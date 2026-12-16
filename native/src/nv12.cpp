#include "nv12.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <numeric>
#include <vector>

#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace ml2rec {
namespace {

bool isInterleavedYuv420(const ml2rec_image_frame& f) {
  return f.pixel_format == ML2REC_PIXEL_YUV_420_888 && f.plane_data[1] != nullptr &&
         f.plane_data[2] != nullptr && f.plane_data_length[1] > 0 && f.plane_data_length[2] > 0 &&
         f.plane_pixel_stride[1] == 2 && f.plane_pixel_stride[2] == 2 &&
         f.plane_row_stride[1] == f.plane_row_stride[2] && f.plane_data[2] == f.plane_data[1] + 1;
}

}  // namespace

bool validNv12Input(const ml2rec_image_frame& f) {
  if (f.width < 2 || f.height < 2 || (f.width & 1u) != 0 || (f.height & 1u) != 0) {
    return false;
  }
  if (f.plane_data[0] == nullptr) {
    return false;
  }
  const uint64_t w = f.width;
  const uint64_t h = f.height;
  const uint64_t cw = w / 2;
  const uint64_t cr = h / 2;

  const uint64_t rs0 = f.plane_row_stride[0];
  const uint64_t ps0 = f.plane_pixel_stride[0];
  const uint64_t len0 = f.plane_data_length[0];
  if (rs0 < w || len0 < (h - 1) * rs0 + w) {
    return false;
  }

  if (f.pixel_format == ML2REC_PIXEL_NV12) {
    if (ps0 != 0 && ps0 != 1) return false;
    if (f.plane_data[1] == nullptr) return false;
    const uint64_t rs1 = f.plane_row_stride[1];
    const uint64_t ps1 = f.plane_pixel_stride[1];
    const uint64_t len1 = f.plane_data_length[1];
    if (ps1 != 0 && ps1 != 2) return false;
    return rs1 >= w && len1 >= (cr - 1) * rs1 + w;
  }

  if (f.pixel_format != ML2REC_PIXEL_YUV_420_888) {
    return false;
  }
  if (ps0 != 1 || f.plane_data[1] == nullptr || f.plane_data[2] == nullptr) {
    return false;
  }

  if (isInterleavedYuv420(f)) {
    const uint64_t rs1 = f.plane_row_stride[1];
    const uint64_t rs2 = f.plane_row_stride[2];
    const uint64_t len1 = f.plane_data_length[1];
    const uint64_t len2 = f.plane_data_length[2];
    // Android YUV_420_888 over NV12 reports each chroma plane up to its own last element
    // ((cr - 1) * rs + w - 1), so validate each plane independently without cross-plane
    // subtraction.
    return rs1 >= w && len1 >= (cr - 1) * rs1 + (w - 1) && len2 >= (cr - 1) * rs2 + (w - 1);
  }

  for (int p = 1; p <= 2; ++p) {
    const uint64_t ps = f.plane_pixel_stride[p];
    const uint64_t rs = f.plane_row_stride[p];
    const uint64_t len = f.plane_data_length[p];
    if (ps == 0) return false;
    const uint64_t rowSpan = (cw - 1) * ps + 1;
    if (rs < rowSpan || len < (cr - 1) * rs + rowSpan) return false;
  }
  return true;
}

