// App streams: what native configure refuses, what a write returns and counts, and what reaches the
// file (docs/api/c.md, App streams).
#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app_stream.h"
#include "fake_device_status.h"
#include "ml2rec/ml2rec.h"
#include "xr_recording.h"

namespace {

const char* const kTrial =
    R"({"fields": [{"name": "trial_id", "type": "i64"}, {"name": "target_in_world_m", "type": "f32[3]"},
                   {"name": "elapsed_s", "type": "f32"}, {"name": "phase", "type": "u8"}]})";

#pragma pack(push, 1)
struct Trial {
  int64_t trialId;
  float target[3];
  float elapsedS;
  uint8_t phase;
};
#pragma pack(pop)
static_assert(sizeof(Trial) == 25);

// `n` fields named f0, f1, ... of one type.
std::string fields(int n, const std::string& type) {
  std::string out;
  for (int i = 0; i < n; ++i) {
    out += std::string(i ? ", " : "") + R"({"name": "f)" + std::to_string(i) + R"(", "type": ")" + type + "\"}";
  }
  return "[" + out + "]";
}

std::string configWith(const std::string& appStreams) {
  return R"({"version": 1, "streams": {"stats": {}}, "app_streams": )" + appStreams + "}";
}

int32_t indexOf(ml2rec_session* s, const std::string& label) {
  for (int32_t i = 0; i < ml2rec_session_stream_count(s); ++i) {
    char name[64];
    ml2rec_session_stream_label(s, i, name, sizeof(name));
    if (label == name) return i;
  }
  return -1;
}

struct Refusal {
  std::string appStreams;
  std::string where;  // the start of what the error says
};

// One case per refusal; each names where in the document it is.
TEST(AppStreamDeclaration, NativeConfigureRefusesEachWrongOneAndCanBeCalledAgain) {
  const std::string ok = R"({"fields": [{"name": "x", "type": "f32"}]})";
  std::string seventeen;
  for (int i = 0; i < 17; ++i) seventeen += std::string(i ? ", " : "") + "\"app_s" + std::to_string(i) + "\": " + ok;
  const std::vector<Refusal> refusals = {
      {"[]", "app_streams: not an object"},
      {"{\"trial\": " + ok + "}", "app_streams.trial: an app stream's name is app_"},
      {"{\"app_Trial\": " + ok + "}", "app_streams.app_Trial: an app stream's name"},
      {"{\"app_" + std::string(33, 'a') + "\": " + ok + "}", "app_streams.app_aaaa"},
      {"{\"app_a\": " + ok + ", \"app_a\": " + ok + "}", "app_streams.app_a: given twice"},
      {"{" + seventeen + "}", "app_streams: more than 16 streams"},
      {R"({"app_a": 3})", "app_streams.app_a: not an object"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f32"}], "unit": "m"}})", "app_streams.app_a.unit: unknown"},
      {R"({"app_a": {}})", "app_streams.app_a.fields: missing"},
      {R"({"app_a": {"rate_hz": 0.05, "fields": [{"name": "x", "type": "f32"}]}})", "app_streams.app_a.rate_hz"},
      {R"({"app_a": {"rate_hz": 1001, "fields": [{"name": "x", "type": "f32"}]}})", "app_streams.app_a.rate_hz"},
      {R"({"app_a": {"rate_hz": "10", "fields": [{"name": "x", "type": "f32"}]}})", "app_streams.app_a.rate_hz"},
      {R"({"app_a": {"fields": []}})", "app_streams.app_a.fields: must be an array of 1 to 64"},
      {R"({"app_a": {"fields": )" + fields(65, "u8") + "}}", "app_streams.app_a.fields: must be an array of 1 to 64"},
      {R"({"app_a": {"fields": [{"name": "x"}]}})", "app_streams.app_a.fields[0].type: missing"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f32", "unit": "m"}]}})", "app_streams.app_a.fields[0].unit: unknown"},
      {R"({"app_a": {"fields": [{"name": "Phase", "type": "u8"}]}})", "app_streams.app_a.fields[0].name"},
      {R"({"app_a": {"fields": [{"name": ")" + std::string(49, 'a') + R"(", "type": "u8"}]}})", "app_streams.app_a.fields[0].name"},
      {R"({"app_a": {"fields": [{"name": "capture_timestamp_ns", "type": "i64"}]}})", "app_streams.app_a.fields[0].name: capture_timestamp_ns is the reader's own"},
      {R"({"app_a": {"fields": [{"name": "record_timestamp_s", "type": "f64"}]}})", "app_streams.app_a.fields[0].name: record_timestamp_s"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "bool"}]}})", "app_streams.app_a.fields[0].type"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f32[0]"}]}})", "app_streams.app_a.fields[0].type"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f32[65]"}]}})", "app_streams.app_a.fields[0].type"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f64[2]"}]}})", "app_streams.app_a.fields[0].type"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "u8"}, {"name": "y", "type": "i64"}]}})", "app_streams.app_a.fields[1]: fields come in order of falling alignment"},
      {R"({"app_a": {"fields": [{"name": "x", "type": "f32"}, {"name": "x", "type": "f32"}]}})", "app_streams.app_a.fields[1].name: the column x is there twice"},
      {R"({"app_a": {"fields": [{"name": "a", "type": "f32[2]"}, {"name": "a_1", "type": "f32"}]}})", "app_streams.app_a.fields[1].name: the column a_1 is there twice"},
      {R"({"app_a": {"fields": )" + fields(17, "f32[64]") + "}}", "app_streams.app_a.fields: the fields take 4352 bytes"},
  };
  for (const Refusal& r : refusals) {
    ml2rec_session* s = nullptr;
    ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_configure(s, configWith(r.appStreams).c_str()), ML2REC_ERR_INVALID_ARG) << r.where;
    EXPECT_EQ(std::string(ml2rec_last_error()).rfind("session_configure: " + r.where, 0), 0u)
        << ml2rec_last_error() << "\n  expected " << r.where;
    EXPECT_EQ(ml2rec_session_stream_count(s), 0);  // nothing was kept
    EXPECT_EQ(ml2rec_session_configure(s, configWith("{\"app_a\": " + ok + "}").c_str()), ML2REC_OK);
    ml2rec_session_destroy(s);
  }
}

