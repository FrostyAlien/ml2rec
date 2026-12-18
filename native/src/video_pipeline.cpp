#include "video_pipeline.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include "clock.h"
#include "hevc_sps.h"
#include "logging.h"
#include "ml_time.h"
#include "nv12.h"
#include "thread_guard.h"
#include "thread_name.h"
#include "xr_reader.h"

namespace ml2rec {
namespace {

// A Camera2 capture result can arrive after its encoded frame; wait this long for it.
constexpr std::chrono::milliseconds kCaptureResultWait{200};

// AMediaCodec_dequeueOutputBuffer returns as soon as there is output.
constexpr int64_t kOutputWaitUs = 100000;
// How long the last output may take once the input has ended.
constexpr int64_t kEndOfStreamWaitNs = 2000000000LL;

std::atomic<void (*)()> gEvictionHookForTest{nullptr};

int64_t toMonotonic(int64_t raw, uint32_t source) {
  switch (source) {
    case ML2REC_TIME_MLTIME:
      return mlTimeToMonotonicNs(raw);
    case ML2REC_TIME_BOOTTIME:
      return boottimeToMonotonicNs(raw);
    default:
      return raw;
  }
}

}  // namespace

void setEvictionHookForTest(void (*hook)()) {
  gEvictionHookForTest.store(hook, std::memory_order_release);
}

VideoPipeline::VideoPipeline(VideoStream& stream, std::shared_ptr<CameraHub> hub)
    : stream_(stream),
      cfg_(stream.config()),
      matcher_(stream.counters(), /*countCaptures=*/!hub),
      live_(stream.live()),
      hub_(std::move(hub)) {
  if (hub_) {
    poseBuffer_ = std::make_unique<PoseBuffer>();
  } else {
    PoseThread::PoseObserver observer;
    if (live_) {
      observer = [this](int64_t, uint64_t liveId, bool hasPoses, const FramePoses& poses) {
        if (liveId != 0) live_->onPoses(liveId, hasPoses, poses);
      };
    }
    poses_ = std::make_unique<PoseThread>([this] { stream_.fail(); }, std::move(observer));
  }
}

VideoPipeline::~VideoPipeline() {
  if (state_ == State::kDrained) return;
  stopInput();
  endInput(INT64_MAX);
  drain();
}

// On a failure the destructor frees what was made.
int VideoPipeline::start() {
  encoder_ = createEncoder();
  if (encoder_ == nullptr) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  const bool fromCamera = isCamera2Source(stream_.source());
  const bool surfaceInput = stream_.source() == VideoSource::kCamera2;
  const int status = encoder_->start(cfg_, surfaceInput);
  if (!encoder_->name().empty()) {
    stream_.setEncoderName(encoder_->name());
    LOGI("%s encoder: %s", stream_.label().c_str(), encoder_->name().c_str());
  }
  if (status != ML2REC_OK) {
    return status;
  }
  if (!isHardwareCodecName(encoder_->name())) {
    LOGW("%s: refusing encoder %s", stream_.label().c_str(),
         encoder_->name().empty() ? "(unnamed)" : encoder_->name().c_str());
    return ML2REC_ERR_UNSUPPORTED;
  }
  state_ = State::kRunning;
  encoderInputGate_.open();
  if (live_ != nullptr) {
    live_->start();
  }
  if (hub_) {
    poseBuffer_->reset();
  } else {
    poses_->start();
  }
  drainThread_ = std::thread([this] {
    guardThread("drain thread", [this] { drainLoop(); },
                [this] {
                  failEncoder();
                  matcher_.discardPending();
                });
  });
  requestSync();
  if (hub_) {
    if (!hub_->attach(this, stream_.configTimeNs())) {
      throw InvalidStateError("live camera is unavailable for recording");
    }
  } else if (fromCamera) {
    // Opening a camera takes most of a second, and the caller is Unity's main thread.
    openCamera();
  }
  return ML2REC_OK;
}

void VideoPipeline::openCamera(bool requestSyncOnOpen) {
  CameraListener& self = *this;
  const bool fanout = stream_.source() == VideoSource::kCamera2Fanout;
  FrameReaderListener* reader = fanout ? static_cast<FrameReaderListener*>(this)
                                       : (live_ != nullptr ? &live_->imageListener() : nullptr);
  void* surface = fanout ? nullptr : encoder_->inputSurface();
  auto rig = std::make_shared<CameraRig>(self, reader, cfg_, surface);
  std::function<void()> opened;
  if (requestSyncOnOpen) {
    opened = [this] { requestSync(); };
  }
  // Opened under rigMutex_ before it is published, so whoever takes rig_ to close it joins
  // CameraRig's open thread only once it exists. open() just starts that thread.
  std::lock_guard<std::mutex> lock(rigMutex_);
  if (stoppingInput_) return;
  // Mark cameraLost_ again on open failure so a later resume can retry reopening the camera.
  rig->open(
      [this] {
        cameraLost_ = true;
        if (stream_.source() == VideoSource::kCamera2Fanout && live_ != nullptr) {
          live_->noteReaderFailed();
        }
        stream_.fail();
      },
      std::move(opened));
  rig_ = std::move(rig);
}

void VideoPipeline::failEncoder() {
  encoderFailed_.store(true, std::memory_order_seq_cst);
  stream_.fail();
}

void VideoPipeline::retireRig(std::shared_ptr<CameraRig> rig) {
  // Keep `rig` in retiringRigs_ until both its gates are closed AND its ClosingCamera is
  // registered in closing().cameras so neither endInput() nor reopenLostCamera() can outrace it.
  struct UnregisterGuard {
    VideoPipeline* self;
    const std::shared_ptr<CameraRig>& rig;
    ~UnregisterGuard() {
      {
        std::lock_guard<std::mutex> lock(self->rigMutex_);
        self->retiringRigs_.erase(
            std::remove(self->retiringRigs_.begin(), self->retiringRigs_.end(), rig),
            self->retiringRigs_.end());
      }
      self->retireCond_.notifyAll();
    }
  } unregister{this, rig};
  rig->closeGates();
  auto trace = rig->closeTrace();
  const ClosingCamera closing([rig] { rig->closeHardware(); }, /*serialize=*/true,
                              [rig] { rig->releaseReaders(); }, stream_.label(), std::move(trace));
}

void VideoPipeline::closeEvictedCamera() {
  std::shared_ptr<CameraRig> evicted;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    // reopenLostCamera() may have retired the evicted rig and published its replacement since the
    // drain thread saw evictPending_.
    if (!evictPending_) return;
    if (stoppingInput_ || state_ != State::kRunning || closing_ != nullptr || rig_ == nullptr) {
      evictPending_ = false;
      return;
    }
    if (rig_->opening()) {
      return;  // retry on the next drain iteration once openCamera() finishes
    }
    evictPending_ = false;
    evicted = std::move(rig_);
    retiringRigs_.push_back(evicted);
  }
  // Close off Camera2's callback thread so the evicted device is released promptly, serialized
  // against any other evicted camera so CV and MR do not stall closing concurrently.
  retireRig(std::move(evicted));
}

