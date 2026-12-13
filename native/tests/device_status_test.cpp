#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

#include "fake_device_status.h"
#include "fake_video.h"
#include "xr_recording.h"

namespace {

// The recorder's events, but for the sources' states, which source_state_test tells.
struct RecorderEvents : vrs::RecordFormatStreamPlayer {
  std::vector<std::pair<std::string, std::string>> all;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::DATA &&
        dl.findDataPieceValue<uint8_t>("kind")->get() == 4 &&
        dl.findDataPieceString("name")->get().rfind("source_", 0) != 0) {
      all.emplace_back(dl.findDataPieceString("name")->get(),
                       dl.findDataPieceString("payload_json")->get());
    }
    return true;
  }
};

struct Rows : vrs::RecordFormatStreamPlayer {
  std::vector<int64_t> times, free;
  std::vector<float> percent;
  std::vector<int32_t> dimmer;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::DATA) {
      times.push_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get());
      free.push_back(dl.findDataPieceValue<int64_t>("free_storage_bytes")->get());
      percent.push_back(dl.findDataPieceValue<float>("battery_percent")->get());
      dimmer.push_back(dl.findDataPieceValue<int32_t>("dimmer_level")->get());
    }
    return true;
  }
};

struct EndReasons : vrs::RecordFormatStreamPlayer {
  std::vector<int> all;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::DATA) {
      all.push_back(dl.findDataPieceValue<uint8_t>("end_reason")->get());
    }
    return true;
  }
};

class DeviceStatusTest : public XrRecording {};

TEST_F(DeviceStatusTest, IsReadAtTheStartAndEveryFiveSeconds) {
  create(test_config::Config().stream("device_status"));
  fake_device_status::reads = 0;
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);
  const int64_t t0 = ml2rec_clock_monotonic_ns();
  EXPECT_EQ(stats("device_status").state, ML2REC_STREAM_RUNNING);  // its first read counts
  clock_.advanceMs(17500);
  EXPECT_EQ(stats("device_status").state, ML2REC_STREAM_RUNNING);
  stop();
  const Rows rows = read<Rows>("device_status");
  ASSERT_EQ(rows.times.size(), 4u);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_NEAR(static_cast<double>(rows.times[i] - t0) * 1e-9, 5.0 * static_cast<double>(i), 0.01);
    EXPECT_EQ(rows.percent[i], 90.0f - static_cast<float>(i));
    EXPECT_EQ(rows.dimmer[i], -1);
    EXPECT_GT(rows.free[i], 0);
  }
  EXPECT_EQ(fake_device_status::reads, 4);
}

TEST_F(DeviceStatusTest, StopSkipsDeviceStatusReadEvenWhenIntervalLinesUp) {
  create(test_config::Config().stream("device_status"));
  fake_device_status::reads = 0;
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);
  // kStart was tick 0 (read #1); advance 4 regular ticks (ticks 1..4) so kEnd would be tick 5.
  clock_.advanceMs(4000);
  EXPECT_EQ(fake_device_status::reads, 1);
  stop();
  EXPECT_EQ(fake_device_status::reads, 1);
}

TEST_F(DeviceStatusTest, TheLastReadCanBeAskedForWhileRecording) {
  create(test_config::Config().stream("device_status"));
  fake_device_status::reads = 0;
  ml2rec_device_status status{};
  EXPECT_EQ(ml2rec_session_get_device_status(s_, &status), ML2REC_ERR_STATE);
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);
  ASSERT_EQ(ml2rec_session_get_device_status(s_, &status), ML2REC_OK);
  EXPECT_EQ(status.battery_percent, 90.0f);
  EXPECT_EQ(status.battery_temperature_deg_c, 30.5f);
  EXPECT_EQ(status.plugged, 2);
  EXPECT_EQ(status.thermal_status, 1);
  EXPECT_GT(status.free_storage_bytes, 0);
  const int64_t first = status.t_ns;
  clock_.advanceMs(5000);
  ASSERT_EQ(ml2rec_session_get_device_status(s_, &status), ML2REC_OK);
  EXPECT_EQ(status.battery_percent, 89.0f);
  EXPECT_NEAR(static_cast<double>(status.t_ns - first) * 1e-9, 5.0, 0.01);
  EXPECT_EQ(fake_device_status::reads, 2);
  EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_get_device_status(s_, &status), ML2REC_ERR_STATE);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
}