void copyToNv12(const ml2rec_image_frame& f, uint8_t* dst, uint32_t dstStride,
                uint32_t dstSliceHeight) {
  const size_t w = f.width;
  const size_t h = f.height;
  const size_t dstRow = dstStride;
  if (f.pixel_format == ML2REC_PIXEL_NV12 && dstRow == w && dstSliceHeight == h &&
      f.plane_row_stride[0] == w && f.plane_row_stride[1] == w &&
      f.plane_data[1] == f.plane_data[0] + w * h) {
    // Tightly packed NV12 source and destination (rowStride == width): single copy.
    std::memcpy(dst, f.plane_data[0], w * h * 3 / 2);
    return;
  }
  for (size_t y = 0; y < h; ++y) {
    std::memcpy(dst + y * dstRow, f.plane_data[0] + y * f.plane_row_stride[0], w);
  }
  uint8_t* uv = dst + dstRow * dstSliceHeight;
  const size_t chromaRows = h / 2;
  if (f.pixel_format == ML2REC_PIXEL_NV12) {
    for (size_t y = 0; y < chromaRows; ++y) {
      std::memcpy(uv + y * dstRow, f.plane_data[1] + y * f.plane_row_stride[1], w);
    }
    return;
  }
  if (isInterleavedYuv420(f)) {
    const size_t rs1 = f.plane_row_stride[1];
    const size_t rs2 = f.plane_row_stride[2];
    for (size_t y = 0; y + 1 < chromaRows; ++y) {
      std::memcpy(uv + y * dstRow, f.plane_data[1] + y * rs1, w);
    }
    // On the last row, plane 1's reported length ends on the last U byte; read the trailing V byte
    // from plane 2 to stay within each plane's bounds.
    const size_t last = chromaRows - 1;
    std::memcpy(uv + last * dstRow, f.plane_data[1] + last * rs1, w - 1);
    uv[last * dstRow + w - 1] = f.plane_data[2][last * rs2 + w - 2];
    return;
  }
  const size_t chromaCols = w / 2;
  for (size_t y = 0; y < chromaRows; ++y) {
    const uint8_t* u = f.plane_data[1] + y * f.plane_row_stride[1];
    const uint8_t* v = f.plane_data[2] + y * f.plane_row_stride[2];
    uint8_t* out = uv + y * dstRow;
    for (size_t x = 0; x < chromaCols; ++x) {
      out[2 * x] = u[x * f.plane_pixel_stride[1]];
      out[2 * x + 1] = v[x * f.plane_pixel_stride[2]];
    }
  }
}

namespace {

template <typename T>
struct AlignedDelete {
  void operator()(T* p) const { ::operator delete[](p, std::align_val_t{32}); }
};

template <typename T>
using Buffer = std::unique_ptr<T[], AlignedDelete<T>>;

template <typename T>
Buffer<T> makeBuffer(size_t count) {
  return Buffer<T>(new (std::align_val_t{32}) T[count]());
}

template <bool Chroma>
struct Plane {
  const ml2rec_image_frame& frame;
  uint8_t* enc;
  size_t stride;
  bool interleaved;

  void read(size_t y, uint8_t* row) const {
    const size_t w = frame.width;
    const auto* src = frame.plane_data[Chroma] + y * frame.plane_row_stride[Chroma];
    if (!Chroma || frame.pixel_format == ML2REC_PIXEL_NV12) {
      std::memcpy(row, src, w);
    } else if (interleaved) {
      // AImage_getPlaneData ends the last U row one byte before the last V.
      if (y + 1 == frame.height / 2) {
        std::memcpy(row, src, w - 1);
        row[w - 1] = frame.plane_data[2][y * frame.plane_row_stride[2] + w - 2];
      } else {
        std::memcpy(row, src, w);
      }
    } else {
      const auto* v = frame.plane_data[2] + y * frame.plane_row_stride[2];
      for (size_t x = 0; x < w / 2; ++x) {
        row[2 * x] = src[x * frame.plane_pixel_stride[1]];
        row[2 * x + 1] = v[x * frame.plane_pixel_stride[2]];
      }
    }
    if (enc) std::memcpy(enc + y * stride, row, w);
  }
};

#if defined(__AVX2__)
template <uint32_t Scale, bool Chroma>
inline __m256i boxPairs(const uint8_t* row) {
  __m256i bytes = _mm256_load_si256(reinterpret_cast<const __m256i*>(row));
  if constexpr (Chroma) {
    // Group U and V separately within each box, keeping the output in NV12 order.
    const __m128i order = Scale == 2
                              ? _mm_setr_epi8(0, 2, 1, 3, 4, 6, 5, 7, 8, 10, 9, 11, 12, 14, 13, 15)
                              : _mm_setr_epi8(0, 2, 4, 6, 1, 3, 5, 7, 8, 10, 12, 14, 9, 11, 13, 15);
    bytes = _mm256_shuffle_epi8(bytes, _mm256_broadcastsi128_si256(order));
  }
  return _mm256_maddubs_epi16(bytes, _mm256_set1_epi8(1));
}
#endif

// For 4x the first pair of rows saves unrounded sums, the second finishes the box.
template <uint32_t Scale, bool Chroma>
__attribute__((noinline)) void boxRows(const uint8_t* a, const uint8_t* b, uint16_t* acc,
                                       uint8_t* dst, uint32_t width) {
  uint32_t x = 0;
#if defined(__AVX2__)
  constexpr uint32_t block = 32 / Scale;
  for (; x + block <= width; x += block) {
    __m256i pairs = _mm256_add_epi16(boxPairs<Scale, Chroma>(a + x * Scale),
                                     boxPairs<Scale, Chroma>(b + x * Scale));
    if constexpr (Scale == 2) {
      const __m256i avg = _mm256_srli_epi16(_mm256_add_epi16(pairs, _mm256_set1_epi16(2)), 2);
      _mm_storeu_si128(
          reinterpret_cast<__m128i*>(dst + x),
          _mm_packus_epi16(_mm256_castsi256_si128(avg), _mm256_extracti128_si256(avg, 1)));
    } else {
      const __m256i sums = _mm256_madd_epi16(pairs, _mm256_set1_epi16(1));
      __m128i half =
          _mm_packus_epi32(_mm256_castsi256_si128(sums), _mm256_extracti128_si256(sums, 1));
      auto* saved = reinterpret_cast<__m128i*>(acc + x);
      if (!dst) {
        _mm_store_si128(saved, half);
      } else {
        half = _mm_add_epi16(half, _mm_load_si128(saved));
        const __m128i avg = _mm_srli_epi16(_mm_add_epi16(half, _mm_set1_epi16(8)), 4);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + x), _mm_packus_epi16(avg, avg));
      }
    }
  }
