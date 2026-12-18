#include "wake_signal.h"

#if defined(__linux__)
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <thread>

#include "logging.h"
#endif

namespace ml2rec {

WakeSignal::WakeSignal(bool forceFallbackForTest) {
#if defined(__linux__)
  if (forceFallbackForTest) return;
  fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (fd_ < 0) {
    LOGW("eventfd unavailable (errno=%d), using degraded mutex wake", errno);
  }
#endif
}

WakeSignal::~WakeSignal() {
#if defined(__linux__)
  // Linux may already have released the descriptor on EINTR.
  if (fd_ >= 0) ::close(fd_);
#endif
}

void WakeSignal::signal() {
#if defined(__linux__)
  if (fd_ >= 0) {
    const uint64_t one = 1;
    ssize_t rc;
    do {
      rc = ::write(fd_, &one, sizeof(one));
    } while (rc < 0 && errno == EINTR);
    // EAGAIN means a wake is already pending.
    return;
  }
#endif
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
  }
  condition_.notifyOne();
}

#if defined(__linux__)
void WakeSignal::drainEventFd() {
  uint64_t value;
  ssize_t rc;
  do {
    rc = ::read(fd_, &value, sizeof(value));
  } while (rc < 0 && errno == EINTR);
}

void WakeSignal::pollForNs(int64_t timeoutNs) {
  const int64_t ms = timeoutNs > 0 ? 1 + (timeoutNs - 1) / 1000000 : timeoutNs;
  const int timeoutMs = ms < 0 ? -1 : static_cast<int>(std::min<int64_t>(ms, INT_MAX));
  pollfd pfd{fd_, POLLIN, 0};
  const int rc = ::poll(&pfd, 1, timeoutMs);
  if ((rc < 0 && errno != EINTR) || (pfd.revents & (POLLERR | POLLNVAL | POLLHUP))) {
    if (!pollErrorLogged_) {
      pollErrorLogged_ = true;
      LOGW("eventfd poll failed (errno=%d, revents=%d), backing off", rc < 0 ? errno : 0,
           static_cast<int>(pfd.revents));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return;
  }
  drainEventFd();
}
#endif

}  // namespace ml2rec