TEST(AppStreamDeclaration, TakesTheLimitsAndNone) {
  std::string sixteen;
  for (int i = 0; i < 14; ++i) sixteen += "\"app_s" + std::to_string(i) + R"(": {"fields": [{"name": "x", "type": "u8"}]}, )";
  sixteen += R"("app_wide": {"rate_hz": 1000, "fields": )" + fields(16, "f32[64]") + "}, ";  // 4096 bytes
  sixteen += R"("app_many": {"rate_hz": 0.1, "fields": [{"name": "T_world_target_txyz_m", "type": "f32[3]"}, )" +
             fields(63, "u8").substr(1) + "}";
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_configure(s, configWith("{" + sixteen + "}").c_str()), ML2REC_OK) << ml2rec_last_error();
  EXPECT_EQ(ml2rec_session_stream_count(s), 17);  // stats, then the 16 in their order
  EXPECT_EQ(indexOf(s, "app_s0"), 1);
  EXPECT_EQ(indexOf(s, "app_many"), 16);
  ml2rec_session_destroy(s);
  for (const char* none : {R"({"version": 1, "streams": {"stats": {}}})", R"({"version": 1, "streams": {"stats": {}}, "app_streams": {}})"}) {
    ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_configure(s, none), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_stream_count(s), 1);
    ml2rec_session_destroy(s);
  }
}

TEST(AppStreamDeclaration, TheConfigurationTagIsTheCoresOwn) {
  ml2rec_session* s = nullptr;
  ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_set_tag(s, "config_json", "{}"), ML2REC_ERR_INVALID_ARG);
  ml2rec_session_destroy(s);
}

