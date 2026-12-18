#include "video_config.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <tuple>

namespace ml2rec {
namespace {

// The encoder's target when the config gives none: 10 Mb/s at 1440x1080 and 30 fps, scaled with the pixel rate.
constexpr double kDefaultBitsPerPixel = 10e6 / (1440.0 * 1080.0 * 30.0);
// On ML2, H.265 up to 40 Mb/s is exact; at 80 the encoder's rate control breaks down.
constexpr uint32_t kMaxAutoBitrateBps = 40000000;

constexpr uint32_t kMinDimension = 16;
constexpr uint32_t kMaxDimension = 4096;
constexpr float kMinFps = 1;
constexpr float kMaxFps = 60;

[[noreturn]] void fail(const ConfigPart* part, const char* key, const char* problem) {
  if (part) part->fail(key, problem);
  throw std::invalid_argument(std::string(key) + ": " + problem);
}

void validateDimension(uint32_t value, const char* key, const ConfigPart* part) {
  if (value < kMinDimension || value > kMaxDimension) {
    fail(part, key, "must be an integer from 16 to 4096");
  }
  // NV12 chroma subsampling and HEVC hardware encoding require even dimensions.
  if (value % 2 != 0) fail(part, key, "must be even");
}

bool validFps(float fps) {
  return fps >= kMinFps && fps <= kMaxFps;
}

}  // namespace

void validateVideoCaptureDims(uint32_t width, uint32_t height, float fps, const ConfigPart* part) {
  validateDimension(width, "width", part);
  validateDimension(height, "height", part);
  if (!validFps(fps)) fail(part, "fps", "must be a number from 1 to 60");
}

bool matchesCaptureFps(float a, float b) {
  // Camera2Source::start sets both ends of ACAMERA_CONTROL_AE_TARGET_FPS_RANGE to lround(fps).
  return validFps(a) && validFps(b) && std::lround(a) == std::lround(b);
}

std::pair<uint32_t, uint32_t> resolveLiveDimensions(uint32_t srcW, uint32_t srcH, uint32_t liveW,
                                                    uint32_t liveH, const ConfigPart* part) {
  validateDimension(srcW, "width", part);
  validateDimension(srcH, "height", part);
  if (liveW == 0 && liveH == 0) return {srcW, srcH};

  const char* key = liveW ? "live_width" : "live_height";
  const auto derive = [&](uint32_t given, uint32_t source, uint32_t other) {
    const uint64_t product = static_cast<uint64_t>(given) * other;
    if (product % source != 0) {
      fail(part, key, "cannot derive an integral live size at the recording aspect ratio");
    }
    return product / source;
  };
  const uint64_t w = liveW ? liveW : derive(liveH, srcH, srcW);
  const uint64_t h = liveH ? liveH : derive(liveW, srcW, srcH);
  const bool badW = w < kMinDimension || w % 2 || w > srcW;
  const bool badH = h < kMinDimension || h % 2 || h > srcH;
  if (badW || badH) {
    const char* badKey = liveW && liveH && !badW ? "live_height" : key;
    fail(part, badKey,
         "both live dimensions must be even, at least 16 and no larger than the recording");
  }
  if (w * srcH != h * srcW) {
    const bool exactW = w * srcH % srcW == 0;
    const bool exactH = h * srcW % srcH == 0;
    fail(part, exactW && !exactH ? "live_height" : "live_width",
         "live_width and live_height must preserve the recording aspect ratio exactly");
  }
  return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

VideoConfig VideoConfig::read(VideoKind kind, ConfigPart& part) {
  VideoConfig c;
  c.kind = kind;
  // Not an option of the registry: for callers of the C API that bring their own frames.
  if (part.has("source")) {
    c.source = static_cast<VideoSource>(part.choice("source", {"camera2", "buffer", "encoded"}));
  }
  c.width = part.integer("width", kMinDimension, kMaxDimension);
  c.height = part.integer("height", kMinDimension, kMaxDimension);
  c.fps = static_cast<float>(part.number("fps", kMinFps, kMaxFps));
  validateVideoCaptureDims(c.width, c.height, c.fps, &part);
  // On ML2, H.265 up to 40 Mb/s is exact; at 80 the encoder's rate control breaks down.
  c.bitrateBps = part.integer("bitrate_bps", 0, 80000000);
  c.keyframeIntervalFrames = part.integer("keyframe_interval_frames", 0, 1000);
  if (kind == VideoKind::kRgbCv) {
    const uint32_t w = part.has("live_width") ? part.integer("live_width", 0, kMaxDimension) : 0;
    const uint32_t h = part.has("live_height") ? part.integer("live_height", 0, kMaxDimension) : 0;
    if ((w || h) && c.source != VideoSource::kCamera2) {
      part.fail(w ? "live_width" : "live_height", "live dimensions require camera2");
    }
    std::tie(c.liveWidth, c.liveHeight) = resolveLiveDimensions(c.width, c.height, w, h, &part);
    c.liveFrameIntervalFrames = part.integer("live_frame_interval_frames", 0, 60);
    if (c.liveFrameIntervalFrames > 0 && c.source != VideoSource::kCamera2) {
      throw std::invalid_argument(
          "streams.rgb_cv.live_frame_interval_frames: live frames come from the camera, not the caller");
    }
  }
  if (kind == VideoKind::kRgbMr) {
    c.mrCaptureMode =
        static_cast<uint8_t>(part.choice("capture_mode", {"mixed_reality", "virtual_only", "camera_only"}));
  }
  if (c.bitrateBps == 0 && c.source != VideoSource::kEncoded) {
    const double scaled = static_cast<double>(c.width) * c.height * c.fps * kDefaultBitsPerPixel;
    c.bitrateBps = static_cast<uint32_t>(std::min<int64_t>(std::llround(scaled), kMaxAutoBitrateBps));
  }
  return c;
}

}  // namespace ml2rec
