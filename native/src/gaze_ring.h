// The gaze samples of the last two seconds, for the app.
#pragma once

#include <array>
#include <mutex>

#include "ml2rec/ml2rec.h"
#include "thread_annotations.h"

namespace ml2rec {

class GazeRing {
 public:
  // In time order. `spaceEpoch`: the `world` its world ray is in (XrReader::spaceEpoch()).
  void add(const ml2rec_gaze_sample& sample, uint64_t spaceEpoch = 0);
  void clear();
  // False if there is none.
  bool latest(ml2rec_gaze_sample* out) const;
  // Between the samples around the time. False if one is missing or not valid, or they are too far apart.
  // Across a change of `world` the world ray is not valid: the two are in different spaces.
  bool at(int64_t tNs, ml2rec_gaze_sample* out) const;

 private:
  static constexpr size_t kSize = 128;
  // i: how many samples before the newest.
  size_t index(size_t i) const REQUIRES(mutex_) { return (next_ + kSize - 1 - i) % kSize; }
  const ml2rec_gaze_sample& before(size_t i) const REQUIRES(mutex_) { return samples_[index(i)]; }

  mutable std::mutex mutex_;  // held for a copy only
  std::array<ml2rec_gaze_sample, kSize> samples_ GUARDED_BY(mutex_){};
  std::array<uint64_t, kSize> epochs_ GUARDED_BY(mutex_){};
  size_t next_ GUARDED_BY(mutex_) = 0;
  size_t count_ GUARDED_BY(mutex_) = 0;
};

}  // namespace ml2rec