// A data record as it is in the file: its fixed data, which is the time then the payload.
struct Raw : vrs::RecordFormatStreamPlayer {
  std::vector<std::vector<uint8_t>> records;
  int64_t trialId = 0;
  std::vector<float> target;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA) return true;
    const auto& fixed = dl.getFixedData();
    records.emplace_back(fixed.begin(), fixed.end());
    if (auto* id = dl.findDataPieceValue<int64_t>("trial_id")) trialId = id->get();
    if (auto* t = dl.findDataPieceArray<float>("target_in_world_m", 3)) t->get(target);
    return true;
  }
};

std::vector<uint8_t> slot(int64_t tNs, const void* payload, size_t size) {
  std::vector<uint8_t> out(8 + size);
  std::memcpy(out.data(), &tNs, 8);
  std::memcpy(out.data() + 8, payload, size);
  return out;
}

class AppStreams : public XrRecording {
 protected:
  void begin(test_config::Config config = test_config::Config()) {
    create(config.stream("events").app("app_trial", kTrial));
    ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
    clock_.waitForSleepers(1);  // the housekeeping thread
    trial_ = indexOf(s_, "app_trial");
  }
  int write(const Trial& t, int64_t tNs = 0) { return ml2rec_app_stream_write(s_, trial_, tNs, &t, sizeof(t)); }
  ml2rec_stream_stats trialStats() {
    ml2rec_stream_stats st{};
    ml2rec_session_get_stats(s_, trial_, &st);
    return st;
  }
  int32_t trial_ = -1;
};

TEST_F(AppStreams, WritesEachRecordAsGivenAtItsTime) {
  begin();
  const int64_t t0 = ml2rec_clock_monotonic_ns();
  clock_.advanceMs(1000);
  const int64_t now = ml2rec_clock_monotonic_ns();
  const Trial a{7, {1.5f, -2.0f, 3.25f}, 0.5f, 2};
  const Trial b{std::numeric_limits<int64_t>::min(), {0, 0, 0}, -1.0f, 255};
  EXPECT_EQ(write(a), ML2REC_OK);              // stamped now
  EXPECT_EQ(write(b, now - 500000000), ML2REC_OK);  // its own time, before a's
  clock_.advanceMs(200);
  EXPECT_EQ(trialStats().frames_written, 2u);
  EXPECT_EQ(trialStats().last_t_ns, now);
  EXPECT_EQ(trialStats().state, ML2REC_STREAM_RUNNING);  // an event stream
  stop();
  const Raw r = read<Raw>("app_trial");
  ASSERT_EQ(r.records.size(), 2u);
  EXPECT_EQ(r.records[0], slot(now - 500000000, &b, sizeof(b)));  // in time order
  EXPECT_EQ(r.records[1], slot(now, &a, sizeof(a)));
  EXPECT_EQ(r.trialId, 7);
  EXPECT_EQ(r.target, (std::vector<float>{1.5f, -2.0f, 3.25f}));
  EXPECT_GT(now - 500000000, t0);
}

