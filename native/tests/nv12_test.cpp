#include "nv12.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "ml2rec/ml2rec.h"
#include "no_alloc.h"

namespace {

constexpr uint32_t kW = 6, kH = 4;

struct PlaneSpec {
  const uint8_t* data;
  uint32_t rowStride;
  uint32_t pixelStride;
  uint32_t length;
};

ml2rec_image_frame makeFrame(uint32_t width, uint32_t height, uint32_t format,
                             std::initializer_list<PlaneSpec> planes) {
  ml2rec_image_frame f{};
  f.width = width;
  f.height = height;
  f.pixel_format = format;
  size_t i = 0;
  for (const PlaneSpec& p : planes) {
    f.plane_data[i] = p.data;
    f.plane_row_stride[i] = p.rowStride;
    f.plane_pixel_stride[i] = p.pixelStride;
    f.plane_data_length[i] = p.length;
    ++i;
  }
  return f;
}

uint8_t yAt(uint32_t x, uint32_t y) {
  return static_cast<uint8_t>(10 * y + x);
}
uint8_t uAt(uint32_t x, uint32_t y) {
  return static_cast<uint8_t>(100 + 10 * y + x);
}
uint8_t vAt(uint32_t x, uint32_t y) {
  return static_cast<uint8_t>(200 + 10 * y + x);
}

// The packed NV12 picture every source must give.
std::vector<uint8_t> expected(uint32_t stride, uint32_t sliceHeight) {
  std::vector<uint8_t> out(stride * sliceHeight * 3 / 2, 0);
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) out[y * stride + x] = yAt(x, y);
  for (uint32_t y = 0; y < kH / 2; ++y)
    for (uint32_t x = 0; x < kW / 2; ++x) {
      out[stride * sliceHeight + y * stride + 2 * x] = uAt(x, y);
      out[stride * sliceHeight + y * stride + 2 * x + 1] = vAt(x, y);
    }
  return out;
}

std::vector<uint8_t> lumaWithPadding(uint32_t rowStride) {
  std::vector<uint8_t> y(rowStride * kH, 0xee);
  for (uint32_t r = 0; r < kH; ++r)
    for (uint32_t x = 0; x < kW; ++x) y[r * rowStride + x] = yAt(x, r);
  return y;
}

}  // namespace

TEST(Nv12, CopiesPlanarChromaWithStrides) {
  const uint32_t rowStride = 8, chromaStride = 5;
  std::vector<uint8_t> y = lumaWithPadding(rowStride), u(chromaStride * kH / 2, 0xee), v = u;
  for (uint32_t r = 0; r < kH / 2; ++r)
    for (uint32_t x = 0; x < kW / 2; ++x) {
      u[r * chromaStride + x] = uAt(x, r);
      v[r * chromaStride + x] = vAt(x, r);
    }
  const ml2rec_image_frame f =
      makeFrame(kW, kH, ML2REC_PIXEL_YUV_420_888,
                {
                    {y.data(), rowStride, 1, static_cast<uint32_t>(y.size())},
                    {u.data(), chromaStride, 1, static_cast<uint32_t>(u.size())},
                    {v.data(), chromaStride, 1, static_cast<uint32_t>(v.size())},
                });
  ASSERT_TRUE(ml2rec::validNv12Input(f));
  std::vector<uint8_t> out(kW * kH * 3 / 2, 0);
  ml2rec::copyToNv12(f, out.data(), kW, kH);
  EXPECT_EQ(out, expected(kW, kH));
}

