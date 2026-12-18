#include "fake_video.h"

#include "fake_openxr.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "clock.h"
#include "fixed_queue.h"
#include "nv12.h"
#include "stop_event.h"
#include "thread_name.h"
#include "video_platform.h"

namespace fake_video {
namespace {

std::mutex gMutex;
std::optional<Options> gOptions;  // set while the fakes are installed
std::vector<std::string> gEvents;
std::atomic<int> gViolations{0};
std::atomic<int> gEncodersWithInput{0};
std::atomic<int> gDequeues{0};
std::atomic<int> gHeldOutputs{0};
std::atomic<int> gPoseLookups{0};
std::atomic<int> gReaderImages{0};
std::atomic<int> gFanoutImages{0};
std::atomic<int> gSyncRequests{0};
std::atomic<int> gFillCalls{0};
std::atomic<int> gMlPerceptionPreloads{0};
std::atomic<int> gCamerasOpened{0};
std::atomic<int> gCameraOpenAttempts{0};
std::atomic<int> gFramesAfterEnd{0};
class FakeReader;
FakeReader* gReader = nullptr;  // the reader that is open, under gMutex

Options options() {
  std::lock_guard<std::mutex> lock(gMutex);
  return gOptions.value_or(Options{});
}

// A lookup in Magic Leap's world. The head's is the one the options slow down.
void lookUp(bool head) {
  if (fake_xr::gForbiddenThread.load() == std::this_thread::get_id()) ++fake_xr::gForbiddenCalls;
  if (!head) return;
  ++gPoseLookups;
  const Options opt = options();
  if (opt.poseLookupThrows) throw std::runtime_error("pose lookup");
  if (opt.poseLookupNs > 0) std::this_thread::sleep_for(std::chrono::nanoseconds(opt.poseLookupNs));
}

std::string label(ml2rec::VideoKind kind) { return kind == ml2rec::VideoKind::kRgbMr ? "rgb_mr" : "rgb_cv"; }

void event(ml2rec::VideoKind kind, const char* what) {
  std::lock_guard<std::mutex> lock(gMutex);
  gEvents.push_back(label(kind) + " " + what);
}

// On a thread of its own: the caller may be blocked in joins afterwards, and a ManualClock waits for
// every thread that has ever waited on it.
void waitOnOwnThread(int64_t ns) {
  if (ns > 0) {
    std::thread([ns] { ml2rec::StopEvent().waitForNs(ns); }).join();
  }
}

// What the camera draws into. It outlives both sides, so a late frame, or a camera that closes on a
// freed surface, is a violation, not a crash. Open while anyone holds it; the encoder holds it until
// it is freed.
struct Surface : std::enable_shared_from_this<Surface> {
  std::mutex mutex;
  int holds = 1;
  bool open = true;
  ml2rec::FixedQueue<int64_t, 256> ptsUs;  // keep fake codec allocations off image callbacks
  bool ended = false;
  bool syncRequested = false;
  ml2rec::StopEvent outputChanged;  // set when there is something to take out
};

void hold(Surface* s, int change) {
  std::lock_guard<std::mutex> lock(s->mutex);
  s->holds += change;
  if (s->holds < 0) ++gViolations;
  if (s->holds <= 0) s->open = false;
}

// Never freed, as no camera that closes late outlives them.
std::shared_ptr<Surface> newSurface() {
  static auto* surfaces = new std::vector<std::shared_ptr<Surface>>;
  auto s = std::make_shared<Surface>();
  std::lock_guard<std::mutex> lock(gMutex);
  surfaces->push_back(s);
  return s;
}

class FakeEncoder : public ml2rec::Encoder {
 public:
  ~FakeEncoder() override {
    hold(surface_.get(), -1);
    event(kind_, "encoder freed");
  }

