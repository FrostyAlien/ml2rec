#include "app_stream.h"

#include <algorithm>
#include <cstring>

#include <vrs/DataPieces.h>

namespace ml2rec {
namespace {

std::unique_ptr<vrs::DataPiece> piece(const AppField& f) {
  switch (f.type) {
    case AppType::kI8: return std::make_unique<vrs::DataPieceValue<int8_t>>(f.name);
    case AppType::kU8: return std::make_unique<vrs::DataPieceValue<uint8_t>>(f.name);
    case AppType::kI16: return std::make_unique<vrs::DataPieceValue<int16_t>>(f.name);
    case AppType::kU16: return std::make_unique<vrs::DataPieceValue<uint16_t>>(f.name);
    case AppType::kI32: return std::make_unique<vrs::DataPieceValue<int32_t>>(f.name);
    case AppType::kU32: return std::make_unique<vrs::DataPieceValue<uint32_t>>(f.name);
    case AppType::kI64: return std::make_unique<vrs::DataPieceValue<int64_t>>(f.name);
    case AppType::kU64: return std::make_unique<vrs::DataPieceValue<uint64_t>>(f.name);
    case AppType::kF32: return std::make_unique<vrs::DataPieceValue<float>>(f.name);
    case AppType::kF64: return std::make_unique<vrs::DataPieceValue<double>>(f.name);
    case AppType::kF32Array: return std::make_unique<vrs::DataPieceArray<float>>(f.name, f.count);
  }
  return nullptr;
}

int64_t timeOf(const unsigned char* slot) {
  int64_t t;
  std::memcpy(&t, slot, sizeof(t));
  return t;
}

}  // namespace

size_t AppStream::slotsFor(uint32_t payloadBytes) {
  return payloadBytes <= 256 ? 256 : std::max<size_t>(1, 65536 / payloadBytes);
}

AppStream::AppStream(AppStreamDeclaration declaration)
    : StreamBase(vrs::RecordableTypeId::AnnotationRecordableClass, "ml2rec/app",
                 declaration.name, "MONOTONIC"),
      declaration_(std::move(declaration)),
      payloadBytes_(declaration_.payloadBytes()),
      slotBytes_(sizeof(int64_t) + payloadBytes_) {
  // The fixed data of a VRS layout is its pieces one after the other, packed: a slot as it is.
  layout_.add(std::make_unique<vrs::DataPieceValue<int64_t>>("capture_timestamp_ns"));
  for (const AppField& f : declaration_.fields) layout_.add(piece(f));
  layout_.endLayout();
  addRecordFormat(vrs::Record::Type::DATA, 1, layout_.getContentBlock(), {&layout_});
  if (declaration_.rateHz > 0) setPeriodNs(static_cast<int64_t>(1e9 / declaration_.rateHz));
}

int AppStream::start() {
  const size_t slots = slotsFor(payloadBytes_);
  ring_.init(slots, slotBytes_);
  taken_.assign(slots * slotBytes_, 0);
  order_.assign(slots, 0);
  counters_.state = eventKind() ? ML2REC_STREAM_RUNNING : ML2REC_STREAM_WAITING;
  return ML2REC_OK;
}

int AppStream::push(int64_t tNs, const void* data) {
  counters_.framesIn.fetch_add(1, std::memory_order_relaxed);
  if (ring_.push(&tNs, sizeof(tNs), data, payloadBytes_, kClaimTries) != MpscRing::Push::kOk) {
    counters_.framesDropped.fetch_add(1, std::memory_order_relaxed);
    return ML2REC_ERR_FULL;
  }
  return ML2REC_OK;
}

void AppStream::drainRing(int64_t nowNs, size_t max) {
  if (ring_.slots() == 0) return;
  while (max > 0) {
    // Out of the ring first, so that its slots are free again at once.
    size_t n = 0;
    for (const unsigned char* slot; n < std::min(max, order_.size()) && (slot = ring_.front()) != nullptr; ++n) {
      std::memcpy(taken_.data() + n * slotBytes_, slot, slotBytes_);
      ring_.pop();
      order_[n] = static_cast<uint32_t>(n);
    }
    if (n == 0) return;
    max -= n;
    // Writers may give their own times, out of order: gaps and the newest time go by time.
    std::sort(order_.begin(), order_.begin() + n, [this](uint32_t a, uint32_t b) {
      return timeOf(taken_.data() + a * slotBytes_) < timeOf(taken_.data() + b * slotBytes_);
    });
    for (size_t i = 0; i < n; ++i) {
      const unsigned char* slot = taken_.data() + order_[i] * slotBytes_;
      const int64_t tNs = timeOf(slot);
      if (tNs < nowNs - kMaxAgeNs) {
        counters_.framesDropped.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      std::memcpy(layout_.getFixedData().data(), slot, slotBytes_);
      writeDataSource(tNs, 1, 1, vrs::DataSource(layout_));
    }
  }
}

void AppStream::release() {
  ring_.init(0, 0);
  taken_ = {};
  order_ = {};
}

}  // namespace ml2rec