#endif
  constexpr uint32_t channels = Chroma ? 2 : 1;
#if defined(__AVX2__) && defined(__clang__)
  // The remaining sub-vector tail cannot fill a second vector loop.
#pragma clang loop vectorize(disable)
#endif
  for (; x < width; ++x) {
    const uint32_t base = (x / channels) * channels * Scale + x % channels;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < Scale; ++i) sum += a[base + i * channels] + b[base + i * channels];
    if constexpr (Scale == 2) {
      dst[x] = (sum + 2) >> 2;
    } else if (!dst) {
      acc[x] = sum;
    } else {
      dst[x] = (sum + acc[x] + 8) >> 4;
    }
  }
}

struct Step {
  uint16_t interior;
  uint16_t bottom;
  uint16_t nextTop;
};

struct Area {
  // Even dimensions make each half of a Y axis repeat the entire chroma plan.
  Area(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh)
      : wide(sw > 256 * dw), start(dw), steps(dh) {
    // The largest fractional start is (dw - gcd) / dw.
    const uint32_t maxSpan = (sw + dw - std::gcd(sw, dw) + dw - 1) / dw;
    taps = (maxSpan + 7) & ~7u;
    weights = makeBuffer<int16_t>(dw * taps);
    // Differencing rounded edges preserves the exact total. Beyond 256x use
    // overlap numerators directly so weight quantization cannot grow with span.
    const uint32_t total = wide ? sw : 32768;
    for (uint32_t x = 0; x < dw; ++x) {
      const uint32_t left = x * sw;
      start[x] = left / dw;
      uint32_t prev = 0;
      for (uint32_t k = 0; prev < total; ++k) {
        const uint32_t edge = std::min(sw, (start[x] + k + 1) * dw - left);
        const uint32_t next = (edge * total + sw / 2) / sw;
        weights[x * taps + k] = static_cast<int16_t>(next - prev);
        prev = next;
      }
    }

    uint32_t first = 0;
    for (uint32_t y = 0; y < dh; ++y) {
      const uint32_t end = (y + 1) * sh;
      const uint32_t last = (end - 1) / dh;
      const uint32_t part = end - last * dh;
      const auto weight = [=](uint32_t n) -> uint16_t {
        return wide ? n : (n * 32768 + sh / 2) / sh;
      };
      steps[y] = {static_cast<uint16_t>(last - first), weight(part), weight(dh - part)};
      first = last + 1;
    }
    if (!wide) {
      // Keep (sum << shift) within 16 bits even for a column of 255s.
      while ((sh << (shift + 1)) <= 256 * dh) ++shift;
      // mulhi divides by 2^16, leaving seven fractional bits in the result.
      interiorWeight = ((dh << (23 - shift)) + sh / 2) / sh;
    }
  }