bool VideoPipeline::reopenLostCamera() {
  if (hub_) {
    hub_->requestReopenIfLost();
    return false;  // the hub reports the actual reopen
  }
  std::shared_ptr<CameraRig> oldRig;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    // Wait until any concurrent drainLoop eviction has closed its gates and registered its
    // ClosingCamera, so the new CameraRig's waitForClosingCameras() cannot miss the closing rig.
    retireCond_.wait(rigMutex_, [this]() REQUIRES(rigMutex_) {
      return stoppingInput_ || retiringRigs_.empty();
    });
    if (stoppingInput_ || (rig_ && rig_->opening()) || state_ != State::kRunning ||
        encoderFailed_) {
      return false;
    }
    if (!cameraLost_.load()) {
      // Main camera live-frame reader can fail independently while the CV camera keeps running
      // (surface mode only; in camera2_fanout the reader IS the CV camera).
      return stream_.source() == VideoSource::kCamera2 && live_ != nullptr &&
             live_->readerFailed() && rig_ != nullptr && rig_->reopenReader();
    }
    oldRig = std::move(rig_);
    if (oldRig) {
      retiringRigs_.push_back(oldRig);
    }
  }
  // Close the evicted rig's gates before clearing the lost/evict flags and reviving the stream so
  // a late callback from the old camera cannot poison the reopened rig.
  if (oldRig) {
    retireRig(std::move(oldRig));
  }
  cameraLost_ = false;
  evictPending_ = false;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    if (stoppingInput_) return false;
  }
  if (encoderFailed_.load()) return false;
  stream_.revive();
  // failEncoder() sets encoderFailed_ before stream_.fail(); rechecking here ensures a concurrent
  // failure during retireRig() or revive() cannot be overwritten to WAITING.
  if (encoderFailed_.load()) {
    stream_.fail();
    return false;
  }
  // Gate post-reopen P-frames until a keyframe arrives; only when the recording camera itself
  // reopened, so normal pauses (or live-reader-only reopens) do not drop frames in flight.
  stream_.restartAtKeyframe();
  requestSync();
  try {
    openCamera(/*requestSyncOnOpen=*/true);
  } catch (...) {
    cameraLost_ = true;
    stream_.fail();
    throw;
  }
  return true;
}

