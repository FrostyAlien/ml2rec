#pragma once

#include <cstdint>
#include <mutex>

#include "monotonic_condition.h"
#include "thread_annotations.h"

namespace ml2rec {

// Coalesces notifications from any number of producers for one waiting worker.
class WakeSignal {
 public:
  // Tests can exercise the condition variable even on hosts with eventfd.
  explicit WakeSignal(bool forceFallbackForTest = false);
  ~WakeSignal();

  // Nonblocking unless eventfd is unavailable.
  void signal();

  // A negative timeout waits indefinitely. Publish work before signal() and check it in ready().
  // Recheck work on return, including after interruptions or spurious wakes.
  template <typename Predicate>
  void waitForNs(int64_t timeoutNs, Predicate ready) {
#if defined(__linux__)
    if (fd_ >= 0) {
      // Drain before checking work so a signal after the check stays readable for poll().
      drainEventFd();
      if (!ready()) pollForNs(timeoutNs);
      return;
    }
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    const auto signalled = [&]() REQUIRES(mutex_) { return pending_ || ready(); };
    if (timeoutNs < 0) {
      condition_.wait(mutex_, signalled);
    } else {
      condition_.waitForNs(mutex_, timeoutNs, signalled);
    }
    pending_ = false;
  }

 private:
#if defined(__linux__)
  void drainEventFd();
  void pollForNs(int64_t timeoutNs);
  int fd_ = -1;
  bool pollErrorLogged_ = false;  // waiter only
#endif
  std::mutex mutex_;
  MonotonicCondition condition_;
  bool pending_ GUARDED_BY(mutex_) = false;
};

}  // namespace ml2rec
