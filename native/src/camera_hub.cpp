#include "camera_hub.h"

#include <algorithm>
#include <cinttypes>
#include <tuple>
#include <utility>

#include "camera_rig.h"
#include "clock.h"
#include "logging.h"
#include "ml_time.h"
#include "session.h"
#include "thread_guard.h"
#include "thread_name.h"
#include "xr_reader.h"

namespace ml2rec {

std::mutex gCvMutex;
CvOwner gCvOwner GUARDED_BY(gCvMutex) = CvOwner::kNone;
std::weak_ptr<CameraHub> gActiveCvHub GUARDED_BY(gCvMutex);
float gActiveMrFps GUARDED_BY(gCvMutex) = 0;

namespace {

void recordSkew(CameraHub::CallbackSkewStats& stats, int64_t ns) {
  constexpr std::array<int64_t, 9> edgesNs = {
      -50000000, -20000000, -10000000, -5000000, 0, 5000000, 10000000, 20000000, 50000000};
  if (stats.count == 0 || ns < stats.minNs) stats.minNs = ns;
  if (stats.count == 0 || ns > stats.maxNs) stats.maxNs = ns;
  ++stats.count;
  stats.resultBeforeImage += ns < 0;
  stats.resultAfterImage += ns > 0;
  stats.sameTime += ns == 0;
  const auto bin = std::upper_bound(edgesNs.begin(), edgesNs.end(), ns);
  ++stats.buckets[bin - edgesNs.begin()];
}

void logSkew(const CameraHub::CallbackSkewStats& stats) {
  const auto& b = stats.buckets;
  LOGI("live camera callback skew (result-image ms): count=%" PRIu64 " min=%.6f max=%.6f "
       "before=%" PRIu64 " after=%" PRIu64 " same=%" PRIu64 " skipped=%" PRIu64
       " overwritten=%" PRIu64 " buckets=[%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
       ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "]",
       stats.count, stats.minNs * 1e-6, stats.maxNs * 1e-6, stats.resultBeforeImage,
       stats.resultAfterImage, stats.sameTime, stats.skipped, stats.overwritten, b[0], b[1],
       b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9]);
}

VideoConfig fanoutConfig(VideoConfig cfg) {
  validateVideoCaptureDims(cfg.width, cfg.height, cfg.fps);
  std::tie(cfg.liveWidth, cfg.liveHeight) =
      resolveLiveDimensions(cfg.width, cfg.height, cfg.liveWidth, cfg.liveHeight);
  if (cfg.liveFrameIntervalFrames < 1 || cfg.liveFrameIntervalFrames > 60) {
    throw std::invalid_argument("interval_frames must be from 1 to 60");
  }
  cfg.kind = VideoKind::kRgbCv;
  cfg.source = VideoSource::kCamera2Fanout;
  return cfg;
}

}  // namespace

CameraHub::CameraHub(const VideoConfig& config)
    : cfg_(fanoutConfig(config)),
      live_(cfg_),
      poses_(
          [this] {
            workerFailed_ = true;
            notify();
          },
          [this](int64_t ptsUs, uint64_t id, bool valid, const FramePoses& poses) {
            onPoses(ptsUs, id, valid, poses);
          },
          /*bufferResults=*/false, "ml2rec-hubpose", /*waitTimeoutNs=*/-1) {}

CameraHub::~CameraHub() {
  stop();
}

