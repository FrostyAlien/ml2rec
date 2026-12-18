#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>

#include "frame_matcher.h"
#include "no_alloc.h"

namespace ml2rec {
struct FrameMatcherTestAccess {
  static std::mutex& mutex(FrameMatcher& matcher) { return matcher.mutex_; }
  static bool queueWithoutWake(FrameMatcher& matcher, int64_t ptsUs, const FrameMeta& meta) {
    return matcher.deferred_.push({ptsUs, meta});
  }
};
}  // namespace ml2rec

using ml2rec::FrameMatcher;
using ml2rec::FrameMeta;
using ml2rec::StreamCounters;
using std::chrono::milliseconds;

namespace {

constexpr milliseconds kNoWait{0};

FrameMeta meta(int64_t t) {
  FrameMeta m;
  m.captureTNs = t;
  return m;
}

// What the pipeline does with a frame that take() found.
void write(StreamCounters& c) { c.framesWritten++; }

void expectCounts(const StreamCounters& c, uint64_t in, uint64_t written, uint64_t dropped) {
  EXPECT_EQ(c.framesIn.load(), in);
  EXPECT_EQ(c.framesWritten.load(), written);
  EXPECT_EQ(c.framesDropped.load(), dropped);
  EXPECT_EQ(in, written + dropped);
}

void captureWhileBusy(FrameMatcher& m, int64_t first, int64_t last, int64_t omit = -1) {
  std::unique_lock<std::mutex> lock(ml2rec::FrameMatcherTestAccess::mutex(m));
  auto camera = std::async(std::launch::async, [&] {
    for (int64_t t = first; t <= last; ++t) {
      if (t != omit) m.captured(t, meta(t * 1000));
    }
  });
  EXPECT_EQ(camera.wait_for(milliseconds(1000)), std::future_status::ready);
  lock.unlock();
  camera.get();
}

}  // namespace

TEST(FrameMatcher, TakesContendedCapturesWithoutAnotherCallback) {
  StreamCounters c;
  FrameMatcher m(c);
  FrameMeta out;
  EXPECT_FALSE(m.take(1, &out, kNoWait));
  for (int t = 1; t <= 401; t += 4) {
    captureWhileBusy(m, t, t + 3);
    for (int i = t; i <= t + 3; ++i) {
      if (i == 1) continue;
      ASSERT_TRUE(m.take(i, &out, kNoWait));
      EXPECT_EQ(out.captureTNs, i * 1000);
      write(c);
    }
  }
  m.finish();
  expectCounts(c, 404, 403, 1);
}

TEST(FrameMatcher, MissingResultsAroundOverflowStillCount) {
  for (int omit : {2, 34}) {
    StreamCounters c;
    FrameMatcher m(c);
    captureWhileBusy(m, 1, 35, omit);
    if (omit == 2) m.endInput();
    FrameMeta out;
    for (int i = 1; i <= 35; ++i) {
      if (m.take(i, &out, kNoWait)) write(c);
    }
    m.finish();
    expectCounts(c, 35, 32, 3);
  }
}

TEST(FrameMatcher, LateOverflowDoesNotRecountTimeouts) {
  StreamCounters c;
  FrameMatcher m(c);
  FrameMeta out;
  for (int i = 1; i <= 33; ++i) EXPECT_FALSE(m.take(i, &out, kNoWait));
  captureWhileBusy(m, 1, 33);
  m.finish();
  expectCounts(c, 33, 0, 33);
}

