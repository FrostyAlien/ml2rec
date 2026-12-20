// Sessions with the fake camera and encoder: the threads and the stop order that ship.
#include "video_pipeline.h"

#include <gtest/gtest.h>
#include <unistd.h>
#include <vrs/DataLayout.h>
#include <vrs/DataPieces.h>
#include <vrs/RecordFileReader.h>
#include <vrs/RecordFormatStreamPlayer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "camera_rig.h"
#include "fake_openxr.h"
#include "fake_video.h"
#include "hevc_samples.h"
#include "manual_clock.h"
#include "ml2rec/ml2rec.h"
#include "no_alloc.h"
#include "test_config.h"
#include "thread_name.h"

namespace {

// The housekeeping thread, the sampler, and the camera and drain threads of one video stream.
constexpr int kHousekeeping = 1;
constexpr int kSampler = 1;
constexpr int kPerVideo = 2;

class VideoPipeline : public ::testing::Test {
 protected:
  void create(int videos, const std::string& source = "camera2", uint32_t xrStreams = 0,
              uint32_t width = 64, uint32_t height = 64) {
    path_ = ::testing::TempDir() + "ml2rec_pipeline" + std::to_string(getpid()) + ".vrs";
    ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
    test_config::Config config;
    config.xr(xrStreams);
    if (withEvents_) config.stream("events");
    for (const char* name : {test_config::kCv, test_config::kMr}) {
      if (videos-- > 0) config.video(name, source, width, height);
    }
    ASSERT_EQ(config.apply(s_), ML2REC_OK);
  }
  void start() { ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK); }

  // Stops on another thread while time goes on. Returns the simulated milliseconds it took.
  int stopWhileTimeGoesOn(ml2rec::ManualClock& clock, int expected = ML2REC_OK) {
    std::atomic<bool> done{false};
    int result = 1;
    std::thread stopper([&] {
      result = ml2rec_session_stop(s_);
      done = true;
    });
    int ms = 0;
    while (!done) {
      clock.advanceMs(1);
      ++ms;
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    stopper.join();
    EXPECT_EQ(result, expected);
    return ms;
  }

  ml2rec_stream_stats stats(const std::string& label) {
    for (int32_t i = 0; i < ml2rec_session_stream_count(s_); ++i) {
      char name[64];
      ml2rec_session_stream_label(s_, i, name, sizeof(name));
      if (name == label) return stats(i);
    }
    ADD_FAILURE() << "no stream " << label;
    return {};
  }
  ml2rec_stream_stats stats(int32_t stream) {
    ml2rec_stream_stats st{};
    EXPECT_EQ(ml2rec_session_get_stats(s_, stream, &st), ML2REC_OK);
    return st;
  }

  // The record times in seconds of every data record of a stream, after destroy().
  std::vector<double> times(const std::string& label) {
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    std::vector<double> out;
    for (const auto& record : reader.getIndex()) {
      if (record.recordType == vrs::Record::Type::DATA &&
          reader.getTag(record.streamId, "label") == label) {
        out.push_back(record.timestamp);
      }
    }
    return out;
  }
  double largestGap(const std::string& label) {
    const std::vector<double> t = times(label);
    double gap = 0;
    for (size_t i = 1; i < t.size(); ++i) {
      gap = std::max(gap, t[i] - t[i - 1]);
    }
    return gap;
  }

  // The events of a kind, as name and payload, after destroy().
  std::vector<std::pair<std::string, std::string>> events(int kind) {
    struct Events : vrs::RecordFormatStreamPlayer {
      int kind;
      std::vector<std::pair<std::string, std::string>> all;
      bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
        if (r.recordType == vrs::Record::Type::DATA &&
            dl.findDataPieceValue<uint8_t>("kind")->get() == kind) {
          all.emplace_back(dl.findDataPieceString("name")->get(),
                           dl.findDataPieceString("payload_json")->get());
        }
        return true;
      }
    } player;
    player.kind = kind;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == "events") reader.setStreamPlayer(id, &player);
    }
    reader.readAllRecords();
    return player.all;
  }

  // Lets the cameras that a stop did not wait for finish closing.
  static void finishClosing(ml2rec::ManualClock& clock) {
    ml2rec::StopEvent never;
    std::atomic<bool> reaped{false};
    std::thread waiter([&] {
      ml2rec::waitForClosingCameras(never, /*timeoutNs=*/-1);
      reaped = true;
    });
    // The waiter counts as running until it waits; give it the time it asks for.
    for (int i = 0; i < 4000 && !reaped; ++i) {
      clock.advanceMs(10);
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    waiter.join();
  }

  void destroy() {
    ml2rec_session_destroy(s_);
    s_ = nullptr;
  }

  // The first keyframe the encoder gives, as recorded, with these parameter sets before its picture.
  std::vector<uint8_t> recordedKeyframe(const std::vector<uint8_t>& parameterSets) {
    struct FirstImage : vrs::RecordFormatStreamPlayer {
      std::vector<uint8_t> bytes;
      bool onImageRead(const vrs::CurrentRecord& r, size_t, const vrs::ContentBlock& cb) override {
        if (!bytes.empty()) return true;
        std::vector<uint8_t> image(cb.getBlockSize());
        if (r.reader->read(image.data(), image.size()) == 0) bytes = std::move(image);
        return true;
      }
    };
    fake_video::Options options;
    options.frameBytes = 16;
    options.keyframeParameterSets = parameterSets;
    fake_video::Install fakes(options);
    ml2rec::ManualClock clock;
    create(1, "camera2", 0, 1440, 1080);
    start();
    clock.waitForSleepers(kHousekeeping + kPerVideo);
    clock.advanceMs(200);
    stopWhileTimeGoesOn(clock);
    destroy();
    FirstImage player;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == test_config::kCv) reader.setStreamPlayer(id, &player);
    }
    reader.readAllRecords();
    std::remove(path_.c_str());
    return player.bytes;
  }
  void TearDown() override {
    if (s_ != nullptr) destroy();
    std::remove(path_.c_str());
    EXPECT_EQ(fake_video::violations(), 0);
  }

  std::string path_;
  ml2rec_session* s_ = nullptr;
  bool withEvents_ = false;
};

class VideoPipelineResize : public VideoPipeline, public ::testing::WithParamInterface<bool> {
 protected:
  void open(ml2rec::ManualClock& clock) {
    path_ = ::testing::TempDir() + "ml2rec_resize" + std::to_string(getpid()) + ".vrs";
    ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
    test_config::Config config;
    config.stream(test_config::kCv,
                  R"("width":64,"height":32,"fps":30,"bitrate_bps":0,"keyframe_interval_frames":0,)"
                  R"("live_frame_interval_frames":1,"live_width":32)");
    const bool appOwnsMain = GetParam();
    if (appOwnsMain) {
      config.appOwnsMainCamera();
    } else {
      config.video(test_config::kMr, "camera2", 64, 32);
    }
    ASSERT_EQ(config.apply(s_), ML2REC_OK);
    start();
    clock.waitForSleepers(kHousekeeping + (appOwnsMain ? 1 : 2) * kPerVideo);
  }

