// Lets calls in from other threads until it is closed. close() returns once the last one has left, so
// what they use can then be taken apart. Entering never waits.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include "logging.h"

namespace ml2rec {

class CallGate {
 public:
  // A call's stay. Converts to false if the gate was closed.
  class Pass {
   public:
    explicit Pass(CallGate& gate)
        : gate_(gate), in_((gate.state_.fetch_add(1, std::memory_order_acq_rel) & kClosed) == 0) {
      if (!in_) gate_.state_.fetch_sub(1, std::memory_order_release);
    }
    ~Pass() {
      if (in_) gate_.state_.fetch_sub(1, std::memory_order_release);
    }
    Pass(const Pass&) = delete;
    Pass& operator=(const Pass&) = delete;
    explicit operator bool() const { return in_; }

   private:
    CallGate& gate_;
    const bool in_;
  };

  void open() { state_.fetch_and(~kClosed, std::memory_order_acq_rel); }
  // Lets no new call in, without waiting for those inside; close() waits for them later.
  void shut() { state_.fetch_or(kClosed, std::memory_order_acq_rel); }
  void close(const char* name = nullptr) {
    state_.fetch_or(kClosed, std::memory_order_acq_rel);
    if (state_.load(std::memory_order_acquire) == kClosed) {
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    int64_t lastWarnMs = 0;
    while (state_.load(std::memory_order_acquire) != kClosed) {
      std::this_thread::sleep_for(std::chrono::microseconds(100));
      if (name != nullptr) {
        const int64_t elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - start)
                                      .count();
        if (elapsedMs >= 500 && (lastWarnMs == 0 || elapsedMs - lastWarnMs >= 1000)) {
          lastWarnMs = elapsedMs;
          LOGW("CallGate(%s): still waiting for %u call(s) after %lld ms", name,
               static_cast<unsigned>(state_.load(std::memory_order_relaxed) & ~kClosed),
               static_cast<long long>(elapsedMs));
        }
      }
    }
  }

 private:
  static constexpr uint32_t kClosed = 1u << 31;
  std::atomic<uint32_t> state_{kClosed};  // the number of calls inside, and kClosed
};

}  // namespace ml2rec
