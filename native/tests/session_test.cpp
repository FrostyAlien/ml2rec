#include <gtest/gtest.h>

#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <vrs/DataLayout.h>
#include <vrs/RecordFileReader.h>
#include <vrs/RecordFormatStreamPlayer.h>

#include "fake_openxr.h"
#include "fake_video.h"
#include "manual_clock.h"
#include "ml2rec/ml2rec.h"
#include "no_alloc.h"
#include "test_config.h"

namespace {

std::string tempPath(const char* name) {
  return std::string(::testing::TempDir()) + name + std::to_string(getpid()) + ".vrs";
}

// A fake H.265 access unit: a start code and a NAL header of the given type.
std::vector<uint8_t> fakeNal(int type, size_t size) {
  std::vector<uint8_t> d(size, 0xAB);
  d[0] = 0, d[1] = 0, d[2] = 0, d[3] = 1;
  d[4] = static_cast<uint8_t>(type << 1);
  d[5] = 1;
  return d;
}

struct Counts {
  std::map<vrs::StreamId, int> data;
  std::vector<double> videoTimes;
  std::vector<uint32_t> keyIndex;
  // Record times per stream, by record type.
  std::map<vrs::StreamId, std::vector<double>> dataTimes;
  std::map<vrs::StreamId, double> configTime;
  std::map<std::string, uint32_t> bitrateBps;  // by stream flavor
  std::vector<float> eyeWidthMax;  // one per eye configuration record
};

class Collector : public vrs::RecordFormatStreamPlayer {
 public:
  explicit Collector(Counts& c) : c_(c) {}
  bool processRecordHeader(const vrs::CurrentRecord& r, vrs::DataReference& ref) override {
    if (r.recordType == vrs::Record::Type::CONFIGURATION) {
      c_.configTime.emplace(r.streamId, r.timestamp);  // the first one
    } else if (r.recordType == vrs::Record::Type::DATA) {
      c_.dataTimes[r.streamId].push_back(r.timestamp);
    }
    return RecordFormatStreamPlayer::processRecordHeader(r, ref);
  }
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::CONFIGURATION) {
      auto* bitrate = dl.findDataPieceValue<uint32_t>("bitrate_bps");
      if (bitrate != nullptr) c_.bitrateBps[r.fileReader->getFlavor(r.streamId)] = bitrate->get();
      auto* width = dl.findDataPieceValue<float>("eye_width_max");
      if (width != nullptr) c_.eyeWidthMax.push_back(width->get());
    }
    if (r.recordType == vrs::Record::Type::DATA &&
        r.streamId.getTypeId() == vrs::RecordableTypeId::RgbCameraRecordableClass) {
      auto* idx = dl.findDataPieceValue<uint32_t>("image_key_frame_index");
      if (idx != nullptr) c_.keyIndex.push_back(idx->get());
      c_.videoTimes.push_back(r.timestamp);
    }
    return true;
  }

 private:
  Counts& c_;
};

const test_config::Config kEncodedCv = test_config::Config().video(test_config::kCv, "encoded");

void writeEncoded(ml2rec_session* s, int32_t stream, uint32_t bytes) {
  static const std::vector<uint8_t> payload(1 << 16, 0x5a);
  ml2rec_encoded_frame f{};
  f.capture_t_ns = ml2rec_clock_monotonic_ns();
  f.data = payload.data();
  f.size = bytes;
  f.is_keyframe = 1;
  ml2rec_video_write_encoded(s, stream, &f);
}

// The housekeeping thread and the sampler.
constexpr int kThreads = 2;

// One Unity frame: the runtime predicts its display, the app records it, 16 ms go by.
void unityFrame(ml2rec_session* s, PFN_xrWaitFrame waitFrame, ml2rec::ManualClock& clock) {
  fake_xr::waitForFrame(waitFrame, ml2rec_clock_monotonic_ns());
  ml2rec_frame_input in{};
  EXPECT_EQ(ml2rec_session_write_frame(s, &in), ML2REC_OK);
  clock.advanceMs(16);
}

}  // namespace