  bool acquireAfter(int64_t ts, ml2rec_live_frame& f) {
    for (int i = 0; i < 1000; ++i) {
      if (ml2rec_session_acquire_live_frame(s_, &f) == ML2REC_OK) {
        if (f.raw_capture_time_ns > ts) return true;
        ml2rec_session_release_live_frame(s_, f.lease);
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return false;
  }

  void expectBalanced() {
    const auto events = fake_video::events();
    EXPECT_EQ(std::count(events.begin(), events.end(), "rgb_cv reader created"), 0);
    const auto cv = stats(test_config::kCv);
    EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  }
};

INSTANTIATE_TEST_SUITE_P(Fanout, VideoPipelineResize, ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) {
                           return info.param ? "AppOwnsMain" : "MixedReality";
                         });

TEST_P(VideoPipelineResize, FusesSelectedFramesAndPreservesLiveOnBusyAndFatalFill) {
  fake_video::Options options;
  options.busyFillOnFrames = {2};
  options.failFillOnFrame = 3;
  ml2rec::Nv12Resampler reference(64, 32, 32, 16);
  std::vector<uint8_t> full(64 * 32 * 3 / 2), live(32 * 16 * 3 / 2);
  int64_t raw = 0;
  int fills = 0, images = 0;
  size_t allocations = 0;
  options.deliverFanout = [&](ml2rec::FrameReaderListener& listener, const ml2rec_image_frame& f) {
    raw = f.raw_capture_time_ns;
    ml2rec::copyToNv12(f, full.data(), 64, 32);
    reference.resizeToNv12(f, live.data());
    if (++images == 2) {
      ml2rec::test::ScopedNoAlloc guard;
      listener.onImage(f);
      allocations = guard.allocations();
    } else {
      listener.onImage(f);
    }
  };
  options.onFill = [&](int64_t ts, const std::vector<uint8_t>& pixels, bool fused) {
    ++fills;
    if (!fused || raw != ts || pixels != full) ADD_FAILURE() << "incorrect encoder input";
  };
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  open(clock);
  int64_t previous = 0;
  for (int i = 0; i < 6; ++i) {
    clock.advanceMs(34);
    ml2rec_live_frame f{};
    ASSERT_TRUE(acquireAfter(previous, f));
    previous = f.raw_capture_time_ns;
    EXPECT_EQ(previous, raw);
    ASSERT_EQ(f.width, 32u);
    ASSERT_EQ(f.height, 16u);
    EXPECT_EQ(std::memcmp(f.data, live.data(), live.size()), 0) << i;
    EXPECT_EQ(f.intrinsics_valid, 1u);
    const float expected[] = {32, 16, 24, 25, 15.25f, 7.75f, 74, 1, 2, 3, 4, 5};
    EXPECT_TRUE(std::equal(expected, expected + 12, f.intrinsics));
    EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  }
  EXPECT_EQ(allocations, 0u);
  EXPECT_EQ(fills, 2);
  EXPECT_EQ(fake_video::fillCalls(), 4);
  EXPECT_EQ(stats(test_config::kCv).frames_input_busy, 1u);
  EXPECT_EQ(stats(test_config::kCv).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  stopWhileTimeGoesOn(clock);
  expectBalanced();
}

TEST_P(VideoPipelineResize, HeldSlotsSkipResizeWhileRecordingFullFrames) {
  fake_video::Options options;
  std::vector<uint8_t> full(64 * 32 * 3 / 2);
  int fused = 0, direct = 0;
  options.deliverFanout = [&](ml2rec::FrameReaderListener& listener, const ml2rec_image_frame& f) {
    ml2rec::copyToNv12(f, full.data(), 64, 32);
    listener.onImage(f);
  };
  options.onFill = [&](int64_t, const std::vector<uint8_t>& pixels, bool resized) {
    EXPECT_EQ(pixels, full);
    if (resized)
      ++fused;
    else
      ++direct;
  };
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  open(clock);
  ml2rec_live_frame held[4]{};
  int64_t previous = 0;
  for (auto& f : held) {
    clock.advanceMs(34);
    ASSERT_TRUE(acquireAfter(previous, f));
    previous = f.raw_capture_time_ns;
  }
  clock.advanceMs(250);
  ml2rec_live_frame_stats live{};
  ASSERT_EQ(ml2rec_session_live_frame_stats(s_, &live), ML2REC_OK);
  EXPECT_EQ(fused, 4);
  EXPECT_GT(direct, 5);
  EXPECT_EQ(live.frames_skipped, static_cast<uint64_t>(direct));
  for (auto& f : held) EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  stopWhileTimeGoesOn(clock);
  expectBalanced();
  EXPECT_EQ(stats(test_config::kCv).frames_written, static_cast<uint64_t>(fused + direct));
}

TEST_P(VideoPipelineResize, ReopensWithTheLiveSizeAfterEviction) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 300000000;
  options.failingCameras = 1;
  options.failFanoutOnly = true;
  options.cameraDisconnected = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  open(clock);
  clock.advanceMs(500);
  EXPECT_EQ(stats(test_config::kCv).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(150);
  const auto resumeTime = ml2rec::monotonicNs();
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 100; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireAfter(resumeTime, f));
  EXPECT_EQ(f.width, 32u);
  EXPECT_EQ(f.height, 16u);
  EXPECT_EQ(f.data[32 * 16], static_cast<uint8_t>(f.raw_capture_time_ns >> 8));
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  EXPECT_EQ(stats(test_config::kCv).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  stopWhileTimeGoesOn(clock);
  expectBalanced();
}

TEST_F(VideoPipelineResize, FailedFillsNeverWriteTheLiveDestination) {
  fake_video::Options options;
  options.busyFillOnFrames = {0};
  options.failFillOnFrame = 1;
  fake_video::Install fakes(options);
  auto encoder = ml2rec::createEncoder();
  ml2rec::VideoConfig cfg;
  cfg.width = 64;
  cfg.height = 32;
  ASSERT_EQ(encoder->start(cfg, false), ML2REC_OK);
  ml2rec::Nv12Resampler resize(64, 32, 32, 16), wrong(32, 16, 16, 8), invalid(64, 32, 63, 16);
  std::vector<uint8_t> input(64 * 32 * 3 / 2, 91), dst(32 * 16 * 3 / 2, 23);
  ml2rec_image_frame f{};
  f.width = 64;
  f.height = 32;
  f.pixel_format = ML2REC_PIXEL_NV12;
  f.plane_data[0] = input.data();
  f.plane_data[1] = input.data() + 64 * 32;
  f.plane_row_stride[0] = f.plane_row_stride[1] = 64;
  f.plane_pixel_stride[0] = 1;
  f.plane_pixel_stride[1] = 2;
  f.plane_data_length[0] = 64 * 32;
  f.plane_data_length[1] = 64 * 16;
  EXPECT_EQ(encoder->fillInputWithResize(f, resize, nullptr), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(encoder->fillInputWithResize(f, wrong, dst.data()), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(encoder->fillInputWithResize(f, invalid, dst.data()), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(encoder->fillInputWithResize(f, resize, dst.data()), ML2REC_ERR_STATE);
  EXPECT_EQ(encoder->fillInputWithResize(f, resize, dst.data()), ML2REC_ERR_DEVICE);
  f.plane_data_length[0] = 1;
  EXPECT_EQ(encoder->fillInputWithResize(f, resize, dst.data()), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(dst, std::vector<uint8_t>(dst.size(), 23));
  encoder->endInput();
}

TEST_F(VideoPipeline, RecordsTwoCameras) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(1000);
  stopWhileTimeGoesOn(clock);
  for (int32_t i = 0; i < 2; ++i) {
    const ml2rec_stream_stats st = stats(i);
    EXPECT_GE(st.frames_written, 28u);
    EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped);
    EXPECT_LE(st.frames_dropped, 1u);
    EXPECT_EQ(st.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  }
}

// Waking for nothing costs the main app.
// Every frame has the head's pose in both worlds, at its own exposure.
TEST_F(VideoPipeline, LinksTheTwoWorldsInEveryFrame) {
  struct Poses : vrs::RecordFormatStreamPlayer {
    std::vector<int64_t> times;
    std::vector<vrs::Point4Df> world, mlworld;
    std::vector<float> mlworldX;
    bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
      if (r.recordType == vrs::Record::Type::DATA) {
        times.push_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get());
        world.push_back(dl.findDataPieceValue<vrs::Point4Df>("T_world_head_qxyzw")->get());
        mlworld.push_back(dl.findDataPieceValue<vrs::Point4Df>("T_mlworld_head_qxyzw")->get());
        mlworldX.push_back(dl.findDataPieceValue<vrs::Point3Df>("T_mlworld_head_txyz_m")->get().x());
      }
      return true;
    }
  } poses;
  fake_video::Options options;
  options.encoderLatencyNs = 20000000;  // the poses are looked up meanwhile
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  fake_xr::install();
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1000);
  stopWhileTimeGoesOn(clock);
  destroy();
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path_), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == "rgb_cv") reader.setStreamPlayer(id, &poses);
  }
  reader.readAllRecords();
  ASSERT_GE(poses.times.size(), 25u);
  const auto yawOf = [](const vrs::Point4Df& q) { return 2 * std::atan2(q.y(), q.w()); };
  for (size_t i = 0; i < poses.times.size(); ++i) {
    const float expected = fake_xr::headYaw(poses.times[i] + fake_xr::gXrOffsetNs);
    EXPECT_NEAR(std::remainder(yawOf(poses.world[i]) - expected, 2 * M_PI), 0, 1e-4) << i;
    EXPECT_NEAR(std::remainder(yawOf(poses.mlworld[i]) - expected - fake_video::kMlworldYaw, 2 * M_PI), 0, 1e-4);
    EXPECT_EQ(poses.mlworldX[i], fake_video::kMlworldShiftM);
  }
}

TEST_F(VideoPipeline, AsksForOutputOncePerFrame) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(2000);
  EXPECT_GE(stats(0).frames_written, 58u);
  EXPECT_LE(fake_video::dequeues(), 63);
  stopWhileTimeGoesOn(clock);
}

TEST_F(VideoPipeline, WritesAFrameWhenItComes) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  for (int i = 0; i < 30; ++i) {
    clock.advanceMs(34);
    EXPECT_EQ(stats(0).frames_in, stats(0).frames_written);
  }
  EXPECT_GE(stats(0).frames_written, 28u);
  stopWhileTimeGoesOn(clock);
}

TEST_F(VideoPipeline, KeepsTheEncoderBytesUnlessAnSpsWasFixed) {
  using namespace hevc_samples;
  std::vector<uint8_t> picture(16, 0xab);
  picture[0] = picture[1] = picture[2] = 0;
  picture[3] = 1;
  picture[4] = 32 << 1;
  picture[5] = 1;
  const auto withPicture = [&](std::vector<uint8_t> v) {
    v.insert(v.end(), picture.begin(), picture.end());
    return v;
  };
  EXPECT_EQ(recordedKeyframe(annexB({kMl2Vps, kMl2Sps, kMl2Pps})),
            withPicture(annexB({kMl2Vps, kMl2SpsFixed, kMl2Pps})));
  const std::vector<uint8_t> noSps = annexB({kMl2Vps, kMl2Pps});
  EXPECT_EQ(recordedKeyframe(noSps), withPicture(noSps));
  const std::vector<uint8_t> unsupported = annexB({kMl2Vps, kMl2Sps, kMl2Pps, kX265SpsNoVui});
  EXPECT_EQ(recordedKeyframe(unsupported), withPicture(unsupported));
}

TEST_F(VideoPipeline, StopsWhileACameraIsOpening) {
  fake_video::Options options;
  options.cameraOpenNs = 800000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);  // the cameras' opening waits count too
  clock.advanceMs(100);
  stopWhileTimeGoesOn(clock);
  EXPECT_EQ(stats(0).frames_in, stats(0).frames_written + stats(0).frames_dropped);
}

TEST_F(VideoPipeline, EverySourceStopsBeforeAnyIsDrained) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(200);
  stopWhileTimeGoesOn(clock);
  const std::vector<std::string> events = fake_video::events();
  const auto at = [&](const std::string& e) {
    return std::find(events.begin(), events.end(), e) - events.begin();
  };
  const auto freed = std::min(at("rgb_cv encoder freed"), at("rgb_mr encoder freed"));
  ASSERT_LT(freed, static_cast<long>(events.size()));
  for (const std::string video : {"rgb_cv", "rgb_mr"}) {
    EXPECT_LT(at(video + " camera closed"), at(video + " encoder input ended")) << video;
    EXPECT_LT(at(video + " encoder input ended"), freed) << video;
  }
}

// No frame after a pause may depend on one from before it.
TEST_F(VideoPipeline, AResumeStartsEveryVideoWithAKeyframe) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(400);
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(200);
  const int64_t resumedAt = ml2rec_clock_monotonic_ns();
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  clock.advanceMs(200);
  stopWhileTimeGoesOn(clock);
  destroy();
  for (const char* label : {"rgb_cv", "rgb_mr"}) {
    struct Keyframes : vrs::RecordFormatStreamPlayer {
      std::vector<int64_t> times;
      bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
        if (r.recordType == vrs::Record::Type::DATA &&
            dl.findDataPieceValue<uint32_t>("image_key_frame_index")->get() == 0) {
          times.push_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get());
        }
        return true;
      }
    } keyframes;
    vrs::RecordFileReader reader;
    ASSERT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == label) reader.setStreamPlayer(id, &keyframes);
    }
    reader.readAllRecords();
    // The fake camera's frames were exposed 20 ms before they arrived; one comes every 33 ms.
    EXPECT_TRUE(std::any_of(keyframes.times.begin(), keyframes.times.end(), [&](int64_t t) {
      return t > resumedAt - 20000000 && t < resumedAt + 50000000;
    })) << label;
  }
}

