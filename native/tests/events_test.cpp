#include <algorithm>
#include <cstring>
#include <set>
#include <string_view>
#include <thread>

#include "no_alloc.h"
#include "streams.h"
#include "writer_backlog.h"
#include "xr_recording.h"

namespace {

struct Events : vrs::RecordFormatStreamPlayer {
  struct Event {
    double recordTime;
    int64_t t, written, span;
    int kind;
    std::string name, payload;
  };
  std::vector<Event> all;  // but the sources' states, which source_state_test tells
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA ||
        dl.findDataPieceString("name")->get().rfind("source_", 0) == 0) {
      return true;
    }
    const auto time = [&](const char* label) { return dl.findDataPieceValue<int64_t>(label)->get(); };
    const auto text = [&](const char* label) { return dl.findDataPieceString(label)->get(); };
    all.push_back({r.timestamp, time("capture_timestamp_ns"), time("write_timestamp_ns"), time("span_id"),
                   dl.findDataPieceValue<uint8_t>("kind")->get(), text("name"), text("payload_json")});
    return true;
  }
};

class EventsTest : public XrRecording {
 protected:
  void start() {
    create(test_config::Config().stream("events"));
    ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
    clock_.waitForSleepers(1);
    clock_.advanceMs(3000);
  }
};

// A stream with no sample long after the start is late, and the events say so once: a camera after
// 5 s, the rest after 2 s. Its first sample makes it run.
TEST_F(EventsTest, AVideoWithNoFrameIsLateAfterFiveSecondsAndSaysSoOnce) {
  create(test_config::Config().stream("events").video(test_config::kCv, "encoded"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);
  clock_.advanceMs(4500);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_WAITING);
  clock_.advanceMs(1000);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_LATE);
  clock_.advanceMs(3000);
  int32_t video = -1;
  for (int32_t i = 0; i < ml2rec_session_stream_count(s_); ++i) {
    char name[64];
    ml2rec_session_stream_label(s_, i, name, sizeof(name));
    if (std::string(name) == "rgb_cv") video = i;
  }
  std::vector<uint8_t> key(200, 0);
  key[3] = 1;
  key[4] = 32 << 1;  // a VPS: H.265's keyframe begins with one
  ml2rec_encoded_frame f{};
  f.capture_t_ns = ml2rec_clock_monotonic_ns();
  f.data = key.data();
  f.size = static_cast<uint32_t>(key.size());
  f.is_keyframe = 1;
  ASSERT_EQ(ml2rec_video_write_encoded(s_, video, &f), ML2REC_OK);
  EXPECT_EQ(stats("rgb_cv").state, ML2REC_STREAM_RUNNING);
  stop();
  std::vector<std::string> late;
  for (const auto& e : read<Events>("events").all) {
    if (e.name == "first_sample_late") late.push_back(e.payload);
  }
  EXPECT_EQ(late, std::vector<std::string>{"{\"stream\": \"rgb_cv\", \"waited_s\": 5.000}"});
}

TEST_F(EventsTest, RecordsMarksSpansAndStates) {
  start();
  const int64_t now = ml2rec_clock_monotonic_ns();
  EXPECT_EQ(ml2rec_session_mark(s_, "stimulus", "{\"n\": 1}", now + 20000000), ML2REC_OK);
  int64_t outer = 0, inner = 0;
  EXPECT_EQ(ml2rec_session_begin_span(s_, "trial", nullptr, 0, &outer), ML2REC_OK);
  clock_.advanceMs(10);
  EXPECT_EQ(ml2rec_session_begin_span(s_, "trial", "{}", 0, &inner), ML2REC_OK);
  EXPECT_NE(outer, inner);
  clock_.advanceMs(30);
  EXPECT_EQ(ml2rec_session_end_span(s_, outer, "{\"ok\": true}", 0), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_note_state(s_, "pause", nullptr), ML2REC_OK);
  EXPECT_EQ(stats("events").frames_written, 5u);
  stop();
  const auto all = read<Events>("events").all;
  ASSERT_EQ(all.size(), 5u);
  EXPECT_TRUE(std::is_sorted(all.begin(), all.end(),
                             [](const auto& a, const auto& b) { return a.recordTime < b.recordTime; }));
  const auto check = [&](size_t i, int kind, int64_t t, int64_t written, int64_t span, const char* name,
                         const char* payload) {
    EXPECT_EQ(all[i].kind, kind) << i;
    EXPECT_EQ(all[i].t, t) << i;
    EXPECT_EQ(all[i].written, written) << i;
    EXPECT_EQ(all[i].span, span) << i;
    EXPECT_EQ(all[i].name, name) << i;
    EXPECT_EQ(all[i].payload, payload) << i;
    EXPECT_NEAR(all[i].recordTime, static_cast<double>(t) * 1e-9, 1e-6) << i;
  };
  check(0, 1, now, now, outer, "trial", "");
  check(1, 1, now + 10000000, now + 10000000, inner, "trial", "{}");
  check(2, 0, now + 20000000, now, 0, "stimulus", "{\"n\": 1}");  // its time, not when it was written
  check(3, 2, now + 40000000, now + 40000000, outer, "trial", "{\"ok\": true}");
  check(4, 3, now + 40000000, now + 40000000, 0, "pause", "");
}

