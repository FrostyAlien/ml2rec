#include "stop_event.h"

namespace ml2rec {

void StopEvent::set() {
  std::lock_guard<std::mutex> lock(mutex_);
  set_ = true;
  changed_.notifyAll();
}

void StopEvent::reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  set_ = false;
}

bool StopEvent::waitForNs(int64_t ns) {
  std::lock_guard<std::mutex> lock(mutex_);
  return changed_.waitForNs(mutex_, ns, [this]() REQUIRES(mutex_) { return set_; });
}

bool StopEvent::waitUntilNs(int64_t deadlineNs) {
  std::lock_guard<std::mutex> lock(mutex_);
  return changed_.waitUntilNs(mutex_, deadlineNs, [this]() REQUIRES(mutex_) { return set_; });
}

}  // namespace ml2rec
