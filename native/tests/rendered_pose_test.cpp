// The rendered pose stream against the fake runtime.
#include <gtest/gtest.h>

#include <thread>
#include <vector>

#include <vrs/DataLayout.h>

#include "spsc_queue.h"
#include "xr_recording.h"

namespace {

struct Rendered : vrs::RecordFormatStreamPlayer {
  std::vector<int64_t> times, submits;
  std::vector<bool> inAppSpace;
  std::vector<float> leftX, rightX, fov;
  std::vector<vrs::Point4Df> orientations;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA) return true;
    times.push_back(dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get());
    submits.push_back(dl.findDataPieceValue<int64_t>("submit_timestamp_ns")->get());
    inAppSpace.push_back(dl.findDataPieceValue<vrs::Bool>("in_world")->get());
    leftX.push_back(dl.findDataPieceValue<vrs::Point3Df>("T_world_leftview_txyz_m")->get().x());
    rightX.push_back(dl.findDataPieceValue<vrs::Point3Df>("T_world_rightview_txyz_m")->get().x());
    orientations.push_back(dl.findDataPieceValue<vrs::Point4Df>("T_world_leftview_qxyzw")->get());
    dl.findDataPieceArray<float>("leftview_fov_left_right_up_down_rad", 4)->get(fov);
    return true;
  }
};

class RenderedPose : public XrRecording {
 protected:
  void start(uint32_t flags = test_config::kRenderedPose) { XrRecording::start(flags); }
  ml2rec_stream_stats stats() { return XrRecording::stats("rendered_pose"); }
  Rendered stopAndRead() {
    stop();
    return read<Rendered>("rendered_pose");
  }
};

TEST_F(RenderedPose, IsWhatTheAppSubmitted) {
  start();
  const int ended = fake_xr::gFramesEnded;
  std::vector<int64_t> display, submitted;
  for (int i = 0; i < 60; ++i) {
    submitted.push_back(ml2rec_clock_monotonic_ns());
    display.push_back(submitted.back() + 30000000);
    fake_xr::endFrame(display.back());
    clock_.advanceMs(16);
  }
  EXPECT_EQ(fake_xr::gFramesEnded - ended, 60) << "the runtime must get every frame";
  const Rendered r = stopAndRead();
  EXPECT_EQ(r.times, display);
  EXPECT_EQ(r.submits, submitted);
  for (size_t i = 0; i < r.times.size(); ++i) {
    EXPECT_TRUE(r.inAppSpace[i]);
    EXPECT_FLOAT_EQ(r.leftX[i], -fake_xr::kHalfEyeDistanceM);
    EXPECT_FLOAT_EQ(r.rightX[i], fake_xr::kHalfEyeDistanceM);
    EXPECT_NEAR(r.orientations[i].y(),
                std::sin(fake_xr::headYaw(r.times[i] + fake_xr::gXrOffsetNs) / 2), 1e-4);
  }
  EXPECT_EQ(r.fov, (std::vector<float>{-0.6f, 0.5f, 0.4f, -0.3f}));
}

TEST_F(RenderedPose, IsRecordedWhenXrTimeIsTheMonotonicClock) {
  fake_xr::gXrOffsetNs = 0;
  start();
  clock_.advanceMs(20);
  const int64_t display = ml2rec_clock_monotonic_ns() + 30000000;
  fake_xr::endFrame(display);
  clock_.advanceMs(20);
  const Rendered r = stopAndRead();
  fake_xr::gXrOffsetNs = fake_xr::kXrOffsetNs;
  EXPECT_EQ(r.times, std::vector<int64_t>{display});
}

TEST_F(RenderedPose, ConvertsFinalDisplayTimeAfterAnOffsetChange) {
  struct RestoreOffset {
    ~RestoreOffset() { fake_xr::gXrOffsetNs = fake_xr::kXrOffsetNs; }
  } restore;
  start();
  clock_.advanceMs(20);
  const int64_t display = ml2rec_clock_monotonic_ns() + 30000000;
  fake_xr::gXrOffsetNs += 2000000;
  const int calls = fake_xr::gTimeToTimespecCalls.load();
  fake_xr::endFrame(display);
  EXPECT_EQ(fake_xr::gTimeToTimespecCalls.load(), calls);
  EXPECT_EQ(stopAndRead().times, std::vector<int64_t>{display});
}

