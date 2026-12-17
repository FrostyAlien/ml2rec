#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

#include "fixed_queue.h"
#include "monotonic_condition.h"
#include "pose.h"
#include "thread_annotations.h"

namespace ml2rec {

// What a frame records about where it was taken. NaN where unknown.
struct FramePoses {
  bool cameraValid = false;
  Vec3f cameraPosition;
  Quatf cameraOrientation;
  // The head in `world` and in Magic Leap's world, which link gaze to the camera.
  Pose headInWorld = Pose::unknown();
  Pose headInMlworld = Pose::unknown();
  bool spaceChanged = false;  // `world` changed after the exposure: headInWorld is unknown
};

// Ordered pose results shared by one lookup worker and one encoder drain.
class PoseBuffer {
 public:
  // Late lookups cannot change a frame the drain already took.
  void put(int64_t ptsUs, const FramePoses& poses) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return;
      stalled_ = false;
      if (ptsUs > lastTakenPtsUs_) {
        results_.push({ptsUs, poses});  // drops the oldest, which was never taken
      }
    }
    looked_.notifyOne();
  }

  // Wait at most 10 ms for this PTS. After a timeout, skip waits until a lookup completes.
  bool take(int64_t ptsUs, FramePoses* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto arrived = [&]() REQUIRES(mutex_) {
      while (!results_.empty() && results_.front().ptsUs < ptsUs) {
        results_.pop();
      }
      return !results_.empty() || closed_;
    };
    if (!arrived() && !stalled_ && !looked_.waitForNs(mutex_, kTakeWaitNs, arrived)) {
      stalled_ = true;
    }
    lastTakenPtsUs_ = ptsUs;
    if (results_.empty() || results_.front().ptsUs != ptsUs) {
      ++notReady_;
      return false;
    }
    *out = results_.front().poses;
    results_.pop();
    return true;
  }

  // Wake the drain and keep completed results unless the drain has already stopped.
  void close(bool discard = false) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
      if (discard) results_.clear();
    }
    looked_.notifyAll();
  }

  // Start a new sequence before either thread runs. Counts span restarts.
  void reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    results_.clear();
    lastTakenPtsUs_ = INT64_MIN;
    stalled_ = false;
    closed_ = false;
  }

  // Number of frames taken without a matching result.
  uint64_t notReady() const { return notReady_.load(); }

 private:
  // Lookups took at most 5.1 ms on the desk.
  static constexpr int64_t kTakeWaitNs = 10000000;
  struct Result {
    int64_t ptsUs = 0;
    FramePoses poses;
  };

  std::mutex mutex_;
  MonotonicCondition looked_;
  FixedQueue<Result, 32> results_ GUARDED_BY(mutex_);
  int64_t lastTakenPtsUs_ GUARDED_BY(mutex_) = INT64_MIN;
  bool stalled_ GUARDED_BY(mutex_) = false;
  bool closed_ GUARDED_BY(mutex_) = false;
  std::atomic<uint64_t> notReady_{0};
};

}  // namespace ml2rec