  bool wide;
  uint32_t taps;
  uint32_t shift = 0;
  uint16_t interiorWeight = 0;
  Buffer<int16_t> weights;
  std::vector<uint16_t> start;
  std::vector<Step> steps;
};

template <typename T>
__attribute__((noinline)) void addInterior(const uint8_t* row, T* sums, uint32_t count) {
#if defined(__AVX2__)
  constexpr uint32_t lanes = 32 / sizeof(T);
  for (uint32_t i = 0; i < count; i += lanes) {
    auto* out = reinterpret_cast<__m256i*>(sums + i);
    const auto* in = reinterpret_cast<const __m128i*>(row + i);
    if constexpr (sizeof(T) == 2) {
      const __m256i pixels = _mm256_cvtepu8_epi16(_mm_load_si128(in));
      _mm256_store_si256(out, _mm256_add_epi16(_mm256_load_si256(out), pixels));
    } else {
      const __m256i pixels = _mm256_cvtepu8_epi32(_mm_loadl_epi64(in));
      _mm256_store_si256(out, _mm256_add_epi32(_mm256_load_si256(out), pixels));
    }
  }
#else
  for (uint32_t i = 0; i < count; ++i) sums[i] += row[i];
#endif
}

template <bool Chroma>
__attribute__((noinline)) void emitQ7(const uint8_t* row, uint16_t* sums, uint16_t* top,
                                      int16_t* out, uint32_t count, const Area& area,
                                      const Step& step) {
#if defined(__AVX2__)
  const __m256i bottom = _mm256_set1_epi16(step.bottom);
  const __m256i next = _mm256_set1_epi16(step.nextTop);
  const __m256i weight = _mm256_set1_epi16(static_cast<int16_t>(area.interiorWeight));
  const __m128i shift = _mm_cvtsi32_si128(area.shift);
  for (uint32_t i = 0; i < count; i += 16) {
    auto* acc = reinterpret_cast<__m256i*>(sums + i);
    auto* carry = reinterpret_cast<__m256i*>(top + i);
    const __m256i pixels =
        _mm256_cvtepu8_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(row + i)));
    const __m256i q7 = _mm256_slli_epi16(pixels, 7);
    const __m256i full =
        _mm256_mulhi_epu16(_mm256_sll_epi16(_mm256_load_si256(acc), shift), weight);
    const __m256i partial =
        _mm256_add_epi16(_mm256_load_si256(carry), _mm256_mulhrs_epi16(q7, bottom));
    const __m256i sum = _mm256_add_epi16(full, partial);
    _mm256_store_si256(acc, _mm256_setzero_si256());
    _mm256_store_si256(carry, _mm256_mulhrs_epi16(q7, next));
    if constexpr (Chroma) {
      const __m128i order = _mm_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, 2, 3, 6, 7, 10, 11, 14, 15);
      const __m256i uv = _mm256_shuffle_epi8(sum, _mm256_broadcastsi128_si256(order));
      const __m128i lo = _mm256_castsi256_si128(uv), hi = _mm256_extracti128_si256(uv, 1);
      _mm_store_si128(reinterpret_cast<__m128i*>(out + i / 2), _mm_unpacklo_epi64(lo, hi));
      _mm_store_si128(reinterpret_cast<__m128i*>(out + count / 2 + i / 2),
                      _mm_unpackhi_epi64(lo, hi));
    } else {
      _mm256_store_si256(reinterpret_cast<__m256i*>(out + i), sum);
    }
  }
#else
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t q7 = row[i] << 7;
    const uint32_t full =
        ((static_cast<uint32_t>(sums[i]) << area.shift) * area.interiorWeight) >> 16;
    const uint32_t partial = top[i] + ((q7 * step.bottom + 16384) >> 15);
    out[Chroma ? (i % 2) * (count / 2) + i / 2 : i] = full + partial;
    sums[i] = 0;
    top[i] = (q7 * step.nextTop + 16384) >> 15;
  }
#endif
}

// Above 256x the reduced destination axis is under 128, so even the unscaled
// boundary contribution fits in top. The full Q7 numerator fits in uint32_t.
void emitWide(const uint8_t* row, uint32_t* sums, uint16_t* top, int16_t* out, uint32_t count,
              uint32_t sh, uint32_t dh, Step step, bool chroma) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t sum = sums[i] * dh + top[i] + row[i] * step.bottom;
    out[chroma ? (i % 2) * (count / 2) + i / 2 : i] = (sum * 128 + sh / 2) / sh;
    sums[i] = 0;
    top[i] = row[i] * step.nextTop;
  }
}

