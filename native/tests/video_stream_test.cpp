#include "video_stream.h"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "clock.h"

namespace ml2rec {
namespace {

class VideoStreamTest : public ::testing::Test {
 protected:
  VideoStreamTest() : stream_(config()) {
    stream_.setBacklog(&backlog_);
    stream_.setConfigTime(t0_);
    stream_.sourceOpening();  // as the session does first
    stream_.start();
  }

  static VideoConfig config() {
    VideoConfig c;
    c.source = VideoSource::kEncoded;
    c.width = 64;
    c.height = 48;
    c.fps = 30;
    return c;
  }

  // Offers frame i of a 30 fps stream. Returns whether it was written.
  bool offer(int i, bool keyframe, int64_t offsetNs = 0, int64_t captureOffsetNs = 0) {
    const std::vector<uint8_t> nal = {0, 0, 0, 1, static_cast<uint8_t>((keyframe ? 32 : 1) << 1), 1};
    FrameMeta meta;
    const int64_t ptsNs = t0_ + i * 33333333LL + offsetNs;
    meta.captureTNs = ptsNs + captureOffsetNs;
    const uint64_t before = stream_.counters().framesWritten;
    stream_.writeEncoded(nal.data(), nal.size(), keyframe, ptsNs / 1000, meta);
    return stream_.counters().framesWritten == before + 1;
  }

  const int64_t t0_ = monotonicNs() + 10000000;  // the frames come after the source turned ready
  std::atomic<uint64_t> queueBytes_{0};
  WriterBacklog backlog_{{1000, 2000}, 2000000000LL, [this] { return queueBytes_.load(); }};
  VideoStream stream_;
};

TEST_F(VideoStreamTest, WritesNothingAfterALostFrameUntilAKeyframe) {
  EXPECT_FALSE(offer(0, false));
  EXPECT_TRUE(offer(1, true));
  EXPECT_TRUE(offer(2, false));
  stream_.encodedFrameLost();  // frame 3
  EXPECT_FALSE(offer(4, false));
  EXPECT_FALSE(offer(5, false));
  EXPECT_TRUE(offer(6, true));
  EXPECT_TRUE(offer(7, false));
  EXPECT_EQ(stream_.counters().framesDropped, 3u);
}

TEST_F(VideoStreamTest, AFrameDroppedForTheBacklogEndsTheGroupToo) {
  EXPECT_TRUE(offer(0, true));
  queueBytes_ = 1001;
  EXPECT_FALSE(offer(1, false));
  queueBytes_ = 0;
  EXPECT_FALSE(offer(2, false));
  EXPECT_TRUE(offer(3, true));
  EXPECT_TRUE(offer(4, false));
}

// Another thread measures the backlog while frames are written.
TEST_F(VideoStreamTest, EveryDroppedFrameEndsTheGroupWhileTheBacklogChanges) {
  std::atomic<bool> done{false};
  std::thread other([&] {
    while (!done) {
      queueBytes_ = queueBytes_ == 0 ? 1001 : 0;
      backlog_.update();
    }
  });
  bool groupIntact = false;
  int violations = 0;
  for (int i = 0; i < 200000; ++i) {
    const bool keyframe = i % 10 == 0;
    const bool written = offer(i, keyframe);
    if (written && !keyframe && !groupIntact) ++violations;
    groupIntact = written && (keyframe || groupIntact);
  }
  done = true;
  other.join();
  EXPECT_EQ(violations, 0);
  EXPECT_GT(stream_.counters().framesWritten, 100u);
  EXPECT_GT(stream_.counters().framesDropped, 100u);
}

TEST_F(VideoStreamTest, AFrameOutOfOrderEndsTheGroupToo) {
  EXPECT_TRUE(offer(0, true));
  EXPECT_TRUE(offer(2, false));
  EXPECT_FALSE(offer(1, false));
  EXPECT_FALSE(offer(3, false));
  EXPECT_TRUE(offer(4, true));
}

// Frame 1 only has the sensor's time, which is later than the centre of exposure.
TEST_F(VideoStreamTest, AFrameWhoseCaptureTimeGoesBackEndsTheGroupToo) {
  EXPECT_TRUE(offer(0, true));
  EXPECT_TRUE(offer(1, false, 0, 35000000));
  EXPECT_FALSE(offer(2, false));
  EXPECT_FALSE(offer(3, false));
  EXPECT_TRUE(offer(4, true));
}

TEST_F(VideoStreamTest, KeepsItsFailure) {
  stream_.fail();
  stream_.updateHealth(t0_ + 1000000000LL);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_FAILED);
  offer(0, true);
  stream_.updateHealth(t0_ + 10000000000LL);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_FAILED);
  stream_.finish();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_FAILED);
}

TEST_F(VideoStreamTest, WaitsUntilItsFirstSample) {
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
  stream_.updateHealth(t0_ + 3000000000LL);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
  stream_.finish();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_WAITING);
}

TEST_F(VideoStreamTest, IsLostWhenItsSamplesStopAndComesBack) {
  offer(0, true);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_RUNNING);
  stream_.updateHealth(t0_ + 1000000000LL);
  stream_.updateHealth(t0_ + 2500000000LL);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_RUNNING);
  stream_.updateHealth(t0_ + 3500000000LL);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_LOST);
  offer(1, false);
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_RUNNING);
}

TEST_F(VideoStreamTest, KeepsThatItWasLost) {
  offer(0, true);
  stream_.updateHealth(t0_ + 1000000000LL);
  stream_.updateHealth(t0_ + 3500000000LL);
  stream_.finish();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_LOST);
}

TEST_F(VideoStreamTest, IsIdleAfterAStopWithoutAProblem) {
  offer(0, true);
  stream_.finish();
  EXPECT_EQ(stream_.counters().state, ML2REC_STREAM_IDLE);
}

TEST_F(VideoStreamTest, FramesCapturedBeforeTheSessionAreNotWritten) {
  EXPECT_FALSE(offer(0, true, -60000000));
  EXPECT_FALSE(offer(1, false, -60000000));
  EXPECT_FALSE(offer(2, false));  // its keyframe was not written
  EXPECT_TRUE(offer(3, true));
  EXPECT_EQ(stream_.counters().framesDropped, 3u);
}

TEST_F(VideoStreamTest, AFrameWithoutCaptureTimeIsDroppedWithoutAdvancingLastTime) {
  EXPECT_TRUE(offer(0, true));
  const std::vector<uint8_t> nal = {0, 0, 0, 1, static_cast<uint8_t>(1 << 1), 1};
  FrameMeta missing;
  missing.captureTNs = 0;
  const int64_t pts1Us = (t0_ + 33333333LL) / 1000;
  EXPECT_EQ(stream_.writeEncoded(nal.data(), nal.size(), false, pts1Us, missing),
            ML2REC_ERR_INVALID_ARG);
  EXPECT_FALSE(offer(2, false));  // group ended until keyframe
  EXPECT_TRUE(offer(3, true));    // next keyframe is accepted at normal monotonic time
  EXPECT_EQ(stream_.counters().framesDropped, 2u);
  EXPECT_EQ(stream_.counters().framesWritten, 2u);
}

}  // namespace
}  // namespace ml2rec
