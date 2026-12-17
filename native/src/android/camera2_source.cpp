// Camera2 NDK capture uses Magic Leap vendor tags for centre-of-exposure time and intrinsics.
// Live pixels come from CV fanout when the app owns Main or Camera2 records MR, otherwise
// from a separate Main reader beside the CV encoder surface.
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadataTags.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "call_gate.h"
#include "clock.h"
#include "logging.h"
#include "ml2rec/ml2rec.h"
#include "ml_time.h"
#include "monotonic_condition.h"
#include "thread_annotations.h"
#include "video_platform.h"

namespace ml2rec {
namespace {

// Magic Leap vendor tags (ml_camera_vendor_tags.h, Magic Leap C SDK 1.12).
constexpr uint32_t kTagCvMlTimeTimestamps = 0x8000000B;  // int64[4], ids 0 and 1
constexpr uint32_t kTagCvIntrinsics = 0x8000001C;        // float[n * 12]
constexpr uint32_t kTagMrCaptureMode = 0x80000105;       // uint8, id 3
constexpr uint32_t kTagMrMlTimeTimestamps = 0x80000106;  // int64[4], id 3
constexpr uint32_t kTagMrIntrinsics = 0x80000113;        // float[n * 12], id 3

// Bounded wait for ACameraCaptureSession onClosed when Binder holds the session ref after close().
constexpr int64_t kSessionCloseWaitNs = 1000000000LL;
// Log any individual Camera2 close phase taking longer than this so slow NDK calls stand out.
constexpr int64_t kSlowClosePhaseNs = 500000000LL;

class Camera2Source;

// Heap-allocated callback context so late Camera2 Binder callbacks never dereference a destroyed
// Camera2Source. Kept alive if onClosed times out until Binder eventually delivers onClosed.
struct CameraCallbackState {
  CallGate gate;
  Camera2Source* owner = nullptr;
  std::atomic<bool> stopping{false};
  std::mutex closedMutex;
  MonotonicCondition closedCond;
  bool sessionClosed GUARDED_BY(closedMutex) = false;
};

void retainUnclosedCallbackState(std::shared_ptr<CameraCallbackState> state) {
  static std::mutex* mutex = new std::mutex;
  static auto* retired PT_GUARDED_BY(*mutex) =
      new std::vector<std::shared_ptr<CameraCallbackState>>;
  std::lock_guard<std::mutex> lock(*mutex);
  retired->erase(std::remove_if(retired->begin(), retired->end(),
                                [](const auto& s) {
                                  std::lock_guard<std::mutex> l(s->closedMutex);
                                  return s->sessionClosed;
                                }),
                 retired->end());
  retired->push_back(std::move(state));
}

class Camera2Source : public Camera {
 public:
  // `cameraId`: Camera2's. Without `results`, no capture result reaches the listener.
  Camera2Source(CameraListener& listener, const VideoConfig& config, uint32_t cameraId, bool results);
  ~Camera2Source() override;

  void setCloseTrace(CameraCloseTrace* trace) override { trace_ = trace; }
  // The surface is an ANativeWindow.
  int start(void* encoderSurface) override;
  void stop() override;

  uint32_t cameraId() const { return cameraId_; }
  void onDeviceFailed(CameraFailureReason reason) { listener_.onCameraFailed(reason); }
  void onCaptureLost() { listener_.onCaptureLost(); }
  void handleResult(const ACameraMetadata* result);

 private:
  static void onCaptureCompleted(void* ctx, ACameraCaptureSession*, ACaptureRequest*,
                                 const ACameraMetadata* result);
  static void onCaptureFailed(void* ctx, ACameraCaptureSession*, ACaptureRequest*,
                              ACameraCaptureFailure*);
  void markPhase(const char* phase) {
    if (trace_ != nullptr) trace_->setHwPhase(static_cast<int32_t>(cameraId_), phase);
  }

  CameraListener& listener_;
  VideoConfig cfg_;
  bool mr_;
  uint32_t cameraId_;
  bool results_;
  CameraCloseTrace* trace_ = nullptr;
  std::shared_ptr<CameraCallbackState> cbState_;
  ACameraManager* manager_ = nullptr;
  ACameraDevice* device_ = nullptr;
  ACaptureSessionOutputContainer* outputs_ = nullptr;
  ACaptureSessionOutput* encoderOutput_ = nullptr;
  ACameraOutputTarget* encoderTarget_ = nullptr;
  ACaptureRequest* request_ = nullptr;
  ACameraCaptureSession* session_ = nullptr;