TEST(Nv12, CopiesInterleavedChromaWithExactAndroidPlaneLengths) {
  const uint32_t rowStride = 7;
  // Exact Android AImage length for interleaved NV12-backed YUV_420_888:
  // plane 1 ends on the last U byte ((cr - 1) * rs + w - 1), plane 2 starts at plane 1 + 1 and
  // ends on the last V byte with the exact same reported length.
  const uint32_t chromaRows = kH / 2;
  const uint32_t exactAndroidLen = (chromaRows - 1) * rowStride + kW - 1;
  std::vector<uint8_t> y = lumaWithPadding(rowStride);
  std::vector<uint8_t> uv(exactAndroidLen + 1, 0xee);
  for (uint32_t r = 0; r < chromaRows; ++r)
    for (uint32_t x = 0; x < kW / 2; ++x) {
      uv[r * rowStride + 2 * x] = uAt(x, r);
      uv[r * rowStride + 2 * x + 1] = vAt(x, r);
    }
  const ml2rec_image_frame f =
      makeFrame(kW, kH, ML2REC_PIXEL_YUV_420_888,
                {
                    {y.data(), rowStride, 1, static_cast<uint32_t>(y.size())},
                    {uv.data(), rowStride, 2, exactAndroidLen},
                    {uv.data() + 1, rowStride, 2, exactAndroidLen},
                });
  ASSERT_TRUE(ml2rec::validNv12Input(f));

  const uint32_t stride = 8, sliceHeight = 6;
  std::vector<uint8_t> out(stride * sliceHeight * 3 / 2, 0);
  ml2rec::copyToNv12(f, out.data(), stride, sliceHeight);
  EXPECT_EQ(out, expected(stride, sliceHeight));

  // One byte shorter on either chroma plane must be rejected.
  ml2rec_image_frame shortU = f;
  shortU.plane_data_length[1] = exactAndroidLen - 1;
  EXPECT_FALSE(ml2rec::validNv12Input(shortU));
  ml2rec_image_frame shortV = f;
  shortV.plane_data_length[2] = exactAndroidLen - 1;
  EXPECT_FALSE(ml2rec::validNv12Input(shortV));
}

TEST(Nv12, CopiesInterleavedSingleChromaRowAndNv21AndPureNv12) {
  // Single chroma row (height == 2) with exact Android length (w - 1).
  std::vector<uint8_t> y2(kW * 2, 42);
  std::vector<uint8_t> uv2(kW, 0);
  for (uint32_t x = 0; x < kW / 2; ++x) {
    uv2[2 * x] = static_cast<uint8_t>(10 + x);
    uv2[2 * x + 1] = static_cast<uint8_t>(20 + x);
  }
  const ml2rec_image_frame h2 = makeFrame(kW, 2, ML2REC_PIXEL_YUV_420_888,
                                          {
                                              {y2.data(), kW, 1, static_cast<uint32_t>(y2.size())},
                                              {uv2.data(), kW, 2, kW - 1},
                                              {uv2.data() + 1, kW, 2, kW - 1},
                                          });
  ASSERT_TRUE(ml2rec::validNv12Input(h2));
  std::vector<uint8_t> out2(kW * 3, 0);
  ml2rec::copyToNv12(h2, out2.data(), kW, 2);
  for (uint32_t i = 0; i < kW; ++i) EXPECT_EQ(out2[kW * 2 + i], uv2[i]);

  // NV21 (V precedes U: plane_data[1] == plane_data[2] + 1) takes the generic chroma loop.
  std::vector<uint8_t> y = lumaWithPadding(kW);
  std::vector<uint8_t> vu(kW * kH / 2, 0);
  for (uint32_t r = 0; r < kH / 2; ++r)
    for (uint32_t x = 0; x < kW / 2; ++x) {
      vu[r * kW + 2 * x] = vAt(x, r);
      vu[r * kW + 2 * x + 1] = uAt(x, r);
    }
  const uint32_t nv21Len = (kH / 2 - 1) * kW + kW - 1;
  const ml2rec_image_frame nv21 = makeFrame(kW, kH, ML2REC_PIXEL_YUV_420_888,
                                            {
                                                {y.data(), kW, 1, static_cast<uint32_t>(y.size())},
                                                {vu.data() + 1, kW, 2, nv21Len},
                                                {vu.data(), kW, 2, nv21Len},
                                            });
  ASSERT_TRUE(ml2rec::validNv12Input(nv21));
  std::vector<uint8_t> outNv21(kW * kH * 3 / 2, 0);
  ml2rec::copyToNv12(nv21, outNv21.data(), kW, kH);
  EXPECT_EQ(outNv21, expected(kW, kH));

  // Pure ML2REC_PIXEL_NV12 allows plane_data[2] == nullptr and pixel strides 0 or 1/2.
  std::vector<uint8_t> uv(kW * kH / 2, 0);
  for (uint32_t r = 0; r < kH / 2; ++r)
    for (uint32_t x = 0; x < kW / 2; ++x) {
      uv[r * kW + 2 * x] = uAt(x, r);
      uv[r * kW + 2 * x + 1] = vAt(x, r);
    }
  const ml2rec_image_frame pure =
      makeFrame(kW, kH, ML2REC_PIXEL_NV12,
                {
                    {y.data(), kW, 0, static_cast<uint32_t>(y.size())},
                    {uv.data(), kW, 0, static_cast<uint32_t>(uv.size())},
                });
  ASSERT_TRUE(ml2rec::validNv12Input(pure));
  std::vector<uint8_t> outPure(kW * kH * 3 / 2, 0);
  ml2rec::copyToNv12(pure, outPure.data(), kW, kH);
  EXPECT_EQ(outPure, expected(kW, kH));
}

