// What a stream's source does: opening, ready, failed with a reason, or unavailable (skipped at the
// start). A source notes each change into one bounded queue on its own thread; ml2rec-maint writes
// them as recorder events `source_state` (docs/format.md).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "ml2rec/ml2rec.h"
#include "mpsc_ring.h"

namespace ml2rec {

enum class SourceState : uint8_t { kNone = 0, kOpening, kReady, kUnavailable, kFailed };

// Why a source is unavailable or failed: ml2rec_source_reason.
constexpr uint32_t kNoReason = ML2REC_SOURCE_REASON_NONE;
constexpr uint32_t kPermissionMissing = ML2REC_SOURCE_REASON_PERMISSION_MISSING;
constexpr uint32_t kSourceError = ML2REC_SOURCE_REASON_ERROR;

const char* sourceStateName(SourceState state);
// Null for a number that is no reason.
const char* sourceReasonName(uint32_t reason);

struct SourceNote {
  int64_t observedNs = 0;
  int32_t stream = 0;
  uint32_t reason = 0;
  SourceState state = SourceState::kNone;
  char detail[95] = {};  // zero-terminated; longer is cut
};

class SourceNotes {
 public:
  static constexpr size_t kCapacity = 64;

  SourceNotes() { ring_.init(kCapacity, sizeof(SourceNote)); }
  // Any thread; never waits. With no room, the note is lost and counted.
  void push(const SourceNote& note) {
    if (ring_.push(&note, sizeof(note), nullptr, 0, kCapacity) != MpscRing::Push::kOk) countLost();
  }
  // Notes the queue or the events' budget had no room for.
  void countLost() { lost_.fetch_add(1, std::memory_order_relaxed); }
  uint64_t lost() const { return lost_.load(std::memory_order_relaxed); }
  // One thread at a time.
  bool pop(SourceNote* out) {
    const unsigned char* slot = ring_.front();
    if (slot == nullptr) return false;
    std::memcpy(out, slot, sizeof(*out));
    ring_.pop();
    return true;
  }

 private:
  MpscRing ring_;
  std::atomic<uint64_t> lost_{0};
};

// The JSON of a recorder event `source_state`.
std::string sourceStateJson(std::string_view label, const SourceNote& note);

}  // namespace ml2rec
