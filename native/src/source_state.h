// What a stream's source does: opening, ready, unavailable with a reason, or failed. A source notes
// each change into one bounded queue on its own thread; ml2rec-maint writes them as recorder events
// `source_state` (docs/format.md), and at the stop a `source_summary`.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "mpsc_ring.h"

namespace ml2rec {

enum class SourceState : uint8_t { kNone = 0, kOpening, kReady, kUnavailable, kFailed };

// Why a source is unavailable or failed. The numbers count the registry's `source_state_reasons`
// from 1; a stream's own reasons, if it has any, follow them. 0: none.
enum SourceReason : uint32_t {
  kNoReason = 0,
  kPermissionMissing = 1,
  kNeeds = 2,
  kOpenTimeout = 3,
  kSourceError = 4,
};

const char* sourceStateName(SourceState state);
// Null for a number that is none of the reasons above.
const char* sourceReasonName(uint32_t reason);

struct SourceNote {
  int64_t observedNs = 0;
  int32_t stream = 0;
  uint32_t seq = 0;
  uint32_t reason = 0;
  SourceState state = SourceState::kNone;
  char detail[95] = {};  // zero-terminated; longer is cut
};

class SourceNotes {
 public:
  static constexpr size_t kCapacity = 64;

  SourceNotes() { ring_.init(kCapacity, sizeof(SourceNote)); }
  // Any thread; never waits. False if there was no room: the note is lost.
  bool push(const SourceNote& note) {
    return ring_.push(&note, sizeof(note), nullptr, 0, kCapacity) == MpscRing::Push::kOk;
  }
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
};

// The JSON of a recorder event `source_state`.
std::string sourceStateJson(std::string_view label, const SourceNote& note);

}  // namespace ml2rec
