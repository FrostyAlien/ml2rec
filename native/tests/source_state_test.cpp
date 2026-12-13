// The sources' states: the bounded ring they go through, the changes a stream may note, and what a
// recording holds of them (docs/format.md, source_state).
#include <gtest/gtest.h>

#include <rapidjson/document.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "mpsc_ring.h"
#include "source_state.h"
#include "video_stream.h"
#include "xr_recording.h"

namespace ml2rec {
namespace {

TEST(MpscRing, RefusesWhenFullAndLeavesItAsItWas) {
  MpscRing ring;
  ring.init(4, 8);
  for (uint64_t i = 0; i < 4; ++i) {
    EXPECT_EQ(ring.push(&i, 8, nullptr, 0, 4), MpscRing::Push::kOk);
  }
  const uint64_t extra = 99;
  EXPECT_EQ(ring.push(&extra, 8, nullptr, 0, 4), MpscRing::Push::kFull);
  for (uint64_t i = 0; i < 4; ++i) {
    const unsigned char* slot = ring.front();
    ASSERT_NE(slot, nullptr);
    uint64_t v = 0;
    std::memcpy(&v, slot, 8);
    EXPECT_EQ(v, i);
    ring.pop();
  }
  EXPECT_EQ(ring.front(), nullptr);
}

TEST(MpscRing, WrapsAroundAndJoinsTwoPartsInOneSlot) {
  MpscRing ring;
  ring.init(3, 12);  // not a power of two
  for (uint32_t i = 0; i < 10; ++i) {
    const uint64_t time = i;
    const uint32_t payload = 1000 + i;
    ASSERT_EQ(ring.push(&time, 8, &payload, 4, 4), MpscRing::Push::kOk);
    const unsigned char* slot = ring.front();
    ASSERT_NE(slot, nullptr);
    uint64_t t = 0;
    uint32_t p = 0;
    std::memcpy(&t, slot, 8);
    std::memcpy(&p, slot + 8, 4);
    EXPECT_EQ(t, i);
    EXPECT_EQ(p, 1000 + i);
    ring.pop();
  }
}

// Every value offered by four threads arrives once, or was refused and counted.
TEST(MpscRing, ManyWritersOneReaderLoseNothingTheyWereToldWasTaken) {
  MpscRing ring;
  ring.init(64, 8);
  constexpr int kWriters = 4;
  constexpr uint64_t kEach = 20000;
  std::atomic<uint64_t> refused{0};
  std::atomic<int> done{0};
  std::vector<std::thread> writers;
  for (int w = 0; w < kWriters; ++w) {
    writers.emplace_back([&, w] {
      for (uint64_t i = 0; i < kEach; ++i) {
        const uint64_t v = static_cast<uint64_t>(w) << 32 | i;
        if (ring.push(&v, 8, nullptr, 0, 8) != MpscRing::Push::kOk) ++refused;
      }
      ++done;
    });
  }
  std::set<uint64_t> seen;
  std::vector<uint64_t> lastOf(kWriters, 0);
  std::vector<bool> any(kWriters, false);
  while (true) {
    const bool finished = done.load() == kWriters;
    while (const unsigned char* slot = ring.front()) {
      uint64_t v = 0;
      std::memcpy(&v, slot, 8);
      ring.pop();
      EXPECT_TRUE(seen.insert(v).second);
      const int w = static_cast<int>(v >> 32);
      if (any[w]) EXPECT_GT(v & 0xffffffff, lastOf[w]);  // each writer's in its order
      any[w] = true;
      lastOf[w] = v & 0xffffffff;
    }
    if (finished) break;
  }
  for (auto& t : writers) t.join();
  EXPECT_EQ(seen.size() + refused.load(), kWriters * kEach);
}

class Sourced : public ::testing::Test {
 protected:
  Sourced() : stream_(config()) {
    stream_.setBacklog(&backlog_);
    stream_.setConfigTime(monotonicNs());
    stream_.setSourceNotes(&notes_, 3);
  }
  static VideoConfig config() {
    VideoConfig c;
    c.source = VideoSource::kEncoded;
    c.width = 64;
    c.height = 48;
    c.fps = 30;
    return c;
  }
  std::vector<std::string> taken() {
    std::vector<std::string> out;
    SourceNote n;
    while (notes_.pop(&n)) {
      EXPECT_EQ(n.stream, 3);
      out.push_back(std::string(sourceStateName(n.state)) + " " + sourceReasonName(n.reason) + " " +
                    n.detail);
    }
    return out;
  }