  int32_t timestampSource_ = 0;  // ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE
  bool missingExposureLogged_ = false;
  ACameraDevice_StateCallbacks deviceCallbacks_{};
  ACameraCaptureSession_stateCallbacks sessionCallbacks_{};
  ACameraCaptureSession_captureCallbacks captureCallbacks_{};
};

// Whether the metadata has at least `count` values for the tag.
bool find(const ACameraMetadata* metadata, uint32_t tag, uint32_t count,
          ACameraMetadata_const_entry* out) {
  return ACameraMetadata_getConstEntry(metadata, tag, out) == ACAMERA_OK && out->count >= count;
}

// Guards NDK AImageReader callbacks from entry (before acquireNextImage) through AImage_delete so
// AImageReader_delete never deadlocks on AImageReader::mLock with an already-posted callback.
struct ReaderCallbackContext {
  CallGate readerGate;
  FrameReaderListener& listener;
  CameraCloseTrace* trace = nullptr;

  explicit ReaderCallbackContext(FrameReaderListener& l, CameraCloseTrace* t)
      : listener(l), trace(t) {}
};

void onReaderImage(void* ctx, AImageReader* reader) {
  auto* state = static_cast<ReaderCallbackContext*>(ctx);
  const CallGate::Pass pass(state->readerGate);
  if (!pass) {
    return;
  }
  AImage* image = nullptr;
  if (AImageReader_acquireNextImage(reader, &image) != AMEDIA_OK || image == nullptr) {
    return;
  }
  if (state->trace != nullptr) {
    state->trace->activeImages.fetch_add(1, std::memory_order_relaxed);
  }
  struct ImageGuard {
    AImage* img;
    ReaderCallbackContext* st;
    ~ImageGuard() {
      AImage_delete(img);
      if (st->trace != nullptr) {
        st->trace->activeImages.fetch_sub(1, std::memory_order_relaxed);
      }
    }
  } guard{image, state};
  ml2rec_image_frame f{};
  int32_t width = 0, height = 0;
  bool ok = AImage_getWidth(image, &width) == AMEDIA_OK &&
            AImage_getHeight(image, &height) == AMEDIA_OK &&
            AImage_getTimestamp(image, &f.raw_capture_time_ns) == AMEDIA_OK && width >= 2 &&
            height >= 2 && (width & 1) == 0 && (height & 1) == 0;
  for (int p = 0; ok && p < 3; ++p) {
    uint8_t* data = nullptr;
    int length = 0;
    int32_t rowStride = 0, pixelStride = 0;
    ok = AImage_getPlaneData(image, p, &data, &length) == AMEDIA_OK &&
         AImage_getPlaneRowStride(image, p, &rowStride) == AMEDIA_OK &&
         AImage_getPlanePixelStride(image, p, &pixelStride) == AMEDIA_OK && data != nullptr &&
         length > 0 && rowStride > 0 && pixelStride > 0;
    if (ok) {
      f.plane_data[p] = data;
      f.plane_row_stride[p] = static_cast<uint32_t>(rowStride);
      f.plane_pixel_stride[p] = static_cast<uint32_t>(pixelStride);
      f.plane_data_length[p] = static_cast<uint32_t>(length);
    }
  }
  f.pixel_format = ML2REC_PIXEL_YUV_420_888;
  if (ok) {
    f.width = static_cast<uint32_t>(width);
    f.height = static_cast<uint32_t>(height);
  }
  // Always deliver to the listener so malformed images are counted as frames_invalid, not silently dropped.
  state->listener.onImage(f);
}

void releaseImageReader(AImageReader*& reader, std::unique_ptr<ReaderCallbackContext>& readerCtx,
                        CameraCloseTrace* trace, uint32_t cameraId) {
  if (reader != nullptr) {
    const int64_t t0 = monotonicNs();
    // Close readerGate before clearing the listener and deleting the reader: already-posted NDK
    // callback messages carry a copy of the listener and must not call acquireNextImage once
    // AImageReader_delete holds mLock.
    if (trace != nullptr) trace->setReaderPhase("readerGateClose");
    if (readerCtx != nullptr) {
      readerCtx->readerGate.close("reader-ndk");
    }
    if (trace != nullptr) trace->setReaderPhase("readerClearListener");
    AImageReader_setImageListener(reader, nullptr);
    if (trace != nullptr) trace->setReaderPhase("readerDelete");
    // Joins the reader's callback thread (NdkImageReader.cpp): readerCtx is safe to free after.
    AImageReader_delete(reader);
    reader = nullptr;
    const int64_t elapsedNs = monotonicNs() - t0;
    if (elapsedNs >= kSlowClosePhaseNs) {
      LOGW("camera %u reader teardown took %lld ms", cameraId,
           static_cast<long long>(elapsedNs / 1000000LL));
    }
    if (trace != nullptr) trace->setReaderPhase("done");
  }
  readerCtx.reset();
}

enum class YuvSizeSupport { kListed, kUnlisted, kUnknown };

// An unlisted YUV_420_888 size can silently select a different stream on ML2.
YuvSizeSupport queryYuvSizeSupport(uint32_t cameraId, uint32_t width, uint32_t height) {
  std::unique_ptr<ACameraManager, decltype(&ACameraManager_delete)> manager(ACameraManager_create(),
                                                                            ACameraManager_delete);
  if (!manager) return YuvSizeSupport::kUnknown;
  const std::string id = std::to_string(cameraId);
  ACameraMetadata* chars = nullptr;
  const auto status = ACameraManager_getCameraCharacteristics(manager.get(), id.c_str(), &chars);
  std::unique_ptr<ACameraMetadata, decltype(&ACameraMetadata_free)> metadata(chars,
                                                                             ACameraMetadata_free);
  ACameraMetadata_const_entry e{};
  if (status != ACAMERA_OK || !metadata ||
      !find(metadata.get(), ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, 4, &e)) {
    return YuvSizeSupport::kUnknown;
  }
  for (size_t i = 0; i + 3 < e.count; i += 4) {
    const int32_t* tuple = e.data.i32 + i;
    if (tuple[0] == AIMAGE_FORMAT_YUV_420_888 && tuple[1] == static_cast<int32_t>(width) &&
        tuple[2] == static_cast<int32_t>(height) &&
        tuple[3] == ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) {
      return YuvSizeSupport::kListed;
    }
  }
  return YuvSizeSupport::kUnlisted;
}

// Camera2 streaming into an AImageReader backed by a gated FrameReaderListener.
// Used in two modes:
// - CV fanout (`cameraListener != nullptr`): CV camera (id 1) with capture results enabled, so
//   VideoPipeline feeds both LiveFrameRing and the buffer-input encoder without Encoder* here.
// - Main live reader (`cameraListener == nullptr`): Main camera (id 0) without results (shares
//   CV's sensor and timestamps; a second output on CV itself leaves one of the two black).
class Camera2ReaderSource : public Camera, private CameraListener {
 public:
  Camera2ReaderSource(CameraListener* cameraListener, FrameReaderListener& imageListener,
                      const VideoConfig& config, uint32_t cameraId, int32_t maxImages,
                      const char* stopPhase, const char* failLog)
      : cameraListener_(cameraListener),
        imageListener_(imageListener),
        cfg_(config),
        cameraId_(cameraId),
        maxImages_(maxImages),
        stopPhase_(stopPhase),
        failLog_(failLog) {}
  ~Camera2ReaderSource() override {
    stop();
    releaseReader();
  }