#if defined(__AVX2__)
__attribute__((always_inline)) inline __m256i loadPair(const int16_t* a, const int16_t* b) {
  return _mm256_loadu2_m128i(reinterpret_cast<const __m128i*>(b),
                             reinterpret_cast<const __m128i*>(a));
}

// Each 128-bit lane computes one column for four rows. Accumulate all
// eight-tap chunks before reducing pairs and rounding Q7 * Q15 to bytes.
template <bool Multi>
__attribute__((always_inline)) inline __m256i dotPair(const int16_t* rows, size_t pitch,
                                                      const Area& area, size_t x) {
  const int16_t* a = rows + area.start[x];
  const int16_t* b = rows + area.start[x + 1];
  const size_t taps = Multi ? area.taps : 8;
  const int16_t* w = area.weights.get() + x * taps;
  __m256i p0 = _mm256_setzero_si256(), p1 = p0, p2 = p0, p3 = p0;
  size_t k = 0;
  do {
    const __m256i weights = loadPair(w + k, w + taps + k);
    auto dot = [&](size_t offset) {
      return _mm256_madd_epi16(loadPair(a + offset + k, b + offset + k), weights);
    };
    p0 = _mm256_add_epi32(p0, dot(0));
    p1 = _mm256_add_epi32(p1, dot(pitch));
    p2 = _mm256_add_epi32(p2, dot(2 * pitch));
    p3 = _mm256_add_epi32(p3, dot(3 * pitch));
    k += 8;
  } while (k < taps);
  const __m256i u = _mm256_add_epi32(_mm256_unpacklo_epi32(p0, p1), _mm256_unpackhi_epi32(p0, p1));
  const __m256i v = _mm256_add_epi32(_mm256_unpacklo_epi32(p2, p3), _mm256_unpackhi_epi32(p2, p3));
  const __m256i sum = _mm256_add_epi32(_mm256_unpacklo_epi64(u, v), _mm256_unpackhi_epi64(u, v));
  __m256i out = _mm256_srli_epi32(_mm256_add_epi32(sum, _mm256_set1_epi32(1 << 21)), 22);
  // Schedule each 4->1 reduction ahead of the next dotPair so Clang 18+ does not keep 16 YMM
  // accumulators live across dot4x8 and spill to the stack.
  asm volatile("" : "+x"(out));
  return out;
}

struct Tile {
  __m128i top, bottom;
};

template <bool Multi>
__attribute__((always_inline)) inline Tile dot4x8(const int16_t* rows, size_t pitch,
                                                  const Area& area, size_t x) {
  const __m256i ab = _mm256_packus_epi32(dotPair<Multi>(rows, pitch, area, x),
                                         dotPair<Multi>(rows, pitch, area, x + 2));
  const __m256i cd = _mm256_packus_epi32(dotPair<Multi>(rows, pitch, area, x + 4),
                                         dotPair<Multi>(rows, pitch, area, x + 6));
  const __m256i bytes = _mm256_packus_epi16(ab, cd);
  const __m128i even = _mm256_castsi256_si128(bytes), odd = _mm256_extracti128_si256(bytes, 1);
  const __m128i transpose = _mm_setr_epi8(0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15);
  const __m128i lo = _mm_shuffle_epi8(_mm_unpacklo_epi32(even, odd), transpose);
  const __m128i hi = _mm_shuffle_epi8(_mm_unpackhi_epi32(even, odd), transpose);
  return {_mm_unpacklo_epi32(lo, hi), _mm_unpackhi_epi32(lo, hi)};
}

