#include "no_alloc.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <new>
#include <thread>
#include <vector>

#include "frame_matcher.h"
#include "gaze_ring.h"
#include "live_frames.h"

namespace {

using ml2rec::test::ScopedNoAlloc;
using ml2rec::test::ScopedNoMemory;

// Direct ::operator new calls are not elidable under C++17 heap elision rules, so these
// canaries fail immediately if the linker stops binding tests/no_alloc.cpp's replacements.
TEST(NoAlloc, CanaryDetectsEveryOperatorNewOverload) {
  if (!ml2rec::test::allocatorHooksActive()) {
    GTEST_SKIP() << "global operator new hooks are disabled under Linux TSan";
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new(16);
    ASSERT_NE(p, nullptr);
    ::operator delete(p);
    EXPECT_EQ(guard.allocations(), 1u);
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new[](64);
    ASSERT_NE(p, nullptr);
    ::operator delete[](p);
    EXPECT_EQ(guard.allocations(), 1u);
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new(64, std::align_val_t{64});
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 64u, 0u);
    ::operator delete(p, std::align_val_t{64});
    EXPECT_EQ(guard.allocations(), 1u);
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new[](128, std::align_val_t{64});
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 64u, 0u);
    ::operator delete[](p, std::align_val_t{64});
    EXPECT_EQ(guard.allocations(), 1u);
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new(16, std::nothrow);
    ASSERT_NE(p, nullptr);
    ::operator delete(p, std::nothrow);
    EXPECT_EQ(guard.allocations(), 1u);
  }
  {
    ScopedNoAlloc guard;
    void* p = ::operator new(64, std::align_val_t{64}, std::nothrow);
    ASSERT_NE(p, nullptr);
    ::operator delete(p, std::align_val_t{64}, std::nothrow);
    EXPECT_EQ(guard.allocations(), 1u);
  }
}

