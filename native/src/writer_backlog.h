// How many bytes wait for the file's writer although they are due, and which streams may still add to
// them. The writer holds records for a while on purpose, to sort late ones in; those do not count.
//
// VRS counts a record only once its writer thread has collected it, and while a write stalls that thread
// collects nothing. So what is due but not collected is counted here.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

#include "fixed_queue.h"
#include "thread_annotations.h"

namespace ml2rec {

// Which streams are dropped first. Video is most of the bytes; the small streams go on writing until
// the second limit. The video held when the first is reached still comes due, so the second has to be
// higher by more than that.
//
// Events pass both limits: the app is told whether each was recorded, and no later record replaces
// one. They have a budget of their own instead, for the event bytes the writer has not collected,
// held on purpose or due. 64 MiB holds a thousand events of the largest size, or an hour and a half
// of 10 events of 1 KB a second while the storage stalls; an app needs a few hundred KB.
struct BacklogLimits {
  uint64_t videoBytes = 256ull << 20;
  uint64_t smallBytes = 320ull << 20;
  uint64_t eventBytes = 64ull << 20;
};

class WriterBacklog {
 public:
  static constexpr int64_t kProdHoldNs = 2000000000LL;
  static constexpr int64_t kMaxEventOffsetNs = 1000000000LL;
  // Approximate per-record VRS overhead held in memory (vrs::Record + RecordHeader + list node +
  // allocator metadata) so small high-rate streams cannot exceed the memory budget.
  static constexpr uint64_t kRecordOverheadBytes = 256;
  static constexpr uint64_t heldRecordBytes(uint64_t payloadBytes) {
    return payloadBytes + kRecordOverheadBytes;
  }

  // `queueBytes`: payload bytes of the records the writer has collected and not written.
  WriterBacklog(BacklogLimits limits, int64_t holdNs, std::function<uint64_t()> queueBytes,
                int64_t eventMaxOffsetNs = kMaxEventOffsetNs);

  // Any thread; never waits. As of the last update().
  bool videoMayWrite() const { return bytes_.load(std::memory_order_acquire) <= limits_.videoBytes; }
  bool smallMayWrite() const { return bytes_.load(std::memory_order_acquire) <= limits_.smallBytes; }
  uint64_t bytes() const { return bytes_.load(std::memory_order_acquire); }
  uint64_t videoLimitBytes() const { return limits_.videoBytes; }
  // A record was handed to the writer (held bytes including record overhead). Any thread; never waits.
  void added(uint64_t heldBytes) { added_.fetch_add(heldBytes, std::memory_order_release); }
  // Takes an event record's held bytes from the events' budget, if they fit; added() follows.
  // Only the recorder's own events (`reserved`) may use the last 1/64 of it, so that the app's marks
  // cannot crowd out the source states. One thread at a time; never waits.
  bool takeEventBytes(uint64_t heldBytes, bool reserved = false);

  // Measures the backlog. Called about once a second, and for every video frame; not on a thread that
  // must not wait.
  void update();
  // Returns the current collection cutoff without advancing pending or retired watermarks.
  // Used by startup sync collection and watchdog kicks off the background writer thread.
  int64_t cutoffNs() const;
  // Called ONLY on VRS's single background writer thread during autoCollectRecords(). When VRS's
  // background queue is empty, every batch collected on prior writer ticks has been written and
  // recycled, so pending_ retires into retired_ before recording the next pending watermark.
  int64_t collectFromWriter();

 private:
  // What had been added by a time. A record's time is close to when it is added, so this tells how much
  // is older than any recent time.
  struct Mark {
    int64_t tNs = 0;
    uint64_t added = 0;
    uint64_t events = 0;  // of the bytes added, those of events
  };
  static constexpr size_t kMarksCapacity = 128;
  static constexpr int64_t kMarkNs = 50000000;
  static_assert((kMarksCapacity - 1) * kMarkNs >= kProdHoldNs + kMaxEventOffsetNs + 1000000000LL,
                "marks_ ring must cover hold + max event future offset + >= 1 s headroom");
  void mark(int64_t nowNs) REQUIRES(mutex_);
  Mark addedBy(int64_t tNs) REQUIRES(mutex_);

  const BacklogLimits limits_;
  const int64_t holdNs_;
  const int64_t eventMaxOffsetNs_;
  const std::function<uint64_t()> queueBytes_;
  std::atomic<uint64_t> added_{0};
  std::atomic<uint64_t> eventsAdded_{0};
  std::atomic<uint64_t> eventsRetired_{0};
  std::atomic<uint64_t> bytes_{0};
  std::mutex mutex_;
  FixedQueue<Mark, kMarksCapacity> marks_
      GUARDED_BY(mutex_);  // covers hold + future event offset + headroom
  uint64_t pendingAdded_ GUARDED_BY(mutex_) = 0;
  uint64_t retiredAdded_ GUARDED_BY(mutex_) = 0;
  uint64_t pendingEvents_ GUARDED_BY(mutex_) = 0;
};

}  // namespace ml2rec