int CameraHub::start() {
  std::lock_guard<std::mutex> lock(lifecycleMutex_);
  if (state() != State::kIdle) return ML2REC_ERR_STATE;
  const auto self = shared_from_this();
  {
    std::lock_guard<std::mutex> cv(gCvMutex);
    if (gCvOwner == CvOwner::kSession) {
      throw InvalidStateError("CV camera is already in use by an active recording");
    }
    if (gCvOwner == CvOwner::kHub) throw InvalidStateError("a live camera is already active");
    if (gActiveMrFps > 0 && !matchesCaptureFps(cfg_.fps, gActiveMrFps)) {
      throw std::invalid_argument("live camera fps must match the active rgb_mr recording");
    }
    gCvOwner = CvOwner::kHub;
  }
  try {
    preloadMlPerception();
    live_.start();
    poses_.start();
    state_ = State::kStarting;
    hubThread_ = std::thread([this] {
      nameThread("ml2rec-hub");
      guardThread(
          "camera hub", [this] { run(); },
          [this] {
            workerFailed_ = true;
            cameraLost_ = true;
            live_.noteReaderFailed();
            std::lock_guard<std::mutex> lock(sinkMutex_);
            state_ = State::kFailed;
            if (sink_) sink_->onHubCameraLost(CameraFailureReason::kError);
          });
      guardThread("camera hub close", [this] { retire(); }, [] {});
    });
  } catch (...) {
    poses_.stop();
    live_.stop();
    state_ = State::kStopped;
    std::lock_guard<std::mutex> cv(gCvMutex);
    gCvOwner = CvOwner::kNone;
    throw;
  }
  std::lock_guard<std::mutex> cv(gCvMutex);
  gActiveCvHub = self;
  return ML2REC_OK;
}

int CameraHub::stop() {
  {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);
    if (!hubThread_.joinable()) {
      state_ = State::kStopped;
      return ML2REC_OK;
    }
    stopRunning();
  }
  logSkew(callbackSkewStats());
  return ML2REC_OK;
}

void CameraHub::stopRunning() {
  const int64_t deadline = monotonicNs() + Session::kCameraCloseBoundNs;
  {
    std::lock_guard<std::mutex> cv(gCvMutex);
    gActiveCvHub.reset();
  }
  {
    std::lock_guard<std::mutex> sinkLock(sinkMutex_);
    stopping_ = true;
    closeSink();
  }
  notify();
  hubThread_.join();
  state_ = State::kStopped;
  {
    // The closer must be registered before another CV owner can start opening.
    std::lock_guard<std::mutex> cv(gCvMutex);
    gCvOwner = CvOwner::kNone;
  }
  poses_.stop();
  live_.stop();
  if (closing_ && !closing_->waitUntil(deadline)) {
    LOGW("live camera: CV still closing in the background");
  }
  closing_.reset();
}

int CameraHub::pause() {
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (stopping_ || state() == State::kIdle || state() == State::kStopped) return ML2REC_ERR_STATE;
  if (paused_) return ML2REC_OK;
  paused_ = true;
  pausedClockOffsetNs_ = boottimeNs() - monotonicNs();
  if (!sink_) {
    pausedForStandby_ = true;
    notify();
  }
  return ML2REC_OK;
}

int CameraHub::resume(int64_t* outAsleepNs) {
  if (!outAsleepNs) return ML2REC_ERR_INVALID_ARG;
  *outAsleepNs = 0;
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (stopping_ || state() == State::kIdle || state() == State::kStopped) return ML2REC_ERR_STATE;
  if (!paused_) return ML2REC_OK;
  const int64_t slept = boottimeNs() - monotonicNs() - pausedClockOffsetNs_;
  paused_ = false;
  const bool standby = std::exchange(pausedForStandby_, false);
  if (slept >= Session::kSleptNs) {
    *outAsleepNs = slept;
    sleepReopenRequested_ = true;
    notify();
  } else if (standby || cameraLost_) {
    reopenRequested_ = true;
    notify();
  }
  return ML2REC_OK;
}

int CameraHub::getState(uint32_t* outState, uint32_t* outRecordingAttached) const {
  if (!outState || !outRecordingAttached) return ML2REC_ERR_INVALID_ARG;
  *outState = static_cast<uint32_t>(state());
  *outRecordingAttached = recordingAttached() ? 1 : 0;
  return ML2REC_OK;
}