  void setCloseTrace(CameraCloseTrace* trace) override { trace_ = trace; }
  int start(void*) override {
    VideoConfig reader = cfg_;
    if (cameraListener_ != nullptr) {
      if (queryYuvSizeSupport(cameraId_, reader.width, reader.height) ==
          YuvSizeSupport::kUnlisted) {
        LOGW("camera %u: YUV_420_888 %ux%u is not in available stream configurations", cameraId_,
             reader.width, reader.height);
        return ML2REC_ERR_DEVICE;
      }
    } else if (cfg_.liveWidth && cfg_.liveHeight &&
               (cfg_.liveWidth < cfg_.width || cfg_.liveHeight < cfg_.height)) {
      if (queryYuvSizeSupport(cameraId_, cfg_.liveWidth, cfg_.liveHeight) ==
          YuvSizeSupport::kListed) {
        reader.width = cfg_.liveWidth;
        reader.height = cfg_.liveHeight;
        LOGI("Main camera %u: ISP live YUV_420_888 %ux%u", cameraId_, reader.width, reader.height);
      } else {
        LOGI("Main camera %u: no listed YUV_420_888 %ux%u, downscaling %ux%u on CPU", cameraId_,
             cfg_.liveWidth, cfg_.liveHeight, reader.width, reader.height);
      }
    }
    ANativeWindow* window = nullptr;
    readerCtx_ = std::make_unique<ReaderCallbackContext>(imageListener_, trace_);
    readerCtx_->readerGate.open();
    AImageReader_ImageListener imageListener{readerCtx_.get(), &onReaderImage};
    if (AImageReader_new(static_cast<int32_t>(reader.width), static_cast<int32_t>(reader.height),
                         AIMAGE_FORMAT_YUV_420_888, maxImages_, &reader_) != AMEDIA_OK ||
        AImageReader_setImageListener(reader_, &imageListener) != AMEDIA_OK ||
        AImageReader_getWindow(reader_, &window) != AMEDIA_OK) {
      LOGW("%s", failLog_);
      return ML2REC_ERR_DEVICE;
    }
    CameraListener& camListener = cameraListener_ != nullptr ? *cameraListener_ : *this;
    camera_ = std::make_unique<Camera2Source>(camListener, reader, cameraId_,
                                              /*results=*/cameraListener_ != nullptr);
    camera_->setCloseTrace(trace_);
    return camera_->start(window);
  }
  void stop() override {
    if (camera_ != nullptr) {
      // readerGate stays open while Camera2 hardware stops so in-flight frames are still acquired
      // and deleted, draining HAL buffers (and staying paired with capture results in fanout mode).
      if (trace_ != nullptr) trace_->setReaderPhase(stopPhase_);
      camera_->stop();
      camera_.reset();
    }
  }
  void releaseReader() override { releaseImageReader(reader_, readerCtx_, trace_, cameraId_); }