  std::atomic<uint64_t> queueBytes_{0};
  WriterBacklog backlog_{{1000, 2000}, 2000000000LL, [this] { return queueBytes_.load(); }};
  SourceNotes notes_;
  VideoStream stream_;
};

TEST_F(Sourced, NotesOnlyTheChangesItMayMakeAndTheStatsFollow) {
  stream_.sourceReady();  // not opening: no change
  stream_.sourceOpening();
  stream_.sourceOpening();  // already opening: no change
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
  stream_.sourceReady();
  stream_.sourceReady();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);  // until its first sample
  stream_.fail(kSourceError, "-2");
  stream_.fail();
  stream_.sourceReady();  // a failed source turns ready only through opening
  ml2rec_stream_stats st{};
  stream_.counters().fill(&st);
  EXPECT_EQ(st.state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(st.reason, static_cast<uint32_t>(ML2REC_SOURCE_REASON_ERROR));
  stream_.sourceOpening();  // a camera that the resume reopens
  stream_.counters().fill(&st);
  EXPECT_EQ(st.state, ML2REC_STREAM_WAITING);
  EXPECT_EQ(st.reason, 0u);
  EXPECT_EQ(taken(), (std::vector<std::string>{"opening  ", "ready  ", "failed error -2", "opening  "}));
}

// Unavailable only from the start, and final.
TEST_F(Sourced, ASkippedSourceIsUnavailableAndStaysSo) {
  stream_.skip("android.permission.CAMERA");
  stream_.noteSkipped();
  stream_.sourceOpening();
  stream_.sourceReady();
  stream_.fail();
  ml2rec_stream_stats st{};
  stream_.counters().fill(&st);
  EXPECT_EQ(st.state, ML2REC_STREAM_UNAVAILABLE);
  EXPECT_EQ(st.reason, static_cast<uint32_t>(ML2REC_SOURCE_REASON_PERMISSION_MISSING));
  EXPECT_EQ(taken(), (std::vector<std::string>{"unavailable permission_missing android.permission.CAMERA"}));
}

TEST_F(Sourced, AFullQueueLosesTheNoteAndCountsIt) {
  for (size_t i = 0; i <= SourceNotes::kCapacity / 2; ++i) {
    stream_.sourceOpening();
    stream_.fail();
  }
  EXPECT_EQ(notes_.lost(), 2u);  // 66 notes, 64 slots
  EXPECT_EQ(taken().size(), SourceNotes::kCapacity);
}

// The first-sample timer starts when the source begins to open, and again at each reopen.
TEST_F(Sourced, IsLateItsBoundAfterItsSourceBeganToOpen) {
  stream_.sourceOpening();
  const int64_t t = monotonicNs();
  EXPECT_FALSE(stream_.firstSampleLate(t + kCallerVideoFirstSampleNs - 1000000));  // an encoded video
  EXPECT_TRUE(stream_.firstSampleLate(t + kCallerVideoFirstSampleNs + 1000000));
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_LATE);
  stream_.fail();
  stream_.sourceOpening();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
  EXPECT_FALSE(stream_.firstSampleLate(monotonicNs() + kCallerVideoFirstSampleNs - 1000000));
}

// A source that turns ready after its stream was late leaves it late, and it is not late twice.
TEST_F(Sourced, ASlowOpenIsLateOnce) {
  stream_.sourceOpening();
  const int64_t t = monotonicNs();
  EXPECT_TRUE(stream_.firstSampleLate(t + kCallerVideoFirstSampleNs + 1000000));
  stream_.sourceReady();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_LATE);
  EXPECT_FALSE(stream_.firstSampleLate(t + kCallerVideoFirstSampleNs + 2000000000));
}

// Once the file failed, a change of the source is still noted, but the live state stays FAILED.
TEST_F(Sourced, AFileFailureKeepsTheLiveStateFailed) {
  stream_.sourceOpening();
  stream_.markFailed();
  stream_.sourceReady();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_FAILED);
  EXPECT_EQ(taken(), (std::vector<std::string>{"opening  ", "ready  "}));
}

