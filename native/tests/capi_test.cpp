#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <thread>

#include "fake_video.h"
#include "manual_clock.h"

#include "ml2rec/ml2rec.h"
#include "no_alloc.h"
#include "test_config.h"

namespace {

TEST(CApi, ReportsThatMemoryHasRunOut) {
  if (!ml2rec::test::allocatorHooksActive()) {
    GTEST_SKIP() << "global operator new hooks are disabled under Linux TSan";
  }
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  const std::string value(1000, 'x');
  int32_t status = ML2REC_OK;
  bool threw = false;
  {
    const ml2rec::test::ScopedNoMemory oom;
    try {
      status = ml2rec_session_set_tag(s, "key", value.c_str());
    } catch (...) {
      threw = true;
    }
  }
  EXPECT_FALSE(threw) << "an exception crossed the C API";
  EXPECT_EQ(status, ML2REC_ERR_INTERNAL);
  EXPECT_EQ(std::string(ml2rec_last_error()).find("session_set_tag: "), 0u) << ml2rec_last_error();
  ml2rec_session_destroy(s);
}

TEST(CApi, AStartNeedsTheConsentTags) {
  const std::string path = ::testing::TempDir() + "ml2rec_consent.vrs";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  const char* config = "{\"version\": 1, \"streams\": {\"stats\": {}}}";
  ASSERT_EQ(ml2rec_session_configure(s, config), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  EXPECT_NE(std::string(ml2rec_last_error()).find("consent"), std::string::npos);
  ASSERT_EQ(ml2rec_session_set_tag(s, "consent", "yes"), ML2REC_OK);  // not a value it knows
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  ASSERT_EQ(ml2rec_session_set_tag(s, "consent", "obtained"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_INVALID_ARG);
  EXPECT_NE(std::string(ml2rec_last_error()).find("protocol_id"), std::string::npos);
  ASSERT_EQ(ml2rec_session_set_tag(s, "protocol_id", "p01"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

constexpr ml2rec_live_camera_config kCamera{64, 64, 30, 32, 0, 1};
using Camera = std::unique_ptr<ml2rec_live_camera, decltype(&ml2rec_live_camera_destroy)>;

Camera createCamera() {
  ml2rec_live_camera* cam = nullptr;
  EXPECT_EQ(ml2rec_live_camera_create(&kCamera, &cam), ML2REC_OK);
  return Camera(cam, ml2rec_live_camera_destroy);
}

template <typename F>
bool waitFor(F ready) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!ready()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

TEST(CApi, LiveCameraRejectsInvalidConfig) {
  for (const ml2rec_live_camera_config& cfg : {
           ml2rec_live_camera_config{15, 64, 30, 0, 0, 1},
           ml2rec_live_camera_config{64, 4098, 30, 0, 0, 1},
           ml2rec_live_camera_config{64, 64, 0, 0, 0, 1},
           ml2rec_live_camera_config{64, 64, 61, 0, 0, 1},
           ml2rec_live_camera_config{64, 64, std::numeric_limits<float>::quiet_NaN(), 0, 0, 1},
           ml2rec_live_camera_config{64, 64, 30, 32, 16, 1},
           ml2rec_live_camera_config{64, 64, 30, 0, 128, 1},
           ml2rec_live_camera_config{64, 64, 30, 33, 0, 1},
           ml2rec_live_camera_config{64, 64, 30, 0, 0, 0},
           ml2rec_live_camera_config{64, 64, 30, 0, 0, 61},
       }) {
    ml2rec_live_camera* out = nullptr;
    EXPECT_EQ(ml2rec_live_camera_create(&cfg, &out), ML2REC_ERR_INVALID_ARG);
    EXPECT_EQ(out, nullptr);
    EXPECT_EQ(std::string(ml2rec_last_error()).find("live_camera_create: "), 0u);
    ml2rec_live_camera_destroy(out);
  }
}

TEST(CApi, LiveCameraChecksRequiredPointers) {
  ml2rec_live_camera* out = nullptr;
  EXPECT_EQ(ml2rec_live_camera_create(nullptr, &out), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_create(&kCamera, nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_start(nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_stop(nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_pause(nullptr), ML2REC_ERR_INVALID_ARG);
  int64_t asleep = -1;
  uint32_t state = 0, attached = 0;
  ml2rec_live_frame frame{};
  ml2rec_live_frame_stats stats{};
  EXPECT_EQ(ml2rec_live_camera_resume(nullptr, &asleep), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_get_state(nullptr, &state, &attached), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_acquire_frame(nullptr, &frame), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_release_frame(nullptr, 1), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_stats(nullptr, &stats), ML2REC_ERR_INVALID_ARG);
  ml2rec_live_camera_destroy(nullptr);

  auto cam = createCamera();
  ASSERT_TRUE(cam);
  EXPECT_EQ(ml2rec_live_camera_resume(cam.get(), nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_get_state(cam.get(), nullptr, &attached), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_get_state(cam.get(), &state, nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_stats(cam.get(), nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_acquire_frame(cam.get(), nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_release_frame(cam.get(), 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(std::string(ml2rec_last_error()).find("live_camera_release_frame: "), 0u);
}

TEST(CApi, EmptyLiveCameraPollPreservesLastError) {
  auto cam = createCamera();
  ASSERT_TRUE(cam);
  ASSERT_EQ(ml2rec_live_camera_release_frame(cam.get(), 0), ML2REC_ERR_INVALID_ARG);
  const std::string error = ml2rec_last_error();
  ASSERT_EQ(error.find("live_camera_release_frame: "), 0u);
  ml2rec_live_frame frame{};
  EXPECT_EQ(ml2rec_live_camera_acquire_frame(cam.get(), &frame), ML2REC_ERR_STATE);
  EXPECT_EQ(ml2rec_last_error(), error);
}

TEST(CApi, LiveCameraStartsAsynchronouslyAndRetainsLeasesThroughStop) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  auto cam = createCamera();
  uint32_t state = 0, attached = 1;
  auto current = [&] {
    EXPECT_EQ(ml2rec_live_camera_get_state(cam.get(), &state, &attached), ML2REC_OK);
    EXPECT_EQ(attached, 0u);
    return state;
  };
  EXPECT_EQ(current(), ML2REC_LIVE_CAMERA_IDLE);
  ASSERT_EQ(ml2rec_live_camera_start(cam.get()), ML2REC_OK);
  EXPECT_EQ(current(), ML2REC_LIVE_CAMERA_STARTING);
  EXPECT_EQ(ml2rec_live_camera_start(cam.get()), ML2REC_ERR_STATE);
  ml2rec_live_frame frame{};
  EXPECT_EQ(ml2rec_live_camera_acquire_frame(cam.get(), &frame), ML2REC_ERR_STATE);
  clock.waitForSleepers(1);
  clock.advanceMs(70);
  ASSERT_TRUE(waitFor([&] { return ml2rec_live_camera_acquire_frame(cam.get(), &frame) == 0; }));
  EXPECT_EQ(current(), ML2REC_LIVE_CAMERA_RUNNING);
  EXPECT_EQ(frame.width, 32u);
  EXPECT_EQ(frame.height, 32u);
  const auto pixel = frame.data[0];
  ml2rec_live_frame_stats stats{};
  EXPECT_EQ(ml2rec_live_camera_stats(cam.get(), &stats), ML2REC_OK);
  EXPECT_GT(stats.frames_published, 0u);
  EXPECT_EQ(ml2rec_live_camera_pause(cam.get()), ML2REC_OK);
  ASSERT_TRUE(waitFor([&] { return current() == ML2REC_LIVE_CAMERA_PAUSED; }));
  clock.suspendNs(250000000);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_live_camera_resume(cam.get(), &asleep), ML2REC_OK);
  EXPECT_EQ(asleep, 250000000);
  ASSERT_TRUE(waitFor([&] { return current() == ML2REC_LIVE_CAMERA_STARTING; }));
  EXPECT_EQ(ml2rec_live_camera_stop(cam.get()), ML2REC_OK);
  EXPECT_EQ(ml2rec_live_camera_stop(cam.get()), ML2REC_OK);
  EXPECT_EQ(current(), ML2REC_LIVE_CAMERA_STOPPED);
  EXPECT_EQ(ml2rec_live_camera_resume(cam.get(), &asleep), ML2REC_ERR_STATE);
  EXPECT_EQ(asleep, 0);
  EXPECT_EQ(frame.data[0], pixel);
  EXPECT_EQ(ml2rec_live_camera_release_frame(cam.get(), frame.lease), ML2REC_OK);
  EXPECT_EQ(ml2rec_live_camera_release_frame(cam.get(), frame.lease), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_live_camera_acquire_frame(cam.get(), &frame), ML2REC_ERR_STATE);
}

TEST(CApi, LiveCameraOpenFailureIsReportedAfterStart) {
  fake_video::Options options;
  options.cameraOpenFails = true;
  fake_video::Install fakes(options);
  auto cam = createCamera();
  ASSERT_EQ(ml2rec_live_camera_start(cam.get()), ML2REC_OK);
  uint32_t state = 0, attached = 0;
  ASSERT_TRUE(waitFor([&] {
    return ml2rec_live_camera_get_state(cam.get(), &state, &attached) == ML2REC_OK &&
           state == ML2REC_LIVE_CAMERA_FAILED;
  }));
  ml2rec_live_frame_stats stats{};
  EXPECT_EQ(ml2rec_live_camera_stats(cam.get(), &stats), ML2REC_OK);
  EXPECT_EQ(stats.reader_failed, 1u);
}

TEST(CApi, DestroyStopsAttachedCameraBeforeRecordingDrains) {
  fake_video::Install fakes;
  auto cam = createCamera();
  auto next = createCamera();
  ASSERT_EQ(ml2rec_live_camera_start(cam.get()), ML2REC_OK);
  EXPECT_EQ(ml2rec_live_camera_start(next.get()), ML2REC_ERR_STATE);
  EXPECT_NE(std::string(ml2rec_last_error()).find("already active"), std::string::npos);
  ml2rec_session* raw = nullptr;
  ASSERT_EQ(ml2rec_session_create(&raw), ML2REC_OK);
  std::unique_ptr<ml2rec_session, decltype(&ml2rec_session_destroy)> session(raw,
                                                                           ml2rec_session_destroy);
  const std::string path = ::testing::TempDir() + "ml2rec_destroy_attached.vrs";
  ASSERT_EQ(test_config::Config().video("rgb_cv", "camera2").apply(raw), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(raw, path.c_str()), ML2REC_OK);
  uint32_t state = 0, attached = 0;
  ASSERT_EQ(ml2rec_live_camera_get_state(cam.get(), &state, &attached), ML2REC_OK);
  EXPECT_EQ(attached, 1u);
  cam.reset();
  EXPECT_EQ(ml2rec_live_camera_start(next.get()), ML2REC_OK);
  bool found = false;
  for (int i = 0; i < ml2rec_session_stream_count(raw); ++i) {
    char name[64]{};
    ASSERT_EQ(ml2rec_session_stream_label(raw, i, name, sizeof(name)), ML2REC_OK);
    if (std::string(name) != "rgb_cv") continue;
    ml2rec_stream_stats stats{};
    ASSERT_EQ(ml2rec_session_get_stats(raw, i, &stats), ML2REC_OK);
    EXPECT_EQ(stats.state, ML2REC_STREAM_FAILED);
    found = true;
  }
  EXPECT_TRUE(found);
  EXPECT_EQ(ml2rec_session_stop(raw), ML2REC_OK);
  session.reset();
  std::remove(path.c_str());
}

}  // namespace
