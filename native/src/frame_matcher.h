// Pairs each encoded frame with the metadata of the capture it came from, and keeps a stream's
// counters balanced: once finish() has run, frames in = frames written + frames dropped.
//
// Each picture is counted once. A picture counted as dropped with one half missing (its metadata
// pushed out, or its frame given up on) is remembered while it is among the last 64, so that its
// other half is not counted again. A half that comes later than that is not counted at all.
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
#include "video_stream.h"

namespace ml2rec {

class FrameMatcher {
 public:
  explicit FrameMatcher(StreamCounters& counters) : counters_(counters) {}

  // Metadata of a captured frame that the caller has already counted as in.
  void add(int64_t ptsUs, const FrameMeta& meta);
  // One Camera2 producer, in PTS order. Never waits for the drain thread.
  void captured(int64_t ptsUs, const FrameMeta& meta);
  // A frame the camera started but could not deliver.
  void lost();

  // Finds the metadata of an encoded frame, waiting up to `timeout` for it. Frames captured before
  // it were skipped by the encoder and count as dropped. Without metadata the frame cannot be
  // stamped: it counts as in and dropped, unless it was counted already, and false is returned.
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
  void accept(int64_t ptsUs, const FrameMeta& meta);
  void collectDeferred();
  void settleOverflow();
  void push(int64_t ptsUs, const FrameMeta& meta);
  void drop(size_t n) { counters_.framesDropped += n; }
  // A picture counted as dropped whose other half may still come. Holds mutex_.
  void settle(int64_t ptsUs);
  // Whether a half of this picture was counted already. Holds mutex_.
  bool counted(int64_t ptsUs);

  StreamCounters& counters_;
  std::mutex mutex_;
  MonotonicCondition added_;
  bool inputEnded_ = false;
  // Fixed: frames are added on camera callback threads, which must not allocate.
  FixedQueue<Pending, 256> pending_;
  // Only the camera pushes. The mutex serializes collection by either thread.
  static constexpr size_t kDeferred = 32;
  SpscQueue<Pending, kDeferred> deferred_;
  // Remember exact losses for the same history as late outputs. Only beyond that
  // history does the camera report a range when it next gets mutex_ or stops.
  static constexpr size_t kHistory = 64;
  SpscQueue<int64_t, kHistory> rejected_;
  SpscQueue<int64_t, 1> firstOverflow_;
  int64_t lastOverflowUs_ = 0;
  FixedQueue<int64_t, kHistory> unmatched_;
  FixedQueue<int64_t, kHistory> settled_;
  int64_t forgottenUs_ = std::numeric_limits<int64_t>::min();  // the newest no longer in settled_
};

}  // namespace ml2rec
