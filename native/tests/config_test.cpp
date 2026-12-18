#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "ml2rec/ml2rec.h"
#include "test_config.h"
#include "video_config.h"

namespace {

// The status, and what ml2rec_last_error says after its "session_configure: ".
std::pair<int32_t, std::string> configure(const std::string& json) {
  ml2rec_session* s = nullptr;
  EXPECT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  const int32_t status = ml2rec_session_configure(s, json.c_str());
  const std::string error = status == ML2REC_OK ? "" : ml2rec_last_error();
  ml2rec_session_destroy(s);
  const std::string what = "session_configure: ";
  return {status, error.compare(0, what.size(), what) == 0 ? error.substr(what.size()) : error};
}

std::string streams(const std::string& s) { return "{\"version\": 1, \"streams\": {" + s + "}}"; }

constexpr char kCv[] =
    "\"rgb_cv\": {\"width\": 1440, \"height\": 1080, \"fps\": 30, \"bitrate_bps\": 0, "
    "\"keyframe_interval_frames\": 0, \"live_frame_interval_frames\": 0";

}  // namespace

TEST(Config, TakesAStreamsOptions) {
  EXPECT_EQ(configure(streams("")).first, ML2REC_OK);
  EXPECT_EQ(configure(streams("\"head_pose\": {\"rate_hz\": 500}, \"eye_gaze\": {}")).first, ML2REC_OK);
  EXPECT_EQ(configure(streams(std::string(kCv) + "}")).first, ML2REC_OK);
  EXPECT_EQ(configure(streams(std::string(kCv) + ", \"source\": \"buffer\"}")).first, ML2REC_OK);
}