TEST_F(EventsTest, RefusesWhatIsOutOfLimits) {
  start();
  const int64_t now = ml2rec_clock_monotonic_ns(), second = 1000000000;
  const auto mark = [&](const std::string& name, const std::string& payload, int64_t t) {
    return ml2rec_session_mark(s_, name.c_str(), payload.c_str(), t);
  };
  EXPECT_EQ(mark("a", "", now - second), ML2REC_OK);
  EXPECT_EQ(mark("a", "", now + second), ML2REC_OK);
  EXPECT_EQ(mark(std::string(256, 'a'), '"' + std::string(65534, 'b') + '"', 0), ML2REC_OK);
  EXPECT_EQ(mark("a", "", now - second - 1), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(mark("a", "", now + second + 1), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(mark("", "", 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(mark(std::string(257, 'a'), "", 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(mark("a", '"' + std::string(65535, 'b') + '"', 0), ML2REC_ERR_INVALID_ARG);
  int64_t id = 0;
  ASSERT_EQ(ml2rec_session_begin_span(s_, "a", nullptr, 0, &id), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_end_span(s_, id + 1, nullptr, 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_end_span(s_, id, nullptr, now - 2 * second), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_end_span(s_, id, nullptr, 0), ML2REC_OK);  // it was still open
  EXPECT_EQ(ml2rec_session_end_span(s_, id, nullptr, 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(stats("events").frames_written, 5u);
}

// A reader could not parse it.
TEST_F(EventsTest, RefusesAPayloadThatIsNotJson) {
  start();
  for (const char* bad : {"A", "{", "{} x", "[1,]", "{\"a\": NaN}", "'a'"}) {
    EXPECT_EQ(ml2rec_session_mark(s_, "a", bad, 0), ML2REC_ERR_INVALID_ARG) << bad;
    int64_t id = 0;
    EXPECT_EQ(ml2rec_session_begin_span(s_, "a", bad, 0, &id), ML2REC_ERR_INVALID_ARG) << bad;
    EXPECT_EQ(ml2rec_session_note_state(s_, "a", bad), ML2REC_ERR_INVALID_ARG) << bad;
  }
  int64_t id = 0;
  ASSERT_EQ(ml2rec_session_begin_span(s_, "a", nullptr, 0, &id), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_end_span(s_, id, "A", 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_end_span(s_, id, "{}", 0), ML2REC_OK);
  for (const char* good : {"", "1", "\"A\"", " {\"a\": [1, 2.5, null, true]} ", "[]"}) {
    EXPECT_EQ(ml2rec_session_mark(s_, "a", good, 0), ML2REC_OK) << good;
  }
  EXPECT_EQ(stats("events").frames_written, 7u);
}

TEST_F(EventsTest, AreNotLostWhenThereAreNone) {
  start();  // 3 s
  EXPECT_EQ(stats("events").state, ML2REC_STREAM_RUNNING);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, 0), ML2REC_OK);
  clock_.advanceMs(5000);
  EXPECT_EQ(stats("events").state, ML2REC_STREAM_RUNNING);
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  EXPECT_EQ(stats("events").state, ML2REC_STREAM_IDLE);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
}

TEST_F(EventsTest, RefusesATimeBeforeTheStart) {
  create(test_config::Config().stream("events"));
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  clock_.waitForSleepers(1);
  const int64_t started = ml2rec_clock_monotonic_ns();
  clock_.advanceMs(10);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, started - 1), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, started), ML2REC_OK);
}

TEST_F(EventsTest, AreTakenOnlyWhileRecording) {
  create(test_config::Config().stream("events"));
  int64_t id = 0;
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, 0), ML2REC_ERR_STATE);
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_begin_span(s_, "a", nullptr, 0, &id), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, 0), ML2REC_ERR_STATE);
  EXPECT_EQ(ml2rec_session_end_span(s_, id, nullptr, 0), ML2REC_ERR_STATE);
  ml2rec_session_destroy(s_);
  s_ = nullptr;
}

TEST_F(EventsTest, AreRefusedWhereTheyAreNotRecorded) {
  create(test_config::Config());
  ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", nullptr, 0), ML2REC_ERR_UNSUPPORTED);
}

// An app that never ends its spans cannot take all the memory.
TEST_F(EventsTest, OpenSpansHaveALimit) {
  constexpr uint64_t kMaxOpen = 4096;
  start();
  int64_t first = 0, id = 0;
  for (uint64_t i = 0; i < kMaxOpen; ++i) {
    ASSERT_EQ(ml2rec_session_begin_span(s_, "trial", nullptr, 0, &id), ML2REC_OK);
    if (i == 0) first = id;
  }
  EXPECT_EQ(ml2rec_session_begin_span(s_, "trial", nullptr, 0, &id), ML2REC_ERR_FULL);
  EXPECT_EQ(ml2rec_session_mark(s_, "still", nullptr, 0), ML2REC_OK);
  const ml2rec_stream_stats st = stats("events");
  EXPECT_EQ(st.frames_in, kMaxOpen + 2);
  EXPECT_EQ(st.frames_dropped, 1u);
  EXPECT_EQ(ml2rec_session_end_span(s_, first, nullptr, 0), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_begin_span(s_, "trial", nullptr, 0, &id), ML2REC_OK);
  stop();
}

TEST_F(EventsTest, ComeFromAnyThread) {
  start();
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 100; ++i) {
        int64_t id = 0;
        EXPECT_EQ(ml2rec_session_begin_span(s_, "a", "{}", 0, &id), ML2REC_OK);
        EXPECT_EQ(ml2rec_session_end_span(s_, id, nullptr, 0), ML2REC_OK);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  stop();
  const auto all = read<Events>("events").all;
  EXPECT_EQ(all.size(), 800u);
  std::set<int64_t> ids;
  for (const auto& e : all) ids.insert(e.span);
  EXPECT_EQ(ids.size(), 400u);
}

TEST(EventJsonValidation, UsesStackBufferWithoutHeapFallbackForTypicalAndNestedJson) {
  const std::string nested40 = std::string(40, '[') + "1" + std::string(40, ']');
  const std::string nested200 = std::string(200, '[') + "1" + std::string(200, ']');
  const char embeddedNul[] = "{}\0x";

  {
    const ml2rec::test::ScopedNoAlloc noAlloc;
    uint64_t fallbacks = 99;
    EXPECT_TRUE(ml2rec::EventStream::validateJson(
        "{\"trial\": 42, \"ok\": true, \"tags\": [\"a\", \"b\"]}", &fallbacks));
    EXPECT_EQ(fallbacks, 0u);

    EXPECT_TRUE(ml2rec::EventStream::validateJson(nested40, &fallbacks));
    EXPECT_EQ(fallbacks, 0u);

    EXPECT_FALSE(ml2rec::EventStream::validateJson("{} x", &fallbacks));
    EXPECT_EQ(fallbacks, 0u);

    EXPECT_FALSE(ml2rec::EventStream::validateJson(
        std::string_view(embeddedNul, sizeof(embeddedNul) - 1), &fallbacks));
    EXPECT_EQ(fallbacks, 0u);

    EXPECT_FALSE(ml2rec::EventStream::validateJson("\"\xff\"", &fallbacks));
    EXPECT_EQ(fallbacks, 0u);
    EXPECT_EQ(noAlloc.allocations(), 0u);
  }

  // Deep nesting beyond the 1024 B stack pool still validates cleanly via heap fallback.
  uint64_t fallbacks = 0;
  EXPECT_TRUE(ml2rec::EventStream::validateJson(nested200, &fallbacks));
  EXPECT_GT(fallbacks, 0u);
}

TEST_F(EventsTest, InvalidArgumentsDoNotIncrementFramesIn) {
  start();
  const int64_t now = ml2rec_clock_monotonic_ns();
  int64_t id = 0;
  EXPECT_EQ(ml2rec_session_mark(s_, "", "{}", 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", "{bad", 0), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_mark(s_, "a", "{}", now + 2000000000LL), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_begin_span(s_, "a", "{bad", 0, &id), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ml2rec_session_end_span(s_, 999, "{}", 0), ML2REC_ERR_INVALID_ARG);
  const ml2rec_stream_stats st = stats("events");
  EXPECT_EQ(st.frames_in, 0u);
  EXPECT_EQ(st.frames_written, 0u);
  EXPECT_EQ(st.frames_dropped, 0u);
}

TEST_F(EventsTest, OpenSpanTableCopiesNameAndDoesNotAliasModuloCapacity) {
  start();
  char mutableName[32] = "alpha";
  int64_t first = 0;
  ASSERT_EQ(ml2rec_session_begin_span(s_, mutableName, "{}", 0, &first), ML2REC_OK);
  std::strcpy(mutableName, "ZZZZZ");

  // Advance span IDs by kMaxOpenSpans (4096) while `first` remains open so the wrapped span
  // shares the same (id % 4096) residue as `first`.
  for (size_t i = 0; i < ml2rec::EventStream::kMaxOpenSpans - 1; ++i) {
    int64_t tmp = 0;
    ASSERT_EQ(ml2rec_session_begin_span(s_, "other", nullptr, 0, &tmp), ML2REC_OK);
    ASSERT_EQ(ml2rec_session_end_span(s_, tmp, nullptr, 0), ML2REC_OK);
  }
  int64_t wrapped = 0;
  ASSERT_EQ(ml2rec_session_begin_span(s_, "beta", nullptr, 0, &wrapped), ML2REC_OK);
  ASSERT_EQ(wrapped, first + static_cast<int64_t>(ml2rec::EventStream::kMaxOpenSpans));
  ASSERT_EQ(ml2rec_session_end_span(s_, wrapped, nullptr, 0), ML2REC_OK);
  ASSERT_EQ(ml2rec_session_end_span(s_, first, nullptr, 0), ML2REC_OK);
  stop();

  const auto all = read<Events>("events").all;
  ASSERT_GE(all.size(), 4u);
  const auto findEnd = [&](int64_t id) -> std::string {
    for (const auto& e : all) {
      if (e.kind == 2 && e.span == id) return e.name;
    }
    return {};
  };
  EXPECT_EQ(findEnd(wrapped), "beta");
  EXPECT_EQ(findEnd(first), "alpha");
}

TEST(EventStreamHotPath, SteadyStateStagingAndSpansAllocateNothing) {
  class ProbeEventStream : public ml2rec::EventStream {
   protected:
    bool mayWrite() const override { return false; }
  };

  ml2rec::ManualClock clock;
  ml2rec::WriterBacklog backlog{{64 << 20, 64 << 20, 64 << 20},
                                ml2rec::WriterBacklog::kProdHoldNs,
                                [] { return uint64_t{0}; }};
  ProbeEventStream events;
  events.setConfigTime(ml2rec::monotonicNs());
  events.setBacklog(&backlog);
  events.start();

  // Warm up VRS DataLayout varData_ buffer once.
  int64_t id = 0;
  ASSERT_EQ(events.beginSpan("warmup_span", "{\"n\": 123, \"label\": \"steady\"}", 0, &id),
            ML2REC_OK);
  ASSERT_EQ(events.endSpan(id, "{\"ok\": true}", 0), ML2REC_OK);

  const ml2rec::test::ScopedNoAlloc noAlloc;
  for (int i = 0; i < 100; ++i) {
    ASSERT_EQ(events.mark("stimulus", "{\"n\": 1}", 0), ML2REC_OK);
    ASSERT_EQ(events.beginSpan("trial", "{\"k\": [1, 2]}", 0, &id), ML2REC_OK);
    ASSERT_EQ(events.endSpan(id, "{\"ok\": true}", 0), ML2REC_OK);
    ASSERT_EQ(events.state("pause", nullptr), ML2REC_OK);
    ASSERT_EQ(events.recorder("note", "{\"v\": 0}"), ML2REC_OK);
  }
  EXPECT_EQ(noAlloc.allocations(), 0u);
}

}  // namespace
