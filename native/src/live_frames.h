// The newest frames of the RGB camera, for the app, while the CV stream records (docs/design.md,
// decision 7). When the app owns Main or Camera2 records MR, CV fanout supplies the pixels.
// Otherwise a Main reader supplies them. Both paths match the CV result and PoseThread lookup
// by sensor timestamp for capture time, intrinsics and poses.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

#include "fixed_queue.h"
#include "ml2rec/ml2rec.h"
#include "nv12.h"
#include "pose_thread.h"
#include "spsc_queue.h"
#include "thread_annotations.h"
#include "video_platform.h"

namespace ml2rec {

// A few frames in memory allocated at construction. The image thread, the pose thread and the app
// share one mutex, which is held for bookkeeping only, never while pixels are copied.
class LiveFrameRing {
 public:
  static constexpr size_t kSlots = 4;
  // Leases one app may hold of one frame.
  static constexpr size_t kLeasesPerSlot = 16;

  // Every `intervalFrames`-th image is copied.
  LiveFrameRing(uint32_t width, uint32_t height, uint32_t intervalFrames);

  LiveFrameRing(uint32_t srcWidth, uint32_t srcHeight, uint32_t liveWidth, uint32_t liveHeight,
                uint32_t intervalFrames);

  uint32_t srcWidth() const { return srcWidth_; }
  uint32_t srcHeight() const { return srcHeight_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  bool downscales() const { return resampler_.has_value(); }
  // Image thread only, when downscales() is true.
  Nv12Resampler& resampler() { return *resampler_; }

  // The image thread owns the live pixels until finishSlot().
  struct FanoutReservation {
    int slot = -1;
    uint8_t* pixels = nullptr;  // width * height * 3 / 2 contiguous NV12 bytes when slot >= 0
    explicit operator bool() const { return slot >= 0; }
  };

  // The image thread. Copies the image into a slot that the app does not hold; with none free it is
  // skipped and counted. An image of another size is ignored. True if it was paired and published.
  bool offerImage(const ml2rec_image_frame& image, int64_t arrivalTNs);
  // Reserves without copying so fanout can fill both outputs in one pass.
  FanoutReservation reserveSlotNonBlocking(const ml2rec_image_frame& image);
  // Image thread only. Non-blocking on mutex_ (skips live on contention rather than stalling
  // recording). Returns a valid reservation after copying `image` into the slot as contiguous NV12.
  FanoutReservation copyToSlotNonBlocking(const ml2rec_image_frame& image);
  // A busy ring defers completion of a filled reservation until its next visit.
  bool finishSlot(FanoutReservation res, int64_t rawCaptureTimeNs, int64_t arrivalTNs);
  // Records an invalid image without blocking on mutex_.
  void noteInvalidImage(const ml2rec_image_frame& image);
  // PoseThread delivers metadata and any poses in capture order. Publishes immediately if the
  // pixels for `meta.raw_capture_time_ns` have arrived.
  void addResult(const ml2rec_live_frame& meta);

  // Any thread. Leases the newest published frame, with a lease of its own. ML2REC_ERR_STATE if there
  // is none yet, or the newest is held kLeasesPerSlot times.
  int acquire(ml2rec_live_frame* out);
  // ML2REC_ERR_INVALID_ARG for a lease that is not held.
  int release(uint64_t lease);
  ml2rec_live_frame_stats stats();

 private:
  friend struct LiveFrameRingTestAccess;

  // kAwaiting: pixels copied, waiting for capture metadata and poses.
  enum class State { kFree, kWriting, kAwaiting, kReady };
  struct Slot {
    std::vector<uint8_t> pixels;
    State state = State::kFree;
    uint32_t holds = 0;  // leases held, the first of `leases`
    std::array<uint64_t, kLeasesPerSlot> leases{};
    ml2rec_live_frame frame{};
  };

  struct Completion {
    int slot;
    int64_t rawNs;
    int64_t arrivalTNs;
  };
  // Ring bookkeeping is serialized by mutex_. Only the image thread takes slots and posts copies.
  void recycle() REQUIRES(mutex_);
  void collectCopies() REQUIRES(mutex_);
  int reuseAwaiting() REQUIRES(mutex_);
  // Holds mutex_. Transitions a kWriting slot to kReady, kAwaiting or kFree.
  bool completeSlotLocked(int slot, int64_t rawNs, int64_t arrivalTNs) REQUIRES(mutex_);
  // Holds mutex_. Makes a slot whose pixels, result and poses are there the newest frame.
  void publish(size_t slot, const ml2rec_live_frame& meta) REQUIRES(mutex_);
  uint8_t* reservedPixels(int slot);

  const uint32_t srcWidth_, srcHeight_, width_, height_, intervalFrames_;
  std::optional<Nv12Resampler> resampler_;
  uint64_t offered_ = 0;  // image thread only
  std::mutex mutex_;
  SpscQueue<int, kSlots> available_;
  SpscQueue<Completion, kSlots> completed_;
  std::array<Slot, kSlots> slots_ GUARDED_BY(mutex_){};
  // Waiting for their pixels, oldest first.
  FixedQueue<ml2rec_live_frame, 16> results_ GUARDED_BY(mutex_);
  int latest_ GUARDED_BY(mutex_) = -1;
  int64_t latestRawNs_ GUARDED_BY(mutex_) = INT64_MIN;
  uint64_t nextLease_ GUARDED_BY(mutex_) = 1;
  ml2rec_live_frame_stats stats_ GUARDED_BY(mutex_){};
  // The image thread updates these without mutex_.
  std::atomic<uint64_t> framesIn_{0};
  std::atomic<uint64_t> contentionSkips_{0};
  std::atomic<uint64_t> invalid_{0};
};

// The ring and the glue between the live-frame image source (main camera reader or CV fanout), the
// CV capture result and CV's PoseThread. Exists only when live frames are asked for; the ring
// outlives the recording, for the leases the app still holds.
class LiveFrames : private FrameReaderListener {
 public:
  explicit LiveFrames(const VideoConfig& config);
  ~LiveFrames() override;