TEST(NoAlloc, ScopesNestAndIsolateThreads) {
  if (!ml2rec::test::allocatorHooksActive()) {
    GTEST_SKIP() << "global operator new hooks are disabled under Linux TSan";
  }
  std::atomic<bool> go{false};
  std::atomic<bool> done{false};
  std::thread worker([&] {
    while (!go.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    void* p = ::operator new(32);
    ::operator delete(p);
    done.store(true, std::memory_order_release);
  });

  size_t innerAfterWorker = 0;
  size_t innerAfterSelf = 0;
  size_t outerTotal = 0;
  {
    ScopedNoAlloc outer;
    {
      ScopedNoAlloc inner;
      go.store(true, std::memory_order_release);
      while (!done.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      innerAfterWorker = inner.allocations();

      void* p = ::operator new(32);
      ::operator delete(p);
      innerAfterSelf = inner.allocations();
    }
    outerTotal = outer.allocations();
  }
  worker.join();
  EXPECT_EQ(innerAfterWorker, 0u);
  EXPECT_EQ(innerAfterSelf, 1u);
  EXPECT_EQ(outerTotal, 1u);
}

TEST(NoAlloc, ScopedNoMemoryInjectsBadAllocAndNullptr) {
  if (!ml2rec::test::allocatorHooksActive()) {
    GTEST_SKIP() << "global operator new hooks are disabled under Linux TSan";
  }
  ScopedNoMemory oom;
  EXPECT_THROW({ void* p = ::operator new(16); ::operator delete(p); }, std::bad_alloc);
  EXPECT_EQ(::operator new(16, std::nothrow), nullptr);
  EXPECT_EQ(::operator new(64, std::align_val_t{64}, std::nothrow), nullptr);
}

TEST(NoAlloc, GazeRingHotPathAllocatesNothing) {
  ml2rec::GazeRing ring;
  ml2rec_gaze_sample s{};
  s.flags = ML2REC_GAZE_VALID | ML2REC_GAZE_IN_WORLD_VALID;
  s.direction_in_head[2] = -1.0f;
  s.direction_in_world[2] = -1.0f;
  s.t_ns = 1000000;
  ring.add(s);

  ScopedNoAlloc guard;
  for (int i = 1; i <= 10; ++i) {
    s.t_ns = 1000000 + i * 16000000;
    ring.add(s);
    ml2rec_gaze_sample out{};
    EXPECT_TRUE(ring.latest(&out));
    EXPECT_TRUE(ring.at(s.t_ns - 8000000, &out));
  }
  EXPECT_EQ(guard.allocations(), 0u);
}

TEST(NoAlloc, FrameMatcherHotPathAllocatesNothing) {
  ml2rec::StreamCounters counters;
  ml2rec::FrameMatcher matcher(counters);
  ml2rec::FrameMeta meta{};
  ml2rec::FrameMeta out{};
  ScopedNoAlloc guard;
  for (int i = 1; i <= 10; ++i) {
    meta.captureTNs = i * 33000000;
    meta.rawTimeNs = meta.captureTNs;
    matcher.add(i * 33000, meta);
    EXPECT_TRUE(matcher.take(i * 33000, &out, std::chrono::milliseconds(0)));
  }
  EXPECT_EQ(guard.allocations(), 0u);
}

TEST(NoAlloc, LiveFrameRingHotPathAllocatesNothing) {
  constexpr uint32_t kW = 8, kH = 4;
  ml2rec::LiveFrameRing ring(kW, kH, 1);
  std::vector<uint8_t> y(kW * kH, 7);
  std::vector<uint8_t> uv(kW * kH / 2, 9);
  ml2rec_image_frame img{};
  img.width = kW;
  img.height = kH;
  img.pixel_format = ML2REC_PIXEL_NV12;
  img.plane_data[0] = y.data();
  img.plane_data[1] = uv.data();
  img.plane_row_stride[0] = kW;
  img.plane_row_stride[1] = kW;
  img.plane_pixel_stride[0] = 1;
  img.plane_pixel_stride[1] = 2;
  img.plane_data_length[0] = static_cast<uint32_t>(y.size());
  img.plane_data_length[1] = static_cast<uint32_t>(uv.size());

  ScopedNoAlloc guard;
  for (int i = 1; i <= 6; ++i) {
    img.raw_capture_time_ns = i * 33000000;
    ml2rec::FrameMeta meta{};
    meta.rawTimeNs = img.raw_capture_time_ns;
    meta.captureTNs = img.raw_capture_time_ns;
    ring.addResult(ml2rec::liveFrameMeta(meta));
    EXPECT_TRUE(ring.offerImage(img, img.raw_capture_time_ns + 1000));
    ml2rec_live_frame lf{};
    ASSERT_EQ(ring.acquire(&lf), ML2REC_OK);
    ASSERT_EQ(ring.release(lf.lease), ML2REC_OK);
  }
  EXPECT_EQ(guard.allocations(), 0u);
}

TEST(NoAlloc, LiveFrameRingFanoutNonBlockingPathAllocatesNothing) {
  constexpr uint32_t kW = 8, kH = 4;
  ml2rec::LiveFrameRing ring(kW, kH, 1);
  std::vector<uint8_t> y(kW * kH, 7);
  std::vector<uint8_t> uv(kW * kH / 2, 9);
  ml2rec_image_frame img{};
  img.width = kW;
  img.height = kH;
  img.pixel_format = ML2REC_PIXEL_NV12;
  img.plane_data[0] = y.data();
  img.plane_data[1] = uv.data();
  img.plane_row_stride[0] = kW;
  img.plane_row_stride[1] = kW;
  img.plane_pixel_stride[0] = 1;
  img.plane_pixel_stride[1] = 2;
  img.plane_data_length[0] = static_cast<uint32_t>(y.size());
  img.plane_data_length[1] = static_cast<uint32_t>(uv.size());

  ScopedNoAlloc guard;
  for (int i = 1; i <= 6; ++i) {
    img.raw_capture_time_ns = i * 33000000;
    ml2rec::FrameMeta meta{};
    meta.rawTimeNs = img.raw_capture_time_ns;
    meta.captureTNs = img.raw_capture_time_ns;
    ring.addResult(ml2rec::liveFrameMeta(meta));
    const auto res = ring.copyToSlotNonBlocking(img);
    ASSERT_TRUE(static_cast<bool>(res));
    EXPECT_TRUE(ring.finishSlot(res, img.raw_capture_time_ns, img.raw_capture_time_ns + 1000));
    ml2rec_live_frame lf{};
    ASSERT_EQ(ring.acquire(&lf), ML2REC_OK);
    ASSERT_EQ(ring.release(lf.lease), ML2REC_OK);
  }
  EXPECT_EQ(guard.allocations(), 0u);
}

}  // namespace