template <bool Chroma, bool Multi>
__attribute__((noinline)) void horizontal4(const int16_t* rows, size_t pitch, const Area& area,
                                           uint8_t* const* dst, size_t width) {
  for (size_t x = 0; x < width; x += 8) {
    const Tile a = dot4x8<Multi>(rows, pitch, area, x);
    if constexpr (Chroma) {
      // A batch of four channel rows is U0, V0, U1, V1.
      _mm_storeu_si128(reinterpret_cast<__m128i*>(dst[0] + 2 * x),
                       _mm_unpacklo_epi8(a.top, _mm_srli_si128(a.top, 8)));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(dst[1] + 2 * x),
                       _mm_unpacklo_epi8(a.bottom, _mm_srli_si128(a.bottom, 8)));
    } else {
      auto store = [&](size_t y, __m128i bytes) {
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst[y] + x), bytes);
      };
      store(0, a.top);
      store(1, _mm_srli_si128(a.top, 8));
      store(2, a.bottom);
      store(3, _mm_srli_si128(a.bottom, 8));
    }
  }
}
#endif

template <bool Chroma>
void horizontal(const int16_t* rows, uint32_t pitch, uint32_t batch, const Area& area, uint8_t* dst,
                uint32_t stride, uint32_t sw) {
  constexpr uint32_t channels = Chroma ? 2 : 1;
  const uint32_t width = stride / 2;
  uint32_t first = 0;
#if defined(__AVX2__)
  if (batch == 4 && !area.wide) {
    first = width & ~7u;
    for (uint32_t i = 0; i < channels; ++i) {
      const auto* in = rows + i * 2 * pitch;
      uint8_t* out[4];
      for (uint32_t r = 0; r < 4 / channels; ++r) out[r] = dst + (2 * i + r) * stride;
      if (area.taps == 8) {
        horizontal4<Chroma, false>(in, pitch / channels, area, out, first);
      } else {
        horizontal4<Chroma, true>(in, pitch / channels, area, out, first);
      }
    }
  }
#endif
  const uint32_t divisor = (area.wide ? sw : 32768) * 128;
  for (uint32_t r = 0; r < batch; ++r) {
    for (uint32_t c = 0; c < channels; ++c) {
      const auto* row = rows + r * pitch + c * (pitch / 2);
      for (uint32_t x = first; x < width; ++x) {
        const auto* samples = row + area.start[x];
        const auto* w = area.weights.get() + x * area.taps;
#if defined(__AVX2__)
        __m128i dots = _mm_setzero_si128();
        for (uint32_t k = 0; k < area.taps; k += 8) {
          const __m128i s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(samples + k));
          const __m128i weights = _mm_load_si128(reinterpret_cast<const __m128i*>(w + k));
          dots = _mm_add_epi32(dots, _mm_madd_epi16(s, weights));
        }
        dots = _mm_add_epi32(dots, _mm_srli_si128(dots, 8));
        const int32_t sum = _mm_cvtsi128_si32(_mm_add_epi32(dots, _mm_srli_si128(dots, 4)));
#else
        int32_t sum = 0;
        for (uint32_t k = 0; k < area.taps; ++k) sum += samples[k] * w[k];
#endif
        dst[r * stride + channels * x + c] = (sum + divisor / 2) / divisor;
      }
    }
  }
}

}  // namespace

struct Nv12Resampler::Plan {
  Plan(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh)
      : scale(sw == dw       ? 1
              : sw == 2 * dw ? 2
              : sw == 4 * dw ? 4
                             : 0),
        pitch((sw + (scale ? 0 : 16) + 31) & ~31u),
        row(makeBuffer<uint8_t>(pitch * (scale == 2 || scale == 4 ? 2 : 1))) {
    if (scale == 4) sums = makeBuffer<uint16_t>(dw);
    if (scale) return;
    area = std::make_unique<Area>(sw / 2, sh / 2, dw / 2, dh / 2);
    if (area->wide) {
      wideSums = makeBuffer<uint32_t>(pitch);
    } else {
      sums = makeBuffer<uint16_t>(pitch);
    }
    top = makeBuffer<uint16_t>(pitch);
    // Each row doubles as U and V with eight guard words per channel for the last dot.
    rows = makeBuffer<int16_t>(4 * pitch);
  }

