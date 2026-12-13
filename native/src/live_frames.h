// The newest frames of the RGB camera, for the app, while the CV stream records (docs/design.md,
// decision 7). Pixels come either from a reader on the main camera (surface mode without rgb_mr)
// or from CV's camera2_fanout reader (alongside rgb_mr); the CV capture result and its pose lookup
// on PoseThread give the time, intrinsics and poses. A frame is published once it has both.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "fixed_queue.h"
#include "ml2rec/ml2rec.h"
#include "pose_thread.h"
#include "spsc_queue.h"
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

  // Non-blocking slot reservation for camera2_fanout: copies gralloc pixels once into a cached
  // ring slot so the caller can feed the encoder from cached RAM before completing publication.
  struct FanoutReservation {
    int slot = -1;
    uint8_t* pixels = nullptr;  // width * height * 3 / 2 contiguous NV12 bytes when slot >= 0
    explicit operator bool() const { return slot >= 0; }
  };

  // The image thread. Copies the image into a slot that the app does not hold; with none free it is
  // skipped and counted. An image of another size is ignored. True if it was paired and published.
  bool offerImage(const ml2rec_image_frame& image, int64_t arrivalTNs);
  // Image thread only. Non-blocking on mutex_ (skips live on contention rather than stalling
  // recording). Returns a valid reservation after copying `image` into the slot as contiguous NV12.
  FanoutReservation copyToSlotNonBlocking(const ml2rec_image_frame& image);
  // Image thread only. Non-blocking completion of a valid copyToSlotNonBlocking() reservation;
  // on mutex_ contention, marks the slot abandoned for reclamation on the next pickSlot() and counts
  // the skip without blocking the callback thread.
  bool finishSlot(FanoutReservation res, int64_t rawCaptureTimeNs, int64_t arrivalTNs);
  // Records an invalid image without blocking on mutex_.
  void noteInvalidImage(const ml2rec_image_frame& image);
  // The pose thread (or capture thread when no pose lookup runs), in capture order: metadata and
  // poses for the frame with `meta.raw_capture_time_ns`. Publishes immediately if pixels arrived.
  void addResult(const ml2rec_live_frame& meta);

  // Any thread. Leases the newest published frame, with a lease of its own. ML2REC_ERR_STATE if there
  // is none yet, or the newest is held kLeasesPerSlot times.
  int acquire(ml2rec_live_frame* out);
  // ML2REC_ERR_INVALID_ARG for a lease that is not held.
  int release(uint64_t lease);
  ml2rec_live_frame_stats stats() const;

 private:
  friend struct LiveFrameRingTestAccess;

  // kAwaiting: pixels copied, waiting for capture metadata and poses.
  enum class State { kFree, kWriting, kAwaiting, kReady };
  struct Slot {
    std::vector<uint8_t> pixels;
    State state = State::kFree;
    // Set lock-free by finishSlot() on mutex_ contention; reclaimed to kFree in pickSlot().
    std::atomic<bool> abandoned{false};
    uint32_t holds = 0;  // leases held, the first of `leases`
    std::array<uint64_t, kLeasesPerSlot> leases{};
    uint64_t sequence = 0;  // of its last publication
    ml2rec_live_frame frame{};
  };

  // Holds mutex_. Reclaims any abandoned slot, then picks a slot to copy into, or -1.
  int pickSlot();
  // Holds mutex_. Transitions a kWriting slot to kReady, kAwaiting or kFree.
  bool completeSlotLocked(int slot, int64_t rawNs, int64_t arrivalTNs);
  // Holds mutex_. Makes a slot whose pixels, result and poses are there the newest frame.
  void publish(size_t slot, const ml2rec_live_frame& meta);

  const uint32_t width_, height_, intervalFrames_;
  uint64_t offered_ = 0;  // image thread only
  mutable std::mutex mutex_;
  std::array<Slot, kSlots> slots_{};
  FixedQueue<ml2rec_live_frame, 16> results_;  // waiting for their pixels, oldest first
  int latest_ = -1;
  int64_t latestRawNs_ = INT64_MIN;
  uint64_t sequence_ = 0;
  uint64_t nextLease_ = 1;
  ml2rec_live_frame_stats stats_{};
  // Counters updated without taking mutex_ when copyToSlotNonBlocking / noteInvalidImage see contention.
  std::atomic<uint64_t> untrackedFramesIn_{0};
  std::atomic<uint64_t> contentionSkips_{0};
  std::atomic<uint64_t> untrackedInvalid_{0};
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
  void onFanoutFrameArrived() { readerFailed_.store(false, std::memory_order_seq_cst); }
  void restoreReaderFailed() { readerFailed_.store(true, std::memory_order_release); }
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

// The frame's metadata as the app gets it, with T_world_camera derived from the three poses.
ml2rec_live_frame liveFrameMeta(const FrameMeta& meta);

}  // namespace ml2rec