// After a camera reopen with an encoder that ignores sync requests, nothing is written until the
// encoder's next keyframe arrives on its own.
TEST_F(VideoPipeline, AfterACameraReopenNothingIsWrittenBeforeAKeyframe) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  options.failingCameras = 1;
  options.syncRequestIgnored = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1000);
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(200);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  const int64_t resumedAt = ml2rec_clock_monotonic_ns();
  for (int i = 0; i < 150; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  stopWhileTimeGoesOn(clock);
  destroy();
  struct Frames : vrs::RecordFormatStreamPlayer {
    std::vector<std::pair<int64_t, uint32_t>> written;  // capture time, index since the keyframe
    bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
      if (r.recordType == vrs::Record::Type::DATA) {
        written.emplace_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get(),
                             dl.findDataPieceValue<uint32_t>("image_key_frame_index")->get());
      }
      return true;
    }
  } frames;
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path_), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == "rgb_cv") reader.setStreamPlayer(id, &frames);
  }
  reader.readAllRecords();
  std::sort(frames.written.begin(), frames.written.end());
  const auto first = std::find_if(frames.written.begin(), frames.written.end(),
                                  [&](const auto& f) { return f.first > resumedAt; });
  ASSERT_NE(first, frames.written.end());
  EXPECT_EQ(first->second, 0u) << "the first frame written after reopen is not a keyframe";
}

// A camera that kept running through a pause must not drop its in-flight frames at resume even if
// the encoder ignores request-sync.
TEST_F(VideoPipeline, ANormalResumeDoesNotDropFramesWhenSyncIsIgnored) {
  fake_video::Options options;
  options.syncRequestIgnored = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(400);
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(200);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  clock.advanceMs(600);
  stopWhileTimeGoesOn(clock);
  EXPECT_EQ(stats(0).frames_dropped, 0u);
  EXPECT_GE(stats(0).frames_written, 30u);
}

// Closed side by side, ML2's mixed reality camera took 2 s or more to close, against 0.25 s after
// the CV camera. One after the other, the cameras share the bound.
TEST_F(VideoPipeline, CamerasCloseOneAfterTheOther) {
  fake_video::Options options;
  options.cameraCloseNs = 1200000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(200);
  const int ms = stopWhileTimeGoesOn(clock);
  EXPECT_GE(ms, 1900);
  EXPECT_LE(ms, 2500);
  const std::vector<std::string> e = fake_video::events();
  const auto at = [&](const std::string& what) { return std::find(e.begin(), e.end(), what) - e.begin(); };
  EXPECT_LT(at("rgb_cv camera closed"), at("rgb_mr camera closing"));
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"camera_still_closing", "{\"stream\": \"rgb_mr\", \"waited_s\": 2.000}"}}));
  finishClosing(clock);
}

// After a sleep ML2's mixed reality camera took 7.9 s to close.
TEST_F(VideoPipeline, AStopWaitsForASlowCameraOnlySoLong) {
  fake_video::Options options;
  options.cameraCloseNs = 8000000000;
  options.framesAfterEndDropped = true;  // the second camera streams until the first has closed
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(500);
  const int ms = stopWhileTimeGoesOn(clock);
  EXPECT_GE(ms, 1900);
  EXPECT_LE(ms, 2500);
  for (int32_t i = 0; i < 2; ++i) {
    const ml2rec_stream_stats st = stats(i);
    EXPECT_EQ(st.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE)) << i;
    EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped) << i;
    EXPECT_GE(st.frames_written, 10u) << i;
  }
  destroy();
  const std::vector<std::string> before = fake_video::events();
  EXPECT_EQ(std::count(before.begin(), before.end(), "rgb_mr camera closed"), 0);
  EXPECT_EQ(events(4),
            (std::vector<std::pair<std::string, std::string>>{
                {"camera_still_closing", "{\"stream\": \"rgb_cv\", \"waited_s\": 2.000}"},
                {"camera_still_closing", "{\"stream\": \"rgb_mr\", \"waited_s\": 2.000}"}}));
  finishClosing(clock);
  const std::vector<std::string> after = fake_video::events();
  EXPECT_EQ(std::count(after.begin(), after.end(), "rgb_mr camera closed"), 1);
  const auto pos = [&](const std::string& what) {
    return std::find(after.begin(), after.end(), what) - after.begin();
  };
  EXPECT_LT(pos("rgb_cv camera closed"), pos("rgb_mr camera closing"));
}

// After a sleep the stop bound is 0, so both cameras close in the background; they still close
// one after the other instead of stalling MR beside CV.
TEST_F(VideoPipeline, StopAfterSleepSerializesCameraCloses) {
  fake_video::Options options;
  options.cameraCloseNs = 500000000;
  options.framesAfterEndDropped = true;  // the second camera streams until the first has closed
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(200);
  std::atomic<bool> done{false};
  int result = 1;
  std::thread stopper([&] {
    result = ml2rec_session_stop_after_sleep(s_);
    done = true;
  });
  while (!done) {
    clock.advanceMs(1);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  EXPECT_EQ(result, ML2REC_OK);
  destroy();
  finishClosing(clock);
  const std::vector<std::string> ev = fake_video::events();
  const auto pos = [&](const std::string& what) {
    return std::find(ev.begin(), ev.end(), what) - ev.begin();
  };
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_cv camera closed"), 1);
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_mr camera closed"), 1);
  const bool cvThenMr = pos("rgb_cv camera closed") < pos("rgb_mr camera closing");
  const bool mrThenCv = pos("rgb_mr camera closed") < pos("rgb_cv camera closing");
  EXPECT_TRUE(cvThenMr || mrThenCv);
}

// A camera whose opening does not end holds up the stop no longer than one that closes slowly.
TEST_F(VideoPipeline, AStopWaitsForAnOpeningCameraOnlySoLong) {
  fake_video::Options options;
  options.cameraOpenNs = 8000000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(100);
  const int ms = stopWhileTimeGoesOn(clock);
  EXPECT_LE(ms, 2500);
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"camera_still_closing", "{\"stream\": \"rgb_cv\", \"waited_s\": 2.000}"}}));
  // It opens, then closes.
  const auto closedOnce = [] {
    const std::vector<std::string> e = fake_video::events();
    return std::count(e.begin(), e.end(), "rgb_cv camera closed") == 1;
  };
  for (int i = 0; i < 4000 && !closedOnce(); ++i) {
    clock.advanceMs(5);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  EXPECT_TRUE(closedOnce());
  finishClosing(clock);
}