TEST_F(AppStreams, RefusesWhatItCannotTakeAndCountsNoneOfIt) {
  create(test_config::Config().stream("events").app("app_trial", kTrial));
  trial_ = indexOf(s_, "app_trial");
  const Trial t{1, {0, 0, 0}, 0, 0};
  EXPECT_EQ(write(t), ML2REC_ERR_STATE);  // configured, not started
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);  // the housekeeping thread
  const int64_t start = ml2rec_clock_monotonic_ns();
  clock_.advanceMs(500);
  const int64_t now = ml2rec_clock_monotonic_ns();
  EXPECT_EQ(ml2rec_app_stream_write(s_, indexOf(s_, "stats"), 0, &t, sizeof(t)), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_app_stream_write(s_, 99, 0, &t, sizeof(t)), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_app_stream_write(s_, -1, 0, &t, sizeof(t)), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_app_stream_write(s_, trial_, 0, &t, sizeof(t) - 1), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_app_stream_write(s_, trial_, 0, nullptr, sizeof(t)), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(write(t, now + 1000000001), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(write(t, now - 1000000001), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(write(t, start - 1), ML2REC_ERR_INVALID_ARG);  // within 1 s, before the start
  EXPECT_EQ(trialStats().frames_in, 0u);
  EXPECT_EQ(write(t, now + 1000000000), ML2REC_OK);
  EXPECT_EQ(write(t, start), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  EXPECT_EQ(write(t), ML2REC_ERR_STATE);
  EXPECT_EQ(write(t, start - 1), ML2REC_ERR_INVALID_ARG);  // a wrong time before the state
  int64_t asleep = -1;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  EXPECT_EQ(write(t), ML2REC_OK);
  EXPECT_EQ(trialStats().frames_in, 3u);
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  EXPECT_EQ(write(t), ML2REC_ERR_STATE);
  const ml2rec_stream_stats st = trialStats();
  EXPECT_EQ(st.frames_in, 3u);
  EXPECT_EQ(st.frames_written + st.frames_dropped, 3u);
  EXPECT_EQ(st.frames_written, 3u);  // the one a second ahead too: the writer holds it until due
  ml2rec_session_destroy(s_);
  s_ = nullptr;
  EXPECT_EQ(read<Raw>("app_trial").records.size(), 3u);
}

// After a sleep the records wait for the next file: none is admitted to this one.
TEST_F(AppStreams, AfterASleepNothingIsAdmittedToTheFile) {
  begin();
  const Trial t{1, {0, 0, 0}, 0, 0};
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock_.suspendNs(30000000000LL);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  ASSERT_GT(asleep, 0);
  EXPECT_EQ(write(t), ML2REC_ERR_STATE);
  // Another pause and resume, without a sleep, before the app stops this file: still none.
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  ASSERT_EQ(asleep, 0);
  EXPECT_EQ(write(t), ML2REC_ERR_STATE);
  EXPECT_EQ(ml2rec_session_stop_after_sleep(s_), ML2REC_OK);
  EXPECT_EQ(trialStats().frames_in, 0u);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
}

TEST_F(AppStreams, AStorageFaultSaysSo) {
  const fake_device_status::Reset reset;
  begin(test_config::Config().stream("device_status"));
  clock_.advanceMs(1000);
  fake_device_status::freeStorageOverride = 64LL << 20;
  clock_.advanceMs(5000);
  const Trial t{1, {0, 0, 0}, 0, 0};
  EXPECT_EQ(write(t), ML2REC_ERR_NO_SPACE);
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  EXPECT_EQ(write(t), ML2REC_ERR_NO_SPACE);  // the fault until the session ends, after the stop too
  EXPECT_EQ(trialStats().frames_in, 0u);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
}

TEST_F(AppStreams, AFullRingRefusesCountsTheDropAndKeepsTheRest) {
  begin();
  const Trial t{1, {0, 0, 0}, 0, 0};
  for (int i = 0; i < 256; ++i) ASSERT_EQ(write(t), ML2REC_OK) << i;  // no drain: the clock stands
  EXPECT_EQ(write(t), ML2REC_ERR_FULL);
  EXPECT_EQ(trialStats().frames_in, 257u);
  EXPECT_EQ(trialStats().frames_dropped, 1u);
  clock_.advanceMs(100);
  EXPECT_EQ(trialStats().frames_written, 256u);
  EXPECT_EQ(write(t), ML2REC_OK);  // drained: room again
  stop();
  EXPECT_EQ(read<Raw>("app_trial").records.size(), 257u);
}

// A record that reaches the writer too old to be written in order is dropped, never given a new time.
// The drain comes every 100 ms, so only a stalled one meets such a record: the stream is driven here.
TEST(AppStream, ARecordTooOldWhenDrainedIsDroppedAndCounted) {
  ml2rec::AppStreamDeclaration d;
  d.name = "app_x";
  d.fields = {{"n", ml2rec::AppType::kU32, 1}};
  ml2rec::AppStream stream(d);
  ASSERT_EQ(stream.start(), ML2REC_OK);
  const uint32_t n = 1;
  ASSERT_EQ(stream.push(1000000000, &n), ML2REC_OK);
  stream.drainRing(1000000000 + ml2rec::AppStream::kMaxAgeNs + 1, 256);
  EXPECT_EQ(stream.counters().framesIn, 1u);
  EXPECT_EQ(stream.counters().framesDropped, 1u);
  EXPECT_EQ(stream.counters().framesWritten, 0u);
}

TEST(AppStream, HasRingsOfAtMost64KiBOfPayload) {
  EXPECT_EQ(ml2rec::AppStream::slotsFor(1), 256u);
  EXPECT_EQ(ml2rec::AppStream::slotsFor(256), 256u);
  EXPECT_EQ(ml2rec::AppStream::slotsFor(257), 255u);
  EXPECT_EQ(ml2rec::AppStream::slotsFor(4096), 16u);
}

// A periodic stream's gaps and newest time go by the records' times, not by the order they came in.
TEST_F(AppStreams, GapsGoByTime) {
  create(test_config::Config().stream("events").app(
      "app_tick", R"({"rate_hz": 10, "fields": [{"name": "n", "type": "u32"}]})"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);  // the housekeeping thread
  const int32_t tick = indexOf(s_, "app_tick");
  clock_.advanceMs(1000);
  const int64_t now = ml2rec_clock_monotonic_ns();
  ml2rec_stream_stats st{};
  ml2rec_session_get_stats(s_, tick, &st);
  EXPECT_EQ(st.state, ML2REC_STREAM_WAITING);  // periodic: waiting for its first record, never late
  for (int64_t ms : {300, 100, 200, 0}) {
    const uint32_t n = static_cast<uint32_t>(ms);
    ASSERT_EQ(ml2rec_app_stream_write(s_, tick, now - 400000000 + ms * 1000000, &n, 4), ML2REC_OK);
  }
  clock_.advanceMs(100);
  ml2rec_session_get_stats(s_, tick, &st);
  EXPECT_EQ(st.frames_written, 4u);
  EXPECT_EQ(st.gaps, 0u);
  EXPECT_EQ(st.last_t_ns, now - 100000000);
  EXPECT_EQ(st.state, ML2REC_STREAM_RUNNING);
}

// Writers on many threads, and a stop among them: every record written is one a writer was told was
// admitted, each once, and every admitted one is counted as written or dropped.
TEST_F(AppStreams, ManyWritersAndAStopLoseNothingUncounted) {
  begin();
  struct Payload {
    int64_t id;
    float target[3];
    float elapsedS;
    uint8_t phase;
  };
  constexpr int kWriters = 4, kEach = 3000;
  std::atomic<bool> go{false};
  std::vector<std::vector<int64_t>> admitted(kWriters);
  std::vector<int> full(kWriters, 0), refused(kWriters, 0);
  std::vector<std::thread> writers;
  for (int w = 0; w < kWriters; ++w) {
    writers.emplace_back([&, w] {
      while (!go) std::this_thread::yield();
      for (int i = 0; i < kEach; ++i) {
        const Trial t{w * 100000 + i, {0, 0, 0}, 0, 0};
        const int status = write(t);
        if (status == ML2REC_OK) admitted[w].push_back(t.trialId);
        else if (status == ML2REC_ERR_FULL) ++full[w];
        else ++refused[w];
      }
    });
  }
  go = true;
  for (int step = 0; step < 20; ++step) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);  // the writers may still be writing
  for (auto& w : writers) w.join();
  uint64_t ok = 0, dropped = 0;
  std::set<int64_t> told;
  for (int w = 0; w < kWriters; ++w) {
    ok += admitted[w].size();
    dropped += full[w];
    told.insert(admitted[w].begin(), admitted[w].end());
  }
  const ml2rec_stream_stats st = trialStats();
  EXPECT_EQ(st.frames_in, ok + dropped);
  EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
  const Raw r = read<Raw>("app_trial");
  EXPECT_EQ(r.records.size(), st.frames_written);
  std::set<int64_t> inFile;
  for (const auto& rec : r.records) {
    int64_t id;
    std::memcpy(&id, rec.data() + 8, 8);
    EXPECT_TRUE(inFile.insert(id).second) << id;  // once
    EXPECT_EQ(told.count(id), 1u) << id;          // one a writer was told was admitted
  }
}

}  // namespace