  // Prepares the live-frame path before CV's PoseThread and reader start.
  void start();
  FrameReaderListener& imageListener() { return *this; }
  // The reader broke or did not open, and has given no image since. Any thread.
  bool readerFailed() const { return readerFailed_; }
  // Logs final stats once the camera rig and PoseThread have both stopped.
  void stop();

  // CV camera's callback thread, called BEFORE PoseThread::request() with the returned id: never
  // locks or allocates. Returns 0 only when inactive; still returns a monotonic watermark id if
  // pending_ is full so the next onPoses() callback drains stranded rejected entries.
  uint64_t expectPoses(const FrameMeta& meta);
  // CV's PoseThread, in FIFO order of accepted requests: pairs poses with the matching capture
  // result by unique id (immune to repeated or backward PTS) and forwards it to the ring.
  void onPoses(uint64_t id, bool hasPoses, const FramePoses& poses);

  LiveFrameRing& ring() { return ring_; }
  // A valid image clears a reader failure only while the camera is still connected.
  void onFanoutFrameArrived(const std::atomic<bool>& cameraLost);
  void noteReaderFailed() { onReaderFailed(); }

 private:
  struct Pending {
    uint64_t id = 0;
    FrameMeta meta;
  };
  void onImage(const ml2rec_image_frame& image) override;
  void onReaderFailed() override;

  LiveFrameRing ring_;
  // Larger than PoseThread's 16-slot request queue so accepted pose requests never overflow here.
  SpscQueue<Pending, 32> pending_;
  uint64_t nextId_ = 1;  // capture callback thread only; strictly monotonic
  std::atomic<bool> active_{false};
  std::atomic<bool> readerFailed_{false};
  std::atomic<uint64_t> requestsLost_{0};
};

// Owns a fanout slot until the image callback finishes using its pixels. The image and live
// frames must outlive this guard, even when the encoder skips a frame.
class FanoutFrame {
 public:
  FanoutFrame(const ml2rec_image_frame& image, const VideoConfig& cfg, LiveFrames* live,
              const std::atomic<bool>& cameraLost);
  ~FanoutFrame();
  FanoutFrame(const FanoutFrame&) = delete;
  FanoutFrame& operator=(const FanoutFrame&) = delete;

  // False only for malformed input. A skipped live frame can still be encoded.
  explicit operator bool() const { return encodeSrc_ != nullptr; }
  // Monotonic time before live slot reservation or copying, zero if unavailable.
  int64_t arrivalTimeNs() const { return arrivalTNs_; }
  // The cached full-size NV12 view when available, otherwise the original image.
  const ml2rec_image_frame& encodeSource() const { return *encodeSrc_; }
  // Non-null only for a reserved downscaled slot.
  Nv12Resampler* resampler() const { return resize_; }
  // The reserved slot, or null when live delivery skips this image.
  uint8_t* livePixels() const { return slot_.pixels; }
  // Call when a fused encoder fill did not write the downscaled pixels.
  void resizeLive() const {
    if (resize_) resize_->resizeToNv12(*encodeSrc_, slot_.pixels);
  }

 private:
  LiveFrameRing* ring_ = nullptr;
  LiveFrameRing::FanoutReservation slot_;
  int64_t arrivalTNs_ = 0;
  Nv12Resampler* resize_ = nullptr;
  const ml2rec_image_frame* encodeSrc_ = nullptr;
  ml2rec_image_frame cached_;
};

// The frame's metadata as the app gets it, with T_world_camera derived from the three poses.
ml2rec_live_frame liveFrameMeta(const FrameMeta& meta);

}  // namespace ml2rec