// A sleep ends the recording, and the file is closed at once.
TEST_F(VideoPipeline, AStopAfterASleepDoesNotWaitForTheCameras) {
  fake_video::Options options;
  options.cameraCloseNs = 8000000000;
  options.framesAfterEndDropped = true;  // the second camera streams until the first has closed
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(500);
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.suspendNs(20000000000LL);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  ASSERT_GT(asleep, 0);
  std::atomic<bool> done{false};
  int result = 1;
  std::thread stopper([&] {
    result = ml2rec_session_stop_after_sleep(s_);
    done = true;
  });
  int ms = 0;
  for (; !done; ++ms) {
    clock.advanceMs(1);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  EXPECT_EQ(result, ML2REC_OK);
  EXPECT_LT(ms, 300);
  destroy();
  const auto notes = events(4);
  ASSERT_EQ(notes.size(), 2u);
  EXPECT_EQ(notes[0].second, "{\"stream\": \"rgb_cv\", \"waited_s\": 0.000}");
  finishClosing(clock);
  // The encoders went first; the cameras closed on surfaces they still held.
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST_F(VideoPipeline, ACameraOpensOnceTheOneBeforeHasClosed) {
  fake_video::Options options;
  options.cameraCloseNs = 5000000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(300);
  stopWhileTimeGoesOn(clock);
  destroy();
  create(1);
  start();
  for (int i = 0; i < 60; ++i) {
    clock.advanceMs(100);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  stopWhileTimeGoesOn(clock);
  const std::vector<std::string> e = fake_video::events();
  const auto closed = std::find(e.begin(), e.end(), "rgb_cv camera closed");
  const auto second = std::find(std::find(e.begin(), e.end(), "rgb_cv camera opening") + 1, e.end(),
                                "rgb_cv camera opening");
  ASSERT_NE(second, e.end());
  EXPECT_LT(closed, second);
  EXPECT_GE(stats(0).frames_written, 5u);
  destroy();
  finishClosing(clock);
}

// A drain that is waited for before the last source has stopped would only end when it is given up.
TEST_F(VideoPipeline, WaitsForNoDrainBeforeEverySourceHasStopped) {
  fake_video::Options options;
  options.encodersEndTogether = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(200);
  EXPECT_LT(stopWhileTimeGoesOn(clock), 1500);
}

// The drain thread asks for a keyframe then, while the stream is being taken apart.
TEST_F(VideoPipeline, LosesFramesWhileItDrains) {
  fake_video::Options options;
  options.resultsStopAfterNs = 300000000;
  fake_video::Install fakes(options);
  create(1);
  start();
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  const ml2rec_stream_stats st = stats(0);
  EXPECT_GE(st.frames_written, 1u);  // how many depends on how busy the machine is
  EXPECT_GE(st.frames_dropped, 1u);
  EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped);
}

// The app's threads may be inside a call when another thread stops the session.
TEST_F(VideoPipeline, AcceptsNothingOnceItStops) {
  fake_video::Install fakes;
  fake_xr::install();
  for (int i = 0; i < 20; ++i) {
    create(1, "buffer", test_config::kHeadPose);
    start();
    std::atomic<bool> stopped{false};
    std::thread camera([&] {
      std::vector<uint8_t> y(64 * 64, 0x80);
      std::vector<uint8_t> uv(64 * 32, 0x80);
      int32_t status = ML2REC_OK;
      while (!stopped || status != ML2REC_ERR_STATE) {
        ml2rec_image_frame f{};
        f.width = f.height = 64;
        f.pixel_format = ML2REC_PIXEL_NV12;
        f.plane_data[0] = y.data();
        f.plane_data[1] = uv.data();
        f.plane_row_stride[0] = 64;
        f.plane_row_stride[1] = 64;
        f.plane_pixel_stride[0] = 1;
        f.plane_pixel_stride[1] = 2;
        f.plane_data_length[0] = static_cast<uint32_t>(y.size());
        f.plane_data_length[1] = static_cast<uint32_t>(uv.size());
        f.raw_capture_time_ns = ml2rec_clock_monotonic_ns();
        status = ml2rec_video_submit_frame(s_, 0, &f);
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    });
    std::thread unity([&] {
      int32_t status = ML2REC_OK;
      while (!stopped || status != ML2REC_ERR_STATE) {
        ml2rec_frame_input in{};
        status = ml2rec_session_write_frame(s_, &in);
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    std::vector<ml2rec_stream_stats> before, after;
    for (int32_t n = 0; n < ml2rec_session_stream_count(s_); ++n) before.push_back(stats(n));
    stopped = true;
    camera.join();
    unity.join();
    for (int32_t n = 0; n < ml2rec_session_stream_count(s_); ++n) after.push_back(stats(n));
    for (size_t n = 0; n < before.size(); ++n) {
      EXPECT_EQ(before[n].frames_in, after[n].frames_in);
      EXPECT_EQ(before[n].frames_written, after[n].frames_written);
    }
    EXPECT_GT(before[0].frames_written, 0u);
    EXPECT_EQ(before[0].frames_in, before[0].frames_written + before[0].frames_dropped);
    destroy();
  }
}

TEST_F(VideoPipeline, RejectsInvalidSubmittedFramesWithoutCountingDrops) {
  fake_video::Install fakes;
  fake_xr::install();
  create(1, "buffer", test_config::kHeadPose);
  start();

  std::vector<uint8_t> y(64 * 64, 0x80);
  std::vector<uint8_t> uv(64 * 32, 0x80);
  auto validFrame = [&] {
    ml2rec_image_frame f{};
    f.width = f.height = 64;
    f.pixel_format = ML2REC_PIXEL_NV12;
    f.plane_data[0] = y.data();
    f.plane_data[1] = uv.data();
    f.plane_row_stride[0] = 64;
    f.plane_row_stride[1] = 64;
    f.plane_pixel_stride[0] = 1;
    f.plane_pixel_stride[1] = 2;
    f.plane_data_length[0] = static_cast<uint32_t>(y.size());
    f.plane_data_length[1] = static_cast<uint32_t>(uv.size());
    f.raw_capture_time_ns = ml2rec_clock_monotonic_ns();
    return f;
  };

  ml2rec_image_frame nullPlanes{};
  nullPlanes.width = nullPlanes.height = 64;
  nullPlanes.pixel_format = ML2REC_PIXEL_NV12;
  nullPlanes.raw_capture_time_ns = ml2rec_clock_monotonic_ns();
  EXPECT_EQ(ml2rec_video_submit_frame(s_, 0, &nullPlanes), ML2REC_ERR_INVALID_ARG);

  ml2rec_image_frame wrongSize = validFrame();
  wrongSize.width = 32;
  EXPECT_EQ(ml2rec_video_submit_frame(s_, 0, &wrongSize), ML2REC_ERR_INVALID_ARG);

  ml2rec_image_frame truncated = validFrame();
  truncated.plane_data_length[1] -= 1;
  EXPECT_EQ(ml2rec_video_submit_frame(s_, 0, &truncated), ML2REC_ERR_INVALID_ARG);

  const ml2rec_stream_stats beforeValid = stats(0);
  EXPECT_EQ(beforeValid.frames_in, 0u);
  EXPECT_EQ(beforeValid.frames_dropped, 0u);

  const ml2rec_image_frame good = validFrame();
  EXPECT_EQ(ml2rec_video_submit_frame(s_, 0, &good), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  const ml2rec_stream_stats afterStop = stats(0);
  EXPECT_EQ(afterStop.frames_in, 1u);
  EXPECT_EQ(afterStop.frames_written, 1u);
  EXPECT_EQ(afterStop.frames_dropped, 0u);
  destroy();
}

TEST_F(VideoPipeline, ACameraThatDoesNotOpenFails) {
  fake_video::Options options;
  options.cameraOpenFails = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + 1);
  clock.advanceMs(100);
  stopWhileTimeGoesOn(clock);
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
}

TEST_F(VideoPipeline, ASoftwareEncoderFailsTheVideo) {
  for (const char* name : {"c2.android.hevc.encoder", "OMX.google.hevc.encoder", ""}) {
    fake_video::Options options;
    options.encoderName = name;
    fake_video::Install fakes(options);
    create(1);
    // The session records the rest.
    EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_UNSUPPORTED) << name;
    EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED)) << name;
    EXPECT_EQ(stats(0).frames_in, 0u) << name;
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    destroy();
  }
}

// The device is the system's, and another app may want it: it is closed at once, not at the stop.
TEST_F(VideoPipeline, ACameraThatDoesNotOpenIsReleasedAtOnce) {
  fake_video::Options options;
  options.cameraOpenFails = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + 1);
  for (int i = 0; i < 1000 && stats(0).state != ML2REC_STREAM_FAILED; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  std::vector<std::string> events;
  for (int i = 0; i < 1000 && events.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    events = fake_video::events();
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const std::string& e) { return e != "rgb_cv camera closed"; }),
                 events.end());
  }
  EXPECT_EQ(events.size(), 1u);
  stopWhileTimeGoesOn(clock);
  events = fake_video::events();
  EXPECT_EQ(std::count(events.begin(), events.end(), "rgb_cv camera closed"), 1);
}

TEST_F(VideoPipeline, ACameraThatIsTakenAwayFails) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1000);
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  // Evicted camera is closed promptly off the callback thread without waiting for stop.
  bool closedBeforeStop = false;
  for (int i = 0; i < 200 && !closedBeforeStop; ++i) {
    const std::vector<std::string> ev = fake_video::events();
    closedBeforeStop = std::find(ev.begin(), ev.end(), "rgb_cv camera closed") != ev.end();
    if (!closedBeforeStop) {
      clock.advanceMs(10);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  }
  EXPECT_TRUE(closedBeforeStop);
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
  EXPECT_GE(stats(0).frames_written, 13u);
}

TEST_F(VideoPipeline, TwoEvictedCamerasCloseSequentiallyAndReopen) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  options.failingCameras = 2;
  options.cameraCloseNs = 300000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  for (int i = 0; i < 200; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    const std::vector<std::string> ev = fake_video::events();
    if (std::count(ev.begin(), ev.end(), "rgb_cv camera closed") == 1 &&
        std::count(ev.begin(), ev.end(), "rgb_mr camera closed") == 1) {
      break;
    }
  }
  const std::vector<std::string> ev = fake_video::events();
  const auto pos = [&](const std::string& what) {
    return std::find(ev.begin(), ev.end(), what) - ev.begin();
  };
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_cv camera closed"), 1);
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_mr camera closed"), 1);
  // One camera finishes closing before the other begins closing.
  const bool cvThenMr = pos("rgb_cv camera closed") < pos("rgb_mr camera closing");
  const bool mrThenCv = pos("rgb_mr camera closed") < pos("rgb_cv camera closing");
  EXPECT_TRUE(cvThenMr || mrThenCv);

  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(100);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 120; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_EQ(stats(1).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
}

// A camera taken away may go on calling until it is closed, and its close can wait seconds behind the
// other camera's. Nothing it says then may reach the pipeline, which a stop may free meanwhile.
TEST_F(VideoPipeline, AnEvictedCameraIsNotHeardWhileItWaitsToClose) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  options.failingCameras = 2;
  // Well above the most the test advances once the first camera begins to close, so the other
  // still waits its turn.
  options.cameraCloseNs = 2000000000;
  options.callsAfterFailing = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  // Until one camera is closing and the other waits its turn. A camera's close starts on a thread
  // of its own, which takes part in the ManualClock only from its first wait.
  int waiting = -1;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (waiting < 0 && std::chrono::steady_clock::now() < deadline) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const std::vector<std::string> ev = fake_video::events();
    const bool cv = std::count(ev.begin(), ev.end(), "rgb_cv camera closing") == 1;
    const bool mr = std::count(ev.begin(), ev.end(), "rgb_mr camera closing") == 1;
    if (cv != mr && stats(0).state == ML2REC_STREAM_FAILED &&
        stats(1).state == ML2REC_STREAM_FAILED) {
      waiting = cv ? 1 : 0;
    }
  }
  ASSERT_GE(waiting, 0);
  // Until the waiting camera's gates are closed, which its drain thread does on its next wake: a
  // camera period passes and its call is not heard. The camera and the drain thread run on the
  // ManualClock, so each advance ends after the camera's call and the drain thread's turn.
  const std::string waitingClosing =
      waiting == 1 ? "rgb_mr camera closing" : "rgb_cv camera closing";
  bool closedGates = false;
  for (int i = 0; i < 10 && !closedGates; ++i) {
    const uint64_t last = stats(waiting).frames_in;
    clock.advanceMs(40);  // longer than a frame at 30 fps
    closedGates = stats(waiting).frames_in == last;
  }
  ASSERT_TRUE(closedGates);
  std::vector<std::string> ev = fake_video::events();
  ASSERT_EQ(std::count(ev.begin(), ev.end(), waitingClosing), 0) << "it no longer waits";
  const uint64_t before = stats(waiting).frames_in;
  for (int i = 0; i < 5; ++i) {
    clock.advanceMs(40);
  }
  ev = fake_video::events();
  ASSERT_EQ(std::count(ev.begin(), ev.end(), waitingClosing), 0) << "it no longer waits";
  EXPECT_EQ(stats(waiting).frames_in, before);
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
}

// After about a minute asleep, with the processor awake, ML2's cameras were lost for good.
TEST_F(VideoPipeline, AResumeReopensACameraThatWasLost) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  options.failingCameras = 1;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1000);
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  const uint64_t before = stats(0).frames_written;
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(300);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  const int64_t resumedAt = ml2rec_clock_monotonic_ns();
  for (int i = 0; i < 100; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_GE(stats(0).frames_written, before + 20);
  stopWhileTimeGoesOn(clock);
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"camera_reopened", "{\"stream\": \"rgb_cv\"}"}}));
  // The first frame after the gap is a keyframe.
  struct Frames : vrs::RecordFormatStreamPlayer {
    std::vector<std::pair<int64_t, uint32_t>> all;  // capture time, key frame index
    bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
      if (r.recordType == vrs::Record::Type::DATA) {
        all.emplace_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get(),
                         dl.findDataPieceValue<uint32_t>("image_key_frame_index")->get());
      }
      return true;
    }
  } frames;
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path_), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == "rgb_cv") reader.setStreamPlayer(id, &frames);
  }
  reader.readAllRecords();
  const auto after = std::find_if(frames.all.begin(), frames.all.end(),
                                  [&](const auto& f) { return f.first > resumedAt; });
  ASSERT_NE(after, frames.all.end());
  EXPECT_EQ(after->second, 0u);
}