// A frame queued while the camera opens again does not make it look running.
TEST_F(Sourced, AFrameWhileOpeningDoesNotRunTheStream) {
  stream_.sourceOpening();
  stream_.start();  // an encoded source is ready at once
  const std::vector<uint8_t> key = {0, 0, 0, 1, 32 << 1, 1};
  FrameMeta meta;
  int64_t t = monotonicNs() + 1000000;
  meta.captureTNs = t;
  stream_.writeEncoded(key.data(), key.size(), true, t / 1000, meta);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_RUNNING);
  stream_.fail();
  stream_.sourceOpening();  // the resume reopens it
  t += 33333333;
  meta.captureTNs = t;
  stream_.writeEncoded(key.data(), key.size(), true, t / 1000, meta);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
}

TEST(SourceStateJson, EscapesTheDetail) {
  SourceNote n;
  n.state = SourceState::kFailed;
  n.reason = kSourceError;
  n.observedNs = 5;
  std::strcpy(n.detail, "a \"b\"\n");
  rapidjson::Document d;
  d.Parse(sourceStateJson("hand_left", n).c_str());
  ASSERT_FALSE(d.HasParseError());
  EXPECT_STREQ(d["detail"].GetString(), "a \"b\"\n");
  EXPECT_STREQ(d["state"].GetString(), "failed");
  EXPECT_EQ(d["observed_ns"].GetInt64(), 5);
}

struct Recorded : vrs::RecordFormatStreamPlayer {
  std::vector<rapidjson::Document> states;
  std::vector<std::string> others;  // the recorder's other events
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA || dl.findDataPieceValue<uint8_t>("kind")->get() != 4) {
      return true;
    }
    const std::string name = dl.findDataPieceString("name")->get();
    const std::string payload = dl.findDataPieceString("payload_json")->get();
    if (name == "source_state") {
      states.emplace_back();
      states.back().Parse(payload.c_str());
    } else {
      others.push_back(name);
    }
    return true;
  }
};

class SourceStates : public XrRecording {};

// Every stream whose source the core opens says so, in well-formed records; those the recorder
// writes say nothing.
TEST_F(SourceStates, ARecordingHoldsEachSourcesStates) {
  create(test_config::Config()
             .xr(test_config::kEyeGaze | test_config::kHeadPose | test_config::kTimePairs |
                 test_config::kWorldSpace)
             .stream("events"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(2);
  clock_.advanceMs(1500);
  EXPECT_EQ(stats("world_space").state, ML2REC_STREAM_RUNNING);  // an event stream: ready, it runs
  stop();
  const Recorded r = read<Recorded>("events");
  std::map<std::string, std::vector<std::string>> by;
  for (const auto& d : r.states) {
    ASSERT_TRUE(d.IsObject());
    for (const char* key : {"stream", "state", "reason", "detail"}) ASSERT_TRUE(d[key].IsString()) << key;
    ASSERT_TRUE(d["observed_ns"].IsInt64());
    EXPECT_GT(d["observed_ns"].GetInt64(), 0);
    by[d["stream"].GetString()].push_back(d["state"].GetString());
  }
  for (const char* stream : {"eye_gaze", "head_pose", "world_space"}) {
    EXPECT_EQ(by[stream], (std::vector<std::string>{"opening", "ready"})) << stream;
  }
  for (const char* stream : {"events", "stats", "time_XR_TIME"}) EXPECT_EQ(by.count(stream), 0u);
  EXPECT_EQ(std::count(r.others.begin(), r.others.end(), "source_notes_lost"), 0);  // none lost
}

int32_t indexOf(ml2rec_session* s, const std::string& label) {
  for (int32_t i = 0; i < ml2rec_session_stream_count(s); ++i) {
    char name[64];
    ml2rec_session_stream_label(s, i, name, sizeof(name));
    if (label == name) return i;
  }
  return -1;
}

struct Counted : vrs::RecordFormatStreamPlayer {
  int data = 0;
  uint32_t width = 99;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::DATA) ++data;
    if (r.recordType == vrs::Record::Type::CONFIGURATION) {
      if (auto* w = dl.findDataPieceValue<uint32_t>("image_width")) width = w->get();
    }
    return true;
  }
};

