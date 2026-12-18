// An RGB video stream: H.265 frames as VRS image/video records.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "record_layouts.h"
#include "stream_base.h"
#include "video_config.h"
#include "pose.h"

namespace ml2rec {

// Everything known about a frame at capture time. Kept until its encoded output appears.
struct FrameMeta {
  int64_t captureTNs = 0;
  layout::CaptureTimeSource captureTimeSource = layout::CaptureTimeSource::kCaller;
  int64_t captureMlTimeNs = 0;
  int64_t rawTimeNs = 0;
  int64_t arrivalTNs = 0;
  uint64_t frameNumber = 0;
  double exposureS = layout::kNaN;
  double gain = layout::kNaN;
  bool intrinsicsValid = false;
  float intrinsics[12] = {};
  bool poseValid = false;
  Vec3f position;
  Quatf orientation;
  // The head at the capture time, in `world` and in Magic Leap's world. NaN where unknown.
  Pose headInWorld = Pose::unknown();
  Pose headInMlworld = Pose::unknown();
  // The poses above come from the pose thread. Missing: the lookup was late or found no room.
  bool posesRequested = false;
  bool posesMissing = false;
};

// ML2's Camera2 ids: 1 is the CV stream, 3 the mixed reality composite.
constexpr uint32_t camera2Id(VideoKind kind) { return kind == VideoKind::kRgbMr ? 3 : 1; }

class CameraHub;
class LiveFrames;
class VideoPipeline;  // the encoder and, for Camera2, the camera

class VideoStream : public StreamBase {
 public:
  explicit VideoStream(const VideoConfig& config);
  ~VideoStream() override;

  void join(StreamHost& host) override;
  // Set after the session has checked the active camera and before start().
  void setCameraHub(const std::shared_ptr<CameraHub>& hub) { hub_ = hub; }
  int start() override;
  void stopSource() override;
  bool slowToStop() const override { return true; }  // a camera
  bool awaitSource(int64_t deadlineNs) override;
  void drain() override;

  VideoSource source() const { return cfg_.source; }
  // Asks the encoder for a keyframe without dropping frames already in flight. Any thread; never
  // during drain().
  void requestSync();
  // Drop dependent frames after a camera gap. Request sync separately outside camera locks.
  void restartAtKeyframe();
  // Reopens its camera if it was lost; whether it did. Never waits. Not during a stop.
  bool reopenLostCamera();
  // Raw frames from the caller. Camera thread; never during drain().
  int submitFrame(const ml2rec_image_frame& frame);
  // One encoded frame. Called by one thread at a time (the encoder's drain thread, or the caller).
  int writeEncoded(const uint8_t* data, size_t size, bool keyframe, int64_t ptsUs,
                   const FrameMeta& meta);
  // An encoded frame that will not be written. The frames after it were encoded against it, so none
  // is written until the next keyframe, which is requested from the encoder. The same thread.
  void encodedFrameLost();
  // The codec's parameter sets, prepended to any keyframe that lacks them.
  void setCodecConfig(const uint8_t* data, size_t size);
  void setEncoderName(const std::string& name) { encoderName_ = name; }
  // Off callback threads. The payload identifies this stream.
  void noteCameraEvent(const char* name);

  const VideoConfig& config() const { return cfg_; }
  // Frames written whose pose lookup was late or found no room. Any thread.
  uint64_t framesWithoutPoses() const { return counters_.framesWithoutPoses.load(); }
  // The app's live frames, from the start until the stream is freed; null without them.
  LiveFrames* live() { return live_.get(); }

 protected:
  // writeEncoded() has asked already, before it moved its key frame on.
  bool mayWrite() const override { return true; }
  const vrs::Record* createConfigurationRecord() override;

 private:
  bool backlogHasRoom();
  int dropEncoded(int status);

  VideoConfig cfg_;
  std::string encoderName_;
  layout::ImageConfig config_;
  layout::ImageData data_;
  std::vector<uint8_t> codecConfig_;
  double keyFrameTimeS_ = -1;
  uint32_t keyFrameIndex_ = 0;
  int64_t lastPtsUs_ = -1;
  int64_t lastCaptureTNs_ = 0;
  bool syncRequested_ = false;
  std::atomic<bool> keyframeWanted_{false};  // set by restartAtKeyframe, taken by writeEncoded
  std::unique_ptr<LiveFrames> live_;  // outlives the pipeline: the app may still hold frames
  std::shared_ptr<CameraHub> hub_;  // transferred to the pipeline at start
  std::function<void(const char*, const std::string&)> onRecorderEvent_;
  std::unique_ptr<VideoPipeline> pipeline_;
};

}  // namespace ml2rec
