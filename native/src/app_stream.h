// A stream the app declares and writes itself (docs/format.md, App streams). Any thread may write a
// record: it is copied into the stream's ring, never waiting, and ml2rec-maint writes it to the file.
#pragma once

#include <memory>
#include <vector>

#include <vrs/DataLayout.h>

#include "config.h"
#include "mpsc_ring.h"
#include "stream_base.h"

namespace ml2rec {

class AppStream : public StreamBase {
 public:
  // A record older than this when it reaches the writer would land behind records already written:
  // it is dropped and counted, never given another time.
  static constexpr int64_t kMaxAgeNs = 1500000000LL;
  // Tries to claim a slot that other writers keep taking before the ring says it is full.
  static constexpr int kClaimTries = 4;

  explicit AppStream(AppStreamDeclaration declaration);

  bool hasSource() const override { return false; }  // the app's own: no source to open
  bool eventKind() const override { return declaration_.rateHz == 0; }
  // Allocates the ring and touches it: on the thread that starts the session.
  int start() override;

  uint32_t payloadBytes() const { return payloadBytes_; }
  // Any thread, once admitted. ML2REC_OK, or ML2REC_ERR_FULL; either is counted.
  int push(int64_t tNs, const void* data);
  // ml2rec-maint, or the stop after it: writes what the ring holds, at most `max` records, in time
  // order. Records `kMaxAgeNs` older than `nowNs` are dropped.
  void drainRing(int64_t nowNs, size_t max);
  // After the file's last drain.
  void release();
  // Slots for a payload of this size: 256 up to 256 bytes, then as many as 64 KiB of payload holds.
  static size_t slotsFor(uint32_t payloadBytes);

 private:
  AppStreamDeclaration declaration_;
  uint32_t payloadBytes_;
  size_t slotBytes_;  // the time, then the payload
  vrs::ManualDataLayout layout_;
  MpscRing ring_;
  std::vector<unsigned char> taken_;  // a drain's records, copied out of the ring
  std::vector<uint32_t> order_;
};

}  // namespace ml2rec