TEST(Nv12, RejectsInvalidDimensionsStridesFormatsAndNullPlanes) {
  std::vector<uint8_t> y(kW * kH, 1), u(kW * kH / 4, 2), v(kW * kH / 4, 3);
  const ml2rec_image_frame base =
      makeFrame(kW, kH, ML2REC_PIXEL_YUV_420_888,
                {
                    {y.data(), kW, 1, static_cast<uint32_t>(y.size())},
                    {u.data(), kW / 2, 1, static_cast<uint32_t>(u.size())},
                    {v.data(), kW / 2, 1, static_cast<uint32_t>(v.size())},
                });
  ASSERT_TRUE(ml2rec::validNv12Input(base));

  auto checkInvalid = [&](auto mutate) {
    ml2rec_image_frame bad = base;
    mutate(bad);
    EXPECT_FALSE(ml2rec::validNv12Input(bad));
  };
  checkInvalid([](auto& f) { f.width = 0; });
  checkInvalid([](auto& f) { f.height = 1; });
  checkInvalid([](auto& f) { f.width = 5; });
  checkInvalid([](auto& f) { f.height = 3; });
  checkInvalid([](auto& f) { f.pixel_format = 99; });
  checkInvalid([](auto& f) { f.plane_data[0] = nullptr; });
  checkInvalid([](auto& f) { f.plane_data[2] = nullptr; });
  checkInvalid([](auto& f) { f.plane_row_stride[0] = kW - 1; });
  checkInvalid([](auto& f) { f.plane_data_length[0] -= 1; });
  checkInvalid([](auto& f) { f.plane_pixel_stride[1] = 0; });
  checkInvalid([](auto& f) { f.plane_row_stride[2] = kW / 2 - 1; });
  checkInvalid([](auto& f) { f.plane_data_length[2] -= 1; });
  // Interleaved pointer match with mismatched chroma row stride must not take fast path
  // and must fail planar validation if length is insufficient for pixel_stride == 2.
  checkInvalid([](auto& f) {
    f.plane_data[2] = f.plane_data[1] + 1;
    f.plane_pixel_stride[1] = f.plane_pixel_stride[2] = 2;
    f.plane_row_stride[1] = kW;
    f.plane_row_stride[2] = kW + 2;
  });
}

namespace {

using ml2rec::Nv12Resampler;
using Bytes = std::vector<uint8_t>;

struct Size {
  uint32_t sw, sh, dw, dh;
  size_t inputBytes() const { return sw * sh * 3 / 2; }
  size_t outputBytes() const { return dw * dh * 3 / 2; }
};

constexpr Size kSizes[] = {
    {1440, 1080, 1440, 1080}, {1440, 1080, 720, 540},
    {1440, 1080, 360, 270},   {1440, 1080, 480, 360},
    {1440, 1080, 640, 480},   {1440, 1080, 320, 240},
    {1920, 1080, 1280, 720},  {1440, 1080, 160, 120},
    {1440, 1080, 192, 144},   {6, 2, 6, 2},
    {36, 20, 18, 10},         {72, 40, 18, 10},
    {12, 12, 6, 6},           {24, 24, 6, 6},
    {26, 26, 6, 6},           {22, 22, 20, 20},
    {142, 142, 18, 18},       {1440, 1080, 8, 6},
    {576, 576, 18, 18},       {512, 512, 2, 2},
    {1030, 1030, 4, 4},
};

enum class Pattern { Gradient, Checker, Random };

Bytes pixels(Size size, Pattern pattern) {
  Bytes result(size.inputBytes());
  uint32_t seed = 123;
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t step = p ? 2 : 1;
    const uint32_t offset = p ? size.sw * size.sh + p - 1 : 0;
    for (uint32_t y = 0; y < size.sh / step; ++y) {
      auto* row = result.data() + offset + y * size.sw;
      for (uint32_t x = 0; x < size.sw / step; ++x) {
        switch (pattern) {
          case Pattern::Gradient:
            row[x * step] = (x * 163 * step / size.sw + y * 89 * step / size.sh + 73 * p) % 256;
            break;
          case Pattern::Checker:
            row[x * step] = (x + y + p) % 2 ? 255 : 0;
            break;
          case Pattern::Random:
            seed = 1664525u * seed + 1013904223u;
            row[x * step] = seed >> 24;
            break;
        }
      }
    }
  }
  return result;
}

