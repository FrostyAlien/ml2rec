// What a video stream is configured with.
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#include "config.h"

namespace ml2rec {

enum class VideoKind { kRgbCv, kRgbMr };

enum class VideoSource {
  kCamera2,        // the core opens the camera through Camera2 and feeds the encoder's input surface
  kBuffer,         // the caller submits raw frames (ml2rec_video_submit_frame); the core encodes them
  kEncoded,        // the caller writes encoded frames (ml2rec_video_write_encoded)
  kCamera2Fanout,  // CV camera into an AImageReader feeding LiveFrameRing and a buffer-input encoder
  kCamera2Hub,     // CV frames shared with a persistent live camera
};

inline bool isCamera2Source(VideoSource source) {
  return source == VideoSource::kCamera2 || source == VideoSource::kCamera2Fanout ||
         source == VideoSource::kCamera2Hub;
}

// Throw std::invalid_argument for invalid capture settings. Supply part for JSON key paths.
void validateVideoCaptureDims(uint32_t width, uint32_t height, float fps,
                              const ConfigPart* part = nullptr);

// Return live width and height, deriving zero dimensions at the exact capture aspect ratio.
// Invalid sizes throw std::invalid_argument, with JSON key paths when part is supplied.
std::pair<uint32_t, uint32_t> resolveLiveDimensions(
    uint32_t srcW, uint32_t srcH, uint32_t liveW, uint32_t liveH, const ConfigPart* part = nullptr);

// Whether both rates select the same Camera2 target FPS range.
bool matchesCaptureFps(float a, float b);

// Camera2 vendor dimensions are floats. Keep malformed metadata out of lround.
inline bool matchesCaptureDimension(float value, uint32_t expected) {
  return std::isfinite(value) && value > 0 &&
         value < static_cast<float>(std::numeric_limits<long>::max()) &&
         std::lround(value) == static_cast<long>(expected);
}

struct VideoConfig {
  VideoKind kind = VideoKind::kRgbCv;
  VideoSource source = VideoSource::kCamera2;
  uint32_t width = 0;
  uint32_t height = 0;
  float fps = 0;
  uint32_t bitrateBps = 0;              // 0 for frames the caller encoded
  uint32_t keyframeIntervalFrames = 0;  // 0: one second
  uint8_t mrCaptureMode = 0;            // Magic Leap's: 0 mixed reality, 1 virtual only, 2 camera only
  uint32_t liveFrameIntervalFrames = 0;  // CV: every that-many-th frame for the app; 0: none
  uint32_t liveWidth = 0;
  uint32_t liveHeight = 0;

  static VideoConfig read(VideoKind kind, ConfigPart& part);
};

}  // namespace ml2rec
