// The app's live CV frames: the ring on its own, then in sessions with the fake camera and reader.
#include "live_frames.h"

#include <gtest/gtest.h>
#include <unistd.h>
#include <vrs/DataLayout.h>
#include <vrs/DataPieces.h>
#include <vrs/RecordFileReader.h>
#include <vrs/RecordFormatStreamPlayer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "camera_rig.h"
#include "clock.h"
#include "fake_video.h"
#include "manual_clock.h"
#include "ml2rec/ml2rec.h"
#include "no_alloc.h"
#include "test_config.h"

namespace ml2rec {
struct LiveFrameRingTestAccess {
  static std::mutex& mutex(LiveFrameRing& ring) { return ring.mutex_; }
};
}  // namespace ml2rec

namespace {

using ml2rec::LiveFrameRing;

constexpr uint32_t kW = 8, kH = 4;

// An NV12 image whose bytes are all `value`.
struct Image {
  explicit Image(int64_t rawNs, uint8_t value, uint32_t w = kW, uint32_t h = kH)
      : pixels(w * h * 3 / 2, value) {
    frame.raw_capture_time_ns = rawNs;
    frame.plane_data[0] = pixels.data();
    frame.plane_data[1] = pixels.data() + w * h;
    frame.plane_data[2] = pixels.data() + w * h + 1;
    frame.plane_row_stride[0] = frame.plane_row_stride[1] = frame.plane_row_stride[2] = w;
    frame.plane_pixel_stride[0] = 1;
    frame.plane_pixel_stride[1] = frame.plane_pixel_stride[2] = 2;
    frame.plane_data_length[0] = w * h;
    frame.plane_data_length[1] = w * h / 2;
    frame.plane_data_length[2] = w * h / 2 - 1;
    frame.width = w;
    frame.height = h;
    frame.pixel_format = ML2REC_PIXEL_NV12;
  }
  std::vector<uint8_t> pixels;
  ml2rec_image_frame frame{};
};

ml2rec_live_frame result(int64_t rawNs) {
  ml2rec::FrameMeta meta;
  meta.rawTimeNs = rawNs;
  meta.captureTNs = rawNs - 1000;
  meta.frameNumber = static_cast<uint64_t>(rawNs);
  return ml2rec::liveFrameMeta(meta);
}

void offerImage(LiveFrameRing& ring, const ml2rec_image_frame& image, int64_t arrivalTNs) {
  ring.offerImage(image, arrivalTNs);
}

void addResult(LiveFrameRing& ring, int64_t rawNs) {
  ring.addResult(result(rawNs));
}

// Offers a frame's image and its result.
void offer(LiveFrameRing& ring, int64_t rawNs, uint8_t value) {
  offerImage(ring, Image(rawNs, value).frame, rawNs);
  addResult(ring, rawNs);
}

bool allBytes(const ml2rec_live_frame& f, uint8_t value) {
  for (size_t i = 0; i < f.width * f.height * 3 / 2; ++i) {
    if (f.data[i] != value) return false;
  }
  return true;
}

void imageWhileBusy(LiveFrameRing& ring, int64_t ts) {
  const Image img(ts, 1);
  std::unique_lock<std::mutex> held(ml2rec::LiveFrameRingTestAccess::mutex(ring));
  auto reader = std::async(std::launch::async, [&] { ring.offerImage(img.frame, ts + 1); });
  EXPECT_EQ(reader.wait_for(std::chrono::seconds(1)), std::future_status::ready);
  held.unlock();
  reader.get();
}

}  // namespace

TEST(LiveFrameRing, ScalesCvCalibrationForBothReaderSizesWithoutAllocating) {
  for (uint32_t w : {720u, 640u}) {
    const uint32_t h = w * 3 / 4;
    LiveFrameRing ring(1440, 1080, w, h, 1);
    ASSERT_TRUE(ring.downscales());
    ASSERT_TRUE(ring.resampler().valid());
    for (bool isp : {false, true}) {
      const int64_t ts = isp ? 2000 : 1000;
      Image image(ts, 0, isp ? w : 1440, isp ? h : 1080);
      for (size_t i = 0; i < image.pixels.size(); ++i)
        image.pixels[i] = static_cast<uint8_t>(i * 11);
      std::vector<uint8_t> expected(w * h * 3 / 2);
      if (isp) {
        expected = image.pixels;
      } else {
        ml2rec::Nv12Resampler(1440, 1080, w, h).resizeToNv12(image.frame, expected.data());
      }
      auto meta = result(ts);
      meta.intrinsics_valid = 1;
      const float k[] = {1440, 1080, 950.5f, 960, 711.25f, 545.5f, 74, 1, 2, 3, 4, 5};
      std::copy_n(k, 12, meta.intrinsics);
      ring.addResult(meta);
      bool published;
      size_t allocations;
      {
        ml2rec::test::ScopedNoAlloc guard;
        published = ring.offerImage(image.frame, ts + 9);
        allocations = guard.allocations();
      }
      EXPECT_EQ(allocations, 0u);
      ASSERT_TRUE(published);
      ml2rec_live_frame f{};
      ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
      EXPECT_EQ(f.width, w);
      EXPECT_EQ(f.height, h);
      EXPECT_EQ(f.arrival_t_ns, ts + 9);
      EXPECT_EQ(f.t_ns, meta.t_ns);
      EXPECT_EQ(std::memcmp(expected.data(), f.data, expected.size()), 0);
      ASSERT_EQ(f.intrinsics_valid, 1u);
      const double scale = w / 1440.0;
      EXPECT_EQ(f.intrinsics[0], w);
      EXPECT_EQ(f.intrinsics[1], h);
      for (int i : {2, 3}) EXPECT_FLOAT_EQ(f.intrinsics[i], k[i] * scale);
      for (int i : {4, 5}) EXPECT_FLOAT_EQ(f.intrinsics[i], (k[i] + 0.5) * scale - 0.5);
      for (int i = 6; i < 12; ++i) EXPECT_EQ(f.intrinsics[i], k[i]);
      EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
    }
  }
}

TEST(FanoutFrame, CachedPixelsArePublishedOnlyAfterEncoderUse) {
  ml2rec::ManualClock clock;
  ml2rec::VideoConfig cfg;
  cfg.width = cfg.liveWidth = kW;
  cfg.height = cfg.liveHeight = kH;
  cfg.liveFrameIntervalFrames = 2;
  ml2rec::LiveFrames live(cfg);
  std::atomic<bool> lost{true};
  live.noteReaderFailed();
  Image image(2000, 91);
  addResult(live.ring(), image.frame.raw_capture_time_ns);
  const int64_t arrivalTNs = ml2rec::monotonicNs();
  ml2rec_live_frame out{};
  const uint8_t* cached = nullptr;
  {
    ml2rec::test::ScopedNoAlloc guard;
    {
      const ml2rec::FanoutFrame frame(image.frame, cfg, &live, lost);
      ASSERT_TRUE(frame);
      EXPECT_TRUE(live.readerFailed());
      EXPECT_EQ(frame.resampler(), nullptr);
      const auto& src = frame.encodeSource();
      ASSERT_TRUE(ml2rec::validNv12Input(src));
      EXPECT_EQ(src.raw_capture_time_ns, image.frame.raw_capture_time_ns);
      cached = src.plane_data[0];
      EXPECT_NE(cached, image.pixels.data());
      EXPECT_EQ(cached, frame.livePixels());
      EXPECT_EQ(src.plane_data[1], cached + kW * kH);
      EXPECT_EQ(live.ring().acquire(&out), ML2REC_ERR_STATE);
      clock.advanceMs(1);
    }
    EXPECT_EQ(guard.allocations(), 0u);
  }
  ASSERT_EQ(live.ring().acquire(&out), ML2REC_OK);
  EXPECT_EQ(out.arrival_t_ns, arrivalTNs);
  EXPECT_EQ(out.data, cached);
  EXPECT_TRUE(allBytes(out, 91));
  EXPECT_EQ(live.ring().release(out.lease), ML2REC_OK);

  lost = false;
  image.frame.raw_capture_time_ns++;
  const ml2rec::FanoutFrame skipped(image.frame, cfg, &live, lost);
  ASSERT_TRUE(skipped);
  EXPECT_FALSE(live.readerFailed());
  EXPECT_EQ(skipped.livePixels(), nullptr);
  EXPECT_EQ(&skipped.encodeSource(), &image.frame);
}