int CameraHub::stats(ml2rec_live_frame_stats* out) {
  if (!out) return ML2REC_ERR_INVALID_ARG;
  *out = live_.ring().stats();
  out->reader_failed = live_.readerFailed() ? 1 : 0;
  return ML2REC_OK;
}

int CameraHub::acquireFrame(ml2rec_live_frame* out) {
  if (!out) return ML2REC_ERR_INVALID_ARG;
  if (state() != State::kRunning || live_.readerFailed()) return ML2REC_ERR_STATE;
  return live_.ring().acquire(out);
}

int CameraHub::releaseFrame(uint64_t lease) {
  return live_.ring().release(lease);
}

bool CameraHub::attach(HubSink* sink, int64_t minCaptureTNs) {
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (!sink || stopping_ || sink_ || workerFailed_ || state() == State::kIdle ||
      state() == State::kStopped) {
    return false;
  }
  sinkMinCaptureTNs_ = minCaptureTNs;
  sinkMinPtsUs_ = INT64_MAX;
  sinkLastQueuedPtsUs_ = INT64_MIN;
  sinkMaxPtsUs_ = INT64_MAX;
  sink_ = sink;
  activeSink_ = sink;
  if (pausedForStandby_ || cameraLost_) {
    pausedForStandby_ = false;
    reopenRequested_ = true;
    notify();
  }
  poseSinkGate_.open();
  resultSinkGate_.open();
  imageSinkGate_.open();
  return true;
}

void CameraHub::detachImages(HubSink* sink) {
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (!sink || sink_ != sink) return;
  imageSinkGate_.close("hub-image");
  sinkMaxPtsUs_.store(sinkLastQueuedPtsUs_, std::memory_order_release);
}

void CameraHub::closeSink() {
  if (!sink_) return;
  imageSinkGate_.close("hub-image");
  resultSinkGate_.close("hub-result");
  poseSinkGate_.close("hub-pose");
  if (stopping_) sink_->onHubStopped();
  activeSink_ = nullptr;
  sink_ = nullptr;
}

void CameraHub::detachSink(HubSink* sink) {
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (!sink || sink_ != sink) return;
  closeSink();
  if (paused_ && !stopping_) {
    pausedForStandby_ = true;
    notify();
  }
}

void CameraHub::requestReopenIfLost() {
  std::lock_guard<std::mutex> lock(sinkMutex_);
  if (cameraLost_ && !stopping_) {
    reopenRequested_ = true;
    notify();
  }
}

void CameraHub::notify() {
  workPending_.store(true, std::memory_order_release);
  wake_.signal();
}

void CameraHub::retire() {
  if (!rig_) return;
  auto rig = std::move(rig_);
  rig->closeGates();
  closing_ = std::make_unique<ClosingCamera>(
      [rig] { rig->closeHardware(); }, /*serialize=*/true, [rig] { rig->releaseReaders(); },
      "rgb_cv", rig->closeTrace());
  evictPending_ = false;
}

void CameraHub::open() {
  frameSeen_ = false;
  lastLossReason_ = CameraFailureReason::kError;
  state_ = State::kStarting;
  CameraListener& camera = *this;
  FrameReaderListener* reader = this;
  rig_ = std::make_shared<CameraRig>(camera, reader, cfg_, nullptr);
  rig_->open([this] { onCameraFailed(CameraFailureReason::kError); },
             [this] {
               const CallGate::Pass pass(resultSinkGate_);
               if (pass) activeSink_.load(std::memory_order_relaxed)->onHubCameraOpened();
             });
}