TEST_F(VideoPipeline, AFailedCameraReopenIsRetriedAtTheNextResume) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 500000000;
  options.failingCameras = 1;
  options.cameraOpenFailsOnAttempt = 2;  // first reopen fails, second succeeds
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1000);
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));

  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(200);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 60 && stats(0).state != ML2REC_STREAM_FAILED; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));

  const uint64_t before = stats(0).frames_written;
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock.advanceMs(200);
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 100; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_GE(stats(0).frames_written, before + 20);
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
}

namespace {

// Holds the first drain thread that sees an eviction until released, in real time.
struct HeldEviction {
  static std::mutex mutex;
  static std::condition_variable changed;
  static bool entered, released;

  HeldEviction() {
    entered = released = false;
    ml2rec::setEvictionHookForTest(&hold);
  }
  ~HeldEviction() {
    release();
    ml2rec::setEvictionHookForTest(nullptr);
  }
  static void hold() {
    std::unique_lock<std::mutex> lock(mutex);
    if (entered) return;
    entered = true;
    changed.notify_all();
    changed.wait_for(lock, std::chrono::seconds(10), [] { return released; });
  }
  bool waitEntered() {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(5), [] { return entered; });
  }
  void release() {
    std::lock_guard<std::mutex> lock(mutex);
    released = true;
    changed.notify_all();
  }
};
std::mutex HeldEviction::mutex;
std::condition_variable HeldEviction::changed;
bool HeldEviction::entered = false;
bool HeldEviction::released = false;

}  // namespace

// The drain thread sees an eviction, then a resume retires that camera and opens another before
// the drain thread closes anything. The camera it then finds is the new one: it leaves it alone.
TEST_F(VideoPipeline, ALateEvictionLeavesTheReopenedCameraAlone) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 300000000;
  options.failingCameras = 1;
  fake_video::Install fakes(options);
  HeldEviction held;
  create(1);
  start();
  ASSERT_TRUE(held.waitEntered());
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  const auto count = [](const std::string& what) {
    const std::vector<std::string> ev = fake_video::events();
    return std::count(ev.begin(), ev.end(), what);
  };
  for (int i = 0; i < 500 && count("rgb_cv camera opened") < 2; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(count("rgb_cv camera opened"), 2);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));  // until it has finished opening
  const uint64_t before = stats(0).frames_written;
  held.release();
  for (int i = 0; i < 500 && stats(0).frames_written < before + 10; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(count("rgb_cv camera closing"), 1);  // the evicted camera only
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_GE(stats(0).frames_written, before + 10);
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
}

TEST_F(VideoPipeline, AnEncoderThatBreaksDropsTheRest) {
  fake_video::Options options;
  options.encoderFails = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(500);
  stopWhileTimeGoesOn(clock);
  EXPECT_EQ(stats(0).frames_written, 0u);
  EXPECT_EQ(stats(0).frames_in, stats(0).frames_dropped);
  EXPECT_GE(stats(0).frames_in, 13u);
}

TEST_F(VideoPipeline, ClockPairsGoOnWhileCamerasClose) {
  fake_video::Options options;
  options.cameraCloseNs = 1900000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  fake_xr::install();
  create(2, "camera2", test_config::kEyeGaze);
  start();
  clock.waitForSleepers(kHousekeeping + kSampler + 2 * kPerVideo);
  clock.advanceMs(2000);
  stopWhileTimeGoesOn(clock);
  for (int32_t i = 0; i < 3; ++i) {  // the eye stream too, which had stopped long before
    EXPECT_EQ(stats(i).state, static_cast<uint32_t>(ML2REC_STREAM_IDLE)) << i;
  }
  destroy();
  EXPECT_GE(times("time_BOOTTIME").size(), 5u);
  EXPECT_LE(largestGap("time_BOOTTIME"), 1.1);
  EXPECT_LE(largestGap("stats"), 1.1);
  finishClosing(clock);
}

TEST_F(VideoPipeline, TheRenderedPoseEndsBeforeTheCameraCloses) {
  ml2rec::ManualClock clock;
  fake_video::Options options;
  options.cameraCloseNs = 2500000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  create(1, "camera2", test_config::kRenderedPose);
  start();
  clock.advanceMs(300);
  const auto frame = [&] { fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000); };
  for (int i = 0; i < 30; ++i) {
    frame();
    clock.advanceMs(16);
  }
  // The app goes on rendering while the recording stops.
  std::atomic<bool> done{false};
  std::thread stopper([&] {
    ml2rec_session_stop(s_);
    done = true;
  });
  for (int ms = 0; !done; ++ms) {
    if (ms % 16 == 0 && ms > 100) frame();
    clock.advanceMs(1);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  const ml2rec_stream_stats st = stats("rendered_pose");
  EXPECT_EQ(st.frames_dropped, 0u);
  EXPECT_EQ(st.frames_written, 30u);
  finishClosing(clock);
}

TEST_F(VideoPipeline, NoOtherRecordingStartsBeforeItsFileIsClosed) {
  ml2rec::ManualClock clock;
  fake_video::Options options;
  options.cameraCloseNs = 1000000000;
  fake_video::Install fakes(options);
  create(1);
  start();
  clock.advanceMs(300);
  const std::string path = path_ + ".second";
  ml2rec_session* second = nullptr;
  ASSERT_EQ(ml2rec_session_create(&second), ML2REC_OK);
  ASSERT_EQ(test_config::Config().apply(second), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(second, path.c_str()), ML2REC_ERR_STATE);
  EXPECT_NE(std::string(ml2rec_last_error()).find("another recording"), std::string::npos);
  EXPECT_NE(std::remove(path.c_str()), 0) << "it made a file";

  std::atomic<bool> stopping{false}, done{false};
  std::thread stopper([&] {
    stopping = true;
    ml2rec_session_stop(s_);
    done = true;
  });
  while (!stopping) std::this_thread::yield();
  int refused = 0;
  for (int ms = 0; !done; ++ms, clock.advanceMs(1)) {
    // The camera takes 1000 ms to close.
    if (ms < 900 && ml2rec_session_start(second, path.c_str()) == ML2REC_ERR_STATE) ++refused;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  EXPECT_GT(refused, 100);
  EXPECT_NE(std::remove(path.c_str()), 0) << "it started before the other one's file was closed";
  // It was refused, not used up.
  EXPECT_EQ(ml2rec_session_start(second, path.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stop(second), ML2REC_OK);
  ml2rec_session_destroy(second);
  std::remove(path.c_str());
}

#ifndef NDEBUG
TEST_F(VideoPipeline, DestroyDuringAnotherCallAbortsInDebugBuilds) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  fake_video::Options options;
  options.cameraCloseNs = 2000000000;
  fake_video::Install fakes(options);
  create(1);
  EXPECT_DEATH(
      {
        ml2rec_session_start(s_, path_.c_str());
        std::thread stopper([&] { ml2rec_session_stop(s_); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ml2rec_session_destroy(s_);
        stopper.join();
      },
      "another call on the session is running");
}
#endif

TEST_F(VideoPipeline, DestroyStopsARunningSession) {
  fake_video::Install fakes;
  create(1);
  start();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  destroy();
  EXPECT_GE(times("rgb_cv").size(), 1u);
  EXPECT_FALSE(times("stats").empty());
}

// The encoder cannot reuse an output buffer until it is released.
TEST_F(VideoPipeline, ADrainThatThrowsReleasesTheOutputItHolds) {
  fake_video::Options options;
  options.resultsStopAfterNs = 100000000;  // a frame without metadata asks for a keyframe
  options.syncRequestThrows = true;
  fake_video::Install fakes(options);
  create(1);
  start();
  for (int i = 0; i < 3000 && stats(0).state != ML2REC_STREAM_FAILED; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(stats(0).state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(fake_video::heldOutputs(), 0);
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
}

TEST_F(VideoPipeline, AnEncoderThatNeverEndsIsGivenUp) {
  fake_video::Options options;
  options.encoderNeverEnds = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(500);
  const int ms = stopWhileTimeGoesOn(clock);
  EXPECT_GE(ms, 1900);
  EXPECT_LE(ms, 2300);  // the file closes in real time, while simulated time goes on
  const ml2rec_stream_stats video = stats(0);
  EXPECT_EQ(video.state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(video.frames_in, video.frames_written + video.frames_dropped);
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"video_not_drained", "{\"stream\": \"rgb_cv\"}"}}));

  // The last stats record is there, and says the stop was clean: the rest of the file is whole.
  struct CleanStops : vrs::RecordFormatStreamPlayer {
    int records = 0, clean = 0;
    bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
      if (r.recordType != vrs::Record::Type::DATA) return true;
      ++records;
      clean += dl.findDataPieceValue<vrs::Bool>("clean_stop")->get() ? 1 : 0;
      return true;
    }
  } stops;
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path_), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == "stats") reader.setStreamPlayer(id, &stops);
  }
  reader.readAllRecords();
  EXPECT_EQ(stops.records, static_cast<int>(times("stats").size()));
  EXPECT_GE(stops.records, 1);
  EXPECT_EQ(stops.clean, 1);
}

TEST_F(VideoPipeline, AnEncoderThatFailsAtTheStopIsNotDrained) {
  fake_video::Options options;
  options.encoderFailsAtEnd = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(500);
  stopWhileTimeGoesOn(clock);
  const ml2rec_stream_stats video = stats(0);
  EXPECT_EQ(video.state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(video.frames_in, video.frames_written + video.frames_dropped);
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"video_not_drained", "{\"stream\": \"rgb_cv\"}"}}));
}