TEST(LiveFrameRing, RejectsWrongReaderSizeAndReservesWithoutCopyOrAllocation) {
  LiveFrameRing ring(64, 48, 32, 24, 1);
  EXPECT_FALSE(ring.reserveSlotNonBlocking(Image(1, 1, 64, 24).frame));
  EXPECT_EQ(ring.stats().frames_invalid, 1u);
  Image image(2, 91, 64, 48);
  LiveFrameRing::FanoutReservation res;
  size_t allocations;
  {
    ml2rec::test::ScopedNoAlloc guard;
    res = ring.reserveSlotNonBlocking(image.frame);
    allocations = guard.allocations();
  }
  ASSERT_TRUE(res);
  EXPECT_EQ(allocations, 0u);
  EXPECT_EQ(res.pixels[0], 0);
  ring.resampler().resizeToNv12(image.frame, res.pixels);
  addResult(ring, 2);
  EXPECT_TRUE(ring.finishSlot(res, 2, 3));
}

TEST(LiveFrameRing, ClearsInvalidCalibrationOnlyWhenScaling) {
  LiveFrameRing ring(64, 48, 32, 24, 1);
  int64_t ts = 0;
  auto check = [&](int index, float value) {
    auto meta = result(++ts);
    meta.intrinsics_valid = index >= 0;
    meta.intrinsics[0] = 64;
    meta.intrinsics[1] = 48;
    if (index >= 0) meta.intrinsics[index] = value;
    ring.addResult(meta);
    ASSERT_TRUE(ring.offerImage(Image(ts, 1, 32, 24).frame, ts));
    ml2rec_live_frame f{};
    ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
    EXPECT_EQ(f.intrinsics_valid, 0u);
    EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  };
  check(-1, 0);
  for (int i : {0, 1}) {
    for (float v : {0.f, -1.f, 32.f, std::numeric_limits<float>::max()}) check(i, v);
  }
  for (int i = 0; i < 6; ++i) {
    check(i, std::numeric_limits<float>::quiet_NaN());
    check(i, std::numeric_limits<float>::infinity());
  }
  LiveFrameRing full(64, 48, 1);
  auto meta = result(1);
  meta.intrinsics_valid = 1;
  meta.intrinsics[0] = 32;
  full.addResult(meta);
  ASSERT_TRUE(full.offerImage(Image(1, 1, 64, 48).frame, 1));
  ml2rec_live_frame f{};
  ASSERT_EQ(full.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.intrinsics_valid, 1u);
  EXPECT_EQ(f.intrinsics[0], 32);
  EXPECT_EQ(full.release(f.lease), ML2REC_OK);
}

TEST(LiveFrameRing, PublishesWhenEveryImageOverlapsTheRingLock) {
  LiveFrameRing ring(kW, kH, 1);
  for (int64_t ts = 1000; ts < 1064; ++ts) {
    if (ts % 2 == 0) addResult(ring, ts);
    imageWhileBusy(ring, ts);
    if (ts % 2 != 0) addResult(ring, ts);
    ml2rec_live_frame f{};
    ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
    EXPECT_EQ(f.raw_capture_time_ns, ts);
    EXPECT_TRUE(allBytes(f, 1));
    EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  }
  EXPECT_EQ(ring.stats().frames_published, 64u);
  EXPECT_EQ(ring.stats().frames_skipped, 0u);
}

TEST(LiveFrameRing, BoundedWhileReaderIsPausedThenRetriesTheWantedFrame) {
  LiveFrameRing ring(kW, kH, 3);
  std::unique_lock<std::mutex> held(ml2rec::LiveFrameRingTestAccess::mutex(ring));
  auto reader = std::async(std::launch::async, [&] {
    for (int i = 0; i < 100; ++i) ring.offerImage(Image(1000 + i, 1).frame, 1001 + i);
  });
  EXPECT_EQ(reader.wait_for(std::chrono::seconds(1)), std::future_status::ready);
  held.unlock();
  reader.get();
  for (int i = 0; i < 4; ++i) addResult(ring, 1000 + 3 * i);
  offer(ring, 2000, 2);
  const auto stats = ring.stats();
  EXPECT_EQ(stats.frames_in, 101u);
  EXPECT_EQ(stats.frames_skipped, 88u);
  EXPECT_EQ(stats.frames_published, 5u);
}

TEST(LiveFrameRing, PublishesAFrameOnceItHasPixelsAndResult) {
  LiveFrameRing ring(kW, kH, 1);
  ml2rec_live_frame f{};
  EXPECT_EQ(ring.acquire(&f), ML2REC_ERR_STATE);
  offerImage(ring, Image(100, 7).frame, 5);
  EXPECT_EQ(ring.acquire(&f), ML2REC_ERR_STATE);  // no time yet
  addResult(ring, 100);
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 100);
  EXPECT_EQ(f.t_ns, 100 - 1000);
  EXPECT_EQ(f.arrival_t_ns, 5);
  EXPECT_EQ(f.width, kW);
  EXPECT_EQ(f.height, kH);
  EXPECT_TRUE(allBytes(f, 7));
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);

  // The result first.
  addResult(ring, 200);
  EXPECT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 100);
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  offerImage(ring, Image(200, 9).frame, 6);
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 200);
  EXPECT_TRUE(allBytes(f, 9));
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  EXPECT_EQ(ring.stats().frames_published, 2u);
}

TEST(LiveFrameRing, KeepsAHeldFrameAsItWas) {
  LiveFrameRing ring(kW, kH, 1);
  offer(ring, 100, 1);
  ml2rec_live_frame held{}, newest{};
  ASSERT_EQ(ring.acquire(&held), ML2REC_OK);
  for (int i = 1; i <= 20; ++i) {
    offer(ring, 100 + i, static_cast<uint8_t>(1 + i));
  }
  EXPECT_TRUE(allBytes(held, 1));
  ASSERT_EQ(ring.acquire(&newest), ML2REC_OK);
  EXPECT_EQ(newest.raw_capture_time_ns, 120);
  EXPECT_TRUE(allBytes(newest, 21));
  EXPECT_EQ(ring.stats().frames_skipped, 0u);
  EXPECT_EQ(ring.release(held.lease), ML2REC_OK);
  EXPECT_EQ(ring.release(newest.lease), ML2REC_OK);
}