TEST(Session, WritesEveryStreamAndReadsBack) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  const std::string path = tempPath("ml2rec_session");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config()
                .xr(test_config::kEyeGaze | test_config::kGazeBehavior | test_config::kHeadPose |
                    test_config::kTimePairs)
                .video(test_config::kCv, "encoded", 64, 48)
                .apply(s),
            ML2REC_OK);
  const int32_t video = 0;
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);

  const int64_t t0 = ml2rec_clock_monotonic_ns();
  const std::vector<uint8_t> key = fakeNal(32, 200), delta = fakeNal(1, 100);
  for (int i = 0; i < 30; ++i) {
    unityFrame(s, waitFrame, clock);
    ml2rec_encoded_frame f{};
    f.capture_t_ns = t0 + i * 33333333LL;
    f.frame_number = i;
    const auto& d = i % 10 == 0 ? key : delta;
    f.data = d.data();
    f.size = static_cast<uint32_t>(d.size());
    f.is_keyframe = i % 10 == 0;
    ASSERT_EQ(ml2rec_video_write_encoded(s, video, &f), ML2REC_OK);
  }
  // A frame older than the last one must be dropped, not written out of order.
  ml2rec_encoded_frame late{};
  late.capture_t_ns = t0;
  late.data = delta.data();
  late.size = static_cast<uint32_t>(delta.size());
  ASSERT_EQ(ml2rec_video_write_encoded(s, video, &late), ML2REC_OK);
  ml2rec_stream_stats st{};
  ASSERT_EQ(ml2rec_session_get_stats(s, video, &st), ML2REC_OK);
  EXPECT_EQ(st.frames_written, 30u);
  EXPECT_EQ(st.frames_dropped, 1u);
  const double seconds = static_cast<double>(ml2rec_clock_monotonic_ns() - t0) * 1e-9;
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);

  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  EXPECT_EQ(reader.getTag("device_type"), "MagicLeap2");
  Counts counts;
  std::vector<std::unique_ptr<Collector>> players;
  for (auto id : reader.getStreams()) {
    players.push_back(std::make_unique<Collector>(counts));
    reader.setStreamPlayer(id, players.back().get());
    counts.data[id] = static_cast<int>(reader.getRecordCount(id, vrs::Record::Type::DATA));
  }
  reader.readAllRecords();
  auto count = [&](vrs::RecordableTypeId type, const std::string& flavor = {}) {
    int n = 0;
    for (auto& [id, c] : counts.data) {
      if (id.getTypeId() == type && reader.getFlavor(id) == flavor) n += c;
    }
    return n;
  };
  // Every sample of a 60 Hz tracker once, none before the configuration record, and no gap.
  // Samples reach the core 50 ms late, so the first and last few are missing.
  const int eyeRecords = count(vrs::RecordableTypeId::GazeRecordableClass, "magicleap2/eye_gaze");
  EXPECT_GE(eyeRecords, 60 * seconds - 4);
  EXPECT_LE(eyeRecords, 60 * seconds);
  for (auto& [id, times] : counts.dataTimes) {
    EXPECT_GE(times.front(), counts.configTime[id]) << reader.getFlavor(id);
    if (reader.getFlavor(id) == "magicleap2/eye_gaze" || reader.getFlavor(id) == "magicleap2/gaze_behavior") {
      for (size_t i = 1; i < times.size(); ++i) {
        const double dt = times[i] - times[i - 1];
        EXPECT_NEAR(dt, 1.0 / 60, 1e-5) << reader.getFlavor(id) << " repeats or skips a sample";
      }
    }
  }
  EXPECT_GE(count(vrs::RecordableTypeId::GazeRecordableClass, "magicleap2/gaze_behavior"), 1);
  // Evenly spaced, up to the stop.
  const int headRecords = count(vrs::RecordableTypeId::PoseRecordableClass, "magicleap2/head");
  EXPECT_GE(headRecords, 60 * seconds - 4);
  EXPECT_LE(headRecords, 60 * seconds + 1);
  EXPECT_EQ(count(vrs::RecordableTypeId::RgbCameraRecordableClass, "magicleap2/rgb_cv"), 30);
  EXPECT_EQ(count(vrs::RecordableTypeId::EventRecordableClass, "ml2rec/unity_frame"), 30);
  EXPECT_GE(count(vrs::RecordableTypeId::TimeRecordableClass, "magicleap2/time"), 4);
  ASSERT_EQ(counts.eyeWidthMax.size(), 2u);  // the second once the tracker runs
  EXPECT_FLOAT_EQ(counts.eyeWidthMax[1], 0.03f);
  ASSERT_EQ(counts.keyIndex.size(), 30u);
  for (size_t i = 0; i < counts.keyIndex.size(); ++i) {
    EXPECT_EQ(counts.keyIndex[i], i % 10);
  }
  std::remove(path.c_str());
}