void VideoPipeline::requestSync() {
  if (!encoderFailed_) encoder_->requestSync();
}

void VideoPipeline::stopInput() {
  if (hub_) return;
  std::shared_ptr<CameraRig> rig;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    if (stoppingInput_) {
      return;
    }
    stoppingInput_ = true;
    rig = rig_;
  }
  retireCond_.notifyAll();
  if (rig == nullptr) {
    return;
  }
  // Keep the fanout reader gate open while Camera2 hardware drains its in-flight frames so images
  // stay paired with their capture results until stop finishes (or endInput closes all gates).
  if (stream_.source() != VideoSource::kCamera2Fanout) {
    rig->closeReaderGate();
  }
  // An opening camera too: the closer waits for it to open, then closes it. Serialized so ML2's MR
  // camera never closes beside CV when CV hits the stop bound or after a sleep (bound 0).
  auto trace = rig->closeTrace();
  auto closer = std::make_unique<ClosingCamera>([rig] { rig->closeHardware(); }, /*serialize=*/true,
                                                [rig] { rig->releaseReaders(); }, stream_.label(),
                                                std::move(trace));
  std::lock_guard<std::mutex> lock(rigMutex_);
  closing_ = std::move(closer);
}

bool VideoPipeline::endInput(int64_t deadlineNs) {
  bool closed = true;
  if (hub_) {
    inputEnding_ = true;
    hub_->detachImages(this);
  } else {
    closed = awaitCamera(deadlineNs);
  }
  encoderInputGate_.close("encoder-input");
  if (!hub_) matcher_.endInput();
  if (state_ == State::kRunning) {
    // Set before the encoder hears of it, so a failure counts as part of the stop.
    giveUpNs_ = monotonicNs() + kEndOfStreamWaitNs;
    encoder_->endInput();
    state_ = State::kInputEnded;
  }
  return closed;
}

bool VideoPipeline::awaitCamera(int64_t deadlineNs) {
  std::unique_ptr<ClosingCamera> closing;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    stoppingInput_ = true;
    closing = std::move(closing_);
  }
  retireCond_.notifyAll();
  bool closed = true;
  if (closing) {
    closed = closing->waitUntil(deadlineNs);
    closing.reset();
  } else {
    joinClosedCameras();
  }
  std::shared_ptr<CameraRig> rig;
  std::vector<std::shared_ptr<CameraRig>> retiring;
  {
    std::lock_guard<std::mutex> lock(rigMutex_);
    rig = std::move(rig_);
    retiring = retiringRigs_;
  }
  if (!closed) {
    LOGW("%s: the camera is still closing (%s); the file does not wait for it",
         stream_.label().c_str(), rig ? rig->closeStatus().c_str() : "no rig");
  }
  if (rig != nullptr) {
    rig->closeGates();  // what the camera still says is not heard
    rig.reset();
  }
  for (auto& oldRig : retiring) {
    oldRig->closeGates();
  }
  return closed;
}