 private:
  void onCaptureResult(int64_t, const FrameMeta&) override {}
  void onCaptureLost() override {}
  void onCameraFailed(CameraFailureReason) override { imageListener_.onReaderFailed(); }

  CameraListener* const cameraListener_;
  FrameReaderListener& imageListener_;
  VideoConfig cfg_;
  const uint32_t cameraId_;
  const int32_t maxImages_;
  const char* const stopPhase_;
  const char* const failLog_;
  CameraCloseTrace* trace_ = nullptr;
  std::unique_ptr<ReaderCallbackContext> readerCtx_;
  AImageReader* reader_ = nullptr;
  std::unique_ptr<Camera2Source> camera_;
};

constexpr uint32_t kMainCameraId = 0;
// Spike-measured buffer depth for camera2_fanout (docs/measurements/spike-2026-12-11-cv-mr-live-fanout.md).
constexpr int32_t kFanoutMaxImages = 6;
constexpr int32_t kReaderMaxImages = 4;

}  // namespace

std::unique_ptr<Camera> createCamera(CameraListener& listener, const VideoConfig& config) {
  return std::make_unique<Camera2Source>(listener, config, camera2Id(config.kind), true);
}

std::unique_ptr<Camera> createFanoutCamera(CameraListener& cameraListener,
                                           FrameReaderListener& imageListener,
                                           const VideoConfig& config) {
  return std::make_unique<Camera2ReaderSource>(&cameraListener, imageListener, config,
                                               camera2Id(config.kind), kFanoutMaxImages,
                                               "fanoutCameraStop",
                                               "camera2_fanout: no image reader");
}

std::unique_ptr<Camera> createFrameReader(FrameReaderListener& listener, const VideoConfig& config) {
  return std::make_unique<Camera2ReaderSource>(nullptr, listener, config, kMainCameraId,
                                               kReaderMaxImages, "readerCameraStop",
                                               "live frames: no image reader");
}

Camera2Source::Camera2Source(CameraListener& listener, const VideoConfig& config, uint32_t cameraId,
                             bool results)
    : listener_(listener),
      cfg_(config),
      mr_(config.kind == VideoKind::kRgbMr),
      cameraId_(cameraId),
      results_(results) {}

Camera2Source::~Camera2Source() { stop(); }

int Camera2Source::start(void* surface) {
  auto* encoderSurface = static_cast<ANativeWindow*>(surface);
  // Cameras are opened on their own threads, one at a time.
  static std::mutex openMutex;
  std::lock_guard<std::mutex> openLock(openMutex);
  const std::string id = std::to_string(cameraId_);
  manager_ = ACameraManager_create();
  if (manager_ == nullptr) {
    LOGW("ACameraManager_create failed");
    return ML2REC_ERR_DEVICE;
  }
  ACameraMetadata* chars = nullptr;
  if (ACameraManager_getCameraCharacteristics(manager_, id.c_str(), &chars) == ACAMERA_OK) {
    ACameraMetadata_const_entry e{};
    if (find(chars, ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE, 1, &e)) {
      timestampSource_ = e.data.u8[0];
    }
    ACameraMetadata_free(chars);
  }
  cbState_ = std::make_shared<CameraCallbackState>();
  cbState_->owner = this;
  cbState_->gate.open();
  deviceCallbacks_.context = cbState_.get();
  deviceCallbacks_.onDisconnected = [](void* ctx, ACameraDevice*) {
    auto* st = static_cast<CameraCallbackState*>(ctx);
    const CallGate::Pass pass(st->gate);
    if (!pass || st->stopping.load(std::memory_order_acquire)) return;
    LOGW("camera %u disconnected", st->owner->cameraId());
    st->owner->onDeviceFailed(CameraFailureReason::kDisconnected);
  };
  deviceCallbacks_.onError = [](void* ctx, ACameraDevice*, int error) {
    auto* st = static_cast<CameraCallbackState*>(ctx);
    const CallGate::Pass pass(st->gate);
    if (!pass || st->stopping.load(std::memory_order_acquire)) return;
    LOGW("camera %u error %d", st->owner->cameraId(), error);
    st->owner->onDeviceFailed(CameraFailureReason::kError);
  };
  camera_status_t st = ACameraManager_openCamera(manager_, id.c_str(), &deviceCallbacks_, &device_);
  if (st != ACAMERA_OK) {
    LOGW("openCamera(%s) failed: %d", id.c_str(), st);
    return ML2REC_ERR_DEVICE;
  }
  if (ACaptureSessionOutputContainer_create(&outputs_) != ACAMERA_OK ||
      ACaptureSessionOutput_create(encoderSurface, &encoderOutput_) != ACAMERA_OK ||
      ACaptureSessionOutputContainer_add(outputs_, encoderOutput_) != ACAMERA_OK ||
      ACameraOutputTarget_create(encoderSurface, &encoderTarget_) != ACAMERA_OK) {
    LOGW("camera output setup failed");
    return ML2REC_ERR_DEVICE;
  }
  st = ACameraDevice_createCaptureRequest(device_, TEMPLATE_RECORD, &request_);
  if (st != ACAMERA_OK) {
    LOGW("createCaptureRequest failed: %d", st);
    return ML2REC_ERR_DEVICE;
  }
  ACaptureRequest_addTarget(request_, encoderTarget_);
  const int32_t fps = static_cast<int32_t>(std::lround(cfg_.fps));
  const int32_t range[2] = {fps, fps};
  ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, range);
  if (mr_) {
    const uint8_t mode = static_cast<uint8_t>(cfg_.mrCaptureMode);
    const camera_status_t ms = ACaptureRequest_setEntry_u8(request_, kTagMrCaptureMode, 1, &mode);
    if (ms != ACAMERA_OK) {
      LOGW("setting the MR capture mode failed: %d", ms);
      return ML2REC_ERR_DEVICE;  // the camera would record its default composition
    }
  }
  sessionCallbacks_.context = cbState_.get();
  sessionCallbacks_.onClosed = [](void* ctx, ACameraCaptureSession*) {
    auto* state = static_cast<CameraCallbackState*>(ctx);
    // Notify while holding closedMutex so stop()/retainUnclosedCallbackState() cannot observe
    // sessionClosed == true and destroy state->closedCond while notifyAll() is still running.
    std::lock_guard<std::mutex> lock(state->closedMutex);
    state->sessionClosed = true;
    state->closedCond.notifyAll();
  };
  sessionCallbacks_.onReady = [](void*, ACameraCaptureSession*) {};
  sessionCallbacks_.onActive = [](void*, ACameraCaptureSession*) {};
  st = ACameraDevice_createCaptureSession(device_, outputs_, &sessionCallbacks_, &session_);
  if (st != ACAMERA_OK) {
    LOGW("createCaptureSession failed: %d", st);
    return ML2REC_ERR_DEVICE;
  }
  captureCallbacks_.context = cbState_.get();
  captureCallbacks_.onCaptureCompleted = &Camera2Source::onCaptureCompleted;
  captureCallbacks_.onCaptureFailed = &Camera2Source::onCaptureFailed;
  // A lost buffer needs no callback: its capture result still arrives and counts the frame, which
  // is dropped when the encoder never produces it.
  int sequence = 0;
  st = ACameraCaptureSession_setRepeatingRequest(session_, results_ ? &captureCallbacks_ : nullptr,
                                                 1, &request_, &sequence);
  if (st != ACAMERA_OK) {
    LOGW("setRepeatingRequest failed: %d", st);
    return ML2REC_ERR_DEVICE;
  }
  LOGI("camera %s streaming %ux%u at %d fps (timestamp source %d)", id.c_str(), cfg_.width,
       cfg_.height, fps, timestampSource_);
  return ML2REC_OK;
}