TEST(Session, WritesEyeStaticDataThatArrivesLate) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  fake_xr::gStaticDataFailures = 3;
  const std::string path = tempPath("ml2rec_static");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  clock.advanceMs(300);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);

  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  Counts counts;
  Collector collector(counts);
  for (auto id : reader.getStreams()) {
    reader.setStreamPlayer(id, &collector);
  }
  reader.readAllRecords();
  ASSERT_EQ(counts.eyeWidthMax.size(), 2u);
  EXPECT_TRUE(std::isnan(counts.eyeWidthMax[0]));
  EXPECT_FLOAT_EQ(counts.eyeWidthMax[1], 0.03f);
  std::remove(path.c_str());
}

TEST(Session, SavesTheBitrateItUses) {
  const std::string path = tempPath("ml2rec_bitrate");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  // The default for 1440x1080 at 30, and one given.
  ASSERT_EQ(test_config::Config()
                .video(test_config::kCv, "camera2", 1440, 1080)
                .video(test_config::kMr, "camera2", 1440, 1080, 30, "20000000")
                .apply(s),
            ML2REC_OK);
  // The host has no encoder; the session still writes the configuration records.
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_UNSUPPORTED);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);

  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  Counts counts;
  Collector collector(counts);
  for (auto id : reader.getStreams()) {
    reader.setStreamPlayer(id, &collector);
  }
  reader.readAllRecords();
  EXPECT_NEAR(counts.bitrateBps["magicleap2/rgb_cv"], 10000000, 1);
  EXPECT_EQ(counts.bitrateBps["magicleap2/rgb_mr"], 20000000u);
  std::remove(path.c_str());
}

TEST(Session, ReportsAStreamThatGivesNoSample) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  fake_xr::gEyeTrackerDenied = true;
  fake_xr::setHandles(0x7);  // a new session, so the tracker is created again
  const std::string path = tempPath("ml2rec_nodata");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze | test_config::kHeadPose).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);

  std::map<std::string, int32_t> index;
  const int32_t count = ml2rec_session_stream_count(s);
  for (int32_t i = 0; i < count; ++i) {
    char label[64];
    ASSERT_EQ(ml2rec_session_stream_label(s, i, label, sizeof(label)), ML2REC_OK);
    index[label] = i;
  }
  ASSERT_TRUE(index.count("eye_gaze"));
  ASSERT_TRUE(index.count("head_pose"));
  char tiny[4];
  EXPECT_EQ(ml2rec_session_stream_label(s, index["eye_gaze"], tiny, sizeof(tiny)),
            ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_stream_label(s, count, tiny, sizeof(tiny)), ML2REC_ERR_INVALID_ARG);

  auto state = [&](const char* label) {
    ml2rec_stream_stats st{};
    EXPECT_EQ(ml2rec_session_get_stats(s, index[label], &st), ML2REC_OK);
    return st.state;
  };
  auto run = [&](int ms) {
    for (int i = 0; i < ms / 16; ++i) {
      unityFrame(s, waitFrame, clock);
    }
  };
  auto reason = [&](const char* label) {
    ml2rec_stream_stats st{};
    EXPECT_EQ(ml2rec_session_get_stats(s, index[label], &st), ML2REC_OK);
    return st.reason;
  };
  run(500);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_WAITING);  // the tracker is opening
  run(3500);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_WAITING);
  EXPECT_EQ(state("head_pose"), ML2REC_STREAM_RUNNING);
  ml2rec_stream_stats headStats{};
  ml2rec_session_get_stats(s, index["head_pose"], &headStats);
  EXPECT_GE(headStats.bytes_written, 80 * headStats.frames_written);
  EXPECT_EQ(state("stats"), ML2REC_STREAM_RUNNING);
  run(2100);  // the open's bound is checked once a second
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_FAILED);  // not open 5 s after the start
  EXPECT_EQ(reason("eye_gaze"), 2u);                   // open_timeout
  EXPECT_EQ(reason("head_pose"), 0u);

  // A new OpenXR session opens it again. Its tracker exists, and gives no sample.
  fake_xr::gEyeTrackerDenied = false;
  fake_xr::gNoSampleTime = true;
  fake_xr::setHandles(0x8);
  run(500);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_WAITING);
  EXPECT_EQ(reason("eye_gaze"), 0u);
  run(3100);  // checked once a second
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_LATE);  // nothing 2 s after it turned ready
  fake_xr::gNoSampleTime = false;
  run(500);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_RUNNING);
  fake_xr::gNoSampleTime = true;  // the tracker stops giving samples
  run(4000);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_LOST);
  fake_xr::gNoSampleTime = false;
  run(100);
  EXPECT_EQ(state("eye_gaze"), ML2REC_STREAM_RUNNING);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