TEST(FrameMatcher, KnownOverflowDoesNotDelayOrHideLaterMissingFrames) {
  StreamCounters c;
  FrameMatcher m(c);
  captureWhileBusy(m, 1, 33);
  FrameMeta out;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(m.take(33, &out, milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(500));
  for (int i = 34; i <= 100; ++i) EXPECT_FALSE(m.take(i, &out, kNoWait));
  m.finish();
  expectCounts(c, 100, 0, 100);
}

TEST(FrameMatcher, RecoversFromContendedOverflowWithoutCountingOutputsTwice) {
  StreamCounters c;
  FrameMatcher m(c);
  captureWhileBusy(m, 1, 400);
  m.captured(401, meta(401000));
  FrameMeta out;
  int written = 0;
  for (int t = 1; t <= 401; ++t) {
    if (m.take(t, &out, kNoWait)) {
      ++written;
      write(c);
      EXPECT_EQ(out.captureTNs, t * 1000);
    } else {
      EXPECT_NE(t, 401);
    }
  }
  EXPECT_GT(written, 1);
  EXPECT_LT(written, 401);
  m.finish();
  expectCounts(c, 401, written, 401 - written);
}

TEST(FrameMatcher, ReconcilesOverflowWhenOutputsDrainBeforeTheCameraResumes) {
  StreamCounters c;
  FrameMatcher m(c);
  captureWhileBusy(m, 1, 400);
  FrameMeta out;
  int written = 0;
  for (int t = 1; t <= 401; ++t) {
    if (m.take(t, &out, kNoWait)) {
      ++written;
      write(c);
      EXPECT_EQ(out.captureTNs, t * 1000);
    }
  }
  m.finish();
  expectCounts(c, 401, written, 401 - written);
}

TEST(FrameMatcher, DeferredResultDoesNotNeedAnotherSignal) {
  StreamCounters c;
  FrameMatcher m(c);
  FrameMeta out;
  std::thread camera([&] {
    std::this_thread::sleep_for(milliseconds(20));
    EXPECT_TRUE(ml2rec::FrameMatcherTestAccess::queueWithoutWake(m, 1, meta(1000)));
  });
  const auto start = std::chrono::steady_clock::now();
  EXPECT_TRUE(m.take(1, &out, milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(500));
  camera.join();
  EXPECT_EQ(out.captureTNs, 1000);
}

TEST(FrameMatcher, ClosedGatesEndTheWaitButKeepQueuedResults) {
  StreamCounters c;
  FrameMatcher m(c);
  captureWhileBusy(m, 1, 400);
  m.endInput();
  FrameMeta out;
  const auto start = std::chrono::steady_clock::now();
  ASSERT_TRUE(m.take(1, &out, kNoWait));
  write(c);
  EXPECT_FALSE(m.take(400, &out, milliseconds(2000)));
  EXPECT_FALSE(m.take(401, &out, milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(500));
  m.finish();
  expectCounts(c, 401, 1, 400);
}

TEST(FrameMatcher, AccountsForContendedTailAtStop) {
  StreamCounters c;
  FrameMatcher m(c);
  captureWhileBusy(m, 1, 400);
  m.finish();
  m.finish();
  expectCounts(c, 400, 0, 400);
}

TEST(FrameMatcher, PairsFramesByTime) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t : {10, 20, 30}) m.captured(t, meta(t * 1000));
  FrameMeta out;
  for (int64_t t : {10, 20, 30}) {
    ASSERT_TRUE(m.take(t, &out, kNoWait));
    EXPECT_EQ(out.captureTNs, t * 1000);
    write(c);
  }
  m.finish();
  expectCounts(c, 3, 3, 0);
}

TEST(FrameMatcher, CountsAFrameWhoseMetadataNeverArrives) {
  StreamCounters c;
  FrameMatcher m(c);
  m.captured(10, meta(1));
  FrameMeta out;
  ASSERT_TRUE(m.take(10, &out, kNoWait));
  write(c);
  EXPECT_FALSE(m.take(20, &out, kNoWait));  // the last frame, after the camera closed
  m.finish();
  expectCounts(c, 2, 1, 1);
}

TEST(FrameMatcher, CountsAFrameOnceWhenItsMetadataIsTooLate) {
  StreamCounters c;
  FrameMatcher m(c);
  FrameMeta out;
  EXPECT_FALSE(m.take(10, &out, kNoWait));
  m.captured(10, meta(1));
  m.captured(20, meta(2));
  ASSERT_TRUE(m.take(20, &out, kNoWait));
  write(c);
  m.finish();
  expectCounts(c, 2, 1, 1);
}

TEST(FrameMatcher, CountsFramesTheEncoderSkipped) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t : {10, 20, 30}) m.captured(t, meta(t));
  FrameMeta out;
  ASSERT_TRUE(m.take(30, &out, kNoWait));
  write(c);
  m.finish();
  expectCounts(c, 3, 1, 2);
}

TEST(FrameMatcher, CountsFramesStillWaitingAtTheEnd) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t : {10, 20, 30}) m.captured(t, meta(t));
  FrameMeta out;
  ASSERT_TRUE(m.take(10, &out, kNoWait));
  write(c);
  m.finish();
  m.finish();
  expectCounts(c, 3, 1, 2);
}

TEST(FrameMatcher, CountsLostFrames) {
  StreamCounters c;
  FrameMatcher m(c);
  m.lost();
  m.finish();
  expectCounts(c, 1, 0, 1);
}

TEST(FrameMatcher, DropsTheOldestWhenTheEncoderStalls) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t = 0; t < 300; ++t) m.captured(t, meta(t));
  m.finish();
  expectCounts(c, 300, 0, 300);
}

TEST(FrameMatcher, WaitsForMetadata) {
  StreamCounters c;
  FrameMatcher m(c);
  std::thread camera([&] {
    std::this_thread::sleep_for(milliseconds(20));
    m.captured(10, meta(5));
  });
  FrameMeta out;
  EXPECT_TRUE(m.take(10, &out, milliseconds(2000)));
  EXPECT_EQ(out.captureTNs, 5);
  write(c);
  camera.join();
  m.finish();
  expectCounts(c, 1, 1, 0);
}

