// Tells a core thread to end, and lets it wait for that with a timeout.
#pragma once

#include <cstdint>
#include <mutex>

#include "monotonic_condition.h"
#include "thread_annotations.h"

namespace ml2rec {

class StopEvent {
 public:
  void set();
  void reset();
  // Waits until set() or for the time given, on the clock of monotonicNs(). Returns whether it was set.
  bool waitForNs(int64_t ns);
  // Waits until set() or until the absolute deadline on the clock of monotonicNs(). Returns whether
  // it was set.
  bool waitUntilNs(int64_t deadlineNs);

 private:
  std::mutex mutex_;
  MonotonicCondition changed_;
  bool set_ GUARDED_BY(mutex_) = false;
};

}  // namespace ml2rec
