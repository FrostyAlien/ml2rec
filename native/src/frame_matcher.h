// Pairs each encoded frame with the metadata of the capture it came from, and keeps a stream's
// counters balanced: once finish() has run, frames in = frames written + frames dropped.
//
// Each picture is counted once within the deferred and rejected history. Beyond it the camera
// reports an overflow range. Advancing the cutoff can undercount missing results even before
// that range or double-count late results whose frames already timed out.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>

#include "fixed_queue.h"
#include "monotonic_condition.h"
#include "spsc_queue.h"
#include "stream_base.h"
#include "thread_annotations.h"
#include "video_stream.h"

namespace ml2rec {

class FrameMatcher {
 public:
  // Disable capture counting when the image callback accounts for encoder input. Explicit
  // capture losses still count because no image will arrive for them.
  explicit FrameMatcher(StreamCounters& counters, bool countCaptures = true)
      : counters_(counters), countCaptures_(countCaptures) {}

  // Metadata of a captured frame that the caller has already counted as in.
  void add(int64_t ptsUs, const FrameMeta& meta);
  // One Camera2 producer, in PTS order. Never waits for the drain thread.
  void captured(int64_t ptsUs, const FrameMeta& meta);
  // A frame the camera started but could not deliver.
  void lost();

  // Wait up to `timeout` for matching metadata. With capture counting enabled, skipped captures
  // count as drops and a missing capture counts as in and dropped unless already counted.
  bool take(int64_t ptsUs, FrameMeta* out, std::chrono::milliseconds timeout);

  // Called once the camera and caller gates have closed. No more metadata can arrive.
  void endInput();
  // No more encoded frames will come: what is still waiting was dropped.
  void discardPending();
  // After capture and drain have both stopped.
  void finish();

 private:
  friend struct FrameMatcherTestAccess;
  struct Pending {
    int64_t ptsUs = 0;
    FrameMeta meta;
  };
  void accept(int64_t ptsUs, const FrameMeta& meta) REQUIRES(mutex_);
  void collectDeferred() REQUIRES(mutex_);
  void settleOverflow() REQUIRES(mutex_);
  void push(int64_t ptsUs, const FrameMeta& meta) REQUIRES(mutex_);
  void drop(size_t n) {
    if (countCaptures_) counters_.framesDropped += n;
  }
  // A picture counted as dropped whose other half may still come. Holds mutex_.
  void settle(int64_t ptsUs) REQUIRES(mutex_);
  // Whether a half of this picture was counted already. Holds mutex_.
  bool counted(int64_t ptsUs) REQUIRES(mutex_);

  StreamCounters& counters_;
  const bool countCaptures_;
  std::mutex mutex_;
  MonotonicCondition added_;
  bool inputEnded_ GUARDED_BY(mutex_) = false;
  // Fixed: frames are added on camera callback threads, which must not allocate.
  FixedQueue<Pending, 256> pending_ GUARDED_BY(mutex_);
  // Only the camera pushes. The mutex serializes collection by either thread.
  static constexpr size_t kDeferred = 32;
  SpscQueue<Pending, kDeferred> deferred_;
  // Remember exact losses for the same history as late outputs. Only beyond that
  // history does the camera report a range when it next gets mutex_ or stops.
  static constexpr size_t kHistory = 64;
  SpscQueue<int64_t, kHistory> rejected_;
  SpscQueue<int64_t, 1> firstOverflow_;
  // The camera owns this until the gates close, then endInput() settles the final range.
  int64_t lastOverflowUs_ = 0;
  FixedQueue<int64_t, kHistory> unmatched_ GUARDED_BY(mutex_);
  FixedQueue<int64_t, kHistory> settled_ GUARDED_BY(mutex_);
  // The newest no longer in settled_.
  int64_t forgottenUs_ GUARDED_BY(mutex_) = std::numeric_limits<int64_t>::min();
};

}  // namespace ml2rec