TEST(Session, WithoutEyeStreamsTheTrackerIsNotStarted) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  fake_xr::setHandles(0x9);  // a new session: no tracker yet
  fake_xr::gEyeTrackersCreated = 0;
  const std::string path = tempPath("ml2rec_headonly");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kHeadPose).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  for (int i = 0; i < 5; ++i) {
    unityFrame(s, waitFrame, clock);
  }
  clock.advanceMs(500);
  EXPECT_EQ(fake_xr::gEyeTrackersCreated, 0);
  ml2rec_stream_stats st{};
  ASSERT_EQ(ml2rec_session_get_stats(s, 0, &st), ML2REC_OK);
  EXPECT_GE(st.frames_written, 25u);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

// A gaze without a sample time is no sample: stamped with the time of the poll, the first real sample
// would seem to lie before it.
TEST(Session, WritesNoGazeWithoutASampleTime) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  fake_xr::gNoSampleTime = true;
  const std::string path = tempPath("ml2rec_notime");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  clock.advanceMs(500);
  ml2rec_stream_stats st{};
  ml2rec_session_get_stats(s, 0, &st);
  EXPECT_EQ(st.frames_in, 0u);
  fake_xr::gNoSampleTime = false;
  clock.advanceMs(500);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);

  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  Counts counts;
  Collector collector(counts);
  for (auto id : reader.getStreams()) {
    reader.setStreamPlayer(id, &collector);
  }
  reader.readAllRecords();
  for (auto& [id, times] : counts.dataTimes) {
    if (reader.getFlavor(id) != "magicleap2/eye_gaze") continue;
    EXPECT_GE(times.size(), 29u);
    for (size_t i = 1; i < times.size(); ++i) {
      EXPECT_NEAR(times[i] - times[i - 1], 1.0 / 60, 1e-5);
    }
  }
  std::remove(path.c_str());
}

// The display time predicted in a session that is gone means nothing in the next one.
TEST(Session, ForgetsTheDisplayTimeOfAnOldSession) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  fake_xr::waitForFrame(waitFrame, ml2rec_clock_monotonic_ns());
  int64_t xr = -1, t = -1;
  EXPECT_EQ(ml2rec_xr_predicted_display_time(&xr, &t), ML2REC_OK);
  EXPECT_EQ(t, ml2rec_clock_monotonic_ns());
  fake_xr::setHandles(0x22);
  EXPECT_EQ(ml2rec_xr_predicted_display_time(&xr, &t), ML2REC_OK);
  EXPECT_EQ(xr, 0);
  EXPECT_EQ(t, 0);
}

// Unity's main thread starts the session and calls write_frame: a stalled runtime must not cost it a
// frame.
TEST(Session, MakesNoRuntimeCallOnTheAppsThread) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  const std::string path = tempPath("ml2rec_mainthread");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze | test_config::kGazeBehavior |
                                                    test_config::kHeadPose | test_config::kTimePairs).apply(s), ML2REC_OK);
  {
    fake_xr::ForbidCalls forbid;
    ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
    clock.waitForSleepers(kThreads);
    for (int i = 0; i < 100; ++i) {
      unityFrame(s, waitFrame, clock);
      int64_t xr = 0, t = 0;
      ASSERT_EQ(ml2rec_xr_predicted_display_time(&xr, &t), ML2REC_OK);
      EXPECT_EQ(xr - t, fake_xr::gXrOffsetNs);
    }
    EXPECT_EQ(fake_xr::gForbiddenCalls, 0);
  }
  ml2rec_stream_stats st{};
  for (int32_t i = 0; i < 3; ++i) {
    ml2rec_session_get_stats(s, i, &st);
    EXPECT_GT(st.frames_written, 80u) << i;
  }
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