  int start(const ml2rec::VideoConfig& config, bool surfaceInput) override {
    inputOptions_ = fake_video::options();
    const auto& opt = inputOptions_;
    if (opt.onEncoderStart) opt.onEncoderStart();
    if (opt.encoderThrows) throw std::runtime_error("no encoder");
    kind_ = config.kind;
    surfaceInput_ = surfaceInput;
    width_ = config.width;
    height_ = config.height;
    if (!surfaceInput) input_.resize(static_cast<size_t>(width_) * height_ * 3 / 2);
    ++gEncodersWithInput;
    gop_ = config.keyframeIntervalFrames > 0 ? static_cast<int>(config.keyframeIntervalFrames) : 30;
    return ML2REC_OK;
  }
  std::string name() const override { return options().encoderName; }
  void* inputSurface() const override { return surfaceInput_ ? surface_.get() : nullptr; }
  void requestSync() override {
    ++gSyncRequests;
    if (gaveOutput_ && options().syncRequestThrows) throw std::runtime_error("sync request");
    if (options().syncRequestIgnored) return;
    std::lock_guard<std::mutex> lock(surface_->mutex);
    surface_->syncRequested = true;
  }
  ptrdiff_t fillInput(const ml2rec_image_frame& frame) override {
    return fill(frame, nullptr, nullptr);
  }
  ptrdiff_t fillInputWithResize(const ml2rec_image_frame& frame, ml2rec::Nv12Resampler& resampler,
                                uint8_t* downscaleDst) override {
    if (!downscaleDst || !resampler.valid() || resampler.srcWidth() != width_ ||
        resampler.srcHeight() != height_)
      return ML2REC_ERR_INVALID_ARG;
    return fill(frame, &resampler, downscaleDst);
  }
  ptrdiff_t fill(const ml2rec_image_frame& frame, ml2rec::Nv12Resampler* resampler, uint8_t* dst) {
    if (frame.width != width_ || frame.height != height_ || !ml2rec::validNv12Input(frame)) {
      return ML2REC_ERR_INVALID_ARG;
    }
    const int call = fillCount_++;
    ++gFillCalls;
    const auto& opt = inputOptions_;
    if (opt.failFillOnFrame >= 0 && call == opt.failFillOnFrame) {
      return ML2REC_ERR_DEVICE;
    }
    if (std::find(opt.busyFillOnFrames.begin(), opt.busyFillOnFrames.end(), call) !=
        opt.busyFillOnFrames.end()) {
      return ML2REC_ERR_STATE;
    }
    if (surfaceInput_) return ML2REC_ERR_INTERNAL;
    if (resampler) {
      resampler->copyToNv12AndResize(frame, input_.data(), width_, height_, dst);
    } else {
      ml2rec::copyToNv12(frame, input_.data(), width_, height_);
    }
    if (opt.onFill) opt.onFill(frame.raw_capture_time_ns, input_, resampler != nullptr);
    return 0;
  }
  int queueInput(ptrdiff_t, int64_t ptsUs) override {
    const int call = queueCount_++;
    const auto& opt = inputOptions_;
    if (opt.failQueueOnFrame >= 0 && call == opt.failQueueOnFrame) {
      return ML2REC_ERR_DEVICE;
    }
    std::lock_guard<std::mutex> lock(surface_->mutex);
    if (surface_->ended) ++gViolations;
    if (call == opt.silentDropOnFrame) return ML2REC_OK;
    if (surface_->ptsUs.push(ptsUs)) ++gViolations;
    surface_->outputChanged.set();
    return ML2REC_OK;
  }
  void endInput() override {
    if (inputOptions_.onEncoderEnd) inputOptions_.onEncoderEnd();
    event(kind_, "encoder input ended");
    --gEncodersWithInput;
    std::lock_guard<std::mutex> lock(surface_->mutex);
    surface_->ended = true;
    if (!options().encoderNeverEnds) surface_->outputChanged.set();
  }

