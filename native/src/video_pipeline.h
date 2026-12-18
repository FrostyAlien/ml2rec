// A video encoder fed through a camera surface or from caller, fanout or hub image buffers.
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "camera_hub.h"
#include "camera_rig.h"
#include "frame_matcher.h"
#include "live_frames.h"
#include "ml2rec/ml2rec.h"
#include "monotonic_condition.h"
#include "pose_thread.h"
#include "thread_annotations.h"
#include "video_platform.h"
#include "video_stream.h"

namespace ml2rec {

class VideoPipeline : private CameraListener, private FrameReaderListener, private HubSink {
 public:
  explicit VideoPipeline(VideoStream& stream, std::shared_ptr<CameraHub> hub = {});
  ~VideoPipeline() override;

  int start();
  // Starts closing the camera. May be called twice.
  void stopInput();
  // Then: waits for the camera to close until the time given at most, on monotonicNs(), and tells
  // the encoder that no more input comes. False if the camera was still closing: it goes on closing
  // on its own thread, and the next camera to open waits for it.
  bool endInput(int64_t deadlineNs);
  // Then: writes what is in flight and ends the threads. Until it returns the stream must not change.
  void drain();
  int submitFrame(const ml2rec_image_frame& frame);
  // Asks the encoder for a keyframe.
  void requestSync();
  // Reopens the camera if it was lost, as one is after a long sleep, on a thread of its own.
  // Does not wait for camera hardware to close (waits only for any in-flight eviction retirement
  // to register its ClosingCamera). Whether it is reopened. Not during stopInput().
  bool reopenLostCamera();

 private:
  void onCaptureResult(int64_t ptsUs, const FrameMeta& meta) override;
  void onCaptureLost() override;
  void onCameraFailed(CameraFailureReason reason) override;
  // Fanout image sink (used only when cfg_.source == VideoSource::kCamera2Fanout).
  void onImage(const ml2rec_image_frame& image) override;
  void onReaderFailed() override;
  void onFanoutImage(const ml2rec_image_frame& image);
  bool onHubImage(const ml2rec_image_frame& image, const ml2rec_image_frame& encodeSrc,
                  Nv12Resampler* resize, uint8_t* livePixels, bool* outQueued) override;
  void onHubInvalidImage() override;
  void onHubCaptureResult(int64_t ptsUs, const FrameMeta& meta) override;
  void onHubCaptureLost() override;
  void onHubPoses(int64_t ptsUs, const FramePoses& poses) override;
  void onHubStopped() override;
  void onHubCameraLost(CameraFailureReason reason) override;
  void onHubCameraReopened() override;
  void onHubCameraOpened() override;
  void onHubPoseFailed() override;
  void flushCameraEvents();
  void drainLoop();
  // Never waits: on a camera's callback thread, or the caller's.
  void requestPoses(int64_t ptsUs, FrameMeta* meta, uint64_t liveId = 0);
  // On the drain thread.
  void addPoses(int64_t ptsUs, FrameMeta* meta);
  // On a thread of its own; reaches the pipeline only through the rig's gates.
  void openCamera(bool requestSyncOnOpen = false);
  // Closes an evicted camera off the Camera2 callback thread so HAL resources are freed promptly.
  void closeEvictedCamera();
  bool awaitCamera(int64_t deadlineNs);
  void retireRig(std::shared_ptr<CameraRig> rig);
  void failEncoder();
  const uint8_t* fixParameterSets(const uint8_t* data, size_t* size);

  VideoStream& stream_;
  VideoConfig cfg_;
  std::unique_ptr<Encoder> encoder_;
  CallGate encoderInputGate_;  // open while buffer-input encoder submissions may run
  std::mutex rigMutex_;
  MonotonicCondition retireCond_;  // notified when retiringRigs_ shrinks or stoppingInput_ is set
  std::shared_ptr<CameraRig> rig_
      GUARDED_BY(rigMutex_);  // until the input has ended; the closer keeps it while it closes
  std::vector<std::shared_ptr<CameraRig>> retiringRigs_
      GUARDED_BY(rigMutex_);  // rigs closing gates and registering close
  std::unique_ptr<ClosingCamera> closing_ GUARDED_BY(rigMutex_);
  bool stoppingInput_ GUARDED_BY(rigMutex_) = false;
  bool fixWarned_ = false;
  std::vector<uint8_t> fixedData_;  // a keyframe with its parameter sets fixed

  FrameMatcher matcher_;
  LiveFrames* const live_;  // standalone live delivery only
  std::unique_ptr<PoseThread> poses_;
  std::shared_ptr<CameraHub> hub_;
  std::unique_ptr<PoseBuffer> poseBuffer_;  // consumes the hub's lookups
  std::atomic<bool> inputEnding_{false};
  std::atomic<bool> hubCameraLostSeen_{false};
  std::atomic<bool> reopenEventPending_{false};
  std::atomic<bool> hubStoppedEventPending_{false};
  std::atomic<uint64_t> hubQueued_{0}, hubQueueFailed_{0};
  uint64_t hubDequeued_ = 0;  // drain thread only, reconciled after join

  enum class State {
    kNew,         // nothing runs
    kRunning,     // frames come in and go out
    kInputEnded,  // the camera is closed; frames still go out
    kDrained,     // the drain thread has ended
  };
  std::atomic<State> state_{State::kNew};
  std::atomic<bool> encoderFailed_{false};
  std::atomic<int64_t> giveUpNs_{0};  // set once the input has ended: stop waiting for end-of-stream
  std::thread drainThread_;
  std::atomic<bool> cameraLost_{false};    // taken away or broken after it opened
  std::atomic<bool> evictPending_{false};  // set on Camera2 callback, drained off callback thread
  std::atomic<bool> evictEventPending_{false};  // set on onDisconnected, logged on drain thread
  std::atomic<uint64_t> fanoutInvalidImages_{0};
};

// Test hook, or null: runs on the drain thread between seeing an eviction and closing a camera.
void setEvictionHookForTest(void (*hook)());

}  // namespace ml2rec