TEST(Session, ReleasesTheEyeTrackerWhenItStops) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  const std::string path = tempPath("ml2rec_release");
  for (int i = 0; i < 2; ++i) {
    fake_xr::setHandles(0x2 + i * 0x10);
    fake_xr::gEyeTrackersCreated = fake_xr::gEyeTrackersDestroyed = 0;
    ml2rec_session* s = nullptr;
    ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
    ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze).apply(s), ML2REC_OK);
    ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
    clock.waitForSleepers(kThreads);
    clock.advanceMs(200);
    EXPECT_EQ(fake_xr::gEyeTrackersCreated, 1);
    EXPECT_EQ(fake_xr::gEyeTrackersDestroyed, 0);
    ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
    EXPECT_EQ(fake_xr::gEyeTrackersDestroyed, 1);
    ml2rec_session_destroy(s);
    std::remove(path.c_str());
  }
}

TEST(Session, CallsNothingInADestroyedInstance) {
  ml2rec::ManualClock clock;
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  const std::string path = tempPath("ml2rec_instance");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze | test_config::kHeadPose |
                                                    test_config::kTimePairs).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  auto run = [&] {
    for (int i = 0; i < 10; ++i) {
      unityFrame(s, waitFrame, clock);
    }
  };
  run();
  ml2rec_xr_handles none{};
  ml2rec_xr_set_handles(&none);
  fake_xr::gInstanceAlive = false;
  run();
  EXPECT_EQ(fake_xr::gCallsAfterDestroy, 0);
  fake_xr::gInstanceAlive = true;
  fake_xr::install();  // a new instance: the eye stream goes on
  ml2rec_stream_stats before{}, after{};
  ml2rec_session_get_stats(s, 0, &before);
  clock.advanceMs(200);
  ml2rec_session_get_stats(s, 0, &after);
  EXPECT_GT(after.frames_written, before.frames_written);
  ASSERT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

TEST(Session, StopsOnAnotherThreadWhileStatsAreRead) {
  fake_xr::install();
  const std::string path = tempPath("ml2rec_stop");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  std::atomic<int> result{1};
  std::thread stopper([&] { result = ml2rec_session_stop(s); });
  ml2rec_stream_stats st{};
  ml2rec_frame_input in{};
  while (result == 1) {
    for (int32_t i = 0; i < ml2rec_session_stream_count(s); ++i) {
      EXPECT_EQ(ml2rec_session_get_stats(s, i, &st), ML2REC_OK);
    }
  }
  stopper.join();
  EXPECT_EQ(result.load(), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_write_frame(s, &in), ML2REC_ERR_STATE);
  ml2rec_session_destroy(s);

  vrs::RecordFileReader reader;
  EXPECT_EQ(reader.openFile(path), 0);
  EXPECT_FALSE(reader.getIndex().empty());
  std::remove(path.c_str());
}

TEST(Session, ReportsAFileThatCannotBeWritten) {
  signal(SIGXFSZ, SIG_IGN);
  rlimit original{};
  getrlimit(RLIMIT_FSIZE, &original);
  rlimit small = original;
  small.rlim_cur = 1 << 20;
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &small), 0);
  const std::string path = tempPath("ml2rec_full");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(kEncodedCv.apply(s), ML2REC_OK);
  const int32_t id = 0;
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  ml2rec_frame_input in{};
  EXPECT_EQ(ml2rec_session_write_frame(s, &in), ML2REC_OK);
  int32_t status = ML2REC_OK;
  for (int i = 0; i < 80 && status == ML2REC_OK; ++i) {
    for (int n = 0; n < 10; ++n) writeEncoded(s, id, 16384);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    status = ml2rec_session_write_frame(s, &in);
  }
  EXPECT_EQ(status, ML2REC_ERR_IO);
  for (int32_t i = 0; i < ml2rec_session_stream_count(s); ++i) {
    ml2rec_stream_stats st{};
    ml2rec_session_get_stats(s, i, &st);
    EXPECT_EQ(st.state, ML2REC_STREAM_FAILED) << i;
  }
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_ERR_IO);
  ml2rec_session_destroy(s);
  setrlimit(RLIMIT_FSIZE, &original);
  std::remove(path.c_str());
}