TEST(LiveFrameRing, SkipsTheFramesThatFindEverySlotHeld) {
  LiveFrameRing ring(kW, kH, 1);
  std::vector<ml2rec_live_frame> held;
  for (int i = 0; i < static_cast<int>(LiveFrameRing::kSlots); ++i) {
    offer(ring, 100 + i, static_cast<uint8_t>(i));
    held.emplace_back();
    ASSERT_EQ(ring.acquire(&held.back()), ML2REC_OK);
  }
  offer(ring, 200, 50);
  offer(ring, 201, 51);
  EXPECT_EQ(ring.stats().frames_skipped, 2u);
  for (size_t i = 0; i < held.size(); ++i) {
    EXPECT_TRUE(allBytes(held[i], static_cast<uint8_t>(i))) << i;
  }
  ml2rec_live_frame f{};
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 103);  // the newest that found room
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);

  EXPECT_EQ(ring.release(held[0].lease), ML2REC_OK);
  offer(ring, 202, 52);
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 202);
  EXPECT_TRUE(allBytes(f, 52));
}

TEST(LiveFrameRing, DropsAFrameWhoseResultNeverCame) {
  LiveFrameRing ring(kW, kH, 1);
  offerImage(ring, Image(100, 1).frame, 0);  // its result is lost
  offer(ring, 101, 2);
  addResult(ring, 100);  // too late: a newer frame is out
  ml2rec_live_frame f{};
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 101);
  EXPECT_EQ(ring.stats().frames_unmatched, 1u);
  EXPECT_EQ(ring.stats().frames_published, 1u);
  // Images without results take no slot from the newer frames.
  for (int i = 0; i < 10; ++i) {
    offerImage(ring, Image(200 + i, 3).frame, 0);
  }
  offer(ring, 300, 4);
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 300);
}

TEST(LiveFrameRing, CopiesEveryNthFrame) {
  LiveFrameRing ring(kW, kH, 3);
  for (int i = 0; i < 9; ++i) {
    offer(ring, 100 + i, static_cast<uint8_t>(i));
  }
  const ml2rec_live_frame_stats s = ring.stats();
  EXPECT_EQ(s.frames_in, 9u);
  EXPECT_EQ(s.frames_published, 3u);
  ml2rec_live_frame f{};
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 106);
}

// Only the frames copied by the interval are published; skipped frames drop their queued result.
TEST(LiveFrameRing, PublishesOnlyTheFramesItCopies) {
  LiveFrameRing ring(kW, kH, 3);
  int published = 0;
  for (int i = 0; i < 9; ++i) {
    ring.addResult(result(100 + i));  // the result first, as usual
    if (ring.offerImage(Image(100 + i, 1).frame, 0)) ++published;
  }
  EXPECT_EQ(published, 3);
  EXPECT_EQ(ring.stats().frames_published, 3u);
}

TEST(LiveFrameRing, IgnoresAnImageOfAnotherSize) {
  LiveFrameRing ring(kW, kH, 1);
  offerImage(ring, Image(100, 1, kW * 2, kH).frame, 0);
  addResult(ring, 100);
  ml2rec_live_frame f{};
  EXPECT_EQ(ring.acquire(&f), ML2REC_ERR_STATE);
  const ml2rec_live_frame_stats s = ring.stats();
  EXPECT_EQ(s.frames_in, 1u);
  EXPECT_EQ(s.frames_invalid, 1u);
  EXPECT_EQ(s.frames_skipped, 0u);
}

TEST(LiveFrameRing, CountsTruncatedPlaneAsInvalidWithoutAffectingSkipped) {
  LiveFrameRing ring(kW, kH, 1);
  Image bad(100, 1);
  bad.frame.plane_data_length[1] = 1;
  offerImage(ring, bad.frame, 0);
  addResult(ring, 100);
  ml2rec_live_frame f{};
  EXPECT_EQ(ring.acquire(&f), ML2REC_ERR_STATE);
  const ml2rec_live_frame_stats s = ring.stats();
  EXPECT_EQ(s.frames_in, 1u);
  EXPECT_EQ(s.frames_invalid, 1u);
  EXPECT_EQ(s.frames_skipped, 0u);
  EXPECT_EQ(s.frames_published, 0u);
}