// A slow start (>= 1 s) must not mark stats or time-pair streams as first_sample_late on the first
// housekeeping tick (StatsStream writes on the regular tick, after firstSampleLate runs).
TEST_F(VideoPipeline, ASlowStartDoesNotMarkStatsOrTimePairsLate) {
  ml2rec::ManualClock clock;
  fake_video::Options options;
  options.onEncoderStart = [&] { clock.advanceMs(1500); };
  fake_video::Install fakes(options);
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(1500);
  EXPECT_EQ(stats("stats").state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_EQ(stats("time_BOOTTIME").state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  stopWhileTimeGoesOn(clock);
  destroy();
  EXPECT_TRUE(events(4).empty());
}

TEST_F(VideoPipeline, PreloadsMlPerceptionBeforeStartingVideoStreams) {
  ml2rec::ManualClock clock;
  int preloadsAtEncoderStart = -1;
  fake_video::Options options;
  options.onEncoderStart = [&] { preloadsAtEncoderStart = fake_video::mlPerceptionPreloads(); };
  fake_video::Install fakes(options);
  create(1);
  start();
  EXPECT_GE(preloadsAtEncoderStart, 1);
  stopWhileTimeGoesOn(clock);
  destroy();
}

TEST_F(VideoPipeline, CameraDisconnectedEmitsEvictedEvent) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 300000000;
  options.cameraDisconnected = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  withEvents_ = true;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(600);
  ASSERT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
  destroy();
  EXPECT_EQ(events(4), (std::vector<std::pair<std::string, std::string>>{
                           {"camera_evicted", "{\"stream\": \"rgb_cv\"}"}}));
}

TEST_F(VideoPipeline, EvictionRacingStopNeverViolatesEndInput) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 150000000;
  options.cameraDisconnected = true;
  options.callsAfterFailing = true;
  options.cameraCloseNs = 200000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(160);
  stopWhileTimeGoesOn(clock);
  finishClosing(clock);
  destroy();
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST_F(VideoPipeline, SerialCloseLockTimesOutWithoutStarvingSecondCamera) {
  struct RestoreBounds {
    ~RestoreBounds() { ml2rec::setCameraCloseBoundsForTest(-1, -1); }
  } restore;
  ml2rec::setCameraCloseBoundsForTest(400000000LL, -1);  // 400 ms serial lock bound

  fake_video::Options options;
  options.cameraCloseNs = 2500000000LL;  // 2.5 s close exceeds 400 ms serial bound
  options.framesAfterEndDropped = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(2);
  start();
  clock.waitForSleepers(kHousekeeping + 2 * kPerVideo);
  clock.advanceMs(200);
  // Stop after sleep starts both closes in the background immediately.
  std::atomic<bool> done{false};
  std::thread stopper([&] {
    EXPECT_EQ(ml2rec_session_stop_after_sleep(s_), ML2REC_OK);
    done = true;
  });
  while (!done) {
    clock.advanceMs(1);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  destroy();
  finishClosing(clock);

  const std::vector<std::string> ev = fake_video::events();
  const auto pos = [&](const std::string& what) {
    return std::find(ev.begin(), ev.end(), what) - ev.begin();
  };
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_cv camera closed"), 1);
  ASSERT_EQ(std::count(ev.begin(), ev.end(), "rgb_mr camera closed"), 1);
  // Second camera begins closing before the first finishes because the 400 ms serial bound fired.
  const bool overlapped =
      pos("rgb_mr camera closing") < pos("rgb_cv camera closed") &&
      pos("rgb_cv camera closing") < pos("rgb_mr camera closed");
  EXPECT_TRUE(overlapped);
}

TEST_F(VideoPipeline, WaitForClosingCamerasTimesOutLoudly) {
  struct RestoreBounds {
    ~RestoreBounds() { ml2rec::setCameraCloseBoundsForTest(-1, -1); }
  } restore;
  ml2rec::setCameraCloseBoundsForTest(-1, 500000000LL);  // 500 ms open wait bound

  fake_video::Options options;
  options.cameraCloseNs = 5000000000LL;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create(1);
  start();
  clock.waitForSleepers(kHousekeeping + kPerVideo);
  clock.advanceMs(200);
  stopWhileTimeGoesOn(clock);
  destroy();

  // Previous camera is still closing for ~3 s more; second session must fail loudly after 500 ms.
  create(1);
  start();
  for (int i = 0; i < 80 && stats(0).state != ML2REC_STREAM_FAILED; ++i) {
    clock.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  EXPECT_EQ(stats(0).state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  stopWhileTimeGoesOn(clock);
  destroy();
  finishClosing(clock);
}

TEST_F(VideoPipeline, ReaderReleaseRunsOutsideSerialCloseLock) {
  ml2rec::ManualClock clock;
  std::atomic<bool> releaseStarted{false};
  std::atomic<bool> secondHardwareStarted{false};
  ml2rec::StopEvent allowReleaseDone;

  // First close holds serial lock only for hardware, then blocks in afterUnlock (reader release).
  ml2rec::ClosingCamera first(
      [] {}, /*serialize=*/true,
      [&] {
        releaseStarted = true;
        allowReleaseDone.waitForNs(5000000000LL);
      },
      "rgb_cv");
  for (int i = 0; i < 2000 && !releaseStarted; ++i) {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  ASSERT_TRUE(releaseStarted.load());

  // Second close must acquire serial lock and run hardware close immediately despite first's reader release.
  ml2rec::ClosingCamera second([&] { secondHardwareStarted = true; }, /*serialize=*/true, {},
                               "rgb_mr");
  for (int i = 0; i < 2000 && !secondHardwareStarted; ++i) {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  EXPECT_TRUE(secondHardwareStarted.load());
  allowReleaseDone.set();
  finishClosing(clock);
}

class HubAttach : public VideoPipeline {
 protected:
  using Hub = ml2rec::CameraHub;
  using Events = std::vector<std::pair<std::string, std::string>>;

  static std::shared_ptr<Hub> startHub(float fps = 30, uint32_t interval = 1,
                                       uint32_t liveWidth = 0) {
    ml2rec::VideoConfig cfg;
    cfg.width = cfg.height = 64;
    cfg.fps = fps;
    cfg.liveFrameIntervalFrames = interval;
    cfg.liveWidth = liveWidth;
    auto hub = std::make_shared<Hub>(cfg);
    EXPECT_EQ(hub->start(), ML2REC_OK);
    return hub;
  }

  template <typename F>
  static bool waitFor(F ready) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!ready()) {
      if (std::chrono::steady_clock::now() >= end) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  void configure(const test_config::Config& config) {
    path_ = ::testing::TempDir() + "ml2rec_hub" + std::to_string(getpid()) + ".vrs";
    std::remove(path_.c_str());
    ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
    ASSERT_EQ(config.apply(s_), ML2REC_OK);
  }

  void record(float fps = 30) {
    configure(test_config::Config().stream("events").video("rgb_cv", "camera2", 64, 64, fps));
    start();
  }

  ml2rec_stream_stats stopRecording() {
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    const auto cv = stats("rgb_cv");
    EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
    EXPECT_LE(cv.frames_input_busy, cv.frames_dropped);
    destroy();
    return cv;
  }

  struct Frames : vrs::RecordFormatStreamPlayer {
    std::string source;
    std::vector<int64_t> captures;
    std::vector<uint32_t> keyIndices;
    size_t poses = 0;
    bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
      if (r.recordType == vrs::Record::Type::CONFIGURATION) {
        source = dl.findDataPieceString("capture_source")->get();
      } else if (r.recordType == vrs::Record::Type::DATA) {
        const auto raw = dl.findDataPieceValue<int64_t>("raw_capture_timestamp_ns")->get();
        const auto capture = dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get();
        EXPECT_EQ(dl.findDataPieceValue<int64_t>("encoder_pts_us")->get(), raw / 1000);
        EXPECT_EQ(capture, raw - 20000000);
        if (!captures.empty()) EXPECT_GT(capture, captures.back());
        captures.push_back(capture);
        keyIndices.push_back(dl.findDataPieceValue<uint32_t>("image_key_frame_index")->get());
        if (dl.findDataPieceValue<vrs::Bool>("pose_valid")->get()) ++poses;
      }
      return true;
    }
  };

  void replay(Frames& frames) {
    vrs::RecordFileReader reader;
    ASSERT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") != "rgb_cv") continue;
      EXPECT_EQ(reader.getTag(id, "capture_source"), "camera2_hub");
      EXPECT_EQ(reader.getTag(id, "source_clock"), "MLTIME");
      reader.setStreamPlayer(id, &frames);
    }
    ASSERT_EQ(reader.readAllRecords(), 0);
    EXPECT_EQ(frames.source, "camera2_hub");
  }
};

TEST_F(HubAttach, SkewAtBothBoundariesNeverCountsMetadataAsFrames) {
  for (int lag : {0, 1, 3, -2}) {
    SCOPED_TRACE(lag);
    std::atomic<int64_t> image{0}, result{0}, resultAtEnd{0};
    fake_video::Options options;
    options.fanoutResultLagFrames = lag;
    options.onFill = [&](int64_t raw, const auto&, bool) { image = raw; };
    options.deliverResult = [&](ml2rec::CameraListener& camera, int64_t pts,
                                const ml2rec::FrameMeta& meta) {
      result = meta.rawTimeNs;
      camera.onCaptureResult(pts, meta);
    };
    options.onEncoderEnd = [&] { resultAtEnd = result.load(); };
    fake_video::Install fakes(options);
    const auto hub = startHub(60);
    ASSERT_TRUE(waitFor([&] { return fake_video::fanoutImages() >= 4; }));
    const int64_t startNs = ml2rec::monotonicNs();
    record(60);
    ASSERT_TRUE(hub->recordingAttached());
    uint64_t previous = 0;
    ASSERT_TRUE(waitFor([&] {
      const auto cv = stats("rgb_cv");
      EXPECT_GE(cv.frames_in, previous);
      previous = cv.frames_in;
      return previous >= 6;
    }));
    const auto final = stopRecording();
    EXPECT_FALSE(hub->recordingAttached());
    EXPECT_GE(final.frames_in, previous);
    EXPECT_EQ(final.frames_in, static_cast<uint64_t>(fake_video::fillCalls()));
    EXPECT_EQ(final.frames_dropped, 0u);
    if (lag > 0) EXPECT_LT(resultAtEnd.load(), image.load());
    if (lag < 0) EXPECT_GT(resultAtEnd.load(), image.load());
    Frames frames;
    replay(frames);
    ASSERT_EQ(frames.captures.size(), final.frames_written);
    ASSERT_FALSE(frames.captures.empty());
    EXPECT_GE(frames.captures.front(), startNs);
    EXPECT_EQ(frames.captures.back(), image - 20000000);
    EXPECT_EQ(hub->stop(), ML2REC_OK);
  }
}

TEST_F(HubAttach, InstantStopAndExposureBeforeStartAtSixtyFps) {
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  const auto hub = startHub(60);
  clock.waitForSleepers(1);
  record(60);
  EXPECT_EQ(stopRecording().frames_in, 0u);
  const int64_t t0 = ml2rec::monotonicNs();
  record(60);
  constexpr int64_t period = 16666666;
  clock.advanceNs(2 * period);  // first exposure precedes t0, second anchors
  EXPECT_EQ(stats("rgb_cv").frames_in, 0u);
  clock.advanceNs(4 * period);
  const auto cv = stopRecording();
  EXPECT_EQ(cv.frames_written, 4u);
  EXPECT_EQ(cv.frames_dropped, 0u);
  Frames frames;
  replay(frames);
  ASSERT_EQ(frames.captures.size(), 4u);
  EXPECT_EQ(frames.captures.front(), t0 + 3 * period - 20000000);
}

TEST_F(HubAttach, LastBusyQueueFailureAndSilentLossCountExactlyOnce) {
  for (int fault : {0, 1, 2}) {
    SCOPED_TRACE(fault);
    fake_video::Options options;
    if (fault == 0) options.busyFillOnFrames = {4};
    if (fault == 1) options.failQueueOnFrame = 4;
    if (fault == 2) options.silentDropOnFrame = 4;
    ml2rec::Nv12Resampler reference(64, 64, 32, 32);
    std::vector<uint8_t> pixels(32 * 32 * 3 / 2);
    options.deliverFanout = [&](ml2rec::FrameReaderListener& reader, const ml2rec_image_frame& f) {
      reference.resizeToNv12(f, pixels.data());
      reader.onImage(f);
    };
    fake_video::Install fakes(options);
    ml2rec::ManualClock clock;
    const auto hub = startHub(30, 1, 32);
    clock.waitForSleepers(1);
    record();
    for (uint64_t i = 0; i < 6; ++i) {
      clock.advanceNs(33333333);
      EXPECT_EQ(stats("rgb_cv").frames_in, i);
    }
    const auto cv = stopRecording();
    EXPECT_EQ(cv.frames_written, 4u);
    EXPECT_EQ(cv.frames_dropped, 1u);
    EXPECT_EQ(cv.frames_input_busy, fault == 0 ? 1u : 0u);
    if (fault == 1) EXPECT_EQ(cv.state, ML2REC_STREAM_FAILED);
    ml2rec_live_frame frame{};
    ASSERT_TRUE(waitFor([&] {
      if (hub->acquireFrame(&frame) != ML2REC_OK) return false;
      if (frame.frame_number == 5) return true;
      hub->releaseFrame(frame.lease);
      return false;
    }));
    EXPECT_EQ(std::memcmp(frame.data, pixels.data(), pixels.size()), 0);
    EXPECT_EQ(hub->releaseFrame(frame.lease), ML2REC_OK);
  }
}

TEST_F(HubAttach, InvalidImagesCountOnlyBeyondTheRecordingAnchor) {
  for (int invalid : {0, 2}) {
    SCOPED_TRACE(invalid);
    fake_video::Options options;
    options.invalidFanoutFrameOn = invalid;
    std::atomic<size_t> allocations{0};
    options.deliverFanout = [&](ml2rec::FrameReaderListener& reader, const ml2rec_image_frame& f) {
      ml2rec::test::ScopedNoAlloc guard;
      reader.onImage(f);
      allocations += guard.allocations();
    };
    fake_video::Install fakes(options);
    ml2rec::ManualClock clock;
    const auto hub = startHub();
    clock.waitForSleepers(1);
    record();
    clock.advanceMs(150);
    const auto cv = stopRecording();
    EXPECT_EQ(cv.frames_in, 3u);
    EXPECT_EQ(cv.frames_dropped, invalid == 0 ? 0u : 1u);
    EXPECT_EQ(cv.frames_input_busy, 0u);
    EXPECT_EQ(cv.frames_written, static_cast<uint64_t>(fake_video::fillCalls()));
    ml2rec_live_frame_stats live{};
    ASSERT_EQ(hub->stats(&live), ML2REC_OK);
    EXPECT_EQ(live.frames_invalid, 1u);
    EXPECT_EQ(allocations, 0u);
  }
}

TEST_F(HubAttach, MissingTimestampCountsOnlyAfterTheRecordingAnchor) {
  fake_video::Options options;
  options.readerImagesFirst = true;
  options.deliverFanout = [](ml2rec::FrameReaderListener& reader, ml2rec_image_frame image) {
    const int n = fake_video::fanoutImages();
    if (n == 1 || n == 3) {
      image.raw_capture_time_ns = 0;
      image.plane_data_length[1] = 1;
    }
    reader.onImage(image);
  };
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  const auto hub = startHub();
  clock.waitForSleepers(1);
  record();
  clock.advanceMs(150);
  testing::internal::CaptureStdout();
  const auto cv = stopRecording();
  const auto log = testing::internal::GetCapturedStdout();
  EXPECT_NE(log.find("invalid_images=1\n"), std::string::npos) << log;
  EXPECT_EQ(cv.frames_in, 3u);
  EXPECT_EQ(cv.frames_dropped, 1u);
  EXPECT_EQ(cv.frames_written, 2u);
  ml2rec_live_frame_stats live{};
  ASSERT_EQ(hub->stats(&live), ML2REC_OK);
  EXPECT_EQ(live.frames_invalid, 2u);
}

TEST_F(HubAttach, AttachedCallbacksCountExplicitLossesWithoutAllocating) {
  std::atomic<size_t> allocations{0};
  fake_video::Options options;
  options.busyFillOnFrames = {1};
  options.deliverFanout = [&](ml2rec::FrameReaderListener& reader, const ml2rec_image_frame& f) {
    ml2rec::test::ScopedNoAlloc guard;
    reader.onImage(f);
    allocations += guard.allocations();
  };
  options.deliverResult = [&](ml2rec::CameraListener& camera, int64_t pts,
                              const ml2rec::FrameMeta& meta) {
    ml2rec::test::ScopedNoAlloc guard;
    if (meta.frameNumber == 0 || meta.frameNumber == 2) camera.onCaptureLost();
    camera.onCaptureResult(pts, meta);
    allocations += guard.allocations();
  };
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  const auto hub = startHub(30, 1, 32);
  clock.waitForSleepers(1);
  record();
  clock.advanceMs(150);
  const auto cv = stopRecording();
  EXPECT_EQ(cv.frames_in, 4u);
  EXPECT_EQ(cv.frames_written, 2u);
  EXPECT_EQ(cv.frames_input_busy, 1u);
  EXPECT_EQ(cv.frames_dropped, 2u);
  EXPECT_EQ(allocations, 0u);
}

TEST_F(HubAttach, FailedPoseWorkerFailsRecordingWithoutAnEviction) {
  fake_video::Options options;
  options.poseLookupThrows = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  const auto hub = startHub();
  clock.waitForSleepers(1);
  record();
  clock.advanceMs(35);
  ASSERT_TRUE(waitFor([&] { return hub->state() == Hub::State::kFailed; }));
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(stopRecording().state, ML2REC_STREAM_FAILED);
  EXPECT_TRUE(events(4).empty());
}

TEST_F(HubAttach, HeldLiveSlotsAndIntervalDoNotThrottleRepeatedRecordings) {
  fake_xr::install();
  fake_video::Install fakes;
  ml2rec::ManualClock clock;
  auto hub = startHub(30, 2);
  clock.waitForSleepers(1);
  std::array<ml2rec_live_frame, 4> leases{};
  for (size_t i = 0; i < leases.size(); ++i) {
    clock.advanceNs(2 * 33333333);
    ASSERT_TRUE(waitFor([&] {
      auto& frame = leases[i];
      if (hub->acquireFrame(&frame) != ML2REC_OK) return false;
      if (frame.frame_number == i * 2) return true;
      hub->releaseFrame(frame.lease);
      return false;
    }));
  }
  for (int i = 0; i < 3; ++i) {
    record();
    clock.advanceNs(31 * 33333333LL);
    const auto cv = stopRecording();
    EXPECT_EQ(cv.frames_written, 30u);
    EXPECT_EQ(cv.frames_dropped, 0u);
    EXPECT_EQ(cv.frames_without_poses, 0u);
    Frames frames;
    replay(frames);
    EXPECT_EQ(frames.poses, 30u);
  }
  ml2rec_live_frame_stats live{};
  EXPECT_EQ(hub->stats(&live), ML2REC_OK);
  EXPECT_EQ(live.frames_published, 4u);
  EXPECT_GT(live.frames_skipped, 0u);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  const std::weak_ptr<Hub> weak = hub;
  auto leaseOwner = std::move(hub);
  for (const auto& f : leases) {
    EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
    EXPECT_EQ(leaseOwner->releaseFrame(f.lease), ML2REC_OK);
  }
  leaseOwner.reset();
  EXPECT_TRUE(weak.expired());
}

TEST_F(HubAttach, IncompatibleConfigLeavesSessionRetryableAndNoFile) {
  fake_video::Install fakes;
  for (const auto& config : {
           test_config::Config().video("rgb_cv", "camera2", 32, 64),
           test_config::Config().video("rgb_cv", "camera2", 64, 32),
           test_config::Config().video("rgb_cv", "camera2", 64, 64, 60),
           test_config::Config().video("rgb_cv", "camera2", 64, 64, 30, "0", 1),
           test_config::Config().video("rgb_mr", "camera2", 64, 64, 60),
           test_config::Config().video("rgb_cv", "camera2").video("rgb_mr", "camera2", 64, 64, 60),
       }) {
    SCOPED_TRACE(config.json());
    const auto hub = startHub();
    configure(config);
    EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_INVALID_ARG);
    EXPECT_NE(std::string(ml2rec_last_error()).find("live camera"), std::string::npos);
    EXPECT_NE(access(path_.c_str(), F_OK), 0);
    EXPECT_FALSE(hub->recordingAttached());
    {
      std::lock_guard<std::mutex> lock(ml2rec::gCvMutex);
      EXPECT_EQ(ml2rec::gActiveCvHub.lock(), hub);
      EXPECT_EQ(ml2rec::gActiveMrFps, 0);
    }
    ASSERT_EQ(hub->stop(), ML2REC_OK);
    start();
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    destroy();
  }
}

TEST_F(HubAttach, DeadWorkerLeavesSessionRetryableWithoutCreatingFile) {
  fake_video::Options options;
  options.poseLookupThrows = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  const auto hub = startHub();
  clock.waitForSleepers(1);
  clock.advanceMs(40);
  ASSERT_TRUE(waitFor([&] { return hub->workerFailed(); }));
  configure(test_config::Config().video("rgb_cv", "camera2"));
  EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_STATE);
  EXPECT_NE(access(path_.c_str(), F_OK), 0);
  EXPECT_FALSE(hub->recordingAttached());
  ASSERT_EQ(hub->stop(), ML2REC_OK);
  start();
  stopRecording();
}

TEST_F(HubAttach, TransientCameraFailureRemainsAttachable) {
  fake_video::Options options;
  options.cameraOpenFailsOnAttempt = 1;
  fake_video::Install fakes(options);
  const auto hub = startHub();
  ASSERT_TRUE(waitFor([&] { return hub->state() == Hub::State::kFailed; }));
  EXPECT_FALSE(hub->workerFailed());
  record();
  ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written > 0; }));
  EXPECT_EQ(stopRecording().state, ML2REC_STREAM_IDLE);
}