TEST(Session, RejectsEncodedFramesForAStreamThatEncodes) {
  const std::string path = tempPath("ml2rec_source");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().video(test_config::kCv, "camera2").apply(s), ML2REC_OK);
  const int32_t id = 0;
  ml2rec_session_start(s, path.c_str());  // no camera on the host
  const std::vector<uint8_t> nal = fakeNal(32, 100);
  ml2rec_encoded_frame f{};
  f.capture_t_ns = ml2rec_clock_monotonic_ns();
  f.data = nal.data();
  f.size = static_cast<uint32_t>(nal.size());
  f.is_keyframe = 1;
  EXPECT_EQ(ml2rec_video_write_encoded(s, id, &f), ML2REC_ERR_INVALID_ARG);
  ml2rec_stream_stats st{};
  ASSERT_EQ(ml2rec_session_get_stats(s, id, &st), ML2REC_OK);
  EXPECT_EQ(st.frames_in, 0u);
  ml2rec_session_stop(s);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

TEST(Session, AFailedStartLeavesRoomForAnother) {
  const std::string path = tempPath("ml2rec_room");
  for (const bool noFile : {false, true}) {
    ml2rec_session* failed = nullptr;
    ASSERT_EQ(ml2rec_session_create(&failed), ML2REC_OK);
    if (noFile) {
      ASSERT_EQ(test_config::Config().apply(failed), ML2REC_OK);
      EXPECT_EQ(ml2rec_session_start(failed, "/no/such/folder/a.vrs"), ML2REC_ERR_IO);
    } else {
      fake_video::Options options;
      options.encoderThrows = true;
      const fake_video::Install fakes(options);
      ASSERT_EQ(test_config::Config().video(test_config::kCv, "camera2").apply(failed), ML2REC_OK);
      EXPECT_EQ(ml2rec_session_start(failed, path.c_str()), ML2REC_ERR_INTERNAL);
      EXPECT_NE(std::remove(path.c_str()), 0);
    }
    EXPECT_EQ(ml2rec_session_start(failed, path.c_str()), ML2REC_ERR_STATE);
    ml2rec_session* s = nullptr;
    ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
    ASSERT_EQ(test_config::Config().apply(s), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
    ml2rec_session_destroy(failed);  // while the other one records
    ml2rec_session* third = nullptr;
    ASSERT_EQ(ml2rec_session_create(&third), ML2REC_OK);
    ASSERT_EQ(test_config::Config().apply(third), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_start(third, path.c_str()), ML2REC_ERR_STATE);
    ml2rec_session_destroy(third);
    ml2rec_session_destroy(s);  // it stops first
  }
  std::remove(path.c_str());
}

TEST(Session, TellsTheRateAndTheGapsOfAStream) {
  ml2rec::ManualClock clock;
  const std::string path = tempPath("ml2rec_health");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(kEncodedCv.apply(s), ML2REC_OK);
  ml2rec_health health{};
  EXPECT_EQ(ml2rec_session_get_health(s, &health), ML2REC_ERR_STATE);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(1);
  const auto frames = [&](int n, double periodMs) {
    for (int i = 0; i < n; ++i) {
      writeEncoded(s, 0, 1000);
      clock.advanceNs(static_cast<int64_t>(periodMs * 1e6));
    }
  };
  const auto stats = [&] {
    ml2rec_stream_stats st{};
    ml2rec_session_get_stats(s, 0, &st);
    return st;
  };
  frames(90, 1000.0 / 30);
  EXPECT_NEAR(stats().rate_hz, 30, 1.1);
  EXPECT_EQ(stats().gaps, 0u);
  frames(1, 1000.0 / 30 * 1.6);
  frames(1, 1000.0 / 30 * 1.4);
  frames(1, 500);
  frames(30, 1000.0 / 30);
  EXPECT_EQ(stats().gaps, 2u);  // after the frames that were 1.6 periods and 500 ms apart
  clock.advanceMs(2100);
  EXPECT_EQ(stats().rate_hz, 0);
  EXPECT_EQ(ml2rec_session_get_health(s, &health), ML2REC_OK);
  EXPECT_EQ(health.writer_limit_bytes, 256ull << 20);
  EXPECT_EQ(health.file_failed, 0u);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

TEST(Session, IsConfiguredOnceBeforeTheStart) {
  const std::string path = tempPath("ml2rec_state");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_ERR_STATE);
  EXPECT_EQ(test_config::Config().stream("no_such_stream").apply(s), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_stream_count(s), 0);
  ASSERT_EQ(test_config::Config().apply(s), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stream_count(s), 5);
  EXPECT_EQ(test_config::Config().apply(s), ML2REC_ERR_STATE);
  EXPECT_EQ(ml2rec_session_set_tag(s, "key", "x"), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_set_tag(s, "late", "x"), ML2REC_ERR_STATE);
  EXPECT_EQ(test_config::Config().apply(s), ML2REC_ERR_STATE);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_ERR_STATE);
  ml2rec_session_destroy(s);
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  EXPECT_EQ(reader.getTag("config_json"), test_config::Config().json());
  std::remove(path.c_str());
}