  ml2rec::EncoderOutput dequeue(int64_t timeoutUs) override {
    ++gDequeues;
    if (timeoutUs < 0) ++gViolations;  // Android waits for ever
    const Options opt = options();
    if (opt.dequeueThrows) throw std::runtime_error("dequeue");
    for (int attempt = 0; attempt < 2; ++attempt) {
      ml2rec::EncoderOutput out;
      {
        std::lock_guard<std::mutex> lock(surface_->mutex);
        surface_->outputChanged.reset();
        if (surface_->ended && opt.encoderFailsAtEnd) {
          out.kind = ml2rec::EncoderOutput::Kind::kFailed;
          return out;
        }
        if (!surface_->ptsUs.empty()) {
          if (opt.encoderFails) {
            out.kind = ml2rec::EncoderOutput::Kind::kFailed;
            return out;
          }
          out.kind = ml2rec::EncoderOutput::Kind::kFrame;
          out.ptsUs = surface_->ptsUs.front();
          surface_->ptsUs.pop();
          out.keyframe = sinceKey_ >= gop_ || surface_->syncRequested;
          if (out.keyframe) {
            sinceKey_ = 0;
            surface_->syncRequested = false;
          }
          ++sinceKey_;
        } else if (surface_->ended && !opt.encoderNeverEnds &&
                   !(opt.encodersEndTogether && gEncodersWithInput > 0)) {
          out.kind = ml2rec::EncoderOutput::Kind::kFrame;
          out.end = true;
          ++gHeldOutputs;
          return out;
        }
      }
      if (out.kind == ml2rec::EncoderOutput::Kind::kFrame) {
        if (opt.encoderLatencyNs > 0) {
          std::this_thread::sleep_for(std::chrono::nanoseconds(opt.encoderLatencyNs));
        }
        data_.assign(opt.frameBytes, 0xab);
        const uint8_t nal[] = {0, 0, 0, 1, static_cast<uint8_t>((out.keyframe ? 32 : 1) << 1), 1};
        std::memcpy(data_.data(), nal, sizeof(nal));
        if (out.keyframe) {
          data_.insert(data_.begin(), opt.keyframeParameterSets.begin(),
                       opt.keyframeParameterSets.end());
        }
        out.data = data_.data();
        out.size = data_.size();
        ++gHeldOutputs;
        gaveOutput_ = true;
        return out;
      }
      if (attempt == 0) {
        surface_->outputChanged.waitForNs(timeoutUs * 1000);
      }
    }
    return {};
  }
  void release(const ml2rec::EncoderOutput&) override {
    if (--gHeldOutputs < 0) ++gViolations;
  }

 private:
  ml2rec::VideoKind kind_ = ml2rec::VideoKind::kRgbCv;
  bool surfaceInput_ = true;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  Options inputOptions_;
  std::vector<uint8_t> input_;
  int fillCount_ = 0;
  int queueCount_ = 0;
  int gop_ = 30;
  int sinceKey_ = 1 << 20;  // the first frame is a keyframe
  std::atomic<bool> gaveOutput_{false};
  std::shared_ptr<Surface> surface_ = newSurface();
  std::vector<uint8_t> data_;
};

// Reads the frames of the CV camera's sensor on a thread of its own, as Camera2 delivers an
// AImageReader's images: the CV camera hands it each frame's sensor timestamp.
class FakeReader : public ml2rec::Camera {
 public:
  FakeReader(ml2rec::FrameReaderListener& listener, const ml2rec::VideoConfig& config)
      : listener_(listener), config_(config), options_(options()) {
    event(config_.kind, "reader created");
  }
  ~FakeReader() override {
    if (thread_.joinable()) {
      ++gViolations;  // freed while it runs
      stop();
    }
  }

  int start(void* surface) override {
    if (surface != nullptr) ++gViolations;
    event(config_.kind, "reader opening");
    if (options_.readerOpenFails) return ML2REC_ERR_DEVICE;
    thread_ = std::thread([this] { run(); });
    std::lock_guard<std::mutex> lock(gMutex);
    gReader = this;
    gEvents.push_back(label(config_.kind) + " reader opened");
    return ML2REC_OK;
  }