// A stream left out keeps its place in the file, empty, and says why from the start.
TEST_F(SourceStates, ASkippedStreamIsUnavailableFromTheStartAndNeverOpens) {
  create(test_config::Config()
             .xr(test_config::kEyeGaze | test_config::kHeadPose | test_config::kTimePairs)
             .stream("events")
             .video(test_config::kCv, "encoded"));
  EXPECT_EQ(ml2rec_session_set_tag(s_, "config_json", "{}"), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_skip_stream(s_, "eye_gaze", "com.magicleap.permission.EYE_TRACKING"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_skip_stream(s_, "rgb_cv", "android.permission.CAMERA"), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_skip_stream(s_, "events", "x"), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_skip_stream(s_, "rgb_mr", "x"), ML2REC_ERR_INVALID_ARG);
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_skip_stream(s_, "head_pose", "x"), ML2REC_ERR_STATE);
  clock_.waitForSleepers(2);
  clock_.advanceMs(3000);
  ml2rec_stream_stats eye = stats("eye_gaze");
  EXPECT_EQ(eye.state, ML2REC_STREAM_UNAVAILABLE);
  EXPECT_EQ(eye.reason, 1u);
  EXPECT_EQ(eye.frames_in, 0u);
  EXPECT_EQ(stats("rgb_cv").reason, 1u);
  EXPECT_EQ(stats("head_pose").state, ML2REC_STREAM_RUNNING);
  ml2rec_gaze_sample gaze{};
  EXPECT_EQ(ml2rec_session_latest_gaze(s_, &gaze), ML2REC_ERR_UNSUPPORTED);
  std::vector<uint8_t> key(200, 0);
  key[3] = 1;
  key[4] = 32 << 1;
  ml2rec_encoded_frame f{};
  f.capture_t_ns = ml2rec_clock_monotonic_ns();
  f.data = key.data();
  f.size = static_cast<uint32_t>(key.size());
  f.is_keyframe = 1;
  EXPECT_EQ(ml2rec_video_write_encoded(s_, indexOf(s_, "rgb_cv"), &f), ML2REC_ERR_STATE);
  stop();
  const Recorded r = read<Recorded>("events");
  std::vector<std::string> eyeStates, cvStates;
  for (const auto& d : r.states) {
    const std::string line = std::string(d["state"].GetString()) + " " + d["reason"].GetString() + " " +
                             d["detail"].GetString();
    if (std::string(d["stream"].GetString()) == "eye_gaze") eyeStates.push_back(line);
    if (std::string(d["stream"].GetString()) == "rgb_cv") cvStates.push_back(line);
  }
  EXPECT_EQ(eyeStates, (std::vector<std::string>{
                           "unavailable permission_missing com.magicleap.permission.EYE_TRACKING"}));
  EXPECT_EQ(cvStates, (std::vector<std::string>{"unavailable permission_missing android.permission.CAMERA"}));
  EXPECT_EQ(read<Counted>("eye_gaze").data, 0);
  const Counted cv = read<Counted>("rgb_cv");
  EXPECT_EQ(cv.data, 0);
  EXPECT_EQ(cv.width, 0u);
}

// A start refused before anything runs forgets the skips: the retry skips what is missing then.
TEST_F(SourceStates, ARefusedStartForgetsItsSkips) {
  const auto config = test_config::Config().xr(test_config::kHeadPose | test_config::kTimePairs);
  create(config);
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);  // holds the one recording
  ml2rec_session* other = nullptr;
  ASSERT_EQ(ml2rec_session_create(&other), ML2REC_OK);
  ASSERT_EQ(config.apply(other), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_skip_stream(other, "head_pose", "x"), ML2REC_OK);
  const std::string otherPath = path_ + ".other.vrs";
  EXPECT_EQ(ml2rec_session_start(other, otherPath.c_str()), ML2REC_ERR_STATE);
  stop();
  ASSERT_EQ(ml2rec_session_start(other, otherPath.c_str()), ML2REC_OK);  // granted meanwhile
  ml2rec_stream_stats st{};
  ml2rec_session_get_stats(other, indexOf(other, "head_pose"), &st);
  EXPECT_NE(st.state, ML2REC_STREAM_UNAVAILABLE);
  EXPECT_EQ(st.reason, 0u);
  EXPECT_EQ(ml2rec_session_stop(other), ML2REC_OK);
  ml2rec_session_destroy(other);
  std::remove(otherPath.c_str());
}

}  // namespace
}  // namespace ml2rec