// On the real clock: writeFrame allocates nothing on the main thread, records its own duration,
// and drains every queued frame at immediate stop without waiting for housekeeping.
TEST(Session, TimesTheWholeWriteFrameCall) {
  struct Frames : vrs::RecordFormatStreamPlayer {
    std::vector<float> ms;
    bool onDataLayoutRead(const vrs::CurrentRecord&, size_t, vrs::DataLayout& dl) override {
      auto* value = dl.findDataPieceValue<float>("last_native_write_frame_ms");
      if (value != nullptr) ms.push_back(value->get());
      return true;
    }
  } frames;
  const std::string path = ::testing::TempDir() + "ml2rec_frames" + std::to_string(getpid()) + ".vrs";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  constexpr int kFrames = 200;  // strictly under the 256-slot SPSC queue capacity
  double callsMs = 0;
  {
    const ml2rec::test::ScopedNoAlloc noAlloc;
    for (int i = 0; i < kFrames; ++i) {
      ml2rec_frame_input in{};
      in.unity_frame_count = i + 1;
      in.unity_realtime_s = 1.0 + i * 0.016;
      const int64_t start = ml2rec_clock_monotonic_ns();
      ASSERT_EQ(ml2rec_session_write_frame(s, &in), ML2REC_OK);
      if (i < kFrames - 1) callsMs += static_cast<double>(ml2rec_clock_monotonic_ns() - start) * 1e-6;
    }
    EXPECT_EQ(noAlloc.allocations(), 0u);
  }
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  vrs::RecordFileReader reader;
  ASSERT_EQ(reader.openFile(path), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == "unity_frame") reader.setStreamPlayer(id, &frames);
  }
  reader.readAllRecords();
  std::remove(path.c_str());
  ASSERT_EQ(frames.ms.size(), static_cast<size_t>(kFrames));
  EXPECT_TRUE(std::isnan(frames.ms[0]));
  double recordedMs = 0;
  for (size_t i = 1; i < frames.ms.size(); ++i) {
    EXPECT_GE(frames.ms[i], 0.0f);
    recordedMs += frames.ms[i];
  }
  EXPECT_LE(recordedMs, callsMs);
}

TEST(Session, WriteFrameOverflowReconcilesCountersAndPreservesUnityTimeAnchors) {
  ml2rec::ManualClock clock;
  const std::string path =
      ::testing::TempDir() + "ml2rec_frames_overflow" + std::to_string(getpid()) + ".vrs";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(1);
  // Burst 500 frames without advancing housekeeping past 500 ms so the 256-slot frame queue overflows.
  for (int i = 0; i < 500; ++i) {
    ml2rec_frame_input in{};
    in.unity_frame_count = i + 1;
    in.unity_realtime_s = 10.0 + i * 0.001;
    ASSERT_EQ(ml2rec_session_write_frame(s, &in), ML2REC_OK);
  }
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_stream_stats frameStats{}, timeStats{};
  for (int32_t i = 0; i < ml2rec_session_stream_count(s); ++i) {
    char label[64];
    ASSERT_EQ(ml2rec_session_stream_label(s, i, label, sizeof(label)), ML2REC_OK);
    if (std::string(label) == "unity_frame") ml2rec_session_get_stats(s, i, &frameStats);
    if (std::string(label) == "time_UNITY_REALTIME") ml2rec_session_get_stats(s, i, &timeStats);
  }
  EXPECT_EQ(frameStats.frames_in, 500u);
  EXPECT_EQ(frameStats.frames_written, 256u);
  EXPECT_EQ(frameStats.frames_dropped, 244u);
  EXPECT_EQ(frameStats.frames_in, frameStats.frames_written + frameStats.frames_dropped);
  EXPECT_EQ(timeStats.frames_written, 1u);
  EXPECT_EQ(timeStats.frames_dropped, 0u);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

namespace {

// The tracker times of a recording's records, by stream label.
struct TrackerTimes : vrs::RecordFormatStreamPlayer {
  std::vector<int64_t> t;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA) return true;
    auto* time = dl.findDataPieceValue<int64_t>("tracker_timestamp_ns");
    if (time == nullptr) time = dl.findDataPieceValue<int64_t>("capture_timestamp_ns");
    t.push_back(time->get());
    return true;
  }
};