ml2rec_image_frame packedFrame(Size s, const Bytes& bytes) {
  const uint32_t y = s.sw * s.sh;
  return makeFrame(s.sw, s.sh, ML2REC_PIXEL_NV12,
                   {{bytes.data(), s.sw, 0, y}, {bytes.data() + y, s.sw, 0, y / 2}});
}

enum class Layout { Nv12, Android, Nv21, Planar, Strided };

struct PaddedFrame {
  Bytes y, u, v;
  ml2rec_image_frame frame;

  PaddedFrame(Size size, const Bytes& packed, Layout layout) {
    const uint32_t w = size.sw, h = size.sh;
    const uint32_t ys = w + 3, cs = w + 5;
    const uint32_t yLen = (h - 1) * ys + w;
    const auto* uv = packed.data() + w * h;
    y.resize(yLen, 0xee);
    for (uint32_t r = 0; r < h; ++r) std::memcpy(y.data() + r * ys, packed.data() + r * w, w);
    const PlaneSpec luma{y.data(), ys, 1, yLen};
    if (layout == Layout::Planar || layout == Layout::Strided) {
      auto plane = [&](Bytes& data, uint32_t channel, uint32_t ps) {
        const uint32_t span = (w / 2 - 1) * ps + 1;
        const uint32_t stride = span + 7 + channel;
        const uint32_t len = (h / 2 - 1) * stride + span;
        data.resize(len, 0xee);
        for (uint32_t r = 0; r < h / 2; ++r) {
          for (uint32_t x = 0; x < w / 2; ++x)
            data.data()[r * stride + x * ps] = uv[r * w + 2 * x + channel];
        }
        return PlaneSpec{data.data(), stride, ps, len};
      };
      frame = makeFrame(w, h, ML2REC_PIXEL_YUV_420_888,
                        {luma, plane(u, 0, layout == Layout::Planar ? 1 : 3),
                         plane(v, 1, layout == Layout::Planar ? 1 : 4)});
      return;
    }
    // The last V is the last byte of the allocation and outside the reported U view.
    const uint32_t len = (h / 2 - 1) * cs + w;
    u.resize(len, 0xee);
    const uint32_t swap = layout == Layout::Nv21;
    for (uint32_t r = 0; r < h / 2; ++r) {
      for (uint32_t x = 0; x < w; ++x) u.data()[r * cs + (x ^ swap)] = uv[r * w + x];
    }
    if (layout == Layout::Nv12) {
      frame = makeFrame(w, h, ML2REC_PIXEL_NV12, {luma, {u.data(), cs, 2, len}});
    } else {
      frame = makeFrame(
          w, h, ML2REC_PIXEL_YUV_420_888,
          {luma, {u.data() + swap, cs, 2, len - 1}, {u.data() + 1 - swap, cs, 2, len - 1}});
    }
  }
};

// Box edges in source pixel units, translated by half a pixel so pixel i covers [i, i+1).
void checkArea(Size s, const Bytes& input, const Bytes& output) {
  const double scale = static_cast<double>(s.sw) / s.dw;
  const int tolerance = scale == 1 || scale == 2 || scale == 4 ? 0 : 1;
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t step = p ? 2 : 1;
    const auto* src = input.data() + (p ? s.sw * s.sh + p - 1 : 0);
    const auto* dst = output.data() + (p ? s.dw * s.dh + p - 1 : 0);
    for (uint32_t y = 0; y < s.dh / step; ++y) {
      const double top = y * scale, bottom = std::min((y + 1) * scale, double(s.sh / step));
      for (uint32_t x = 0; x < s.dw / step; ++x) {
        const double left = x * scale, right = std::min((x + 1) * scale, double(s.sw / step));
        double sum = 0;
        for (uint32_t sy = static_cast<uint32_t>(top); sy < bottom; ++sy) {
          const double h = std::min(sy + 1.0, bottom) - std::max(double(sy), top);
          for (uint32_t sx = static_cast<uint32_t>(left); sx < right; ++sx) {
            const double w = std::min(sx + 1.0, right) - std::max(double(sx), left);
            sum += w * h * src[sy * s.sw + sx * step];
          }
        }
        const int ref = static_cast<int>(std::round(sum / (scale * scale)));
        const int actual = dst[y * s.dw + x * step];
        if (std::abs(ref - actual) > tolerance) {
          FAIL() << "plane " << p << " (" << x << "," << y << ") expected " << ref << " got "
                 << actual;
        }
      }
    }
  }
}

}  // namespace