  void stop() override {
    if (stopped_) return;
    stopped_ = true;
    {
      std::lock_guard<std::mutex> lock(gMutex);
      if (gReader == this) gReader = nullptr;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
    waitOnOwnThread(options_.readerCloseNs);
    event(config_.kind, "reader closed");
  }

  void releaseReader() override {
    if (released_) return;
    released_ = true;
    waitOnOwnThread(options_.readerReleaseNs);
    event(config_.kind, "reader released");
  }

  // Under gMutex.
  void deliver(int64_t sensorTs) {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.push_back(sensorTs);
    wake_.notify_one();
  }

 private:
  void run() {
    const uint32_t w = config_.width, h = config_.height;
    // Planar YUV_420_888, with rows padded.
    const uint32_t stride = w + 8;
    std::vector<uint8_t> y(stride * h), u(stride * h / 2), v(stride * h / 2);
    while (true) {
      int64_t ts = 0;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
        if (stopping_) return;
        ts = pending_.front();
        pending_.pop_front();
      }
      for (uint32_t r = 0; r < h; ++r) {
        for (uint32_t x = 0; x < w; ++x) y[r * stride + x] = static_cast<uint8_t>(ts + r * w + x);
      }
      std::memcpy(y.data(), &ts, sizeof(ts));
      std::fill(u.begin(), u.end(), static_cast<uint8_t>(ts >> 8));
      std::fill(v.begin(), v.end(), static_cast<uint8_t>(ts >> 16));
      ml2rec_image_frame f{};
      f.raw_capture_time_ns = ts;
      f.plane_data[0] = y.data();
      f.plane_data[1] = u.data();
      f.plane_data[2] = v.data();
      f.plane_row_stride[0] = f.plane_row_stride[1] = f.plane_row_stride[2] = stride;
      f.plane_pixel_stride[0] = f.plane_pixel_stride[1] = f.plane_pixel_stride[2] = 1;
      f.plane_data_length[0] = static_cast<uint32_t>(y.size());
      f.plane_data_length[1] = static_cast<uint32_t>(u.size());
      f.plane_data_length[2] = static_cast<uint32_t>(v.size());
      f.width = w;
      f.height = h;
      f.pixel_format = ML2REC_PIXEL_YUV_420_888;
      f.time_source = ML2REC_TIME_BOOTTIME;
      listener_.onImage(f);
      if (++gReaderImages == options_.readerFailsAfter) {
        listener_.onReaderFailed();
        return;
      }
    }
  }

  ml2rec::FrameReaderListener& listener_;
  const ml2rec::VideoConfig config_;
  const Options options_;
  std::mutex mutex_;
  std::condition_variable wake_;  // real time: the test's clock does not drive it
  std::deque<int64_t> pending_;
  bool stopping_ = false;
  bool stopped_ = false;
  bool released_ = false;
  std::thread thread_;
};

void toReader(int64_t sensorTs) {
  std::lock_guard<std::mutex> lock(gMutex);
  if (gReader != nullptr) gReader->deliver(sensorTs);
}

class FakeCamera : public ml2rec::Camera {
 public:
  FakeCamera(ml2rec::CameraListener& listener, const ml2rec::VideoConfig& config)
      : listener_(listener), config_(config), options_(options()) {}
  ~FakeCamera() override {
    if (thread_.joinable()) {
      ++gViolations;  // freed while it runs
      stop();
    }
  }

