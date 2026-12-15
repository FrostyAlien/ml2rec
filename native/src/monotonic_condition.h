// A condition variable whose timed waits run on CLOCK_MONOTONIC. Those of libc++ run on the wall clock
// before Android API 30, where a time correction stretches or cuts them.
#pragma once

#include <errno.h>
#include <pthread.h>
#include <time.h>

#include <cstdint>
#include <limits>
#include <mutex>

#include "thread_annotations.h"

namespace ml2rec {

class MonotonicCondition {
 public:
  MonotonicCondition() {
#if defined(__APPLE__)
    pthread_cond_init(&cond_, nullptr);
#else
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    pthread_cond_init(&cond_, &attributes);
    pthread_condattr_destroy(&attributes);
#endif
  }
  ~MonotonicCondition() { pthread_cond_destroy(&cond_); }
  MonotonicCondition(const MonotonicCondition&) = delete;
  MonotonicCondition& operator=(const MonotonicCondition&) = delete;

  void notifyOne() { pthread_cond_signal(&cond_); }
  void notifyAll() { pthread_cond_broadcast(&cond_); }

  static int64_t nowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
  }

  template <typename Predicate>
  void wait(std::mutex& lock, Predicate predicate) REQUIRES(lock) {
    pthread_mutex_t* mutex = lock.native_handle();
    while (!check(predicate)) {
      if (pthread_cond_wait(&cond_, mutex) != 0) {
        return;
      }
    }
  }

  // Waits until the predicate holds or until the absolute CLOCK_MONOTONIC deadline.
  template <typename Predicate>
  bool waitUntilNs(std::mutex& lock, int64_t deadlineNs, Predicate predicate) REQUIRES(lock) {
    if (check(predicate)) return true;
    if (deadlineNs <= 0) return false;
    return waitUntilLoop(lock, deadlineNs, predicate);
  }

  // Waits until the predicate holds or for the duration given. Returns the predicate.
  template <typename Predicate>
  bool waitForNs(std::mutex& lock, int64_t ns, Predicate predicate) REQUIRES(lock) {
    if (check(predicate)) return true;
    if (ns <= 0) return false;
    const int64_t now = nowNs();
    const int64_t maxNs = std::numeric_limits<int64_t>::max();
    const int64_t endNs = (ns > maxNs - now) ? maxNs : now + ns;
    return waitUntilLoop(lock, endNs, predicate);
  }

 private:
  // Clang cannot match the predicate's captured mutex to the wait's mutex parameter.
  template <typename Predicate>
  static bool check(Predicate& predicate) NO_THREAD_SAFETY_ANALYSIS {
    return predicate();
  }

  template <typename Predicate>
  bool waitUntilLoop(std::mutex& lock, int64_t endNs, Predicate& predicate) REQUIRES(lock) {
    do {
      if (!waitUntil(lock, endNs)) {
        return check(predicate);
      }
    } while (!check(predicate));
    return true;
  }
  static timespec toTimespec(int64_t ns) {
    if (ns <= 0) return {0, 0};
    return {static_cast<time_t>(ns / 1000000000LL), static_cast<long>(ns % 1000000000LL)};
  }

  // True only when woken normally (rc == 0); ETIMEDOUT or EINVAL terminates the wait loop cleanly.
  bool waitUntil(std::mutex& lock, int64_t endNs) REQUIRES(lock) {
    pthread_mutex_t* mutex = lock.native_handle();
#if defined(__APPLE__)
    const int64_t left = endNs - nowNs();
    if (left <= 0) return false;
    const timespec ts = toTimespec(left);
    return pthread_cond_timedwait_relative_np(&cond_, mutex, &ts) == 0;
#else
    if (endNs <= 0) return false;
    const timespec ts = toTimespec(endNs);
    return pthread_cond_timedwait(&cond_, mutex, &ts) == 0;
#endif
  }

  pthread_cond_t cond_;
};

}  // namespace ml2rec