TEST(Nv12Resampler, MatchesDoublePrecisionAreaForEachChannel) {
  for (Size s : kSizes) {
    SCOPED_TRACE(testing::PrintToString(s.dw) + "x" + testing::PrintToString(s.dh));
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    ASSERT_TRUE(resize.valid());
    EXPECT_EQ(resize.srcWidth(), s.sw);
    EXPECT_EQ(resize.srcHeight(), s.sh);
    EXPECT_EQ(resize.dstWidth(), s.dw);
    EXPECT_EQ(resize.dstHeight(), s.dh);
    EXPECT_EQ(resize.isIdentity(), s.sw == s.dw);
    for (Pattern pattern : {Pattern::Gradient, Pattern::Checker, Pattern::Random}) {
      SCOPED_TRACE(static_cast<int>(pattern));
      const Bytes input = pixels(s, pattern);
      Bytes output(s.outputBytes(), 0xab);
      resize.resizeToNv12(packedFrame(s, input), output.data());
      ASSERT_NO_FATAL_FAILURE(checkArea(s, input, output));
    }
  }
}

TEST(Nv12Resampler, PreservesConstantPlanesAcrossFrames) {
  for (Size s : kSizes) {
    SCOPED_TRACE(s.dw);
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    Bytes input(s.inputBytes()), output(s.outputBytes(), 0xab);
    for (uint8_t value : {0, 1, 127, 128, 200, 255}) {
      std::fill(input.begin(), input.end(), value);
      resize.resizeToNv12(packedFrame(s, input), output.data());
      ASSERT_EQ(output, Bytes(output.size(), value)) << "constant " << int(value);
    }
  }
}

TEST(Nv12Resampler, FusedMatchesIndependentCopiesAcrossLayoutsWithoutTouchingPadding) {
  for (Size s : kSizes) {
    SCOPED_TRACE(s.dw);
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    ASSERT_TRUE(resize.valid());
    const Bytes input = pixels(s, Pattern::Random);
    Bytes expectedLive(s.outputBytes());
    resize.resizeToNv12(packedFrame(s, input), expectedLive.data());
    const uint32_t stride = s.sw + 11, slice = s.sh + 4;
    Bytes expectedEnc(stride * slice * 3 / 2, 0xa5);
    ml2rec::copyToNv12(packedFrame(s, input), expectedEnc.data(), stride, slice);
    for (Layout layout :
         {Layout::Nv12, Layout::Android, Layout::Nv21, Layout::Planar, Layout::Strided}) {
      SCOPED_TRACE(static_cast<int>(layout));
      const PaddedFrame padded(s, input, layout);
      const auto& f = padded.frame;
      ASSERT_TRUE(ml2rec::validNv12Input(f));
      Bytes live(s.outputBytes(), 0x55), fused(s.outputBytes(), 0x77);
      Bytes enc(expectedEnc.size(), 0xa5), copied = enc;
      ml2rec::copyToNv12(f, copied.data(), stride, slice);
      resize.resizeToNv12(f, live.data());
      resize.copyToNv12AndResize(f, enc.data(), stride, slice, fused.data());
      ASSERT_EQ(copied, expectedEnc);
      ASSERT_EQ(enc, copied);
      ASSERT_EQ(live, expectedLive);
      ASSERT_EQ(fused, live);
    }
  }
}

TEST(Nv12Resampler, DoesNotAllocateOnEitherPath) {
  for (Size s : kSizes) {
    SCOPED_TRACE(s.dw);
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    ASSERT_TRUE(resize.valid());
    const Bytes input = pixels(s, Pattern::Random);
    const auto frame = packedFrame(s, input);
    Bytes live(s.outputBytes()), enc(s.inputBytes()), fused(s.outputBytes());
    size_t count;
    {
      ml2rec::test::ScopedNoAlloc guard;
      resize.resizeToNv12(frame, live.data());
      resize.copyToNv12AndResize(frame, enc.data(), s.sw, s.sh, fused.data());
      count = guard.allocations();
    }
    EXPECT_EQ(count, 0u);
    ASSERT_EQ(live, fused);
    ASSERT_EQ(enc, input);
  }
}