TEST(Config, AppOwnershipAllowsLiveCvButRejectsMixedReality) {
  test_config::Config config;
  config.appOwnsMainCamera().video(test_config::kCv, "camera2", 1440, 1080, 30, "0", 1);
  EXPECT_EQ(configure(config.json()).first, ML2REC_OK);
  config.video(test_config::kMr, "camera2", 1440, 1080);
  const auto [status, error] = configure(config.json());
  EXPECT_EQ(status, ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(error, "streams.rgb_mr: needs main_camera_owner to be library");
}

TEST(Config, ReadsNoOtherTopLevelKey) {
  EXPECT_EQ(configure("{\"version\": 1, \"streams\": {}, \"added\": [{\"stream\": 1}]}").first, ML2REC_OK);
}

TEST(Config, NamesTheKeyThatIsWrong) {
  const struct {
    std::string json;
    std::string error;
  } cases[] = {
      {"", "not JSON: The document is empty. at byte 0"},
      {"{", "not JSON: Missing a name for object member. at byte 1"},
      {"[]", "not an object"},
      {"{\"streams\": {}}", "version: must be 1"},
      {"{\"version\": 2, \"streams\": {}}", "version: must be 1"},
      {"{\"version\": 1}", "streams: missing"},
      {"{\"version\": 1, \"streams\": []}", "streams: not an object"},
      {streams("\"eye_gaze\": 1"), "streams.eye_gaze: not an object"},
      {streams("\"lidar\": {}"), "streams.lidar: no such stream"},
      {streams("\"eye_gaze\": {}, \"eye_gaze\": {}"), "streams.eye_gaze: given twice"},
      {streams("\"eye_gaze\": {\"rate_hz\": 1}"), "streams.eye_gaze.rate_hz: unknown"},
      {streams("\"head_pose\": {}"), "streams.head_pose.rate_hz: missing"},
      {streams("\"head_pose\": {\"rate_hz\": 60, \"rate_hz\": 90}"), "streams.head_pose.rate_hz: given twice"},
      {streams("\"head_pose\": {\"rate_hz\": \"60\"}"),
       "streams.head_pose.rate_hz: must be a number from 1 to 1000"},
      {streams(std::string(kCv) + ", \"source\": \"mlcamera\"}"),
       "streams.rgb_cv.source: must be one of camera2 buffer encoded"},
      {streams(std::string(kCv) + ", \"capture_mode\": \"mixed_reality\"}"),
       "streams.rgb_cv.capture_mode: unknown"},
      {streams("\"rgb_mr\": {\"width\": 1440.5}"), "streams.rgb_mr.width: must be an integer from 16 to 4096"},
      {streams("\"rgb_mr\": {\"width\": -1}"), "streams.rgb_mr.width: must be an integer from 16 to 4096"},
  };
  for (const auto& c : cases) {
    const auto [status, error] = configure(c.json);
    EXPECT_EQ(status, ML2REC_ERR_INVALID_ARG) << c.json;
    EXPECT_EQ(error, c.error) << c.json;
  }
}

TEST(Config, SurvivesADocumentNestedTooDeep) {
  EXPECT_EQ(configure(std::string(1 << 20, '[')).first, ML2REC_ERR_INVALID_ARG);
}

TEST(Config, HeadPoseRateHasLimits) {
  for (const char* rate : {"0", "-1", "0.5", "1000.5", "1e300", "NaN"}) {
    EXPECT_EQ(configure(streams(std::string("\"head_pose\": {\"rate_hz\": ") + rate + "}")).first,
              ML2REC_ERR_INVALID_ARG)
        << rate;
  }
}

TEST(Config, VideoRequiresEvenDimensions) {
  const auto oddW = configure(
      streams("\"rgb_cv\": {\"width\": 1441, \"height\": 1080, \"fps\": 30, \"bitrate_bps\": 0, "
              "\"keyframe_interval_frames\": 0, \"live_frame_interval_frames\": 0}"));
  EXPECT_EQ(oddW.first, ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(oddW.second, "streams.rgb_cv.width: must be even");

  const auto oddH = configure(
      streams("\"rgb_mr\": {\"width\": 1440, \"height\": 1081, \"fps\": 30, \"bitrate_bps\": 0, "
              "\"keyframe_interval_frames\": 0, \"capture_mode\": \"mixed_reality\"}"));
  EXPECT_EQ(oddH.first, ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(oddH.second, "streams.rgb_mr.height: must be even");
}

TEST(VideoConfig, ValidatesCaptureSettingsWithoutJson) {
  using ml2rec::validateVideoCaptureDims;
  EXPECT_NO_THROW(validateVideoCaptureDims(16, 16, 1));
  EXPECT_NO_THROW(validateVideoCaptureDims(4096, 4096, 60));
  EXPECT_NO_THROW(validateVideoCaptureDims(1440, 1080, 29.97f));
  for (uint32_t size : {0u, 14u, 17u, 4098u, UINT32_MAX}) {
    EXPECT_THROW(validateVideoCaptureDims(size, 1080, 30), std::invalid_argument);
    EXPECT_THROW(validateVideoCaptureDims(1440, size, 30), std::invalid_argument);
  }
  for (float fps : {0.99f, 60.01f, std::numeric_limits<float>::infinity(),
                    std::numeric_limits<float>::quiet_NaN()}) {
    EXPECT_THROW(validateVideoCaptureDims(1440, 1080, fps), std::invalid_argument);
    EXPECT_FALSE(ml2rec::matchesCaptureFps(fps, fps));
  }
}

TEST(VideoConfig, MatchesRoundedCamera2Rates) {
  using ml2rec::matchesCaptureFps;
  EXPECT_TRUE(matchesCaptureFps(29.97f, 30));
  EXPECT_TRUE(matchesCaptureFps(59.94f, 60));
  EXPECT_TRUE(matchesCaptureFps(29.5f, 30));
  EXPECT_TRUE(matchesCaptureFps(30, std::nextafter(30.5f, 30.0f)));
  EXPECT_FALSE(matchesCaptureFps(30, 30.5f));
  EXPECT_FALSE(matchesCaptureFps(std::nextafter(29.5f, 29.0f), 29.5f));
}

TEST(VideoConfig, ResolvesLiveSizesWithoutJson) {
  using ml2rec::resolveLiveDimensions;
  EXPECT_EQ(resolveLiveDimensions(1440, 1080, 0, 0), std::make_pair(1440u, 1080u));
  EXPECT_EQ(resolveLiveDimensions(1440, 1080, 640, 0), std::make_pair(640u, 480u));
  EXPECT_EQ(resolveLiveDimensions(1080, 1440, 0, 640), std::make_pair(480u, 640u));
  EXPECT_EQ(resolveLiveDimensions(4096, 4096, 16, 16), std::make_pair(16u, 16u));
  EXPECT_THROW(resolveLiveDimensions(0, 1080, 640, 0), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(1440, 0, 0, 480), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(1440, 1080, 642, 0), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(1440, 1080, 644, 0), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(1440, 1080, 640, 482), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(1440, 1080, 16, 0), std::invalid_argument);
  EXPECT_THROW(resolveLiveDimensions(16, 4096, UINT32_MAX, 0), std::invalid_argument);
}

TEST(Config, ResolvesLiveDimensionsWithoutChangingTheRecording) {
  const struct {
    const char* options;
    uint32_t width, height, liveWidth, liveHeight;
  } cases[] = {
      {"", 1440, 1080, 1440, 1080},
      {R"(,"live_width":0,"live_height":0)", 1440, 1080, 1440, 1080},
      {R"(,"source":"buffer","live_width":0)", 1440, 1080, 1440, 1080},
      {R"(,"live_width":640)", 1440, 1080, 640, 480},
      {R"(,"live_height":540)", 1440, 1080, 720, 540},
      {R"(,"live_width":1280,"live_height":0)", 1920, 1080, 1280, 720},
      {R"(,"live_width":320,"live_height":240)", 1440, 1080, 320, 240},
      {R"(,"live_width":1440,"live_height":1080)", 1440, 1080, 1440, 1080},
  };
  for (const auto& c : cases) {
    const std::string json = streams(
        R"("rgb_cv":{"width":)" + std::to_string(c.width) + R"(,"height":)" +
        std::to_string(c.height) +
        R"(,"fps":30,"bitrate_bps":0,"keyframe_interval_frames":0,"live_frame_interval_frames":0)" +
        c.options + "}");
    ml2rec::ConfigDocument(json.c_str())
        .forEachStream([&](const std::string&, ml2rec::ConfigPart& part) {
          const auto cfg = ml2rec::VideoConfig::read(ml2rec::VideoKind::kRgbCv, part);
          EXPECT_EQ(cfg.width, c.width);
          EXPECT_EQ(cfg.height, c.height);
          EXPECT_EQ(cfg.liveWidth, c.liveWidth);
          EXPECT_EQ(cfg.liveHeight, c.liveHeight);
        });
  }
}

TEST(Config, MixedRealityHasNoLiveDimensions) {
  rapidjson::Document d;
  d.Parse(R"({"width":1440,"height":1080,"fps":30,"bitrate_bps":0,)"
          R"("keyframe_interval_frames":0,"capture_mode":"mixed_reality"})");
  ml2rec::ConfigPart part(d, "streams.rgb_mr");
  const auto cfg = ml2rec::VideoConfig::read(ml2rec::VideoKind::kRgbMr, part);
  part.finish();
  EXPECT_EQ(cfg.liveWidth, 0u);
  EXPECT_EQ(cfg.liveHeight, 0u);
}

TEST(Config, RejectsInvalidLiveSizesEvenWithLiveDeliveryOff) {
  const struct {
    const char* options;
    const char* prefix;
  } cases[] = {
      {R"("live_width":644)", "streams.rgb_cv.live_width:"},
      {R"("live_width":642)", "streams.rgb_cv.live_width:"},
      {R"("live_height":482)", "streams.rgb_cv.live_height:"},
      {R"("live_width":16)", "streams.rgb_cv.live_width:"},
      {R"("live_height":6)", "streams.rgb_cv.live_height:"},
      {R"("live_width":1920)", "streams.rgb_cv.live_width:"},
      {R"("live_width":640,"live_height":482)", "streams.rgb_cv.live_height:"},
      {R"("live_width":640,"live_height":481)", "streams.rgb_cv.live_height:"},
      {R"("live_width":640,"live_height":2000)", "streams.rgb_cv.live_height:"},
      {R"("live_width":641,"live_height":481)", "streams.rgb_cv.live_width:"},
      {R"("source":"buffer","live_height":540)", "streams.rgb_cv.live_height:"},
      {R"("source":"encoded","live_width":640)", "streams.rgb_cv.live_width:"},
  };
  for (const auto& c : cases) {
    const auto [status, error] = configure(streams(std::string(kCv) + "," + c.options + "}"));
    EXPECT_EQ(status, ML2REC_ERR_INVALID_ARG) << c.options;
    EXPECT_EQ(error.find(c.prefix), 0u) << c.options << " -> " << error;
  }
}

TEST(Config, AutoBitrateCapsAtFortyMegabitsPerSecond) {
  const auto readVideo = [](const char* json) {
    rapidjson::Document d;
    d.Parse(json);
    ml2rec::ConfigPart part(d, "streams.rgb_cv");
    const ml2rec::VideoConfig cfg = ml2rec::VideoConfig::read(ml2rec::VideoKind::kRgbCv, part);
    part.finish();
    return cfg;
  };
  const ml2rec::VideoConfig high = readVideo(
      "{\"width\": 4096, \"height\": 4096, \"fps\": 60, \"bitrate_bps\": 0, "
      "\"keyframe_interval_frames\": 0, \"live_frame_interval_frames\": 0}");
  EXPECT_EQ(high.bitrateBps, 40000000u);

  const ml2rec::VideoConfig base = readVideo(
      "{\"width\": 1440, \"height\": 1080, \"fps\": 30, \"bitrate_bps\": 0, "
      "\"keyframe_interval_frames\": 0, \"live_frame_interval_frames\": 0}");
  EXPECT_EQ(base.bitrateBps, 10000000u);

  const ml2rec::VideoConfig explicitHigh = readVideo(
      "{\"width\": 4096, \"height\": 2160, \"fps\": 60, \"bitrate_bps\": 60000000, "
      "\"keyframe_interval_frames\": 0, \"live_frame_interval_frames\": 0}");
  EXPECT_EQ(explicitHigh.bitrateBps, 60000000u);
}