TEST_F(HubAttach, BusyOwnerRejectsBeforeStreamsStartAndRetrySucceeds) {
  fake_video::Install fakes;
  configure(test_config::Config().video("rgb_cv", "camera2"));
  for (const auto owner : {ml2rec::CvOwner::kSession, ml2rec::CvOwner::kHub}) {
    {
      std::lock_guard<std::mutex> lock(ml2rec::gCvMutex);
      ml2rec::gCvOwner = owner;
    }
    EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_STATE);
    EXPECT_NE(access(path_.c_str(), F_OK), 0);
    std::lock_guard<std::mutex> lock(ml2rec::gCvMutex);
    EXPECT_EQ(ml2rec::gCvOwner, owner);
    ml2rec::gCvOwner = ml2rec::CvOwner::kNone;
  }
  start();
  EXPECT_THROW(startHub(), ml2rec::InvalidStateError);
  stopRecording();
  EXPECT_EQ(startHub()->stop(), ML2REC_OK);
}

TEST_F(HubAttach, StopDuringEncoderStartRejectsAttachWithoutCreatingFile) {
  std::shared_ptr<Hub> hub;
  fake_video::Options options;
  options.onEncoderStart = [&] {
    std::thread stop([&] {
      ml2rec::nameThread("test-hub-stop");
      EXPECT_EQ(hub->stop(), ML2REC_OK);
    });
    stop.join();
  };
  fake_video::Install fakes(options);
  hub = startHub();
  configure(test_config::Config().video("rgb_cv", "camera2").video("rgb_mr", "camera2"));
  EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_STATE);
  EXPECT_NE(std::string(ml2rec_last_error()).find("live camera"), std::string::npos);
  EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_STATE);
  EXPECT_NE(access(path_.c_str(), F_OK), 0);
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_ERR_STATE);
  destroy();
  std::lock_guard<std::mutex> lock(ml2rec::gCvMutex);
  EXPECT_EQ(ml2rec::gCvOwner, ml2rec::CvOwner::kNone);
  EXPECT_EQ(ml2rec::gActiveMrFps, 0);
}

