// A process-wide CV camera that can stream live frames between recordings.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "call_gate.h"
#include "live_frames.h"
#include "pose_thread.h"
#include "thread_annotations.h"
#include "video_platform.h"
#include "wake_signal.h"

namespace ml2rec {

class CameraHub;
class CameraRig;
class ClosingCamera;

// Leaf lock. An expired hub with kHub still owns CV during startup or shutdown.
enum class CvOwner { kNone, kSession, kHub };
extern std::mutex gCvMutex;
extern CvOwner gCvOwner GUARDED_BY(gCvMutex);
extern std::weak_ptr<CameraHub> gActiveCvHub GUARDED_BY(gCvMutex);
extern float gActiveMrFps GUARDED_BY(gCvMutex);

struct InvalidStateError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// One recording. Calls must not throw or reenter the hub. Image, result and pose calls can overlap.
class HubSink {
 public:
  virtual ~HubSink() = default;
  // True if the live pixels were filled, even if queuing failed. Set outQueued on success only.
  virtual bool onHubImage(const ml2rec_image_frame& image, const ml2rec_image_frame& encodeSrc,
                          Nv12Resampler* resize, uint8_t* livePixels, bool* outQueued) = 0;
  virtual void onHubInvalidImage() = 0;
  virtual void onHubCaptureResult(int64_t ptsUs, const FrameMeta& meta) = 0;
  virtual void onHubCaptureLost() = 0;
  virtual void onHubPoses(int64_t ptsUs, const FramePoses& poses) = 0;
  // On the camera opening thread, outside the hub lock so the encoder can request a keyframe.
  virtual void onHubCameraOpened() = 0;
  // Under the hub lock. No hardware calls or I/O.
  virtual void onHubStopped() = 0;
  virtual void onHubCameraLost(CameraFailureReason reason) = 0;
  virtual void onHubCameraReopened() = 0;
  virtual void onHubPoseFailed() = 0;
};

class CameraHub : public std::enable_shared_from_this<CameraHub>,
                  private CameraListener,
                  private FrameReaderListener {
 public:
  enum class State : uint32_t { kIdle = 0, kStarting, kRunning, kPaused, kFailed, kStopped };

  // Result minus image arrival across the lifetime of this hub.
  struct CallbackSkewStats {
    uint64_t count = 0;
    int64_t minNs = 0, maxNs = 0;
    uint64_t resultBeforeImage = 0, resultAfterImage = 0, sameTime = 0;
    std::array<uint64_t, 10> buckets{};
    uint64_t skipped = 0, overwritten = 0;
  };

  explicit CameraHub(const VideoConfig& config);
  ~CameraHub() override;
  const VideoConfig& config() const { return cfg_; }
  // Requires shared ownership. A conflicting owner or MR frame rate leaves the hub idle.
  int start();
  int stop();
  int pause();
  int resume(int64_t* outAsleepNs);

  State state() const { return state_.load(); }
  bool workerFailed() const { return workerFailed_.load(); }
  bool recordingAttached() const { return activeSink_.load() != nullptr; }
  int getState(uint32_t* outState, uint32_t* outRecordingAttached) const;
  int stats(ml2rec_live_frame_stats* out);
  CallbackSkewStats callbackSkewStats() const;
  int acquireFrame(ml2rec_live_frame* out);
  // Leases remain valid after stop, until released or the hub is destroyed.
  int releaseFrame(uint64_t lease);

  // The sink must outlive detachSink. minCaptureTNs is the recording's monotonic start time.
  bool attach(HubSink* sink, int64_t minCaptureTNs);
  // Keep results and poses open through the last successfully queued image.
  void detachImages(HubSink* sink);
  void detachSink(HubSink* sink);
  void requestReopenIfLost();

 private:
  enum class Callback { kImage, kResult };
  struct Arrival {
    int64_t ptsUs, timeNs;
    Callback source;
  };

  void noteArrival(int64_t ptsUs, int64_t timeNs, Callback source);
  void stopRunning() REQUIRES(lifecycleMutex_);
  void closeSink() REQUIRES(sinkMutex_);
  void notify();
  void run();
  void retire();
  void open();
  void handleImage(const ml2rec_image_frame& image);
  void handleCaptureResult(int64_t ptsUs, const FrameMeta& meta);
  void onImage(const ml2rec_image_frame& image) override;
  void onCaptureResult(int64_t ptsUs, const FrameMeta& meta) override;
  void onCaptureLost() override;
  void onCameraFailed(CameraFailureReason reason) override;
  void onReaderFailed() override;
  void onPoses(int64_t ptsUs, uint64_t liveId, bool hasPoses, const FramePoses& poses);

  const VideoConfig cfg_;
  LiveFrames live_;
  WakeSignal wake_;
  PoseThread poses_;
  std::mutex lifecycleMutex_ ACQUIRED_BEFORE(sinkMutex_);
  std::thread hubThread_ GUARDED_BY(lifecycleMutex_);
  std::atomic<State> state_{State::kIdle};

  mutable std::mutex skewMutex_;
  std::array<Arrival, 32> arrivals_ GUARDED_BY(skewMutex_){};
  size_t pendingArrivals_ GUARDED_BY(skewMutex_) = 0;
  CallbackSkewStats skew_ GUARDED_BY(skewMutex_);
  std::atomic<uint64_t> skewSkipped_{0};

  std::mutex sinkMutex_;
  bool stopping_ GUARDED_BY(sinkMutex_) = false;
  bool paused_ GUARDED_BY(sinkMutex_) = false;
  int64_t pausedClockOffsetNs_ GUARDED_BY(sinkMutex_) = 0;
  bool pausedForStandby_ GUARDED_BY(sinkMutex_) = false;
  bool reopenRequested_ GUARDED_BY(sinkMutex_) = true;
  bool sleepReopenRequested_ GUARDED_BY(sinkMutex_) = false;
  HubSink* sink_ GUARDED_BY(sinkMutex_) = nullptr;

  CallGate imageSinkGate_, resultSinkGate_, poseSinkGate_;
  std::atomic<HubSink*> activeSink_{nullptr};
  // Reset only with all gates closed. Only the result thread anchors, only the image thread queues.
  int64_t sinkMinCaptureTNs_ = 0;
  std::atomic<int64_t> sinkMinPtsUs_{INT64_MAX};
  int64_t sinkLastQueuedPtsUs_ = INT64_MIN;
  std::atomic<int64_t> sinkMaxPtsUs_{INT64_MAX};

  std::atomic<bool> workPending_{false};
  std::atomic<bool> frameSeen_{false};
  std::atomic<bool> cameraLost_{false};
  std::atomic<bool> evictPending_{false};
  std::atomic<CameraFailureReason> lastLossReason_{CameraFailureReason::kError};
  std::atomic<bool> workerFailed_{false};
  std::shared_ptr<CameraRig> rig_;           // hub thread only
  std::unique_ptr<ClosingCamera> closing_;  // stop waits only after joining the hub thread
};

}  // namespace ml2rec