void CameraHub::run() {
  enum class Action { kWait, kRetry, kRetire, kOpen, kReplace };
  constexpr int64_t kOpeningRetryNs = 10000000;
  for (;;) {
    workPending_.exchange(false);
    Action action = Action::kWait;
    {
      std::lock_guard<std::mutex> lock(sinkMutex_);
      if (stopping_) return;
      if (workerFailed_) {
        cameraLost_ = true;
        if (sink_) sink_->onHubPoseFailed();
        break;
      }
      if (pausedForStandby_ && !sink_) {
        state_ = State::kPaused;
        if (rig_) action = Action::kRetire;
      } else if (sleepReopenRequested_) {
        sleepReopenRequested_ = false;
        reopenRequested_ = false;
        action = Action::kReplace;
      } else if (evictPending_ && rig_) {
        if (rig_->opening()) {
          action = Action::kRetry;
        } else {
          state_ = State::kFailed;
          if (sink_) sink_->onHubCameraLost(lastLossReason_);
          action = Action::kRetire;
        }
      } else if (reopenRequested_ && !rig_) {
        reopenRequested_ = false;
        if (cameraLost_.exchange(false) && sink_) sink_->onHubCameraReopened();
        action = Action::kOpen;
      } else if (!cameraLost_) {
        // A failure publishes cameraLost_ before evictPending_. Keep a concurrent reopen request.
        reopenRequested_ = false;
        if (frameSeen_ && rig_) state_ = State::kRunning;
      }
    }
    if (action == Action::kRetire || action == Action::kReplace) retire();
    if (action == Action::kReplace) cameraLost_ = false;
    if (action == Action::kOpen || action == Action::kReplace) open();
    if (action == Action::kWait || action == Action::kRetry) {
      wake_.waitForNs(action == Action::kRetry ? kOpeningRetryNs : -1,
                      [this] { return workPending_.load(std::memory_order_acquire); });
    }
  }
  live_.noteReaderFailed();
  state_ = State::kFailed;
}

CameraHub::CallbackSkewStats CameraHub::callbackSkewStats() const {
  std::lock_guard<std::mutex> lock(skewMutex_);
  auto stats = skew_;
  stats.skipped = skewSkipped_.load(std::memory_order_relaxed);
  return stats;
}