TEST(Nv12Resampler, RejectsInvalidSizesBeforeAllocating) {
  const Size invalid[] = {{0, 4, 2, 2},        {4, 0, 2, 2}, {4, 4, 0, 0},
                          {3, 3, 2, 2},        {6, 4, 3, 2}, {4, 6, 2, 3},
                          {4, 4, 6, 6},        {6, 4, 2, 2}, {UINT32_MAX - 1, 2, UINT32_MAX - 1, 2},
                          {65536, 65536, 2, 2}};
  for (Size s : invalid) {
    EXPECT_FALSE(Nv12Resampler::validDimensions(s.sw, s.sh, s.dw, s.dh));
    ml2rec::test::ScopedNoAlloc guard;
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    EXPECT_FALSE(resize.valid());
    EXPECT_FALSE(resize.isIdentity());
    EXPECT_EQ(guard.allocations(), 0u);
  }
  if (ml2rec::test::allocatorHooksActive()) {
    bool valid;
    {
      ml2rec::test::ScopedNoMemory failure;
      valid = Nv12Resampler(16, 16, 6, 6).valid();
    }
    EXPECT_FALSE(valid);
  }
}

TEST(Nv12Resampler, InvalidCallsLeaveBothOutputsUntouched) {
  constexpr Size s{12, 12, 6, 6};
  const Bytes input(s.inputBytes(), 23), sentinel(s.inputBytes(), 0xcc);
  const auto frame = packedFrame(s, input);
  Bytes enc = sentinel, live = sentinel;
  Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh), invalid(s.sw, s.sh, 5, 5), mismatch(6, 6, 2, 2);
  auto reject = [&](Nv12Resampler& r, const ml2rec_image_frame& f) {
    r.resizeToNv12(f, live.data());
    r.copyToNv12AndResize(f, enc.data(), s.sw, s.sh, live.data());
  };
  reject(invalid, frame);
  reject(mismatch, frame);
  auto shortFrame = frame;
  --shortFrame.plane_data_length[1];
  reject(resize, shortFrame);
  const PaddedFrame android(s, input, Layout::Android);
  for (int plane : {1, 2}) {
    auto truncated = android.frame;
    --truncated.plane_data_length[plane];
    reject(resize, truncated);
  }
  resize.resizeToNv12(frame, nullptr);
  resize.copyToNv12AndResize(frame, nullptr, s.sw, s.sh, live.data());
  resize.copyToNv12AndResize(frame, enc.data(), s.sw, s.sh, nullptr);
  resize.copyToNv12AndResize(frame, enc.data(), 0, 0, live.data());
  resize.copyToNv12AndResize(frame, enc.data(), s.sw - 1, s.sh, live.data());
  resize.copyToNv12AndResize(frame, enc.data(), s.sw, s.sh - 1, live.data());
  resize.copyToNv12AndResize(frame, enc.data(), UINT32_MAX, UINT32_MAX, live.data());
  EXPECT_EQ(live, sentinel);
  EXPECT_EQ(enc, sentinel);
}

#ifdef ML2REC_EXPECT_AVX2
#if !defined(__AVX2__)
#error "ML2REC_HOST_AVX2 requires __AVX2__ code generation"
#endif
#endif

// Pins the exact byte output across scalar (ARM/non-AVX2) and x86-64 AVX2 builds.
TEST(Nv12Resampler, MatchesCrossArchDigest) {
  uint64_t hash = 14695981039346656037ULL;
  auto mix = [&](const Bytes& data) {
    for (uint8_t b : data) {
      hash ^= b;
      hash *= 1099511628211ULL;
    }
  };
  for (Size s : kSizes) {
    Nv12Resampler resize(s.sw, s.sh, s.dw, s.dh);
    ASSERT_TRUE(resize.valid());
    for (Pattern p : {Pattern::Gradient, Pattern::Checker, Pattern::Random}) {
      const Bytes input = pixels(s, p);
      const PaddedFrame android(s, input, Layout::Android);
      Bytes live(s.outputBytes()), enc(s.inputBytes()), fused(s.outputBytes());
      resize.resizeToNv12(android.frame, live.data());
      resize.copyToNv12AndResize(android.frame, enc.data(), s.sw, s.sh, fused.data());
      ASSERT_EQ(fused, live);
      ASSERT_EQ(enc, input);
      mix(live);
    }
  }
  constexpr uint64_t kExpectedDigest = 18145780535726036038ULL;
  EXPECT_EQ(hash, kExpectedDigest);
}
