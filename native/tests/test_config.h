// Session configurations for tests.
#pragma once

#include <cstdint>
#include <string>

#include "ml2rec/ml2rec.h"

namespace test_config {

enum XrStreams : uint32_t {
  kEyeGaze = 1u << 0,
  kGazeBehavior = 1u << 1,
  kHeadPose = 1u << 2,
  kTimePairs = 1u << 3,
  kRenderedPose = 1u << 4,
  kCalibration = 1u << 5,
  kWorldSpace = 1u << 6,
};

constexpr const char* kCv = "rgb_cv";
constexpr const char* kMr = "rgb_mr";

// The streams that every recording has, and those added.
class Config {
 public:
  Config& stream(const std::string& name, const std::string& options = "") {
    streams_ += ", \"" + name + "\": {" + options + "}";
    return *this;
  }
  Config& xr(uint32_t streams, double headPoseRateHz = 60) {
    if (streams & kEyeGaze) stream("eye_gaze");
    if (streams & kGazeBehavior) stream("gaze_behavior");
    if (streams & kHeadPose) stream("head_pose", "\"rate_hz\": " + std::to_string(headPoseRateHz));
    if (streams & kCalibration) stream("calibration");
    if (streams & kTimePairs) stream("time_XR_TIME");
    if (streams & kRenderedPose) stream("rendered_pose");
    if (streams & kWorldSpace) stream("world_space");
    return *this;
  }
  Config& imu() {
    for (const char* side : {"left", "right"}) {
      stream(std::string("imu_") + side + "_accelerometer");
      stream(std::string("imu_") + side + "_gyroscope");
    }
    return *this;
  }
  // `source`: camera2, buffer or encoded. `liveInterval`: the CV stream's live_frame_interval_frames.
  Config& video(const std::string& name, const std::string& source, int width = 64, int height = 64,
                double fps = 30, const std::string& bitrateBps = "0", int liveInterval = 0) {
    return stream(name, "\"source\": \"" + source + "\", \"width\": " + std::to_string(width) +
                            ", \"height\": " + std::to_string(height) + ", \"fps\": " +
                            std::to_string(fps) + ", \"bitrate_bps\": " + bitrateBps +
                            ", \"keyframe_interval_frames\": 0" +
                            (name == kMr ? ", \"capture_mode\": \"mixed_reality\""
                                         : ", \"live_frame_interval_frames\": " +
                                               std::to_string(liveInterval)));
  }
  // `declaration`: the stream's object under app_streams, such as {"fields": [...]}.
  Config& app(const std::string& name, const std::string& declaration) {
    apps_ += std::string(apps_.empty() ? "" : ", ") + "\"" + name + "\": " + declaration;
    return *this;
  }
  Config& appOwnsMainCamera() {
    appOwnsMain_ = true;
    return *this;
  }
  std::string json() const {
    const std::string owner = appOwnsMain_ ? R"("main_camera_owner": "app", )" : "";
    return "{\"version\": 1, " + owner + "\"streams\": {" + streams_ + "}" +
           (apps_.empty() ? "" : ", \"app_streams\": {" + apps_ + "}") + "}";
  }
  // Also tags the session with the consent that every start needs.
  int32_t apply(ml2rec_session* s) const {
    if (ml2rec_session_set_tag(s, "consent", "not_required") != ML2REC_OK ||
        ml2rec_session_set_tag(s, "protocol_id", "test") != ML2REC_OK) {
      return ML2REC_ERR_STATE;
    }
    return ml2rec_session_configure(s, json().c_str());
  }

 private:
  bool appOwnsMain_ = false;
  std::string streams_ =
      "\"unity_frame\": {}, \"time_BOOTTIME\": {}, \"time_REALTIME\": {}, \"time_UNITY_REALTIME\": {}, "
      "\"stats\": {}";
  std::string apps_;
};

}  // namespace test_config
