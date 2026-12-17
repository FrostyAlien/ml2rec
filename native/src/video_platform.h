// What a video stream needs from the platform: an encoder, a camera that feeds it, and Magic Leap's
// times and camera poses. Android has the real ones, the host none, and the tests fakes.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "clock.h"
#include "ml2rec/ml2rec.h"
#include "video_stream.h"

namespace ml2rec {

class Nv12Resampler;

struct EncoderOutput {
  enum class Kind {
    kNone,         // nothing within the timeout, or nothing to write
    kFrame,        // an encoded frame; `size` can be 0
    kCodecConfig,  // the parameter sets
    kFailed,       // the encoder is gone
  };
  Kind kind = Kind::kNone;
  const uint8_t* data = nullptr;  // `size` bytes, valid until release()
  size_t size = 0;
  int64_t ptsUs = 0;
  bool keyframe = false;
  bool end = false;  // the last output
  ptrdiff_t buffer = -1;  // to release
};

// Hardware encoders on Android identify themselves by vendor name; empty names and Android's own
// software codecs (OMX.google.*, c2.android.*) are rejected before starting.
inline bool isHardwareCodecName(const std::string& name) {
  return !name.empty() && name.rfind("OMX.google.", 0) != 0 && name.rfind("c2.android.", 0) != 0;
}

// A hardware encoder. start() is called once, then requestSync(), the input and the output calls by
// one thread each; the destructor frees it, after the output thread has ended.
class Encoder {
 public:
  virtual ~Encoder() = default;

  // With surface input, a camera draws into inputSurface().
  virtual int start(const VideoConfig& config, bool surfaceInput) = 0;
  virtual std::string name() const = 0;
  virtual void* inputSurface() const = 0;
  // Asks for a keyframe. Any thread.
  virtual void requestSync() = 0;

  // Buffer input: copies a frame into a free input buffer. Returns the buffer index (>= 0),
  // ML2REC_ERR_STATE if temporarily busy (no free input buffer), ML2REC_ERR_INVALID_ARG if the
  // frame is malformed, or another negative error (e.g. ML2REC_ERR_DEVICE) on a fatal codec fault.
  virtual ptrdiff_t fillInput(const ml2rec_image_frame& frame) = 0;
  // Same result as fillInput. A negative result leaves the separate live NV12 destination
  // untouched.
  virtual ptrdiff_t fillInputWithResize(const ml2rec_image_frame& frame, Nv12Resampler& resampler,
                                        uint8_t* downscaleDst) = 0;
  // Queues a buffer returned by either fill method. Returns ML2REC_OK or a negative codec error.
  virtual int queueInput(ptrdiff_t buffer, int64_t ptsUs) = 0;
  // No more input: the output ends after what is in flight.
  virtual void endInput() = 0;

  virtual EncoderOutput dequeue(int64_t timeoutUs) = 0;
  virtual void release(const EncoderOutput& output) = 0;
};

enum class CameraFailureReason {
  kError,
  kDisconnected,
};

// Lock-free close-phase breadcrumbs read only on timeout warnings.
struct CameraCloseTrace {
  std::atomic<const char*> rigStage{"idle"};
  std::atomic<int64_t> rigStageStartNs{0};
  std::atomic<int32_t> hwCameraId{-1};
  std::atomic<const char*> hwPhase{"idle"};
  std::atomic<int64_t> hwPhaseStartNs{0};
  std::atomic<const char*> readerPhase{"idle"};
  std::atomic<int64_t> readerPhaseStartNs{0};
  std::atomic<int32_t> activeImages{0};

  void setRigStage(const char* stage) {
    rigStageStartNs.store(monotonicNs(), std::memory_order_relaxed);
    rigStage.store(stage, std::memory_order_release);
  }
  void setHwPhase(int32_t camId, const char* phase) {
    hwCameraId.store(camId, std::memory_order_relaxed);
    hwPhaseStartNs.store(monotonicNs(), std::memory_order_relaxed);
    hwPhase.store(phase, std::memory_order_release);
  }
  void setReaderPhase(const char* phase) {
    readerPhaseStartNs.store(monotonicNs(), std::memory_order_relaxed);
    readerPhase.store(phase, std::memory_order_release);
  }