TEST_F(RenderedPose, CountsFailedConversionsWithoutUsingAStaleOffset) {
  start();
  const int64_t display = ml2rec_clock_monotonic_ns() + 30000000;
  fake_xr::gTimeToTimespecFails = true;
  fake_xr::endFrame(display);
  clock_.advanceMs(20);
  fake_xr::gTimeToTimespecFails = false;
  EXPECT_EQ(stats().frames_dropped, 1u);
  fake_xr::endFrame(display + 20000000);
  clock_.advanceMs(20);
  EXPECT_EQ(stats().frames_in, 2u);
  EXPECT_EQ(stopAndRead().times, std::vector<int64_t>{display + 20000000});
}

TEST_F(RenderedPose, SaysWhenAnotherSpaceWasUsed) {
  start();
  clock_.advanceMs(20);
  fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000, 0x99);
  fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 40000000, 0x3, 0xdead);
  clock_.advanceMs(20);
  const Rendered r = stopAndRead();
  ASSERT_EQ(r.inAppSpace.size(), 2u);
  EXPECT_FALSE(r.inAppSpace[0]);
  EXPECT_FALSE(r.inAppSpace[1]);
}

TEST_F(RenderedPose, ConcurrentSetHandlesAndEndFrameStaySynchronized) {
  start();
  std::atomic<bool> done{false};
  std::thread handles([&] {
    for (int i = 0; i < 400; ++i) {
      fake_xr::setHandles(fake_xr::kSession, (i & 1) == 0 ? 0x3 : 0x5);
    }
    fake_xr::setHandles(fake_xr::kSession, 0x3);
    done.store(true, std::memory_order_release);
  });
  int64_t i = 0;
  while (!done.load(std::memory_order_acquire)) {
    fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000 + (++i) * 1000, 0x3);
    if ((i & 31) == 0) clock_.advanceMs(2);
  }
  handles.join();
  clock_.advanceMs(20);
  stopAndRead();
}

TEST_F(RenderedPose, TheLastFramesAreWrittenAtTheStop) {
  start();
  clock_.advanceMs(20);
  for (int i = 0; i < 5; ++i) fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000 + i);
  EXPECT_EQ(stopAndRead().times.size(), 5u);
}

TEST_F(RenderedPose, FramesThatFindNoRoomAreCounted) {
  start();
  clock_.advanceMs(20);
  for (int i = 0; i < 100; ++i) fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000 + i);
  clock_.advanceMs(20);
  EXPECT_EQ(stats().frames_in, 100u);
  EXPECT_EQ(stats().frames_written, 64u);
  EXPECT_EQ(stats().frames_dropped, 36u);
  stopAndRead();
}

TEST_F(RenderedPose, NothingWaitsBeforeARecordingOrForAnOldSession) {
  start();
  clock_.advanceMs(20);
  stopAndRead();
  for (int i = 0; i < 10; ++i) fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000 + i);
  start();
  clock_.advanceMs(20);
  fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000);
  fake_xr::setHandles(0x88);
  clock_.advanceMs(20);
  EXPECT_EQ(stats().frames_written, 0u);
  stopAndRead();
}

TEST_F(RenderedPose, IsHandedOverFromTheAppsRenderThread) {
  start(test_config::kRenderedPose | test_config::kEyeGaze);
  std::thread render([&] {
    fake_xr::ForbidCalls forbid;
    for (int i = 0; i < 2000; ++i) fake_xr::endFrame(ml2rec_clock_monotonic_ns() + 30000000 + i);
    EXPECT_EQ(fake_xr::gForbiddenCalls, 0);
  });
  for (int i = 0; i < 50; ++i) clock_.advanceMs(4);
  render.join();
  clock_.advanceMs(40);
  const ml2rec_stream_stats st = stats();
  EXPECT_GT(st.frames_written, 0u);
  EXPECT_EQ(st.frames_in, 2000u);
  EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped);
  stopAndRead();
}

TEST(SpscQueue, KeepsTheOrderBetweenTwoThreads) {
  ml2rec::SpscQueue<int, 8> queue;
  std::thread producer([&] {
    for (int i = 0; i < 100000; ++i) {
      while (!queue.push(i)) std::this_thread::yield();
    }
  });
  for (int i = 0; i < 100000; ++i) {
    int value = -1;
    while (!queue.pop(&value)) std::this_thread::yield();
    ASSERT_EQ(value, i);
  }
  producer.join();
}

}  // namespace