TrackerTimes readTimes(const std::string& path, const std::string& label) {
  TrackerTimes times;
  vrs::RecordFileReader reader;
  EXPECT_EQ(reader.openFile(path), 0);
  for (auto id : reader.getStreams()) {
    if (reader.getTag(id, "label") == label) reader.setStreamPlayer(id, &times);
  }
  reader.readAllRecords();
  return times;
}

// Five seconds of the eye streams, while every third read gives a sample this many periods old.
void recordOldReads(const std::string& path, int periods) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze | test_config::kGazeBehavior).apply(s),
            ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  fake_xr::gEveryThirdReadIsOld = periods;
  fake_xr::gEveryThirdBehaviorIsOld = periods;
  clock.advanceMs(5000);
  fake_xr::gEveryThirdReadIsOld = 0;
  fake_xr::gEveryThirdBehaviorIsOld = 0;
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
}

}  // namespace

// An older sample read again is not written again, out of order: each once, in order.
TEST(Session, WritesASampleOnceThatIsReadAgain) {
  const std::string path = tempPath("ml2rec_again");
  for (const int periods : {1, 2}) {
    recordOldReads(path, periods);
    for (const char* label : {"eye_gaze", "gaze_behavior"}) {
      const std::vector<int64_t> t = readTimes(path, label).t;
      ASSERT_GE(t.size(), 290u) << label << " " << periods;
      for (size_t i = 1; i < t.size(); ++i) {
        EXPECT_NEAR(static_cast<double>(t[i] - t[i - 1]), 1e9 / 60, 1e4) << label << " " << i;
      }
    }
  }
  std::remove(path.c_str());
}

// A new OpenXR instance may count its XrTime from elsewhere: the gaze goes on.
TEST(Session, GoesOnWhenANewInstanceCountsItsTimeFromElsewhere) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  const std::string path = tempPath("ml2rec_newtime");
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze | test_config::kGazeBehavior).apply(s),
            ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  clock.advanceMs(1000);
  ml2rec_xr_handles none{};
  ml2rec_xr_set_handles(&none);
  fake_xr::gXrOffsetNs = fake_xr::kXrOffsetNs - 3000000000LL;
  fake_xr::install();
  clock.advanceMs(1000);
  ml2rec_stream_stats before[2]{}, after[2]{};
  for (int32_t i = 0; i < 2; ++i) ml2rec_session_get_stats(s, i, &before[i]);
  clock.advanceMs(1000);
  for (int32_t i = 0; i < 2; ++i) {
    ml2rec_session_get_stats(s, i, &after[i]);
    const uint64_t written = after[i].frames_written - before[i].frames_written;
    EXPECT_NEAR(static_cast<double>(written), 60, 2) << i;
  }
  fake_xr::gXrOffsetNs = fake_xr::kXrOffsetNs;
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}

// The tracker's first samples are from before the recording: they cost the cheap call a poll, like one that
// was written.
TEST(Session, ReadsASampleFromBeforeTheStartOnce) {
  ml2rec::ManualClock clock;
  fake_xr::install();
  const std::string path = ::testing::TempDir() + "ml2rec_before" + std::to_string(getpid()) + ".vrs";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(test_config::Config().xr(test_config::kEyeGaze).apply(s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_start(s, path.c_str()), ML2REC_OK);
  clock.waitForSleepers(kThreads);
  const auto callsIn40Ms = [&] {
    const int64_t before = fake_xr::gTrackerCalls;
    clock.advanceMs(40);
    return fake_xr::gTrackerCalls - before;
  };
  const int64_t first = callsIn40Ms();
  clock.advanceMs(1000);
  EXPECT_NEAR(static_cast<double>(first), static_cast<double>(callsIn40Ms()), 12);
  EXPECT_EQ(ml2rec_session_stop(s), ML2REC_OK);
  ml2rec_session_destroy(s);
  std::remove(path.c_str());
}