  int start(void* surface) override {
    event(config_.kind, "camera opening");
    surface_ = static_cast<Surface*>(surface)->shared_from_this();
    waitOnOwnThread(options_.cameraOpenNs);
    if (options_.cameraThrows) throw std::runtime_error("camera");
    const int attempt = ++gCameraOpenAttempts;
    if (options_.cameraOpenFails ||
        (options_.cameraOpenFailsOnAttempt > 0 && attempt == options_.cameraOpenFailsOnAttempt)) {
      return ML2REC_ERR_DEVICE;
    }
    event(config_.kind, "camera opened");
    if (!options_.failFanoutOnly) {
      const int opened = gCamerasOpened++;
      fails_ = options_.cameraFailsAfterNs > 0 &&
               (options_.failingCameras == 0 || opened < options_.failingCameras);
    }
    thread_ = std::thread([this] { run(); });
    return ML2REC_OK;
  }

  void stop() override {
    event(config_.kind, "camera closing");
    stop_.set();
    if (thread_.joinable()) {
      thread_.join();
    }
    waitOnOwnThread(options_.cameraCloseNs);
    if (surface_) {
      // Closing frees the camera's output on the surface, as Camera2's does.
      std::lock_guard<std::mutex> lock(surface_->mutex);
      if (!surface_->open) ++gViolations;
    }
    event(config_.kind, "camera closed");
  }

 private:
  void run() {
    std::optional<fake_xr::ForbidCalls> forbid;
    if (options_.cameraForbidsRuntimeCalls) forbid.emplace();
    const int64_t startNs = ml2rec::monotonicNs();
    const int64_t periodNs = static_cast<int64_t>(1e9 / config_.fps);
    uint64_t n = 0;
    while (!stop_.waitForNs(periodNs)) {
      const int64_t now = ml2rec::monotonicNs();
      if (fails_ && now - startNs >= options_.cameraFailsAfterNs) {
        listener_.onCameraFailed(options_.cameraDisconnected
                                     ? ml2rec::CameraFailureReason::kDisconnected
                                     : ml2rec::CameraFailureReason::kError);
        while (options_.callsAfterFailing && !stop_.waitForNs(periodNs)) {
          listener_.onCaptureLost();
        }
        return;
      }
      if (options_.readerImagesFirst) toReader(now);
      // The result first: a frame that comes before it makes the encoder's thread wait in real time.
      if (options_.resultsStopAfterNs == 0 || now - startNs < options_.resultsStopAfterNs) {
        ml2rec::FrameMeta meta;
        meta.captureTNs = now - 20000000;
        meta.captureMlTimeNs = meta.captureTNs + kMlTimeOffsetNs;
        meta.rawTimeNs = now;
        meta.arrivalTNs = now;
        meta.frameNumber = n++;
        listener_.onCaptureResult(now / 1000, meta);
      }
      if (!options_.readerImagesFirst) toReader(now);
      std::lock_guard<std::mutex> lock(surface_->mutex);
      if (surface_->ended && surface_->open && options_.framesAfterEndDropped) {
        ++gFramesAfterEnd;
      } else if (!surface_->open || surface_->ended) {
        ++gViolations;  // a frame into an encoder whose input has ended
      } else {
        if (surface_->ptsUs.push(now / 1000)) ++gViolations;
        surface_->outputChanged.set();
      }
    }
  }

  ml2rec::CameraListener& listener_;
  const ml2rec::VideoConfig config_;
  const Options options_;
  std::shared_ptr<Surface> surface_;
  bool fails_ = false;
  ml2rec::StopEvent stop_;
  std::thread thread_;
};

// Simulates Camera2ReaderSource in CV fanout mode (CV camera id 1 into AImageReader feeding
// VideoPipeline's gated FrameReaderListener without holding an Encoder* or opening Main id 0).
class FakeFanoutCamera : public ml2rec::Camera {
 public:
  FakeFanoutCamera(ml2rec::CameraListener& cameraListener,
                   ml2rec::FrameReaderListener& imageListener, const ml2rec::VideoConfig& config)
      : cameraListener_(cameraListener),
        imageListener_(imageListener),
        config_(config),
        options_(options()) {}
  ~FakeFanoutCamera() override {
    if (thread_.joinable()) {
      ++gViolations;
      stop();
    }
  }

