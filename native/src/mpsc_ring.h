// Records offered by many threads to one consumer, in a fixed number of slots of a fixed size. A
// writer never waits: it claims the next slot only if its sequence says it is free, copies, then
// publishes the slot once. A full ring refuses, and so does a claim lost to other writers too often;
// a refusal leaves the ring as it was. The consumer takes slots in order and stops at the first one
// not yet published, which a slow writer may hold for as long as it likes: no claim is ever taken back.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace ml2rec {

class MpscRing {
 public:
  enum class Push { kOk, kFull, kBusy };

  MpscRing() = default;
  MpscRing(const MpscRing&) = delete;
  MpscRing& operator=(const MpscRing&) = delete;

  // Allocates every slot and touches its bytes. Not while the ring is in use.
  void init(size_t slots, size_t slotBytes) {
    slots_ = slots;
    slotBytes_ = slotBytes;
    sequences_ = std::make_unique<std::atomic<uint64_t>[]>(slots);
    bytes_ = std::make_unique<unsigned char[]>(slots * slotBytes);
    std::memset(bytes_.get(), 0, slots * slotBytes);
    for (size_t i = 0; i < slots; ++i) sequences_[i].store(i, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    head_ = 0;
  }
  size_t slots() const { return slots_; }
  size_t slotBytes() const { return slotBytes_; }

  // Any thread. Copies `a`, then `b` after it, into one slot; together at most slotBytes().
  Push push(const void* a, size_t aBytes, const void* b, size_t bBytes, int maxTries) {
    uint64_t pos = tail_.load(std::memory_order_relaxed);
    for (int tries = 0; tries < maxTries; ++tries) {
      std::atomic<uint64_t>& sequence = sequences_[pos % slots_];
      const uint64_t seq = sequence.load(std::memory_order_acquire);
      const int64_t diff = static_cast<int64_t>(seq - pos);
      if (diff == 0) {
        if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          unsigned char* slot = bytes_.get() + (pos % slots_) * slotBytes_;
          std::memcpy(slot, a, aBytes);
          if (bBytes > 0) std::memcpy(slot + aBytes, b, bBytes);
          sequence.store(pos + 1, std::memory_order_release);
          return Push::kOk;
        }
        // Another writer took it: `pos` now holds the cursor it left.
      } else if (diff < 0) {
        return Push::kFull;  // the consumer has not freed the slot yet
      } else {
        pos = tail_.load(std::memory_order_relaxed);
      }
    }
    return Push::kBusy;
  }

  // Consumer. The oldest slot, if it is published; null otherwise.
  const unsigned char* front() const {
    const std::atomic<uint64_t>& sequence = sequences_[head_ % slots_];
    if (sequence.load(std::memory_order_acquire) != head_ + 1) return nullptr;
    return bytes_.get() + (head_ % slots_) * slotBytes_;
  }
  // Consumer. Frees the slot front() gave.
  void pop() {
    sequences_[head_ % slots_].store(head_ + slots_, std::memory_order_release);
    ++head_;
  }

 private:
  size_t slots_ = 0;
  size_t slotBytes_ = 0;
  std::unique_ptr<std::atomic<uint64_t>[]> sequences_;
  std::unique_ptr<unsigned char[]> bytes_;
  alignas(64) std::atomic<uint64_t> tail_{0};
  alignas(64) uint64_t head_ = 0;  // the consumer's
};

}  // namespace ml2rec
