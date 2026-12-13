#include "writer_backlog.h"

#include <algorithm>
#include <utility>

#include <vrs/FileFormat.h>
#include <vrs/Record.h>

#include "clock.h"

namespace ml2rec {

static_assert(WriterBacklog::kRecordOverheadBytes >=
                  sizeof(vrs::Record) + sizeof(vrs::FileFormat::RecordHeader) + sizeof(void*) * 3,
              "kRecordOverheadBytes must cover vrs::Record, RecordHeader, and RecordManager list node");

WriterBacklog::WriterBacklog(BacklogLimits limits, int64_t holdNs,
                             std::function<uint64_t()> queueBytes, int64_t eventMaxOffsetNs)
    : limits_(limits),
      holdNs_(holdNs),
      eventMaxOffsetNs_(eventMaxOffsetNs),
      queueBytes_(std::move(queueBytes)) {}

bool WriterBacklog::takeEventBytes(uint64_t heldBytes, bool reserved) {
  const uint64_t retired = eventsRetired_.load(std::memory_order_acquire);
  const uint64_t added = eventsAdded_.load(std::memory_order_relaxed);
  const uint64_t limit = reserved ? limits_.eventBytes : limits_.eventBytes - limits_.eventBytes / 64;
  if (added - retired + heldBytes > limit) {
    return false;
  }
  eventsAdded_.fetch_add(heldBytes, std::memory_order_acq_rel);
  return true;
}

void WriterBacklog::mark(int64_t nowNs) {
  if (marks_.empty() || nowNs - marks_[marks_.size() - 1].tNs >= kMarkNs) {
    marks_.push({nowNs, added_.load(std::memory_order_acquire),
                 eventsAdded_.load(std::memory_order_acquire)});
  }
}

WriterBacklog::Mark WriterBacklog::addedBy(int64_t tNs) {
  Mark by;
  for (size_t i = 0; i < marks_.size() && marks_[i].tNs <= tNs; ++i) {
    by = marks_[i];
  }
  return by;
}

void WriterBacklog::update() {
  const int64_t now = monotonicNs();
  std::lock_guard<std::mutex> lock(mutex_);
  mark(now);
  const uint64_t due = addedBy(now - holdNs_).added;
  const uint64_t unretired = due > retiredAdded_ ? due - retiredAdded_ : 0;
  bytes_.store(std::max(unretired, queueBytes_()), std::memory_order_release);
}

int64_t WriterBacklog::cutoffNs() const { return monotonicNs() - holdNs_; }

int64_t WriterBacklog::collectFromWriter() {
  const int64_t now = monotonicNs();
  const int64_t cutoff = now - holdNs_;
  std::lock_guard<std::mutex> lock(mutex_);
  mark(now);  // the events' budget follows the writer, even when nothing calls update()
  // Only VRS's single background writer thread reaching autoCollect with an empty queue proves
  // that every previously collected batch has finished writeOneRecord() and record->recycle().
  if (queueBytes_() == 0) {
    retiredAdded_ = std::max(retiredAdded_, pendingAdded_);
    const uint64_t retiredEvents =
        std::max(eventsRetired_.load(std::memory_order_relaxed), pendingEvents_);
    eventsRetired_.store(retiredEvents, std::memory_order_release);
  }
  const uint64_t byAdded = addedBy(cutoff).added;
  // Events may carry timestamps up to +eventMaxOffsetNs_ ahead of write time, so VRS only
  // guarantees collecting events added at or before cutoff - eventMaxOffsetNs_.
  const uint64_t byEvents = addedBy(cutoff - eventMaxOffsetNs_).events;
  pendingAdded_ = std::max(pendingAdded_, byAdded);
  pendingEvents_ = std::max(pendingEvents_, byEvents);
  return cutoff;
}

}  // namespace ml2rec