TEST_F(HubAttach, MrOnlyChecksRoundedRateAndCallerSourcesLeaveHubAlone) {
  fake_video::Install fakes;
  configure(test_config::Config().video("rgb_mr", "camera2", 64, 64, 29.97));
  start();
  EXPECT_THROW(startHub(60), std::invalid_argument);
  const auto hub = startHub();
  EXPECT_FALSE(hub->recordingAttached());
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  destroy();
  for (const auto& config : {
           test_config::Config(),
           test_config::Config().video("rgb_mr", "camera2"),
           test_config::Config().video("rgb_cv", "buffer", 64, 32, 60),
           test_config::Config().video("rgb_cv", "encoded").video("rgb_mr", "buffer", 64, 64, 60),
       }) {
    configure(config);
    start();
    EXPECT_FALSE(hub->recordingAttached());
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    destroy();
    std::lock_guard<std::mutex> lock(ml2rec::gCvMutex);
    EXPECT_EQ(ml2rec::gActiveCvHub.lock(), hub);
    EXPECT_EQ(ml2rec::gActiveMrFps, 0);
  }
}

TEST_F(HubAttach, HubStopFailsOnlyCvAndRecordsOneEvent) {
  fake_video::Install fakes;
  const auto hub = startHub();
  configure(test_config::Config()
                .stream("events")
                .video("rgb_cv", "camera2", 64, 64, 29.97)
                .video("rgb_mr", "camera2"));
  start();
  ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written > 0; }));
  ASSERT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_FAILED);
  const auto before = stats("rgb_mr").frames_written;
  ASSERT_TRUE(waitFor([&] { return stats("rgb_mr").frames_written > before; }));
  EXPECT_THROW(startHub(60), std::invalid_argument);
  const auto cv = stopRecording();
  EXPECT_EQ(cv.state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(events(4), (Events{{"camera_hub_stopped", R"({"stream": "rgb_cv"})"}}));
}

TEST_F(HubAttach, HubStopAfterImageDetachDoesNotFailEndingStream) {
  for (bool lag : {false, true}) {
    SCOPED_TRACE(lag);
    std::shared_ptr<Hub> hub;
    fake_video::Options options;
    if (lag) options.fanoutResultLagFrames = 2;
    options.onEncoderEnd = [&] {
      EXPECT_TRUE(hub->recordingAttached());
      EXPECT_EQ(hub->stop(), ML2REC_OK);
    };
    fake_video::Install fakes(options);
    hub = startHub();
    record();
    ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written >= 2; }));
    const auto cv = stopRecording();
    EXPECT_EQ(cv.state, ML2REC_STREAM_IDLE);
    EXPECT_EQ(cv.frames_in, static_cast<uint64_t>(fake_video::fillCalls()));
    // Closing the result gate can leave trailing images without metadata.
    if (lag) EXPECT_GT(cv.frames_dropped, 0u);
    EXPECT_TRUE(events(4).empty());
    hub.reset();
  }
}

TEST_F(HubAttach, FailedDrainLeavesLiveRunningAndFlushesLaterHubStop) {
  for (bool throws : {false, true}) {
    fake_video::Options options;
    options.encoderFails = !throws;
    options.dequeueThrows = throws;
    fake_video::Install fakes(options);
    const auto hub = startHub(30, 1, 32);
    record();
    ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").state == ML2REC_STREAM_FAILED; }));
    const uint64_t before = stats("rgb_cv").frames_in;
    ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_in > before + 2; }));
    ml2rec_live_frame frame{};
    ASSERT_TRUE(waitFor([&] { return hub->acquireFrame(&frame) == ML2REC_OK; }));
    EXPECT_EQ(hub->state(), Hub::State::kRunning);
    EXPECT_EQ(frame.width, 32u);
    EXPECT_EQ(hub->releaseFrame(frame.lease), ML2REC_OK);
    EXPECT_EQ(hub->stop(), ML2REC_OK);
    const auto cv = stopRecording();
    EXPECT_EQ(cv.frames_dropped, cv.frames_in);
    EXPECT_EQ(events(4), (Events{{"camera_hub_stopped", R"({"stream": "rgb_cv"})"}}));
  }
}

TEST_F(HubAttach, LiveResumeRevivesEvictedStreamOnceAtKeyframe) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 160000000;
  options.failingCameras = 1;
  options.cameraDisconnected = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  const auto hub = startHub();
  clock.waitForSleepers(1);
  record();
  clock.advanceMs(100);
  ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written > 0; }));
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  ASSERT_EQ(hub->pause(), ML2REC_OK);
  clock.advanceMs(70);
  ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").state == ML2REC_STREAM_FAILED; }));
  const int64_t resumedAt = ml2rec::monotonicNs();
  int64_t asleep = -1;
  ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
  EXPECT_EQ(asleep, 0);
  ASSERT_TRUE(waitFor([&] {
    clock.advanceMs(20);
    return stats("rgb_cv").state == ML2REC_STREAM_RUNNING;
  }));
  EXPECT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  EXPECT_EQ(asleep, 0);
  stopRecording();
  EXPECT_EQ(events(4), (Events{{"camera_evicted", R"({"stream": "rgb_cv"})"},
                               {"camera_reopened", R"({"stream": "rgb_cv"})"}}));
  Frames frames;
  replay(frames);
  const auto after = std::upper_bound(frames.captures.begin(), frames.captures.end(), resumedAt);
  ASSERT_NE(after, frames.captures.end());
  EXPECT_EQ(frames.keyIndices[after - frames.captures.begin()], 0u);
}

TEST_F(HubAttach, PausedStandbyAttachesAndClosesOnlyAfterDrain) {
  fake_video::Install fakes;
  const auto hub = startHub();
  ASSERT_EQ(hub->pause(), ML2REC_OK);
  ASSERT_TRUE(waitFor([&] { return hub->state() == Hub::State::kPaused; }));
  record();
  ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written > 0; }));
  stopRecording();
  EXPECT_TRUE(waitFor([&] { return hub->state() == Hub::State::kPaused; }));
  EXPECT_TRUE(events(4).empty());
}

TEST_F(HubAttach, BothSleepResumeOrdersCloseOldFileWithoutCameraEvents) {
  for (bool hubFirst : {false, true}) {
    fake_video::Install fakes;
    ml2rec::ManualClock clock;
    const auto hub = startHub();
    clock.waitForSleepers(1);
    record();
    clock.advanceMs(150);
    ASSERT_TRUE(waitFor([&] { return stats("rgb_cv").frames_written > 0; }));
    ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
    ASSERT_EQ(hub->pause(), ML2REC_OK);
    clock.suspendNs(500000000);
    int64_t liveSleep = 0, recordingSleep = 0;
    if (hubFirst) ASSERT_EQ(hub->resume(&liveSleep), ML2REC_OK);
    ASSERT_EQ(ml2rec_session_resume(s_, &recordingSleep), ML2REC_OK);
    if (!hubFirst) ASSERT_EQ(hub->resume(&liveSleep), ML2REC_OK);
    EXPECT_EQ(liveSleep, 500000000);
    EXPECT_EQ(recordingSleep, liveSleep);
    ASSERT_TRUE(waitFor([&] {
      clock.advanceMs(10);
      const auto all = fake_video::events();
      return std::count(all.begin(), all.end(), "rgb_cv fanout opened") == 2 &&
             hub->state() == Hub::State::kRunning;
    }));
    EXPECT_EQ(ml2rec_session_stop_after_sleep(s_), ML2REC_OK);
    destroy();
    EXPECT_TRUE(events(4).empty());
    EXPECT_EQ(hub->stop(), ML2REC_OK);
  }
}

}  // namespace
