#include "video_config.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ml2rec {
namespace {

// The encoder's target when the config gives none: 10 Mb/s at 1440x1080 and 30 fps, scaled with the pixel rate.
constexpr double kDefaultBitsPerPixel = 10e6 / (1440.0 * 1080.0 * 30.0);
// On ML2, H.265 up to 40 Mb/s is exact; at 80 the encoder's rate control breaks down.
constexpr uint32_t kMaxAutoBitrateBps = 40000000;

uint32_t deriveDimension(ConfigPart& part, const char* key, uint32_t given, uint32_t source,
                         uint32_t other) {
  const uint64_t product = static_cast<uint64_t>(given) * other;
  if (product % source != 0)
    part.fail(key, "cannot derive an integral live size at the recording aspect ratio");
  return static_cast<uint32_t>(product / source);
}

void readLiveSize(ConfigPart& part, VideoConfig& c) {
  if (part.has("live_width")) c.liveWidth = part.integer("live_width", 0, 4096);
  if (part.has("live_height")) c.liveHeight = part.integer("live_height", 0, 4096);
  if (c.liveWidth == 0 && c.liveHeight == 0) {
    c.liveWidth = c.width;
    c.liveHeight = c.height;
    return;
  }
  const bool givenW = c.liveWidth != 0;
  const bool givenH = c.liveHeight != 0;
  const char* key = givenW ? "live_width" : "live_height";
  if (c.source != VideoSource::kCamera2) part.fail(key, "live dimensions require camera2");
  if (!givenW) {
    c.liveWidth = deriveDimension(part, "live_height", c.liveHeight, c.height, c.width);
  } else if (!givenH) {
    c.liveHeight = deriveDimension(part, "live_width", c.liveWidth, c.width, c.height);
  }
  const auto invalidDim = [](uint32_t v, uint32_t limit) { return v < 16 || v % 2 || v > limit; };
  const bool badW = invalidDim(c.liveWidth, c.width);
  const bool badH = invalidDim(c.liveHeight, c.height);
  if (badW || badH) {
    const char* badKey = (badW && !badH)   ? (givenW ? "live_width" : "live_height")
                         : (badH && !badW) ? (givenH ? "live_height" : "live_width")
                                           : key;
    part.fail(badKey,
              "both live dimensions must be even, at least 16 and no larger than the recording");
  }
  if (static_cast<uint64_t>(c.liveWidth) * c.height !=
      static_cast<uint64_t>(c.liveHeight) * c.width) {
    const bool exactW = (static_cast<uint64_t>(c.liveWidth) * c.height) % c.width == 0;
    const bool exactH = (static_cast<uint64_t>(c.liveHeight) * c.width) % c.height == 0;
    const char* mismatchKey = (exactW && !exactH) ? "live_height" : "live_width";
    part.fail(mismatchKey,
              "live_width and live_height must preserve the recording aspect ratio exactly");
  }
}

}  // namespace

VideoConfig VideoConfig::read(VideoKind kind, ConfigPart& part) {
  VideoConfig c;
  c.kind = kind;
  // Not an option of the registry: for callers of the C API that bring their own frames.
  if (part.has("source")) {
    c.source = static_cast<VideoSource>(part.choice("source", {"camera2", "buffer", "encoded"}));
  }
  c.width = part.integer("width", 16, 4096);
  // NV12 chroma subsampling and HEVC hardware encoding require even dimensions.
  if (c.width % 2 != 0) {
    part.fail("width", "must be even");
  }
  c.height = part.integer("height", 16, 4096);
  if (c.height % 2 != 0) {
    part.fail("height", "must be even");
  }
  c.fps = static_cast<float>(part.number("fps", 1, 60));
  // On ML2, H.265 up to 40 Mb/s is exact; at 80 the encoder's rate control breaks down.
  c.bitrateBps = part.integer("bitrate_bps", 0, 80000000);
  c.keyframeIntervalFrames = part.integer("keyframe_interval_frames", 0, 1000);
  if (kind == VideoKind::kRgbCv) {
    readLiveSize(part, c);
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