void CameraHub::noteArrival(int64_t ptsUs, int64_t timeNs, Callback source) {
  if (timeNs <= 0) return;
  if (!skewMutex_.try_lock()) {
    skewSkipped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  std::lock_guard<std::mutex> lock(skewMutex_, std::adopt_lock);
  for (size_t i = 0; i < pendingArrivals_; ++i) {
    const Arrival prior = arrivals_[i];
    if (prior.ptsUs != ptsUs) continue;
    if (prior.source == source) return;
    arrivals_[i] = arrivals_[--pendingArrivals_];
    recordSkew(skew_, source == Callback::kResult ? timeNs - prior.timeNs : prior.timeNs - timeNs);
    return;
  }
  if (pendingArrivals_ < arrivals_.size()) {
    arrivals_[pendingArrivals_++] = {ptsUs, timeNs, source};
    return;
  }
  const auto oldest = std::min_element(
      arrivals_.begin(), arrivals_.end(),
      [](const Arrival& a, const Arrival& b) { return a.timeNs < b.timeNs; });
  *oldest = {ptsUs, timeNs, source};
  ++skew_.overwritten;
}

void CameraHub::onImage(const ml2rec_image_frame& image) {
  guardThread(
      "camera hub image", [&] { handleImage(image); },
      [this] { onCameraFailed(CameraFailureReason::kError); });
}

void CameraHub::handleImage(const ml2rec_image_frame& image) {
  const FanoutFrame frame(image, cfg_, &live_, cameraLost_);
  const int64_t ptsUs = image.raw_capture_time_ns / 1000;
  if (frame && image.raw_capture_time_ns != 0) {
    noteArrival(ptsUs, frame.arrivalTimeNs(), Callback::kImage);
  }
  if (frame && !frameSeen_.load(std::memory_order_relaxed)) {
    frameSeen_ = true;
    notify();
  }
  bool filled = false;
  {
    const CallGate::Pass pass(imageSinkGate_);
    const int64_t anchor = pass ? sinkMinPtsUs_.load(std::memory_order_acquire) : INT64_MAX;
    if (anchor != INT64_MAX && (ptsUs > anchor || (!frame && image.raw_capture_time_ns == 0))) {
      HubSink* sink = activeSink_.load(std::memory_order_relaxed);
      if (!frame) {
        sink->onHubInvalidImage();
        return;
      }
      bool queued = false;
      filled = sink->onHubImage(image, frame.encodeSource(), frame.resampler(), frame.livePixels(),
                                &queued);
      if (queued) sinkLastQueuedPtsUs_ = std::max(sinkLastQueuedPtsUs_, ptsUs);
    }
  }
  if (frame && !filled) frame.resizeLive();
}

void CameraHub::onCaptureResult(int64_t ptsUs, const FrameMeta& meta) {
  guardThread(
      "camera hub result", [&] { handleCaptureResult(ptsUs, meta); },
      [this] { onCameraFailed(CameraFailureReason::kError); });
}

void CameraHub::handleCaptureResult(int64_t ptsUs, const FrameMeta& meta) {
  if (meta.rawTimeNs != 0) noteArrival(ptsUs, meta.arrivalTNs, Callback::kResult);
  const uint64_t liveId = meta.captureTNs != 0 ? live_.expectPoses(meta) : 0;
  const CallGate::Pass pass(resultSinkGate_);
  bool forSink = false;
  if (pass) {
    if (sinkMinPtsUs_.load(std::memory_order_relaxed) == INT64_MAX) {
      if (meta.captureTNs != 0 && meta.captureTNs >= sinkMinCaptureTNs_) {
        sinkMinPtsUs_.store(ptsUs, std::memory_order_release);
      }
    } else {
      forSink = ptsUs <= sinkMaxPtsUs_.load(std::memory_order_acquire);
    }
  }
  if (!liveId && !forSink) return;
  FrameMeta requested = meta;
  if (meta.captureMlTimeNs != 0) {
    requested.posesRequested = poses_.request(ptsUs, meta.captureTNs, meta.captureMlTimeNs,
                                              XrReader::get().spaceEpoch(), liveId);
    requested.posesMissing = !requested.posesRequested;
  } else if (liveId) {
    poses_.request(ptsUs, meta.captureTNs, 0, 0, liveId);
  }
  if (forSink) activeSink_.load(std::memory_order_relaxed)->onHubCaptureResult(ptsUs, requested);
}

void CameraHub::onCaptureLost() {
  guardThread(
      "camera hub capture loss",
      [this] {
        const CallGate::Pass pass(resultSinkGate_);
        if (pass && sinkMinPtsUs_.load(std::memory_order_relaxed) != INT64_MAX &&
            sinkMaxPtsUs_.load(std::memory_order_acquire) == INT64_MAX) {
          activeSink_.load(std::memory_order_relaxed)->onHubCaptureLost();
        }
      },
      [this] { onCameraFailed(CameraFailureReason::kError); });
}

void CameraHub::onPoses(int64_t ptsUs, uint64_t liveId, bool hasPoses, const FramePoses& poses) {
  if (liveId) live_.onPoses(liveId, hasPoses, poses);
  if (!hasPoses) return;
  const CallGate::Pass pass(poseSinkGate_);
  if (pass && ptsUs <= sinkMaxPtsUs_.load(std::memory_order_acquire)) {
    activeSink_.load(std::memory_order_relaxed)->onHubPoses(ptsUs, poses);
  }
}

void CameraHub::onCameraFailed(CameraFailureReason reason) {
  cameraLost_ = true;
  if (reason == CameraFailureReason::kDisconnected) lastLossReason_ = reason;
  live_.noteReaderFailed();
  evictPending_ = true;
  notify();
}

void CameraHub::onReaderFailed() {
  onCameraFailed(CameraFailureReason::kError);
}

}  // namespace ml2rec