void Camera2Source::stop() {
  const auto logIfSlow = [this](const char* phase, int64_t startNs) {
    const int64_t elapsedNs = monotonicNs() - startNs;
    if (elapsedNs >= kSlowClosePhaseNs) {
      LOGW("camera %u close phase %s took %lld ms", cameraId_, phase,
           static_cast<long long>(elapsedNs / 1000000LL));
    }
  };
  if (cbState_ != nullptr) {
    // Suppress disconnect/error callbacks during intentional teardown, but keep cbState_->gate open
    // until ACameraDevice_close completes so in-flight frames flushed into the encoder surface still
    // deliver their onCaptureCompleted metadata instead of timing out in VideoPipeline::drainLoop.
    cbState_->stopping.store(true, std::memory_order_release);
  }
  bool hadSession = false;
  if (session_ != nullptr) {
    hadSession = true;
    // Close at once. A wait here for frames in flight, to save the video's last frame, timed out,
    // and one run then hung while closing the mixed reality camera.
    markPhase("stopRepeating");
    int64_t t0 = monotonicNs();
    ACameraCaptureSession_stopRepeating(session_);
    logIfSlow("stopRepeating", t0);

    markPhase("sessionClose");
    t0 = monotonicNs();
    ACameraCaptureSession_close(session_);
    logIfSlow("sessionClose", t0);
    session_ = nullptr;

    if (cbState_ != nullptr) {
      markPhase("waitSessionClosed");
      t0 = monotonicNs();
      bool closed = false;
      {
        std::lock_guard<std::mutex> lock(cbState_->closedMutex);
        closed = cbState_->closedCond.waitForNs(
            cbState_->closedMutex, kSessionCloseWaitNs,
            [this]() REQUIRES(cbState_->closedMutex) { return cbState_->sessionClosed; });
      }
      if (!closed) {
        LOGW("camera %u session onClosed timed out after %lld ms", cameraId_,
             static_cast<long long>(kSessionCloseWaitNs / 1000000LL));
      } else {
        logIfSlow("waitSessionClosed", t0);
      }
    }
  }
  if (device_ != nullptr) {
    markPhase("deviceClose");
    const int64_t t0 = monotonicNs();
    ACameraDevice_close(device_);
    logIfSlow("deviceClose", t0);
    device_ = nullptr;
  }
  if (cbState_ != nullptr) {
    markPhase("gateClose");
    const int64_t t0 = monotonicNs();
    cbState_->gate.close("camera2-cb");
    logIfSlow("gateClose", t0);
  }
  markPhase("freeHandles");
  if (request_ != nullptr) {
    ACaptureRequest_free(request_);
    request_ = nullptr;
  }
  if (encoderTarget_ != nullptr) {
    ACameraOutputTarget_free(encoderTarget_);
    encoderTarget_ = nullptr;
  }
  if (encoderOutput_ != nullptr) {
    ACaptureSessionOutput_free(encoderOutput_);
    encoderOutput_ = nullptr;
  }
  if (outputs_ != nullptr) {
    ACaptureSessionOutputContainer_free(outputs_);
    outputs_ = nullptr;
  }
  if (manager_ != nullptr) {
    ACameraManager_delete(manager_);
    manager_ = nullptr;
  }
  if (cbState_ != nullptr) {
    bool retain = false;
    if (hadSession) {
      std::lock_guard<std::mutex> lock(cbState_->closedMutex);
      retain = !cbState_->sessionClosed;
    }
    if (retain) {
      retainUnclosedCallbackState(std::move(cbState_));
    } else {
      cbState_.reset();
    }
  }
  markPhase("done");
}