  template <bool Chroma>
  void run(const Plane<Chroma>& plane, uint8_t* dst, uint32_t dw, uint32_t dh) {
    const uint32_t height = Chroma ? dh / 2 : dh;
    const uint32_t halfW = plane.frame.width / 2, halfH = plane.frame.height / 2;
    uint8_t* a = row.get();
    uint32_t sy = 0;
    if (scale) {
      for (uint32_t y = 0; y < height; ++y) {
        uint8_t* out = dst + static_cast<size_t>(y) * dw;
        plane.read(sy++, a);
        if (scale == 1) {
          std::memcpy(out, a, dw);
          continue;
        }
        uint8_t* b = a + pitch;
        plane.read(sy++, b);
        if (scale == 2) {
          boxRows<2, Chroma>(a, b, nullptr, out, dw);
        } else {
          boxRows<4, Chroma>(a, b, sums.get(), nullptr, dw);
          plane.read(sy++, a);
          plane.read(sy++, b);
          boxRows<4, Chroma>(a, b, sums.get(), out, dw);
        }
      }
      return;
    }

    for (uint32_t y = 0; y < height; ++y) {
      const Step& step = area->steps[y < dh / 2 ? y : y - dh / 2];
      for (uint32_t i = 0; i < step.interior; ++i) {
        plane.read(sy++, a);
        if (area->wide) {
          addInterior(a, wideSums.get(), pitch);
        } else {
          addInterior(a, sums.get(), pitch);
        }
      }
      plane.read(sy++, a);
      const uint32_t slot = y % 4;
      auto* completed = rows.get() + slot * pitch;
      if (area->wide) {
        emitWide(a, wideSums.get(), top.get(), completed, pitch, halfH, dh / 2, step, Chroma);
      } else {
        emitQ7<Chroma>(a, sums.get(), top.get(), completed, pitch, *area, step);
      }
      if (slot == 3 || y + 1 == height) {
        uint8_t* out = dst + static_cast<size_t>(y - slot) * dw;
        horizontal<Chroma>(rows.get(), pitch, slot + 1, *area, out, dw, halfW);
        if constexpr (!Chroma) {
          horizontal<false>(rows.get() + halfW, pitch, slot + 1, *area, out + dw / 2, dw, halfW);
        }
      }
    }
  }

  uint32_t scale, pitch;
  Buffer<uint8_t> row;
  Buffer<uint16_t> sums, top;
  Buffer<uint32_t> wideSums;
  Buffer<int16_t> rows;
  std::unique_ptr<Area> area;
};

bool Nv12Resampler::validDimensions(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
  return sw <= UINT16_MAX && sh <= UINT16_MAX && dw >= 2 && dh >= 2 && dw <= sw && dh <= sh &&
         ((sw | sh | dw | dh) & 1u) == 0 && static_cast<uint64_t>(sw) * sh * 3 / 2 <= PTRDIFF_MAX &&
         static_cast<uint64_t>(dw) * sh == static_cast<uint64_t>(dh) * sw;
}

Nv12Resampler::Nv12Resampler(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh)
    : srcW_(sw), srcH_(sh), dstW_(dw), dstH_(dh) {
  if (!validDimensions(sw, sh, dw, dh)) return;
  try {
    plan_ = std::make_unique<Plan>(sw, sh, dw, dh);
  } catch (const std::bad_alloc&) {
    return;
  }
}

Nv12Resampler::~Nv12Resampler() = default;

void Nv12Resampler::resizeToNv12(const ml2rec_image_frame& f, uint8_t* live) {
  process(f, live, nullptr, 0, 0);
}

void Nv12Resampler::copyToNv12AndResize(const ml2rec_image_frame& f, uint8_t* enc, uint32_t stride,
                                        uint32_t slice, uint8_t* live) {
  if (!enc || stride == 0 || stride < srcW_ || slice < srcH_ ||
      static_cast<uint64_t>(slice) + srcH_ / 2 > PTRDIFF_MAX / stride) {
    return;
  }
  process(f, live, enc, stride, slice);
}

void Nv12Resampler::process(const ml2rec_image_frame& f, uint8_t* live, uint8_t* enc,
                            uint32_t stride, uint32_t slice) {
  if (!valid() || !live || f.width != srcW_ || f.height != srcH_ || !validNv12Input(f)) return;
  if (!enc && isIdentity()) {
    copyToNv12(f, live, dstW_, dstH_);
    return;
  }
  plan_->run<false>({f, enc, stride, false}, live, dstW_, dstH_);
  uint8_t* encUv = enc ? enc + static_cast<size_t>(stride) * slice : nullptr;
  plan_->run<true>({f, encUv, stride, isInterleavedYuv420(f)},
                   live + static_cast<size_t>(dstW_) * dstH_, dstW_, dstH_);
}

}  // namespace ml2rec