  std::string format() const {
    const int64_t now = monotonicNs();
    const char* rStage = rigStage.load(std::memory_order_acquire);
    const int64_t rStart = rigStageStartNs.load(std::memory_order_relaxed);
    const int32_t camId = hwCameraId.load(std::memory_order_relaxed);
    const char* hPhase = hwPhase.load(std::memory_order_acquire);
    const int64_t hStart = hwPhaseStartNs.load(std::memory_order_relaxed);
    const char* rdPhase = readerPhase.load(std::memory_order_acquire);
    const int64_t rdStart = readerPhaseStartNs.load(std::memory_order_relaxed);
    const int32_t imgs = activeImages.load(std::memory_order_relaxed);
    const auto ms = [now](int64_t start) -> long long {
      return start > 0 && now >= start ? static_cast<long long>((now - start) / 1000000LL) : 0LL;
    };
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "stage=%s(%lldms) cam=%d hw=%s(%lldms) reader=%s(%lldms) active_images=%d",
                  rStage, ms(rStart), static_cast<int>(camId), hPhase, ms(hStart), rdPhase,
                  ms(rdStart), static_cast<int>(imgs));
    return buf;
  }
};

// Hears from a camera, on the camera's threads.
class CameraListener {
 public:
  virtual ~CameraListener() = default;
  virtual void onCaptureResult(int64_t ptsUs, const FrameMeta& meta) = 0;
  // A frame the camera started but could not deliver.
  virtual void onCaptureLost() = 0;
  // The camera was taken away or broke.
  virtual void onCameraFailed(CameraFailureReason reason) = 0;
};

class Camera {
 public:
  virtual ~Camera() = default;
  virtual void setCloseTrace(CameraCloseTrace*) {}
  // Opens the camera and streams into the surface (none for a frame reader). Takes most of a second.
  virtual int start(void* encoderSurface) = 0;
  // Stops hardware capture session and device. Serialized across CV/MR closes.
  virtual void stop() = 0;
  // Tears down any AImageReader outside the hardware camera-close lock. Idempotent.
  virtual void releaseReader() {}
};

// Hears from a frame reader, on its thread.
class FrameReaderListener {
 public:
  virtual ~FrameReaderListener() = default;
  // An image with its sensor timestamp in raw_capture_time_ns. The planes are valid until it returns.
  virtual void onImage(const ml2rec_image_frame& image) = 0;
  // The reader was taken away or broke.
  virtual void onReaderFailed() = 0;
};

// An encoder's input surface lives while anyone holds it; the encoder holds it until it is freed.
// A camera closing on its own thread may still use it after that.
void holdSurface(void* surface);
void releaseSurface(void* surface);

// Null where there is none.
std::unique_ptr<Encoder> createEncoder();
std::unique_ptr<Camera> createCamera(CameraListener& listener, const VideoConfig& config);
// Opens the CV camera into an AImageReader and delivers frames through `imageListener` alongside
// capture results through `cameraListener` (camera2_fanout). Holds no Encoder*.
std::unique_ptr<Camera> createFanoutCamera(CameraListener& cameraListener,
                                           FrameReaderListener& imageListener,
                                           const VideoConfig& config);
// Reads the main camera into memory beside the CV camera, at the CV rate and a supported reader
// size.
std::unique_ptr<Camera> createFrameReader(FrameReaderListener& listener, const VideoConfig& config);

// Starts the trackers, so that the first frame does not have to.
void prepareMlPerception();
// The RGB camera's pose in Magic Leap's world. False if unavailable.
bool rgbCameraPose(int64_t mlTime, Vec3f* position, Quatf* orientation);
// The head's pose in Magic Leap's world, up to about 400 ms back. Unknown if unavailable.
Pose mlHeadPose(int64_t mlTime);

}  // namespace ml2rec