  int start(void* surface) override {
    if (surface != nullptr) ++gViolations;
    event(config_.kind, "fanout opening");
    if (options_.onFanoutOpening) options_.onFanoutOpening(cameraListener_);
    waitOnOwnThread(options_.cameraOpenNs);
    if (options_.cameraThrows) throw std::runtime_error("camera");
    const int attempt = ++gCameraOpenAttempts;
    if (options_.cameraOpenFails ||
        (options_.cameraOpenFailsOnAttempt > 0 && attempt == options_.cameraOpenFailsOnAttempt)) {
      return ML2REC_ERR_DEVICE;
    }
    event(config_.kind, "fanout opened");
    const int opened = gCamerasOpened++;
    fails_ = options_.cameraFailsAfterNs > 0 &&
             (options_.failingCameras == 0 || opened < options_.failingCameras);
    const int64_t startNs = options_.fanoutResultLagFrames ? ml2rec::monotonicNs() : 0;
    thread_ = std::thread([this, startNs] {
      ml2rec::nameThread("fake-image");
      run(startNs, /*resultsOnly=*/false);
    });
    if (options_.fanoutResultLagFrames) {
      resultThread_ = std::thread([this, startNs] {
        ml2rec::nameThread("fake-result");
        run(startNs, /*resultsOnly=*/true);
      });
    }
    return ML2REC_OK;
  }

  void stop() override {
    if (stopped_) return;
    stopped_ = true;
    event(config_.kind, "fanout closing");
    stop_.set();
    if (resultThread_.joinable()) resultThread_.join();
    if (thread_.joinable()) {
      thread_.join();
    }
    waitOnOwnThread(options_.cameraCloseNs);
    event(config_.kind, "fanout closed");
  }

  void releaseReader() override {
    if (released_) return;
    released_ = true;
    waitOnOwnThread(options_.readerReleaseNs);
    event(config_.kind, "fanout released");
  }

 private:
  void deliverImage(int64_t ts, uint32_t w, uint32_t h, uint32_t stride, std::vector<uint8_t>& y,
                    std::vector<uint8_t>& u, std::vector<uint8_t>& v, bool invalid) {
    for (uint32_t r = 0; r < h; ++r) {
      for (uint32_t x = 0; x < w; ++x) y[r * stride + x] = static_cast<uint8_t>(ts + r * w + x);
    }
    std::memcpy(y.data(), &ts, sizeof(ts));
    std::fill(u.begin(), u.end(), static_cast<uint8_t>(ts >> 8));
    std::fill(v.begin(), v.end(), static_cast<uint8_t>(ts >> 16));
    ml2rec_image_frame f{};
    f.raw_capture_time_ns = ts;
    f.plane_data[0] = y.data();
    f.plane_data[1] = u.data();
    f.plane_data[2] = v.data();
    f.plane_row_stride[0] = f.plane_row_stride[1] = f.plane_row_stride[2] = stride;
    f.plane_pixel_stride[0] = f.plane_pixel_stride[1] = f.plane_pixel_stride[2] = 1;
    f.plane_data_length[0] = static_cast<uint32_t>(y.size());
    f.plane_data_length[1] = invalid ? 1u : static_cast<uint32_t>(u.size());
    f.plane_data_length[2] = static_cast<uint32_t>(v.size());
    f.width = w;
    f.height = h;
    f.pixel_format = ML2REC_PIXEL_YUV_420_888;
    f.time_source = ML2REC_TIME_BOOTTIME;
    ++gFanoutImages;
    if (options_.deliverFanout) {
      options_.deliverFanout(imageListener_, f);
    } else {
      imageListener_.onImage(f);
    }
  }