void VideoPipeline::drain() {
  const bool drained = drainThread_.joinable();
  if (drained) {
    drainThread_.join();
    state_ = State::kDrained;
  }
  if (hub_) {
    hub_->detachSink(this);
    hub_.reset();
    poseBuffer_->close();
    // The codec can silently consume inputs without producing corresponding output buffers.
    const uint64_t queued = hubQueued_.load() - hubQueueFailed_.load();
    if (queued > hubDequeued_) stream_.counters().framesDropped += queued - hubDequeued_;
    flushCameraEvents();
    if (drained) {
      LOGI("%s: %llu frames written without poses (hub poses not ready %llu) invalid_images=%llu",
           stream_.label().c_str(), static_cast<unsigned long long>(stream_.framesWithoutPoses()),
           static_cast<unsigned long long>(poseBuffer_->notReady()),
           static_cast<unsigned long long>(fanoutInvalidImages_.load(std::memory_order_relaxed)));
    }
  } else if (poses_) {
    poses_->stop();
    if (live_) live_->stop();
  }
  if (drained && poses_) {
    const PoseCounts c = poses_->counts();
    LOGI("%s: %llu frames written without poses (queue full %llu, not ready %llu); lookups: world "
         "unknown %llu, Magic Leap failed %llu, space changed %llu",
         stream_.label().c_str(), static_cast<unsigned long long>(stream_.framesWithoutPoses()),
         static_cast<unsigned long long>(c.queueFull), static_cast<unsigned long long>(c.notReady),
         static_cast<unsigned long long>(c.worldUnknown),
         static_cast<unsigned long long>(c.mlFailed),
         static_cast<unsigned long long>(c.spaceChanged));
    if (stream_.source() == VideoSource::kCamera2Fanout) {
      LOGI("%s: fanout input_busy_misses=%llu invalid_images=%llu", stream_.label().c_str(),
           static_cast<unsigned long long>(
               stream_.counters().framesInputBusy.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(fanoutInvalidImages_.load(std::memory_order_relaxed)));
    }
  }
  matcher_.finish();  // frames that arrived after the drain thread had ended
}

int VideoPipeline::submitFrame(const ml2rec_image_frame& f) {
  const CallGate::Pass inputPass(encoderInputGate_);
  if (!inputPass || state_ != State::kRunning) {
    return ML2REC_ERR_STATE;
  }
  if (f.width != cfg_.width || f.height != cfg_.height || !validNv12Input(f)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  StreamCounters& c = stream_.counters();
  c.framesIn.fetch_add(1, std::memory_order_relaxed);
  if (encoderFailed_) {
    c.framesDropped.fetch_add(1, std::memory_order_relaxed);
    return ML2REC_ERR_STATE;
  }
  FrameMeta meta;
  meta.rawTimeNs = f.raw_capture_time_ns;
  meta.arrivalTNs = monotonicNs();
  meta.captureTNs = toMonotonic(f.raw_capture_time_ns, f.time_source);
  if (f.time_source == ML2REC_TIME_MLTIME) {
    meta.captureMlTimeNs = f.raw_capture_time_ns;
  }
  meta.frameNumber = f.frame_number;
  meta.exposureS = f.exposure_s;
  meta.gain = f.gain;
  meta.intrinsicsValid = f.intrinsics_valid != 0;
  std::memcpy(meta.intrinsics, f.intrinsics, sizeof(meta.intrinsics));
  if (meta.captureTNs == 0) {
    c.framesDropped++;
    return ML2REC_ERR_STATE;
  }
  const ptrdiff_t buffer = encoder_->fillInput(f);
  if (buffer < 0) {
    c.framesDropped++;
    if (buffer == ML2REC_ERR_STATE) {
      c.framesInputBusy.fetch_add(1, std::memory_order_relaxed);
    } else if (buffer != ML2REC_ERR_INVALID_ARG) {
      failEncoder();
    }
    // With no free buffer the encoder is busy; never wait on the camera thread.
    return buffer == ML2REC_ERR_STATE ? ML2REC_OK : static_cast<int>(buffer);
  }
  const int64_t ptsUs = meta.captureTNs / 1000;
  requestPoses(ptsUs, &meta);
  matcher_.add(ptsUs, meta);
  const int qst = encoder_->queueInput(buffer, ptsUs);
  if (qst != ML2REC_OK) {
    failEncoder();
    return qst;
  }
  return ML2REC_OK;
}

void VideoPipeline::onImage(const ml2rec_image_frame& image) {
  guardThread("fanout image", [&] { onFanoutImage(image); }, [this] { failEncoder(); });
}

void VideoPipeline::onFanoutImage(const ml2rec_image_frame& image) {
  const FanoutFrame frame(image, cfg_, live_, cameraLost_);
  if (!frame) {
    fanoutInvalidImages_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const CallGate::Pass inputPass(encoderInputGate_);
  if (!inputPass || state_.load(std::memory_order_acquire) != State::kRunning ||
      encoderFailed_.load(std::memory_order_acquire)) {
    frame.resizeLive();
    return;
  }
  Nv12Resampler* resize = frame.resampler();
  const ptrdiff_t buffer = resize
                               ? encoder_->fillInputWithResize(image, *resize, frame.livePixels())
                               : encoder_->fillInput(frame.encodeSource());
  if (buffer < 0) {
    frame.resizeLive();
    if (buffer == ML2REC_ERR_STATE) {
      // Codec input queue temporarily full: skip before encoding without requestSync() (HEVC
      // references stay intact) and without matcher_.lost() (FrameMatcher accounts the drop).
      stream_.counters().framesInputBusy.fetch_add(1, std::memory_order_relaxed);
    } else {
      LOGW("%s: fanout encoder fillInput failed (%td)", stream_.label().c_str(), buffer);
      failEncoder();
    }
    return;
  }
  const int qst = encoder_->queueInput(buffer, image.raw_capture_time_ns / 1000);
  if (qst != ML2REC_OK) {
    LOGW("%s: fanout encoder queueInput failed (%d)", stream_.label().c_str(), qst);
    failEncoder();
  }
}

bool VideoPipeline::onHubImage(const ml2rec_image_frame& image,
                               const ml2rec_image_frame& encodeSrc, Nv12Resampler* resize,
                               uint8_t* livePixels, bool* outQueued) {
  const CallGate::Pass inputPass(encoderInputGate_);
  if (!inputPass || state_ != State::kRunning) return false;
  StreamCounters& c = stream_.counters();
  c.framesIn.fetch_add(1, std::memory_order_relaxed);
  if (encoderFailed_.load(std::memory_order_acquire)) {
    c.framesDropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  bool filled = false;
  guardThread(
      "hub image",
      [&] {
        const ptrdiff_t buffer = resize ? encoder_->fillInputWithResize(image, *resize, livePixels)
                                        : encoder_->fillInput(encodeSrc);
        if (buffer < 0) {
          c.framesDropped.fetch_add(1, std::memory_order_relaxed);
          if (buffer == ML2REC_ERR_STATE) {
            c.framesInputBusy.fetch_add(1, std::memory_order_release);
          } else {
            failEncoder();
          }
          return;
        }
        filled = true;  // the live pixels are complete even if queueInput fails
        hubQueued_.fetch_add(1, std::memory_order_relaxed);
        if (encoder_->queueInput(buffer, image.raw_capture_time_ns / 1000) == ML2REC_OK) {
          *outQueued = true;
        } else {
          hubQueueFailed_.fetch_add(1, std::memory_order_relaxed);
          c.framesDropped.fetch_add(1, std::memory_order_relaxed);
          failEncoder();
        }
      },
      [&] {
        if (filled) hubQueueFailed_.fetch_add(1, std::memory_order_relaxed);
        c.framesDropped.fetch_add(1, std::memory_order_relaxed);
        failEncoder();
      });
  return filled;
}

void VideoPipeline::onHubInvalidImage() {
  StreamCounters& c = stream_.counters();
  c.framesIn.fetch_add(1, std::memory_order_relaxed);
  c.framesDropped.fetch_add(1, std::memory_order_relaxed);
  fanoutInvalidImages_.fetch_add(1, std::memory_order_relaxed);
}

void VideoPipeline::onHubCaptureResult(int64_t ptsUs, const FrameMeta& meta) {
  matcher_.captured(ptsUs, meta);
}

void VideoPipeline::onHubCaptureLost() { matcher_.lost(); }

void VideoPipeline::onHubPoses(int64_t ptsUs, const FramePoses& poses) {
  poseBuffer_->put(ptsUs, poses);
}

void VideoPipeline::onHubStopped() {
  if (!inputEnding_ && state_ == State::kRunning) {
    hubStoppedEventPending_ = true;
    stream_.fail();
  }
  matcher_.endInput();
  poseBuffer_->close();
}

void VideoPipeline::onHubCameraLost(CameraFailureReason reason) {
  if (inputEnding_ || state_ != State::kRunning) return;
  hubCameraLostSeen_ = true;
  if (reason == CameraFailureReason::kDisconnected) evictEventPending_ = true;
  stream_.fail();
}

void VideoPipeline::onHubCameraReopened() {
  if (inputEnding_ || state_ != State::kRunning || encoderFailed_ ||
      !hubCameraLostSeen_.exchange(false)) {
    return;
  }
  stream_.revive();
  if (encoderFailed_) {
    stream_.fail();
    return;
  }
  stream_.restartAtKeyframe();
  reopenEventPending_ = true;
}

void VideoPipeline::onHubCameraOpened() {
  const CallGate::Pass pass(encoderInputGate_);
  if (pass && !inputEnding_) {
    guardThread("hub camera sync", [this] { requestSync(); }, [this] { failEncoder(); });
  }
}

void VideoPipeline::onHubPoseFailed() {
  poseBuffer_->close();
  stream_.fail();
}

void VideoPipeline::flushCameraEvents() {
  // Take later notifications first so a concurrent reopen cannot overtake its eviction.
  const bool hub = cfg_.source == VideoSource::kCamera2Hub;
  const bool stopped = hub && hubStoppedEventPending_.exchange(false);
  const bool reopened = hub && reopenEventPending_.exchange(false);
  if (evictEventPending_.exchange(false)) stream_.noteCameraEvent("camera_evicted");
  if (reopened) stream_.noteCameraEvent("camera_reopened");
  if (stopped) stream_.noteCameraEvent("camera_hub_stopped");
}

void VideoPipeline::onReaderFailed() {
  if (live_ != nullptr) {
    live_->noteReaderFailed();
  }
  onCameraFailed(CameraFailureReason::kError);
}

void VideoPipeline::onCaptureResult(int64_t ptsUs, const FrameMeta& meta) {
  const bool encoderFailed = encoderFailed_.load(std::memory_order_acquire);
  if (encoderFailed && live_ == nullptr) {
    matcher_.lost();
    return;
  }
  guardThread("capture result",
              [&] {
                FrameMeta requested = meta;
                // Enqueue live metadata before poses_->request() so PoseThread's acquire pop
                // strictly happens-after the live pending push; pass-through keeps FIFO order and
                // avoids taking ring_.mutex_ on the Camera2 callback thread even when mlTime == 0.
                const uint64_t liveId =
                    (live_ != nullptr && meta.captureTNs != 0) ? live_->expectPoses(meta) : 0;
                if (encoderFailed) {
                  // Live frames outlive the encoder. Their lookups also land in PoseThread's
                  // pose buffer, which drops the oldest once no drain thread takes them.
                  if (liveId != 0) requestPoses(ptsUs, &requested, liveId);
                  matcher_.lost();
                  return;
                }
                requestPoses(ptsUs, &requested, liveId);
                matcher_.captured(ptsUs, requested);
              },
              [this] { stream_.fail(); });
}

void VideoPipeline::requestPoses(int64_t ptsUs, FrameMeta* meta, uint64_t liveId) {
  if (meta->captureMlTimeNs == 0) {
    if (liveId != 0) {
      poses_->request(ptsUs, meta->captureTNs, 0, 0, liveId);
    }
    return;  // no time to look poses up at
  }
  meta->posesRequested = poses_->request(ptsUs, meta->captureTNs, meta->captureMlTimeNs,
                                         XrReader::get().spaceEpoch(), liveId);
  meta->posesMissing = !meta->posesRequested;
}

void VideoPipeline::addPoses(int64_t ptsUs, FrameMeta* meta) {
  if (!meta->posesRequested) {
    return;
  }
  FramePoses p;
  const bool found = poseBuffer_ ? poseBuffer_->take(ptsUs, &p) : poses_->take(ptsUs, &p);
  if (!found) {
    meta->posesMissing = true;
    return;
  }
  meta->poseValid = p.cameraValid;
  meta->position = p.cameraPosition;
  meta->orientation = p.cameraOrientation;
  meta->headInWorld = p.headInWorld;
  meta->headInMlworld = p.headInMlworld;
}

void VideoPipeline::onCaptureLost() { matcher_.lost(); }

void VideoPipeline::onCameraFailed(CameraFailureReason reason) {
  cameraLost_ = true;
  evictPending_ = true;
  if (reason == CameraFailureReason::kDisconnected) {
    evictEventPending_.store(true, std::memory_order_release);
  }
  if (stream_.source() == VideoSource::kCamera2Fanout && live_ != nullptr) {
    live_->noteReaderFailed();
  }
  stream_.fail();
}

// ML2's encoder writes parameter sets that players misread: frames padded to 1472 columns without a
// crop, and a limited colour range with no standard.
const uint8_t* VideoPipeline::fixParameterSets(const uint8_t* data, size_t* size) {
  const HevcFix fix = fixHevcSps(data, *size, cfg_.width, cfg_.height, fixedData_);
  if (fix == HevcFix::kUnsupported && !fixWarned_) {
    fixWarned_ = true;
    LOGW("%s: the stream keeps its own size and colour labels", stream_.label().c_str());
  }
  if (fix != HevcFix::kFixed) {
    return data;
  }
  *size = fixedData_.size();
  return fixedData_.data();
}

void VideoPipeline::drainLoop() {
  nameThread("ml2rec-drain");
  const auto metaWait = isCamera2Source(stream_.source()) ? kCaptureResultWait
                                                          : std::chrono::milliseconds(0);
  while (true) {
    flushCameraEvents();
    if (evictPending_.load()) {
      if (void (*hook)() = gEvictionHookForTest.load(std::memory_order_acquire)) hook();
      closeEvictedCamera();
    }
    int64_t waitUs = kOutputWaitUs;
    if (const int64_t giveUpNs = giveUpNs_; giveUpNs != 0) {
      const int64_t leftNs = giveUpNs - monotonicNs();
      if (leftNs <= 0) {  // a negative wait would never end
        LOGW("%s: no end-of-stream from the encoder", stream_.label().c_str());
        stream_.stopIncomplete();
        break;
      }
      waitUs = std::min(waitUs, leftNs / 1000 + 1);
    }
    const EncoderOutput out = encoder_->dequeue(waitUs);
    if (out.kind == EncoderOutput::Kind::kNone) {
      continue;
    }
    if (out.kind == EncoderOutput::Kind::kFailed) {
      LOGW("%s: the encoder failed", stream_.label().c_str());
      failEncoder();
      bool stopping = inputEnding_ || giveUpNs_.load() != 0;
      if (!stopping && !hub_) {
        std::lock_guard<std::mutex> lock(rigMutex_);
        stopping = stoppingInput_;
      }
      if (stopping) stream_.stopIncomplete();  // what was in flight at the stop is lost
      break;
    }
    // Released on every way out, an exception too: the encoder cannot reuse the buffer until then.
    const struct Release {
      Encoder& encoder;
      const EncoderOutput& out;
      ~Release() { encoder.release(out); }
    } release{*encoder_, out};
    const uint8_t* data = out.data;
    size_t size = out.size;
    const bool config = out.kind == EncoderOutput::Kind::kCodecConfig;
    if (size > 0 && (config || out.keyframe)) {
      data = fixParameterSets(data, &size);
    }
    if (size > 0 && config) {
      stream_.setCodecConfig(data, size);
    } else if (size > 0) {
      if (hub_) ++hubDequeued_;
      FrameMeta meta;
      if (matcher_.take(out.ptsUs, &meta, metaWait)) {
        addPoses(out.ptsUs, &meta);  // waits briefly for a lookup under way
        stream_.writeEncoded(data, size, out.keyframe, out.ptsUs, meta);
      } else {
        if (hub_) ++stream_.counters().framesDropped;
        stream_.encodedFrameLost();
        LOGW("%s: no capture metadata for pts %lld", stream_.label().c_str(),
             static_cast<long long>(out.ptsUs));
      }
    }
    if (out.end) {
      break;
    }
  }
  flushCameraEvents();
  matcher_.discardPending();
}

}  // namespace ml2rec