TEST(LiveFrameRing, RefusesALeaseThatIsNotHeld) {
  LiveFrameRing ring(kW, kH, 1);
  offer(ring, 100, 1);
  ml2rec_live_frame f{};
  ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(ring.release(f.lease + LiveFrameRing::kSlots), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  EXPECT_EQ(ring.release(f.lease), ML2REC_ERR_INVALID_ARG);
}

// A copy of a lease released twice must not release another holder's lease of the same frame.
TEST(LiveFrameRing, GivesEachLeaseItsOwnId) {
  LiveFrameRing ring(kW, kH, 1);
  offer(ring, 100, 1);
  ml2rec_live_frame a{}, b{};
  ASSERT_EQ(ring.acquire(&a), ML2REC_OK);
  ASSERT_EQ(ring.acquire(&b), ML2REC_OK);
  EXPECT_EQ(a.raw_capture_time_ns, b.raw_capture_time_ns);
  EXPECT_NE(a.lease, b.lease);
  EXPECT_EQ(ring.release(a.lease), ML2REC_OK);
  EXPECT_EQ(ring.release(a.lease), ML2REC_ERR_INVALID_ARG);
  EXPECT_EQ(ring.release(b.lease), ML2REC_OK);
}

TEST(LiveFrameRing, RefusesMoreLeasesOfAFrameThanItKeeps) {
  LiveFrameRing ring(kW, kH, 1);
  offer(ring, 100, 1);
  ml2rec_live_frame f{};
  for (size_t i = 0; i < LiveFrameRing::kLeasesPerSlot; ++i) ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
  EXPECT_EQ(ring.acquire(&f), ML2REC_ERR_STATE);
  EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  EXPECT_EQ(ring.acquire(&f), ML2REC_OK);
}

TEST(LiveFrameMeta, PutsTheCameraInTheAppSpace) {
  ml2rec::FrameMeta m;
  m.poseValid = true;
  const float s = std::sqrt(0.5f);
  m.position = {1, 2, 3};
  m.orientation = {0, 0, 0, 1};
  m.headInMlworld = {{0, 0, 0}, {0, s, 0, s}};  // a quarter turn about y
  m.headInWorld = {{10, 0, 0}, {0, 0, 0, 1}};
  const ml2rec_live_frame f = ml2rec::liveFrameMeta(m);
  // T_world_camera = T_world_head * inverse(T_mlworld_head) * T_mlworld_camera.
  EXPECT_NEAR(f.t_world_camera_txyz_m[0], 10 - 3, 1e-5);
  EXPECT_NEAR(f.t_world_camera_txyz_m[1], 2, 1e-5);
  EXPECT_NEAR(f.t_world_camera_txyz_m[2], 1, 1e-5);
  EXPECT_NEAR(f.t_world_camera_qxyzw[1], -s, 1e-5);
  EXPECT_NEAR(f.t_world_camera_qxyzw[3], s, 1e-5);

  m.poseValid = false;
  const ml2rec_live_frame unknown = ml2rec::liveFrameMeta(m);
  EXPECT_EQ(unknown.pose_valid, 0u);
  EXPECT_TRUE(std::isnan(unknown.t_mlworld_camera_txyz_m[0]));
  EXPECT_TRUE(std::isnan(unknown.t_world_camera_qxyzw[3]));
}

namespace {

constexpr int kHousekeeping = 1;
constexpr int kPerVideo = 2;  // its camera and its drain thread

class LiveFrames : public ::testing::Test {
 protected:
  void create(int liveInterval, bool mixedReality = false, bool appOwnsMain = false) {
    mixedReality_ = mixedReality;
    path_ = ::testing::TempDir() + "ml2rec_live" + std::to_string(getpid()) + ".vrs";
    ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
    test_config::Config config;
    if (appOwnsMain) config.appOwnsMainCamera();
    config.video(test_config::kCv, "camera2", 64, 32, 30, "0", liveInterval);
    if (mixedReality) config.video(test_config::kMr, "camera2", 64, 32, 30);
    status_ = config.apply(s_);
  }
  void start() {
    ASSERT_EQ(status_, ML2REC_OK);
    ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
    clock_.waitForSleepers(kHousekeeping + (mixedReality_ ? 2 : 1) * kPerVideo);
  }
  // Frames reach the ring through threads that the test's clock does not drive.
  bool acquireNewerThan(int64_t rawNs, ml2rec_live_frame* out) {
    for (int i = 0; i < 2000; ++i) {
      if (ml2rec_session_acquire_live_frame(s_, out) == ML2REC_OK) {
        if (out->raw_capture_time_ns > rawNs) return true;
        EXPECT_EQ(ml2rec_session_release_live_frame(s_, out->lease), ML2REC_OK);
      }
      if (i % 20 == 19) clock_.advanceMs(5);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    return false;
  }
  void stop() {
    std::atomic<bool> done{false};
    std::thread stopper([&] {
      EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
      done = true;
    });
    while (!done) {
      clock_.advanceMs(1);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    stopper.join();
  }
  ml2rec_stream_stats cvStats() {
    ml2rec_stream_stats st{};
    EXPECT_EQ(ml2rec_session_get_stats(s_, 0, &st), ML2REC_OK);
    return st;
  }
  ml2rec_stream_stats mrStats() {
    ml2rec_stream_stats st{};
    EXPECT_EQ(ml2rec_session_get_stats(s_, 1, &st), ML2REC_OK);
    return st;
  }
  // Returns {streamTagCaptureSource, configRecordCaptureSource} for `label`, after destroy().
  std::pair<std::string, std::string> captureSources(const std::string& label) {
    struct ConfigReader : vrs::RecordFormatStreamPlayer {
      std::string captureSource;
      bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
        if (r.recordType == vrs::Record::Type::CONFIGURATION) {
          if (auto* piece = dl.findDataPieceString("capture_source")) {
            captureSource = piece->get();
          }
        }
        return true;
      }
    } cfgReader;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    std::string tagSource;
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == label) {
        tagSource = reader.getTag(id, "capture_source");
        reader.setStreamPlayer(id, &cfgReader);
      }
    }
    reader.readAllRecords();
    return {tagSource, cfgReader.captureSource};
  }
  ml2rec_live_frame_stats liveStats() {
    ml2rec_live_frame_stats st{};
    EXPECT_EQ(ml2rec_session_live_frame_stats(s_, &st), ML2REC_OK);
    return st;
  }
  // The recorded CV frames' capture time by raw capture time, after destroy().
  std::map<int64_t, int64_t> recordedTimes() {
    struct Times : vrs::RecordFormatStreamPlayer {
      std::map<int64_t, int64_t> byRaw;
      bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
        if (r.recordType == vrs::Record::Type::DATA) {
          byRaw[dl.findDataPieceValue<int64_t>("raw_capture_timestamp_ns")->get()] =
              dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get();
        }
        return true;
      }
    } times;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == "rgb_cv") reader.setStreamPlayer(id, &times);
    }
    reader.readAllRecords();
    return times.byRaw;
  }
  void finishClosing() {
    ml2rec::StopEvent never;
    std::atomic<bool> reaped{false};
    std::thread waiter([&] {
      ml2rec::waitForClosingCameras(never, /*timeoutNs=*/-1);
      reaped = true;
    });
    for (int i = 0; i < 4000 && !reaped; ++i) {
      clock_.advanceMs(5);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    EXPECT_TRUE(reaped);
    waiter.join();
  }
  void destroy() {
    ml2rec_session_destroy(s_);
    s_ = nullptr;
  }
  void TearDown() override {
    if (s_ != nullptr) destroy();
    std::remove(path_.c_str());
    EXPECT_EQ(fake_video::violations(), 0);
  }

  ml2rec::ManualClock clock_;
  std::string path_;
  ml2rec_session* s_ = nullptr;
  int32_t status_ = ML2REC_OK;
  bool mixedReality_ = false;
};

bool hasEvent(const std::string& what) {
  for (const std::string& e : fake_video::events()) {
    if (e == what) return true;
  }
  return false;
}

}  // namespace

TEST_F(LiveFrames, GiveTheNewestFrameWithTheTimeAndPoseItIsRecordedWith) {
  fake_video::Install fakes;
  create(1);
  start();
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  EXPECT_EQ(f.width, 64u);
  EXPECT_EQ(f.height, 32u);
  EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);  // its own pixels
  EXPECT_EQ(f.capture_time_source, 0u);  // the fake camera's results leave it to the caller
  EXPECT_NE(f.capture_ml_time_ns, 0);
  ASSERT_EQ(f.pose_valid, 1u);
  const ml2rec::Pose camera = fake_video::cameraPose(f.capture_ml_time_ns);
  EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], camera.position.x);
  EXPECT_EQ(f.t_mlworld_camera_qxyzw[3], camera.orientation.w);
  EXPECT_FALSE(std::isnan(f.t_mlworld_head_qxyzw[3]));
  clock_.advanceMs(500);
  stop();
  ml2rec_live_frame late{};
  EXPECT_EQ(ml2rec_session_acquire_live_frame(s_, &late), ML2REC_ERR_STATE);
  // The lease outlives the stop, until it is released.
  EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  EXPECT_GT(liveStats().frames_published, 5u);
  destroy();
  const std::map<int64_t, int64_t> recorded = recordedTimes();
  ASSERT_EQ(recorded.count(f.raw_capture_time_ns), 1u);
  EXPECT_EQ(recorded.at(f.raw_capture_time_ns), f.t_ns);
}

TEST_F(LiveFrames, WaitForTheResultOfAnImageThatCameFirst) {
  fake_video::Options options;
  options.readerImagesFirst = true;
  fake_video::Install fakes(options);
  create(1);
  start();
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  stop();
}

TEST_F(LiveFrames, OpenNoReaderUnlessAskedFor) {
  fake_video::Install fakes;
  create(0);
  start();
  clock_.advanceMs(500);
  ml2rec_live_frame f{};
  EXPECT_EQ(ml2rec_session_acquire_live_frame(s_, &f), ML2REC_ERR_UNSUPPORTED);
  ml2rec_live_frame_stats st{};
  EXPECT_EQ(ml2rec_session_live_frame_stats(s_, &st), ML2REC_ERR_UNSUPPORTED);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, 0), ML2REC_ERR_UNSUPPORTED);
  stop();
  EXPECT_FALSE(hasEvent("rgb_cv reader opening"));
  EXPECT_EQ(fake_video::readerImages(), 0);
}