  void run(int64_t startNs, bool resultsOnly) {
    const uint32_t w = config_.width, h = config_.height;
    const uint32_t stride = w + 8;
    const size_t bytes = resultsOnly ? 0 : stride * h;
    std::vector<uint8_t> y(bytes), u(bytes / 2), v(bytes / 2);
    const bool split = options_.fanoutResultLagFrames.has_value();
    if (!split) startNs = ml2rec::monotonicNs();
    const int64_t lag = options_.fanoutResultLagFrames.value_or(0);
    const int64_t periodNs = static_cast<int64_t>(1e9 / config_.fps);
    const int64_t delayNs = std::max<int64_t>(0, resultsOnly ? lag : -lag) * periodNs;
    uint64_t n = 0;
    for (;;) {
      const int64_t ts = startNs + (static_cast<int64_t>(n) + 1) * periodNs;
      if (split ? stop_.waitUntilNs(ts + delayNs) : stop_.waitForNs(periodNs)) break;
      const int64_t now = split ? ts : ml2rec::monotonicNs();
      if (fails_ && now - startNs >= options_.cameraFailsAfterNs) {
        if (!split || resultsOnly) {
          cameraListener_.onCameraFailed(options_.cameraDisconnected
                                             ? ml2rec::CameraFailureReason::kDisconnected
                                             : ml2rec::CameraFailureReason::kError);
        }
        while (options_.callsAfterFailing && !stop_.waitForNs(periodNs)) {
          if (!split || resultsOnly) cameraListener_.onCaptureLost();
          if (!resultsOnly) deliverImage(ml2rec::monotonicNs(), w, h, stride, y, u, v, false);
        }
        return;
      }
      const bool invalid = options_.invalidFanoutFrameOn >= 0 &&
                           static_cast<int>(n) == options_.invalidFanoutFrameOn;
      if (!resultsOnly && options_.readerImagesFirst) {
        deliverImage(now, w, h, stride, y, u, v, invalid);
      }
      if ((!split || resultsOnly) &&
          (options_.resultsStopAfterNs == 0 || now - startNs < options_.resultsStopAfterNs)) {
        ml2rec::FrameMeta meta;
        meta.captureTNs = now - 20000000;
        meta.captureMlTimeNs = meta.captureTNs + kMlTimeOffsetNs;
        meta.rawTimeNs = now;
        meta.arrivalTNs = split ? ml2rec::monotonicNs() : now;
        meta.frameNumber = n;
        meta.intrinsicsValid = true;
        const float calibration[] = {float(w), float(h), 48, 50, 31, 16, 74, 1, 2, 3, 4, 5};
        std::copy_n(calibration, 12, meta.intrinsics);
        if (options_.deliverResult) {
          options_.deliverResult(cameraListener_, now / 1000, meta);
        } else {
          cameraListener_.onCaptureResult(now / 1000, meta);
        }
      }
      if (!resultsOnly && !options_.readerImagesFirst) {
        deliverImage(now, w, h, stride, y, u, v, invalid);
      }
      ++n;
    }
    if (resultsOnly) return;
    const int64_t flushBase = ml2rec::monotonicNs();
    for (int i = 0; i < options_.fanoutStopFlushFrames; ++i) {
      const int64_t ts = flushBase + (i + 1) * periodNs;
      ml2rec::FrameMeta meta;
      meta.captureTNs = ts - 20000000;
      meta.captureMlTimeNs = meta.captureTNs + kMlTimeOffsetNs;
      meta.rawTimeNs = ts;
      meta.arrivalTNs = ts;
      meta.frameNumber = n++;
      cameraListener_.onCaptureResult(ts / 1000, meta);
      deliverImage(ts, w, h, stride, y, u, v, false);
    }
  }