TEST(FrameMatcher, AddLeavesCountingToTheCaller) {
  StreamCounters c;
  FrameMatcher m(c);
  c.framesIn++;
  m.add(10, meta(1));
  FrameMeta out;
  ASSERT_TRUE(m.take(10, &out, kNoWait));
  write(c);
  m.finish();
  expectCounts(c, 1, 1, 0);
}

TEST(FixedQueue, KeepsOrderWhileItWrapsAndDropsTheOldest) {
  ml2rec::FixedQueue<int, 3> q;
  EXPECT_TRUE(q.empty());
  for (int i = 0; i < 3; ++i) EXPECT_FALSE(q.push(i));
  EXPECT_TRUE(q.push(3));  // 0 goes
  EXPECT_EQ(q.size(), 3u);
  EXPECT_EQ(q.front(), 1);
  EXPECT_FALSE(q.remove(0));
  EXPECT_TRUE(q.remove(2));
  EXPECT_FALSE(q.push(4));
  for (int expected : {1, 3, 4}) {
    ASSERT_FALSE(q.empty());
    EXPECT_EQ(q.front(), expected);
    q.pop();
  }
  EXPECT_TRUE(q.empty());
}

TEST(FrameMatcher, CountsTheFramesThatDoNotFit) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t = 0; t < 300; ++t) m.captured(t, meta(t + 1));
  EXPECT_EQ(c.framesDropped.load(), 300u - 256u);
  m.finish();
  expectCounts(c, 300, 0, 300);
}

TEST(FrameMatcher, CountsAFrameOnceWhoseMetadataWasPushedOut) {
  StreamCounters c;
  FrameMatcher m(c);
  for (int64_t t = 0; t < 257; ++t) m.captured(t, meta(t + 1));
  FrameMeta out;
  EXPECT_FALSE(m.take(0, &out, milliseconds(2000)));  // and without waiting for it
  for (int64_t t = 1; t < 257; ++t) {
    ASSERT_TRUE(m.take(t, &out, kNoWait));
    write(c);
  }
  m.finish();
  expectCounts(c, 257, 256, 1);
}

TEST(FrameMatcher, CountsAFrameOnceWhoseMetadataComesLaterThanItsHistory) {
  StreamCounters c;
  FrameMatcher m(c);
  FrameMeta out;
  for (int64_t t = 1; t <= 65; ++t) EXPECT_FALSE(m.take(t, &out, kNoWait));
  m.captured(1, meta(1));
  m.captured(65, meta(65));
  m.finish();
  expectCounts(c, 65, 0, 65);
}

TEST(FrameMatcher, FailsFastWhenLaterMetadataIsQueued) {
  StreamCounters c;
  FrameMatcher m(c);
  m.captured(20, meta(200));
  FrameMeta out;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(m.take(10, &out, milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(200));
  m.captured(10, meta(100));  // late metadata is not counted again
  ASSERT_TRUE(m.take(20, &out, kNoWait));
  EXPECT_EQ(out.captureTNs, 200);
  write(c);
  m.finish();
  expectCounts(c, 2, 1, 1);
}

TEST(FrameMatcher, FailsFastWhenLaterMetadataArrivesWhileWaiting) {
  StreamCounters c;
  FrameMatcher m(c);
  std::thread camera([&] {
    std::this_thread::sleep_for(milliseconds(20));
    m.captured(20, meta(200));
  });
  FrameMeta out;
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(m.take(10, &out, milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - start, milliseconds(500));
  camera.join();
  ASSERT_TRUE(m.take(20, &out, kNoWait));
  EXPECT_EQ(out.captureTNs, 200);
  write(c);
  m.finish();
  expectCounts(c, 2, 1, 1);
}

TEST(FrameMatcher, MetadataOnlyIgnoresUnpairedResultsAndOutputsEvenOnOverflow) {
  StreamCounters c;
  FrameMatcher m(c, /*countCaptures=*/false);
  captureWhileBusy(m, 1, 400);
  FrameMeta out;
  ASSERT_TRUE(m.take(2, &out, kNoWait));
  EXPECT_EQ(out.captureTNs, 2000);
  EXPECT_FALSE(m.take(400, &out, kNoWait));
  size_t allocations;
  {
    ml2rec::test::ScopedNoAlloc guard;
    for (int i = 401; i <= 800; ++i) m.captured(i, meta(i * 1000));
    allocations = guard.allocations();
  }
  EXPECT_EQ(allocations, 0u);
  EXPECT_TRUE(m.take(799, &out, kNoWait));
  m.discardPending();
  m.finish();
  expectCounts(c, 0, 0, 0);
  m.lost();
  expectCounts(c, 1, 0, 1);
}