void Camera2Source::onCaptureCompleted(void* ctx, ACameraCaptureSession*, ACaptureRequest*,
                                       const ACameraMetadata* result) {
  auto* st = static_cast<CameraCallbackState*>(ctx);
  const CallGate::Pass pass(st->gate);
  if (!pass) return;
  st->owner->handleResult(result);
}

void Camera2Source::onCaptureFailed(void* ctx, ACameraCaptureSession*, ACaptureRequest*,
                                    ACameraCaptureFailure*) {
  auto* st = static_cast<CameraCallbackState*>(ctx);
  const CallGate::Pass pass(st->gate);
  if (!pass) return;
  st->owner->onCaptureLost();
}

void Camera2Source::handleResult(const ACameraMetadata* result) {
  ACameraMetadata_const_entry e{};
  int64_t sensorTs = 0;
  if (find(result, ACAMERA_SENSOR_TIMESTAMP, 1, &e)) {
    sensorTs = e.data.i64[0];
  }
  if (sensorTs == 0) {
    listener_.onCaptureLost();
    return;
  }
  FrameMeta meta;
  meta.rawTimeNs = sensorTs;
  meta.arrivalTNs = monotonicNs();
  if (find(result, ACAMERA_SYNC_FRAME_NUMBER, 1, &e)) {
    meta.frameNumber = static_cast<uint64_t>(e.data.i64[0]);
  }
  if (find(result, ACAMERA_SENSOR_EXPOSURE_TIME, 1, &e)) {
    meta.exposureS = static_cast<double>(e.data.i64[0]) * 1e-9;
  }
  if (find(result, ACAMERA_SENSOR_SENSITIVITY, 1, &e)) {
    meta.gain = static_cast<double>(e.data.i32[0]) / 100.0;  // ISO 100 = gain 1
  }
  // [StartOfFrameTransfer, CentreOfExposure, EndOfFrameTransfer, ExternalCameraSync] in MLTime.
  int64_t centreMlTime = 0;
  if (find(result, mr_ ? kTagMrMlTimeTimestamps : kTagCvMlTimeTimestamps, 2, &e)) {
    centreMlTime = e.data.i64[1];
  }
  if (centreMlTime > 0) {
    meta.captureTNs = mlTimeToMonotonicNs(centreMlTime);
    meta.captureTimeSource = layout::CaptureTimeSource::kCentreOfExposure;
    meta.captureMlTimeNs = centreMlTime;  // the pipeline looks up the poses at it
  }
  if (meta.captureTNs == 0) {
    // Only REALTIME sensor timestamps have a known clock domain (BOOTTIME -> MONOTONIC).
    // ML2 reports UNKNOWN (raw MLTime): never store it as MONOTONIC; leave captureTNs = 0
    // so the matcher pairs the PTS without waiting and writeEncoded drops it and requests a keyframe.
    meta.captureTimeSource = layout::CaptureTimeSource::kSensorTimestamp;
    meta.captureMlTimeNs = 0;
    if (timestampSource_ == ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME) {
      meta.captureTNs = boottimeToMonotonicNs(sensorTs);
    } else if (!missingExposureLogged_) {
      missingExposureLogged_ = true;
      LOGW("%s: camera missing CentreOfExposure with UNKNOWN sensor clock; dropping frame",
           mr_ ? "rgb_mr" : "rgb_cv");
    }
  }
  if (find(result, mr_ ? kTagMrIntrinsics : kTagCvIntrinsics, 12, &e)) {
    // One set of 12 per configured stream; pick the one matching our size.
    for (size_t i = 0; i < e.count / 12; ++i) {
      const float* set = e.data.f + i * 12;
      if (matchesCaptureDimension(set[0], cfg_.width) &&
          matchesCaptureDimension(set[1], cfg_.height)) {
        std::memcpy(meta.intrinsics, set, sizeof(meta.intrinsics));
        meta.intrinsicsValid = true;
        break;
      }
    }
  }
  listener_.onCaptureResult(sensorTs / 1000, meta);
}

}  // namespace ml2rec