  ml2rec::CameraListener& cameraListener_;
  ml2rec::FrameReaderListener& imageListener_;
  const ml2rec::VideoConfig config_;
  const Options options_;
  bool fails_ = false;
  bool stopped_ = false;
  bool released_ = false;
  ml2rec::StopEvent stop_;
  std::thread thread_;
  std::thread resultThread_;
};

}  // namespace

Install::Install(const Options& options) {
  std::lock_guard<std::mutex> lock(gMutex);
  gOptions = options;
  gEvents.clear();
  gViolations = 0;
  gEncodersWithInput = 0;
  gDequeues = 0;
  gHeldOutputs = 0;
  gPoseLookups = 0;
  gReaderImages = 0;
  gFanoutImages = 0;
  gSyncRequests = 0;
  gFillCalls = 0;
  gMlPerceptionPreloads = 0;
  gCamerasOpened = 0;
  gCameraOpenAttempts = 0;
  gFramesAfterEnd = 0;
}

Install::~Install() {
  std::lock_guard<std::mutex> lock(gMutex);
  gOptions.reset();
}

std::vector<std::string> events() {
  std::lock_guard<std::mutex> lock(gMutex);
  return gEvents;
}

int violations() { return gViolations; }
int framesAfterEnd() { return gFramesAfterEnd; }
int dequeues() { return gDequeues; }
int heldOutputs() { return gHeldOutputs; }
int poseLookups() { return gPoseLookups; }
int readerImages() { return gReaderImages; }
int fanoutImages() { return gFanoutImages; }
int syncRequests() { return gSyncRequests; }
int fillCalls() { return gFillCalls; }
int mlPerceptionPreloads() { return gMlPerceptionPreloads; }

int64_t imageTimestamp(const uint8_t* luma) {
  int64_t ts = 0;
  std::memcpy(&ts, luma, sizeof(ts));
  return ts;
}

ml2rec::Pose cameraPose(int64_t mlTime) {
  const float t = static_cast<float>(mlTime % 1000000000000LL) * 1e-9f;
  const XrQuaternionf q = fake_xr::yaw(0.2f * t);
  return {{0.03f * t, 1.6f, -0.01f * t}, {q.x, q.y, q.z, q.w}};
}

bool installed() {
  std::lock_guard<std::mutex> lock(gMutex);
  return gOptions.has_value();
}

}  // namespace fake_video

namespace ml2rec {

void holdSurface(void* surface) { fake_video::hold(static_cast<fake_video::Surface*>(surface), 1); }
void releaseSurface(void* surface) { fake_video::hold(static_cast<fake_video::Surface*>(surface), -1); }

std::unique_ptr<Encoder> createEncoder() {
  return fake_video::installed() ? std::make_unique<fake_video::FakeEncoder>() : nullptr;
}
std::unique_ptr<Camera> createCamera(CameraListener& listener, const ml2rec::VideoConfig& config) {
  return std::make_unique<fake_video::FakeCamera>(listener, config);
}
std::unique_ptr<Camera> createFanoutCamera(CameraListener& cameraListener,
                                           FrameReaderListener& imageListener,
                                           const ml2rec::VideoConfig& config) {
  return std::make_unique<fake_video::FakeFanoutCamera>(cameraListener, imageListener, config);
}
std::unique_ptr<Camera> createFrameReader(FrameReaderListener& listener, const VideoConfig& config) {
  return std::make_unique<fake_video::FakeReader>(listener, config);
}
void preloadMlPerception() { ++fake_video::gMlPerceptionPreloads; }
void prepareMlPerception() {}
bool rgbCameraPose(int64_t mlTime, Vec3f* position, Quatf* orientation) {
  fake_video::lookUp(false);
  const Pose p = fake_video::cameraPose(mlTime);
  *position = p.position;
  *orientation = p.orientation;
  return true;
}
Pose mlHeadPose(int64_t mlTime) {
  fake_video::lookUp(true);
  // As the fake runtime turns the head.
  const XrTime t = mlTime - fake_video::kMlTimeOffsetNs + fake_xr::gXrOffsetNs;
  const XrQuaternionf q = fake_xr::yaw(fake_xr::headYaw(t) + fake_video::kMlworldYaw);
  return {{fake_video::kMlworldShiftM, 1.6f, 0}, {q.x, q.y, q.z, q.w}};
}

}  // namespace ml2rec