TEST_F(LiveFrames, CloseTheReaderFirst) {
  fake_video::Install fakes;
  create(1);
  start();
  clock_.advanceMs(200);
  stop();
  const std::vector<std::string> e = fake_video::events();
  const auto at = [&](const std::string& what) { return std::find(e.begin(), e.end(), what) - e.begin(); };
  EXPECT_LT(at("rgb_cv camera opened"), at("rgb_cv reader created"));
  EXPECT_LT(at("rgb_cv reader created"), at("rgb_cv reader opening"));
  EXPECT_LT(at("rgb_cv reader closed"), at("rgb_cv camera closing"));
}

TEST_F(LiveFrames, AStopWaitsForTheReaderOnlySoLong) {
  fake_video::Options options;
  options.readerCloseNs = 8000000000;
  options.framesAfterEndDropped = true;  // the camera streams until the reader has closed
  fake_video::Install fakes(options);
  create(1);
  start();
  clock_.advanceMs(200);
  std::atomic<bool> done{false};
  std::thread stopper([&] {
    EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
    done = true;
  });
  int ms = 0;
  for (; !done; ++ms) {
    clock_.advanceMs(1);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  stopper.join();
  EXPECT_LE(ms, 2500);
  destroy();
  // Then it closes, the camera after it.
  ml2rec::StopEvent never;
  std::atomic<bool> reaped{false};
  std::thread waiter([&] {
    ml2rec::waitForClosingCameras(never);
    reaped = true;
  });
  for (int i = 0; i < 4000 && !reaped; ++i) {
    clock_.advanceMs(5);
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  EXPECT_TRUE(hasEvent("rgb_cv camera closed"));
  EXPECT_TRUE(reaped);
  waiter.join();
}

TEST_F(LiveFrames, HeldFramesCostTheAppNotTheRecording) {
  fake_video::Install fakes;
  create(1);
  start();
  std::vector<ml2rec_live_frame> held;
  int64_t newest = 0;
  while (held.size() < ml2rec::LiveFrameRing::kSlots) {
    held.emplace_back();
    ASSERT_TRUE(acquireNewerThan(newest, &held.back()));
    newest = held.back().raw_capture_time_ns;
  }
  const uint64_t writtenBefore = cvStats().frames_written;
  clock_.advanceMs(1000);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_GE(cv.frames_written - writtenBefore, 28u);
  EXPECT_LE(cv.frames_dropped, 1u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_GE(liveStats().frames_skipped, 25u);
  for (const ml2rec_live_frame& f : held) {
    EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
    EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  }
}

TEST_F(LiveFrames, CopyEveryNthFrame) {
  fake_video::Install fakes;
  create(3);
  start();
  // The fake reader drains its queue independently of ManualClock.
  for (int i = 0; i < 100 && fake_video::readerImages() < 27; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  stop();
  const ml2rec_live_frame_stats st = liveStats();
  EXPECT_GE(st.frames_in, 27u);
  EXPECT_GT(st.frames_published, 0u);
  EXPECT_LE(st.frames_published, (st.frames_in + 2) / 3);
  EXPECT_GE(st.frames_published + st.frames_unmatched + st.frames_skipped, st.frames_in / 3);
  // Live frames reuse CV's PoseThread lookup rather than looking up each frame a second time.
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_LE(static_cast<uint64_t>(fake_video::poseLookups()), cv.frames_in);
}

TEST_F(LiveFrames, SharesPoseLookupsWithRecordingAtIntervalOne) {
  fake_video::Install fakes;
  create(1);
  start();
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  ASSERT_EQ(f.pose_valid, 1u);
  const ml2rec::Pose camera = fake_video::cameraPose(f.capture_ml_time_ns);
  EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], camera.position.x);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  clock_.advanceMs(1000);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_GE(liveStats().frames_published, 20u);
  EXPECT_GT(cv.frames_in, 20u);
  EXPECT_LE(static_cast<uint64_t>(fake_video::poseLookups()), cv.frames_in);
}

TEST_F(LiveFrames, LeaveTheRecordingAloneWhenTheReaderDoesNotOpen) {
  fake_video::Options options;
  options.readerOpenFails = true;
  fake_video::Install fakes(options);
  create(1);
  start();
  clock_.advanceMs(1000);
  ml2rec_live_frame f{};
  EXPECT_EQ(ml2rec_session_acquire_live_frame(s_, &f), ML2REC_ERR_STATE);
  EXPECT_EQ(liveStats().reader_failed, 1u);
  stop();
  EXPECT_GE(cvStats().frames_written, 28u);
  EXPECT_EQ(cvStats().state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
}

// The last frame of a reader that broke is not handed out as the newest.
TEST_F(LiveFrames, SayWhenTheReaderBreaks) {
  fake_video::Options options;
  options.readerFailsAfter = 10;
  fake_video::Install fakes(options);
  create(1);
  start();
  ml2rec_live_frame f{};
  for (int i = 0; i < 200 && fake_video::readerImages() < 10; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  ASSERT_EQ(fake_video::readerImages(), 10);
  clock_.advanceMs(200);
  EXPECT_EQ(liveStats().reader_failed, 1u);
  EXPECT_EQ(ml2rec_session_acquire_live_frame(s_, &f), ML2REC_ERR_STATE);
  stop();
}

TEST_F(LiveFrames, ReopenFailedReaderOnResumeWithoutInterruptingCvCamera) {
  fake_video::Options options;
  options.readerFailsAfter = 10;
  fake_video::Install fakes(options);
  create(1);
  start();
  for (int i = 0; i < 200 && fake_video::readerImages() < 10; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  ASSERT_EQ(fake_video::readerImages(), 10);
  clock_.advanceMs(200);
  ASSERT_EQ(liveStats().reader_failed, 1u);
  ASSERT_EQ(cvStats().state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  const uint64_t publishedBefore = liveStats().frames_published;

  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock_.advanceMs(100);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 200 && liveStats().frames_published <= publishedBefore; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  EXPECT_EQ(liveStats().reader_failed, 0u);
  EXPECT_GT(liveStats().frames_published, publishedBefore);
  ml2rec_live_frame f{};
  ASSERT_EQ(ml2rec_session_acquire_live_frame(s_, &f), ML2REC_OK);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  // CV camera itself was never closed during resume.
  const std::vector<std::string> ev = fake_video::events();
  EXPECT_EQ(std::count(ev.begin(), ev.end(), "rgb_cv camera closed"), 0);
  stop();
}

TEST_F(LiveFrames, WorkBesideMixedRealityViaFanout) {
  fake_video::Install fakes;
  create(1, true);
  start();
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  EXPECT_EQ(f.width, 64u);
  EXPECT_EQ(f.height, 32u);
  EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
  ASSERT_EQ(f.pose_valid, 1u);
  const ml2rec::Pose camera = fake_video::cameraPose(f.capture_ml_time_ns);
  EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], camera.position.x);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  clock_.advanceMs(500);
  stop();
  // Main camera reader is never opened when MR is active; CV uses internal camera2_fanout.
  EXPECT_FALSE(hasEvent("rgb_cv reader opening"));
  EXPECT_TRUE(hasEvent("rgb_cv fanout opened"));
  EXPECT_GT(fake_video::fanoutImages(), 10);
  const ml2rec_stream_stats cv = cvStats();
  const ml2rec_stream_stats mr = mrStats();
  EXPECT_GE(cv.frames_written, 12u);
  EXPECT_GE(mr.frames_written, 12u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_EQ(mr.frames_in, mr.frames_written + mr.frames_dropped);
  EXPECT_EQ(cv.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_EQ(mr.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_LE(static_cast<uint64_t>(fake_video::poseLookups()), cv.frames_in + mr.frames_in);
  destroy();
  EXPECT_EQ(captureSources("rgb_cv"), (std::pair<std::string, std::string>{"camera2_fanout", "camera2_fanout"}));
  EXPECT_EQ(captureSources("rgb_mr"), (std::pair<std::string, std::string>{"camera2_surface", "camera2_surface"}));
  const std::map<int64_t, int64_t> recorded = recordedTimes();
  ASSERT_EQ(recorded.count(f.raw_capture_time_ns), 1u);
  EXPECT_EQ(recorded.at(f.raw_capture_time_ns), f.t_ns);
}

TEST_F(LiveFrames, WithoutLiveFramesKeepsZeroCopySurfaceBesideMixedReality) {
  fake_video::Install fakes;
  create(0, true);
  start();
  clock_.advanceMs(300);
  stop();
  EXPECT_FALSE(hasEvent("rgb_cv fanout opened"));
  EXPECT_FALSE(hasEvent("rgb_cv reader opening"));
  EXPECT_TRUE(hasEvent("rgb_cv camera opened"));
  destroy();
  EXPECT_EQ(captureSources("rgb_cv"), (std::pair<std::string, std::string>{"camera2_surface", "camera2_surface"}));
  EXPECT_EQ(captureSources("rgb_mr"), (std::pair<std::string, std::string>{"camera2_surface", "camera2_surface"}));
}

TEST_F(LiveFrames, AppOwnsMainAndReceivesFullSizeCvFromFanout) {
  fake_video::Install fakes;
  create(1, /*mixedReality=*/false, /*appOwnsMain=*/true);
  start();
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  EXPECT_EQ(f.width, 64u);
  EXPECT_EQ(f.height, 32u);
  EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
  EXPECT_EQ(f.intrinsics_valid, 1u);
  EXPECT_EQ(f.intrinsics[2], 48);
  EXPECT_EQ(f.intrinsics[4], 31);
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  clock_.advanceMs(500);
  stop();
  EXPECT_FALSE(hasEvent("rgb_cv reader created"));
  EXPECT_TRUE(hasEvent("rgb_cv fanout opened"));
  EXPECT_GT(cvStats().frames_written, 0u);
  destroy();
  EXPECT_EQ(captureSources("rgb_cv"),
            (std::pair<std::string, std::string>{"camera2_fanout", "camera2_fanout"}));
  EXPECT_EQ(recordedTimes().at(f.raw_capture_time_ns), f.t_ns);
}

TEST_F(LiveFrames, AppOwnsMainAndKeepsSurfaceWithoutLiveFrames) {
  fake_video::Install fakes;
  create(0, /*mixedReality=*/false, /*appOwnsMain=*/true);
  start();
  clock_.advanceMs(300);
  ml2rec_live_frame f{};
  EXPECT_EQ(ml2rec_session_acquire_live_frame(s_, &f), ML2REC_ERR_UNSUPPORTED);
  stop();
  EXPECT_FALSE(hasEvent("rgb_cv reader created"));
  EXPECT_FALSE(hasEvent("rgb_cv fanout opened"));
  EXPECT_TRUE(hasEvent("rgb_cv camera opened"));
  EXPECT_GT(cvStats().frames_written, 0u);
  destroy();
  EXPECT_EQ(captureSources("rgb_cv"),
            (std::pair<std::string, std::string>{"camera2_surface", "camera2_surface"}));
}

TEST_F(LiveFrames, FanoutHeldFramesSkipLiveWithoutDroppingVideo) {
  fake_video::Install fakes;
  create(1, true);
  start();
  std::vector<ml2rec_live_frame> held;
  int64_t newest = 0;
  while (held.size() < ml2rec::LiveFrameRing::kSlots) {
    held.emplace_back();
    ASSERT_TRUE(acquireNewerThan(newest, &held.back()));
    newest = held.back().raw_capture_time_ns;
  }
  const uint64_t writtenBefore = cvStats().frames_written;
  clock_.advanceMs(1000);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  const ml2rec_stream_stats mr = mrStats();
  EXPECT_GE(cv.frames_written - writtenBefore, 28u);
  EXPECT_LE(cv.frames_dropped, 1u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_EQ(mr.frames_in, mr.frames_written + mr.frames_dropped);
  EXPECT_GE(liveStats().frames_skipped, 25u);
  for (const ml2rec_live_frame& f : held) {
    EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
    EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  }
}

TEST_F(LiveFrames, FanoutCodecBusyMissesPreserveCountBalanceWithoutSyncRequest) {
  fake_video::Options options;
  options.busyFillOnFrames = {0, 5, 10, 11, 12, 28, 29};
  fake_video::Install fakes(options);
  create(1, true);
  start();
  const int syncsAfterStart = fake_video::syncRequests();
  clock_.advanceMs(1000);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_EQ(cv.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_GE(cv.frames_dropped, 5u);
  EXPECT_GE(cv.frames_input_busy, 5u);
  EXPECT_LE(cv.frames_input_busy, cv.frames_dropped);
  EXPECT_GE(cv.frames_written, 20u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  // Pre-encode busy drops must NOT call requestSync().
  EXPECT_EQ(fake_video::syncRequests(), syncsAfterStart);
}

TEST_F(LiveFrames, FanoutCodecFatalFillErrorFailsOnlyCv) {
  fake_video::Options options;
  options.failFillOnFrame = 4;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  clock_.advanceMs(500);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  const ml2rec_stream_stats mr = mrStats();
  EXPECT_EQ(cv.state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_EQ(mr.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_GE(mr.frames_written, 12u);
}

TEST_F(LiveFrames, FanoutCodecFatalQueueErrorFailsOnlyCv) {
  fake_video::Options options;
  options.failQueueOnFrame = 4;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  clock_.advanceMs(500);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  const ml2rec_stream_stats mr = mrStats();
  EXPECT_EQ(cv.state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_EQ(mr.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_GE(mr.frames_written, 12u);
}

// A broken encoder ends CV's recording, not the app's view of the camera.
TEST_F(LiveFrames, FanoutKeepsGivingFreshFramesAfterTheEncoderFails) {
  fake_video::Options options;
  options.encoderFails = true;  // its drain thread ends, and takes no more poses
  fake_video::Install fakes(options);
  create(1, true);
  start();
  for (int i = 0; i < 200 && cvStats().state != ML2REC_STREAM_FAILED; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  ASSERT_EQ(cvStats().state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  int64_t newestRaw = 0;
  int64_t newestT = INT64_MIN;
  // More frames than PoseThread keeps lookups for.
  for (int i = 0; i < 40; ++i) {
    ml2rec_live_frame f{};
    ASSERT_TRUE(acquireNewerThan(newestRaw, &f)) << i;
    EXPECT_GT(f.t_ns, newestT);
    EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
    ASSERT_EQ(f.pose_valid, 1u);
    const ml2rec::Pose camera = fake_video::cameraPose(f.capture_ml_time_ns);
    EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], camera.position.x);
    newestRaw = f.raw_capture_time_ns;
    newestT = f.t_ns;
    EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  }
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_EQ(cv.frames_written, 0u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
}

TEST_F(LiveFrames, FanoutInvalidImageCountedWithoutTouchingEncoder) {
  fake_video::Options options;
  options.invalidFanoutFrameOn = 3;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  clock_.advanceMs(500);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_EQ(cv.state, static_cast<uint32_t>(ML2REC_STREAM_IDLE));
  EXPECT_EQ(liveStats().frames_invalid, 1u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_EQ(fake_video::fillCalls(), fake_video::fanoutImages() - 1);
}

TEST_F(LiveFrames, FanoutEvictionReopensBufferEncoderAndSurvivesStopRace) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 300000000;
  options.failingCameras = 1;
  options.failFanoutOnly = true;
  options.cameraDisconnected = true;
  options.callsAfterFailing = true;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  clock_.advanceMs(500);
  ASSERT_EQ(cvStats().state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  EXPECT_EQ(liveStats().reader_failed, 1u);
  const uint64_t writtenBefore = cvStats().frames_written;

  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  clock_.advanceMs(150);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 120; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  EXPECT_EQ(cvStats().state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  EXPECT_EQ(liveStats().reader_failed, 0u);
  EXPECT_GT(cvStats().frames_written, writtenBefore + 15);
  ml2rec_live_frame f{};
  ASSERT_TRUE(acquireNewerThan(0, &f));
  EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
  stop();
  EXPECT_EQ(cvStats().frames_in, cvStats().frames_written + cvStats().frames_dropped);
  finishClosing();
}

TEST_F(LiveFrames, FanoutEvictionRacingStopProducesZeroViolations) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 150000000;
  options.failingCameras = 1;
  options.failFanoutOnly = true;
  options.cameraDisconnected = true;
  options.callsAfterFailing = true;
  options.cameraCloseNs = 200000000;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  clock_.advanceMs(160);
  stop();
  finishClosing();
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST_F(LiveFrames, FanoutEvictionRacingResumeWaitsForOldCloseBeforeReopen) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 150000000;
  options.failingCameras = 1;
  options.failFanoutOnly = true;
  options.cameraDisconnected = true;
  options.callsAfterFailing = true;
  options.cameraCloseNs = 250000000;
  options.readerReleaseNs = 50000000;
  fake_video::Install fakes(options);
  create(1, true);
  start();
  // Advance past eviction and immediately pause+resume so resume races drainLoop's retireRig().
  clock_.advanceMs(170);
  ASSERT_EQ(ml2rec_session_pause(s_), ML2REC_OK);
  int64_t asleep = 0;
  ASSERT_EQ(ml2rec_session_resume(s_, &asleep), ML2REC_OK);
  for (int i = 0; i < 120; ++i) {
    clock_.advanceMs(10);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
  }
  stop();
  finishClosing();
  EXPECT_EQ(fake_video::violations(), 0);
  const std::vector<std::string> ev = fake_video::events();
  int firstOpen = -1, firstClose = -1, firstRelease = -1, secondOpen = -1;
  for (int i = 0; i < static_cast<int>(ev.size()); ++i) {
    if (ev[i] == "rgb_cv fanout opened") {
      if (firstOpen < 0) firstOpen = i;
      else if (secondOpen < 0) secondOpen = i;
    } else if (ev[i] == "rgb_cv fanout closed" && firstClose < 0) {
      firstClose = i;
    } else if (ev[i] == "rgb_cv fanout released" && firstRelease < 0) {
      firstRelease = i;
    }
  }
  ASSERT_GE(firstOpen, 0);
  ASSERT_GT(firstClose, firstOpen);
  ASSERT_GT(firstRelease, firstClose);
  ASSERT_GT(secondOpen, firstRelease);
}

TEST_F(LiveFrames, RgbMrWithBufferSourceKeepsSurfaceCvAndMainReader) {
  fake_video::Install fakes;
  path_ = ::testing::TempDir() + "ml2rec_live_mrbuf" + std::to_string(getpid()) + ".vrs";
  ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
  test_config::Config config;
  config.video(test_config::kCv, "camera2", 64, 32, 30, "0", 1);
  config.video(test_config::kMr, "buffer", 64, 32, 30, "0");
  status_ = config.apply(s_);
  start();
  clock_.advanceMs(300);
  stop();
  EXPECT_FALSE(hasEvent("rgb_cv fanout opened"));
  EXPECT_TRUE(hasEvent("rgb_cv camera opened"));
  EXPECT_GT(fake_video::readerImages(), 0);
  EXPECT_EQ(fake_video::fanoutImages(), 0);
  destroy();
  EXPECT_EQ(captureSources("rgb_cv"),
            (std::pair<std::string, std::string>{"camera2_surface", "camera2_surface"}));
}

TEST_F(LiveFrames, FanoutIntervalDecimatesLiveWithoutDroppingVideo) {
  fake_video::Install fakes;
  create(3, true);
  start();
  clock_.advanceMs(1000);
  stop();
  const ml2rec_live_frame_stats ls = liveStats();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_GE(cv.frames_written, 28u);
  EXPECT_LE(cv.frames_dropped, 1u);
  EXPECT_EQ(cv.frames_in, cv.frames_written + cv.frames_dropped);
  EXPECT_GE(ls.frames_in, 27u);
  EXPECT_GT(ls.frames_published, 0u);
  EXPECT_LE(ls.frames_published, (ls.frames_in + 2) / 3);
  EXPECT_GE(ls.frames_published + ls.frames_unmatched + ls.frames_skipped, ls.frames_in / 3);
}

TEST_F(LiveFrames, FanoutInFlightFramesDuringStopStayPairedWithZeroDrops) {
  fake_video::Options opt;
  opt.fanoutStopFlushFrames = 7;
  fake_video::Install fakes(opt);
  create(1, true);
  start();
  clock_.advanceMs(500);
  stop();
  const ml2rec_stream_stats cv = cvStats();
  EXPECT_GE(cv.frames_written, 20u);
  EXPECT_EQ(cv.frames_dropped, 0u);
  EXPECT_EQ(cv.frames_in, cv.frames_written);
}

TEST_F(LiveFrames, ComeOnlyFromTheCamera) {
  ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
  test_config::Config config;
  config.video(test_config::kCv, "buffer", 64, 32, 30, "0", 1);
  EXPECT_EQ(config.apply(s_), ML2REC_ERR_INVALID_ARG);
}

TEST_F(LiveFrames, CanBeTakenOnAnyThreadWhileRecording) {
  fake_video::Install fakes;
  create(1);
  start();
  std::atomic<bool> done{false};
  std::atomic<int> taken{0};
  std::thread app([&] {
    while (!done) {
      ml2rec_live_frame f{};
      if (ml2rec_session_acquire_live_frame(s_, &f) == ML2REC_OK) {
        if (fake_video::imageTimestamp(f.data) == f.raw_capture_time_ns) ++taken;
        EXPECT_EQ(ml2rec_session_release_live_frame(s_, f.lease), ML2REC_OK);
      }
      std::this_thread::yield();
    }
  });
  for (int i = 0; i < 50; ++i) {
    clock_.advanceMs(20);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  stop();
  done = true;
  app.join();
  EXPECT_GT(taken, 0);
}

// Rejected pose requests and repeated/backward PTS never attach frame B's poses to frame A, and
// mlTime==0 pass-through entries stay strictly ordered with posed frames.
TEST(LiveFramesQueue, UniqueIdPreventsPoseMismatchOnRejectionAndReorderedPts) {
  ml2rec::VideoConfig cfg{};
  cfg.width = cfg.liveWidth = kW;
  cfg.height = cfg.liveHeight = kH;
  cfg.liveFrameIntervalFrames = 1;
  ml2rec::LiveFrames live(cfg);
  live.start();

  // Frame A is queued in pending_ (idA), but suppose PoseThread::request() rejected it.
  ml2rec::FrameMeta metaA{};
  metaA.rawTimeNs = 1000;
  metaA.captureTNs = 900;
  metaA.frameNumber = 1;
  const uint64_t idA = live.expectPoses(metaA);
  ASSERT_NE(idA, 0u);

  // Frame B arrives (even with same or smaller captureTNs/PTS) and its pose lookup succeeds.
  ml2rec::FrameMeta metaB{};
  metaB.rawTimeNs = 2000;
  metaB.captureTNs = 500;
  metaB.frameNumber = 2;
  const uint64_t idB = live.expectPoses(metaB);
  ASSERT_GT(idB, idA);

  // Frame C has no MLTime (hasPoses=false), arriving strictly after B.
  ml2rec::FrameMeta metaC{};
  metaC.rawTimeNs = 3000;
  metaC.captureTNs = 2900;
  metaC.frameNumber = 3;
  const uint64_t idC = live.expectPoses(metaC);
  ASSERT_GT(idC, idB);

  ml2rec::FramePoses posesB{};
  posesB.cameraValid = true;
  posesB.cameraPosition = {7.0f, 8.0f, 9.0f};
  posesB.cameraOrientation = {0.0f, 0.0f, 0.0f, 1.0f};
  posesB.headInWorld = {{0, 0, 0}, {0, 0, 0, 1}};
  posesB.headInMlworld = {{0, 0, 0}, {0, 0, 0, 1}};

  // PoseThread only delivers idB (idA was rejected) and then idC (hasPoses=false).
  live.onPoses(idB, true, posesB);
  live.onPoses(idC, false, ml2rec::FramePoses{});

  // Image A must get unknown poses (never B's poses!).
  live.ring().offerImage(Image(1000, 1).frame, 1001);
  ml2rec_live_frame f{};
  ASSERT_EQ(live.ring().acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 1000);
  EXPECT_EQ(f.pose_valid, 0u);
  EXPECT_EQ(live.ring().release(f.lease), ML2REC_OK);

  // Image B gets B's exact poses.
  live.ring().offerImage(Image(2000, 2).frame, 2001);
  ASSERT_EQ(live.ring().acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 2000);
  EXPECT_EQ(f.pose_valid, 1u);
  EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], 7.0f);
  EXPECT_EQ(live.ring().release(f.lease), ML2REC_OK);

  // Image C stays ordered after B with unknown poses.
  live.ring().offerImage(Image(3000, 3).frame, 3001);
  ASSERT_EQ(live.ring().acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 3000);
  EXPECT_EQ(f.pose_valid, 0u);
  EXPECT_EQ(live.ring().release(f.lease), ML2REC_OK);

  live.stop();
}

// Filling pending_ with rejected pose requests must not wedge live publication permanently: a later
// accepted request's watermark id drains the stranded entries and resumes normal delivery.
TEST(LiveFramesQueue, RecoversAfterPendingQueueSaturation) {
  ml2rec::VideoConfig cfg{};
  cfg.width = cfg.liveWidth = kW;
  cfg.height = cfg.liveHeight = kH;
  cfg.liveFrameIntervalFrames = 1;
  ml2rec::LiveFrames live(cfg);
  live.start();

  // Saturate all 32 pending_ slots with captures whose pose requests were rejected.
  for (int i = 1; i <= 32; ++i) {
    ml2rec::FrameMeta m{};
    m.rawTimeNs = i * 1000;
    m.captureTNs = i * 1000;
    ASSERT_NE(live.expectPoses(m), 0u);
  }
  // 33rd capture overflows pending_, yet still gets a monotonic watermark id > 32.
  ml2rec::FrameMeta overflow{};
  overflow.rawTimeNs = 33000;
  overflow.captureTNs = 33000;
  const uint64_t watermarkId = live.expectPoses(overflow);
  ASSERT_GT(watermarkId, 32u);

  // When PoseThread delivers watermarkId, all 32 stranded entries are drained cleanly.
  live.onPoses(watermarkId, true, ml2rec::FramePoses{});

  // Subsequent capture 34 must push into pending_ and publish with its exact poses.
  ml2rec::FrameMeta recovered{};
  recovered.rawTimeNs = 34000;
  recovered.captureTNs = 33900;
  const uint64_t id34 = live.expectPoses(recovered);
  ASSERT_GT(id34, watermarkId);

  ml2rec::FramePoses poses34{};
  poses34.cameraValid = true;
  poses34.cameraPosition = {3.0f, 4.0f, 5.0f};
  poses34.cameraOrientation = {0.0f, 0.0f, 0.0f, 1.0f};
  poses34.headInWorld = {{0, 0, 0}, {0, 0, 0, 1}};
  poses34.headInMlworld = {{0, 0, 0}, {0, 0, 0, 1}};
  live.onPoses(id34, true, poses34);

  live.ring().offerImage(Image(34000, 42).frame, 34001);
  ml2rec_live_frame f{};
  ASSERT_EQ(live.ring().acquire(&f), ML2REC_OK);
  EXPECT_EQ(f.raw_capture_time_ns, 34000);
  EXPECT_EQ(f.pose_valid, 1u);
  EXPECT_EQ(f.t_mlworld_camera_txyz_m[0], 3.0f);
  EXPECT_EQ(live.ring().release(f.lease), ML2REC_OK);

  live.stop();
}

TEST(LiveFrameRingTest, FanoutContentionReclaimsSlotsWithoutLeaking) {
  ml2rec::LiveFrameRing ring(kW, kH, /*intervalFrames=*/1);
  std::atomic<bool> stopHammer{false};
  std::thread hammer([&] {
    while (!stopHammer.load(std::memory_order_relaxed)) {
      ml2rec_live_frame f{};
      if (ring.acquire(&f) == ML2REC_OK) {
        (void)ring.release(f.lease);
      }
      (void)ring.stats();
    }
  });
  int64_t ts = 1000;
  for (int i = 0; i < 2000; ++i, ts += 1000) {
    const Image img(ts, static_cast<uint8_t>(i));
    const auto res = ring.copyToSlotNonBlocking(img.frame);
    if (res) {
      ring.finishSlot(res, ts, ts + 1);
    }
    ring.addResult(result(ts));
  }
  stopHammer.store(true, std::memory_order_relaxed);
  hammer.join();

  // Every slot must be reclaimable after contention stops.
  for (int i = 0; i < 8; ++i, ts += 1000) {
    const Image img(ts, static_cast<uint8_t>(i));
    const auto res = ring.copyToSlotNonBlocking(img.frame);
    ASSERT_TRUE(res);
    ring.finishSlot(res, ts, ts + 1);
    ring.addResult(result(ts));
    ml2rec_live_frame f{};
    ASSERT_EQ(ring.acquire(&f), ML2REC_OK);
    EXPECT_EQ(f.raw_capture_time_ns, ts);
    EXPECT_EQ(ring.release(f.lease), ML2REC_OK);
  }
}
