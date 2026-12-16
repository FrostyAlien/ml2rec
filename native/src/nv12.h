// Validates and copies camera frames into NV12, the layout the encoder and live frames use.
#pragma once

#include <cstdint>
#include <memory>

#include "ml2rec/ml2rec.h"

namespace ml2rec {

// Returns true iff `frame` has valid even dimensions (>= 2x2), supported pixel format,
// non-null planes, compatible strides and sufficient plane_data_length bounds.
bool validNv12Input(const ml2rec_image_frame& frame);

// Copies a validated YUV_420_888 or NV12 frame into an NV12 buffer whose Y rows are
// `dstStride` apart and whose interleaved U,V rows start `dstSliceHeight` rows after the Y plane.
void copyToNv12(const ml2rec_image_frame& frame, uint8_t* dst, uint32_t dstStride,
                uint32_t dstSliceHeight);

// Reusable, single-caller NV12 area downscaler. Only construction allocates.
class Nv12Resampler {
 public:
  // Invalid dimensions or insufficient scratch memory leave valid() false.
  Nv12Resampler(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH);
  ~Nv12Resampler();

  // Even, positive, 16-bit dimensions with equal aspect ratio and no enlargement.
  static bool validDimensions(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH);
  bool valid() const { return plan_ != nullptr; }
  // Sizes are the requested dimensions in pixels, even on failure.
  uint32_t srcWidth() const { return srcW_; }
  uint32_t srcHeight() const { return srcH_; }
  uint32_t dstWidth() const { return dstW_; }
  uint32_t dstHeight() const { return dstH_; }
  bool isIdentity() const { return valid() && srcW_ == dstW_; }

  // Writes tightly packed NV12 into a separate buffer. Invalid calls leave outputs untouched.
  void resizeToNv12(const ml2rec_image_frame& frame, uint8_t* dstLive);

  // Also writes full-resolution NV12 with copyToNv12's stride and slice layout.
  // Source and both destination buffers must be disjoint.
  void copyToNv12AndResize(const ml2rec_image_frame& frame, uint8_t* dstEnc, uint32_t dstStride,
                           uint32_t dstSliceHeight, uint8_t* dstLive);

 private:
  struct Plan;
  void process(const ml2rec_image_frame& frame, uint8_t* dstLive, uint8_t* dstEnc,
               uint32_t dstStride, uint32_t dstSliceHeight);

  uint32_t srcW_, srcH_, dstW_, dstH_;
  std::unique_ptr<Plan> plan_;
};

}  // namespace ml2rec
