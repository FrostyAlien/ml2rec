#include "frame_matcher.h"

#include <algorithm>

namespace ml2rec {

void FrameMatcher::settle(int64_t ptsUs) {
  if (settled_.full()) {
    forgottenUs_ = std::max(forgottenUs_, settled_.front());
  }
  settled_.push(ptsUs);
}

bool FrameMatcher::counted(int64_t ptsUs) {
  return settled_.remove(ptsUs) || ptsUs <= forgottenUs_;
}

void FrameMatcher::push(int64_t ptsUs, const FrameMeta& meta) {
  if (pending_.full()) {
    settle(pending_.front().ptsUs);  // the encoder has not produced the oldest yet, and may never
    pending_.pop();
    drop(1);
  }
  pending_.push({ptsUs, meta});
}

void FrameMatcher::add(int64_t ptsUs, const FrameMeta& meta) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    push(ptsUs, meta);
  }
  added_.notifyOne();
}

void FrameMatcher::accept(int64_t ptsUs, const FrameMeta& meta) {
  if (counted(ptsUs)) return;
  counters_.framesIn++;
  push(ptsUs, meta);
}

void FrameMatcher::collectDeferred() {
  Pending p;
  for (size_t i = 0; i < kDeferred && deferred_.pop(&p); ++i) {
    accept(p.ptsUs, p.meta);
  }
  int64_t ptsUs;
  for (size_t i = 0; i < kHistory && rejected_.pop(&ptsUs); ++i) {
    if (counted(ptsUs)) continue;
    lost();
    settle(ptsUs);
  }
}

void FrameMatcher::settleOverflow() {
  int64_t first;
  if (!firstOverflow_.pop(&first)) return;
  forgottenUs_ = std::max(forgottenUs_, lastOverflowUs_);
  while (!unmatched_.empty()) {
    const int64_t ptsUs = unmatched_.front();
    unmatched_.pop();
    if (ptsUs > lastOverflowUs_) {
      lost();
      settle(ptsUs);
    }
  }
}

void FrameMatcher::captured(int64_t ptsUs, const FrameMeta& meta) {
  {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (lock.owns_lock()) {
      collectDeferred();
      settleOverflow();
      accept(ptsUs, meta);
    } else if (!deferred_.push({ptsUs, meta}) && !rejected_.push(ptsUs)) {
      // A full one-entry queue retains the first PTS of this burst.
      firstOverflow_.push(ptsUs);
      lastOverflowUs_ = ptsUs;
      lost();
    }
  }
  added_.notifyOne();
}

void FrameMatcher::lost() {
  counters_.framesIn++;
  drop(1);
}

bool FrameMatcher::take(int64_t ptsUs, FrameMeta* out, std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(mutex_);
  bool alreadyCounted = false;
  const auto find = [&] {
    collectDeferred();
    while (!pending_.empty() && pending_.front().ptsUs < ptsUs) {
      pending_.pop();
      drop(1);
    }
    alreadyCounted = counted(ptsUs);
    return !pending_.empty() || alreadyCounted || inputEnded_;
  };
  if (!find() && timeout.count() > 0) {
    // A deferred push can signal between the predicate and sleep. Recheck only while
    // holding an actual encoder output, keeping the original deadline across wakeups.
    const int64_t end = MonotonicCondition::nowNs() + std::chrono::nanoseconds(timeout).count();
    constexpr int64_t kRecheckNs = 4000000;
    int64_t now = MonotonicCondition::nowNs();
    while (now < end && !added_.waitUntilNs(lock, std::min(end, now + kRecheckNs), find)) {
      now = MonotonicCondition::nowNs();
    }
  }
  if (pending_.empty() || pending_.front().ptsUs != ptsUs) {
    if (alreadyCounted) return false;
    int64_t first;
    if (firstOverflow_.peek(&first) && ptsUs >= first) {
      // The capture may already have counted this output. Reconcile on recovery.
      unmatched_.push(ptsUs);
      return false;
    }
    lost();
    settle(ptsUs);
    return false;
  }
  *out = pending_.front().meta;
  pending_.pop();
  return true;
}

void FrameMatcher::endInput() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    collectDeferred();
    settleOverflow();
    inputEnded_ = true;
  }
  added_.notifyOne();
}

void FrameMatcher::discardPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  collectDeferred();
  drop(pending_.size());
  pending_.clear();
}

void FrameMatcher::finish() {
  endInput();
  discardPending();
}

}  // namespace ml2rec