TEST_F(DeviceStatusTest, CannotBeAskedForWhenNotRecorded) {
  create(test_config::Config().stream("events"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  ml2rec_device_status status{};
  EXPECT_EQ(ml2rec_session_get_device_status(s_, &status), ML2REC_ERR_UNSUPPORTED);
  stop();
}

TEST_F(DeviceStatusTest, PreflightRefusesStartWhenFreeStorageIsLow) {
  const fake_device_status::Reset reset;
  create(test_config::Config().stream("device_status"));
  fake_device_status::freeStorageOverride = 64LL << 20;
  EXPECT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_ERR_IO);
  EXPECT_NE(std::string(ml2rec_last_error()).find("not enough free storage"), std::string::npos)
      << ml2rec_last_error();
  EXPECT_NE(std::remove(path_.c_str()), 0) << "preflight created a file";

  // Once space is available, the same configured session can still start.
  fake_device_status::freeStorageOverride = fake_device_status::kUseRealFreeStorage;
  EXPECT_GT(ml2rec::freeStorageBytes(path_.c_str()), 0);
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  stop();
}

// A hot headset is the wearer's call, not the library's: every level is journalled, and capture goes on.
TEST_F(DeviceStatusTest, ThermalStatusIsJournalledAndNeverStopsCapture) {
  const fake_device_status::Reset reset;
  fake_video::Install fakes;
  create(test_config::Config()
             .stream("device_status")
             .stream("events")
             .xr(test_config::kHeadPose)
             .video("rgb_cv", "camera2"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(4);  // housekeeping, sampler, camera, encoder
  clock_.advanceMs(1000);
  EXPECT_EQ(stats("head_pose").state, ML2REC_STREAM_RUNNING);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_RUNNING);

  // SEVERE (3): alert emitted once; the same level at the next read is not repeated.
  fake_device_status::thermalStatus = 3;
  clock_.advanceMs(10000);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_RUNNING);

  // EMERGENCY (5): journalled, and every stream records on.
  fake_device_status::thermalStatus = 5;
  clock_.advanceMs(5000);
  const uint64_t headBefore = stats("head_pose").frames_in;
  const uint64_t videoBefore = stats("rgb_cv").frames_in;
  clock_.advanceMs(1000);
  EXPECT_EQ(stats("head_pose").state, ML2REC_STREAM_RUNNING);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_RUNNING);
  EXPECT_GT(stats("head_pose").frames_in, headBefore);
  EXPECT_GT(stats("rgb_cv").frames_in, videoBefore);
  const std::vector<std::string> ev = fake_video::events();
  EXPECT_EQ(std::find(ev.begin(), ev.end(), "rgb_cv camera closing"), ev.end());
  ml2rec_frame_input in{};
  EXPECT_EQ(ml2rec_session_write_frame(s_, &in), ML2REC_OK);

  stop();
  const RecorderEvents events = read<RecorderEvents>("events");
  EXPECT_EQ(events.all, (std::vector<std::pair<std::string, std::string>>{
                            {"thermal_alert", "{\"thermal_status\": 3}"},
                            {"thermal_emergency", "{\"thermal_status\": 5}"}}));
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST_F(DeviceStatusTest, LowStorageWarnsThenEndsTheRecordingBeforeTheDiskFills) {
  const fake_device_status::Reset reset;
  create(test_config::Config().stream("device_status").stream("events").xr(test_config::kHeadPose));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(2);
  clock_.advanceMs(1000);

  // 400 MiB (< 512 MiB warn, > 128 MiB stop): warns, keeps recording.
  fake_device_status::freeStorageOverride = 400LL << 20;
  clock_.advanceMs(5000);
  EXPECT_EQ(stats("head_pose").state, ML2REC_STREAM_RUNNING);
  ml2rec_frame_input in{};
  EXPECT_EQ(ml2rec_session_write_frame(s_, &in), ML2REC_OK);

  // 64 MiB (< 128 MiB stop): alerts, stops producers, and writeFrame tells the app to stop. The
  // streams did not fail: the recording ended.
  fake_device_status::freeStorageOverride = 64LL << 20;
  clock_.advanceMs(5000);
  EXPECT_EQ(stats("head_pose").state, ML2REC_STREAM_RUNNING);
  EXPECT_EQ(ml2rec_session_write_frame(s_, &in), ML2REC_ERR_NO_SPACE);
  // Let fault stop thread finish stopping sampler before checking silence.
  for (int i = 0; i < 100; ++i) {
    const uint64_t a = stats("head_pose").frames_in;
    clock_.advanceMs(50);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (stats("head_pose").frames_in == a) break;
  }
  const uint64_t headBefore = stats("head_pose").frames_in;
  clock_.advanceMs(500);
  EXPECT_EQ(stats("head_pose").frames_in, headBefore);

  // File still closes cleanly because producers stopped before ENOSPC, and says why it ended.
  ml2rec_health health{};
  EXPECT_EQ(ml2rec_session_get_health(s_, &health), ML2REC_OK);
  EXPECT_EQ(health.storage_low, 1u);
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  health = {};
  EXPECT_EQ(ml2rec_session_get_health(s_, &health), ML2REC_OK);
  EXPECT_EQ(health.storage_low, 1u);
  EXPECT_EQ(health.file_failed, 0u);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
  const RecorderEvents events = read<RecorderEvents>("events");
  ASSERT_EQ(events.all.size(), 2u);
  EXPECT_EQ(events.all[0].first, "storage_low_warning");
  EXPECT_EQ(events.all[1].first, "storage_low");
  const EndReasons ends = read<EndReasons>("stats");
  ASSERT_FALSE(ends.all.empty());
  EXPECT_EQ(ends.all.back(), 3);  // storage ran low, not the app's stop
}

TEST_F(DeviceStatusTest, TooLittleStorageAtTheFirstReadEndsTheRecordingWithItsProducersStopped) {
  const fake_device_status::Reset reset;
  create(test_config::Config().stream("device_status").xr(test_config::kHeadPose));
  // The start's own check passes; the first read, at the start, finds 64 MiB.
  fake_device_status::freeStorageReads = 0;
  fake_device_status::overrideFromRead = 1;
  fake_device_status::freeStorageOverride = 64LL << 20;
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  ml2rec_frame_input in{};  // the first tick comes without the clock: no thread waits for it
  for (int i = 0; i < 1000 && ml2rec_session_write_frame(s_, &in) != ML2REC_ERR_NO_SPACE; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(ml2rec_session_write_frame(s_, &in), ML2REC_ERR_NO_SPACE);
  // The producers stopped after they started, not before: none runs on.
  for (int i = 0; i < 100; ++i) {
    const uint64_t a = stats("head_pose").frames_in;
    clock_.advanceMs(50);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (stats("head_pose").frames_in == a) break;
  }
  const uint64_t before = stats("head_pose").frames_in;
  clock_.advanceMs(1000);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(stats("head_pose").frames_in, before);
  stop();
  const EndReasons ends = read<EndReasons>("stats");
  ASSERT_FALSE(ends.all.empty());
  EXPECT_EQ(ends.all.back(), 3);
}

}  // namespace
