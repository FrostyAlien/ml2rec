// The base of every stream: a VRS recordable with at most one configuration layout and one data
// layout, and its counters.
#pragma once

#include <atomic>
#include <string>

#include <vrs/DataLayout.h>
#include <vrs/DataPieces.h>
#include <vrs/RecordFormat.h>
#include <vrs/Recordable.h>

#include "clock.h"
#include "ml2rec/ml2rec.h"
#include "stream_host.h"
#include "writer_backlog.h"
#include "xr_reader.h"

namespace ml2rec {

inline vrs::Point3Df p3(const Vec3f& v) { return vrs::Point3Df(v.x, v.y, v.z); }
inline vrs::Point4Df q4(const Quatf& q) { return vrs::Point4Df(q.x, q.y, q.z, q.w); }

// Counters every stream keeps, in samples. Written by the stream's producer thread, read by anyone.
struct StreamCounters {
  std::atomic<uint64_t> framesIn{0};
  std::atomic<uint64_t> framesWritten{0};
  std::atomic<uint64_t> framesDropped{0};
  std::atomic<uint64_t> bytesWritten{0};
  std::atomic<int64_t> lastTNs{0};
  std::atomic<uint64_t> gaps{0};
  std::atomic<float> rateHz{0};
  std::atomic<uint32_t> state{0};
  std::atomic<uint64_t> framesWithoutPoses{0};  // video only
  std::atomic<uint64_t> framesInputBusy{0};     // video buffer/fanout/hub input only

  void fill(ml2rec_stream_stats* out) const {
    // Read busy first for hub and buffer inputs, which count the drop before the busy miss.
    // Standalone fanout counts the drop later on the drain thread.
    out->frames_input_busy = framesInputBusy.load();
    out->frames_in = framesIn.load();
    out->frames_written = framesWritten.load();
    out->frames_dropped = framesDropped.load();
    out->bytes_written = bytesWritten.load();
    out->last_t_ns = lastTNs.load();
    out->gaps = gaps.load();
    out->rate_hz = rateHz.load();
    out->state = state.load();
    out->frames_without_poses = framesWithoutPoses.load();
  }
};

// A stream that has written and then writes nothing for this long is lost.
constexpr int64_t kLostNs = 2000000000LL;
// A stream that has written nothing this long after the start is late; a camera, after the longer.
constexpr int64_t kFirstSampleNs = 2000000000LL;
constexpr int64_t kCameraFirstSampleNs = 5000000000LL;

class StreamBase : public vrs::Recordable {
 public:
  // `sourceClock`: the clock that gives the samples their time, before it is converted.
  StreamBase(vrs::RecordableTypeId typeId, const std::string& flavor, std::string label,
             const char* sourceClock)
      : vrs::Recordable(typeId, flavor), label_(std::move(label)) {
    setTag("label", label_);
    setTag("source_clock", sourceClock);
  }

  const std::string& label() const { return label_; }
  StreamCounters& counters() { return counters_; }

  // Before start(), of every stream: it registers with what drives it.
  virtual void join(StreamHost& host) {}
  // Called before the file is created.
  virtual int start() { counters_.state = ML2REC_STREAM_WAITING; return ML2REC_OK; }
  // Before the file closes, first of every stream: nothing new comes in after it returns.
  virtual void stopSource() {}
  // Whether stopSource() can take seconds.
  virtual bool slowToStop() const { return false; }
  // Then of every stream: waits for the source to stop until the time given at most, on
  // monotonicNs(). False if it was still stopping, as a slow camera does: the stream then goes on
  // without it.
  virtual bool awaitSource(int64_t deadlineNs) { return true; }
  // Then of every stream: what is in flight is written, and the stream's threads have ended.
  virtual void drain() {}
  // After its last record. A stream that failed, was lost or never gave a sample still says so.
  void finish() { changeState(ML2REC_STREAM_RUNNING, ML2REC_STREAM_IDLE); }

  // Any thread. Final, but for a camera that a resume reopens (revive()).
  void fail() { counters_.state = ML2REC_STREAM_FAILED; }
  // A failed stream waits for samples again.
  void revive() { changeState(ML2REC_STREAM_FAILED, ML2REC_STREAM_WAITING); }
  // What was in flight at the stop was not all written: the stream fails, and the events say so.
  void stopIncomplete() {
    incomplete_ = true;
    fail();
  }
  bool stoppedIncomplete() const { return incomplete_; }

  // Called about once a second while recording, by one thread. Finds a stream that stopped writing.
  void updateRate(int64_t nowNs) {
    const uint64_t written = counters_.framesWritten.load();
    if (rateNs_ != 0 && nowNs > rateNs_) {
      counters_.rateHz = static_cast<float>(static_cast<double>(written - rateWritten_) * 1e9 /
                                            static_cast<double>(nowNs - rateNs_));
    }
    rateWritten_ = written;
    rateNs_ = nowNs;
  }
  virtual void updateHealth(int64_t nowNs) {
    const uint64_t written = counters_.framesWritten.load();
    if (written != healthWritten_) {
      healthWritten_ = written;
      healthNs_ = nowNs;
    } else if (nowNs - healthNs_ > kLostNs) {
      changeState(ML2REC_STREAM_RUNNING, ML2REC_STREAM_LOST);
      if (counters_.framesWritten.load() != written) {  // a sample came in between
        changeState(ML2REC_STREAM_LOST, ML2REC_STREAM_RUNNING);
      }
    }
  }

  // How long after the start its first sample may take; 0 for a stream that may have none for long.
  virtual int64_t firstSampleTimeoutNs() const {
    return slowToStop() ? kCameraFirstSampleNs : kFirstSampleNs;
  }
  // About once a second while recording, by one thread. True once: when the stream has written
  // nothing for its time since the start. It is LATE from then until its first sample.
  bool firstSampleLate(int64_t nowNs) {
    const int64_t timeoutNs = firstSampleTimeoutNs();
    if (timeoutNs <= 0 || nowNs - configTNs_ < timeoutNs || counters_.framesWritten.load() != 0 ||
        counters_.state.load() != ML2REC_STREAM_WAITING) {
      return false;
    }
    uint32_t waiting = ML2REC_STREAM_WAITING;
    return counters_.state.compare_exchange_strong(waiting, ML2REC_STREAM_LATE);
  }

  // Before start(). Every stream needs one.
  void setBacklog(WriterBacklog* backlog) { backlog_ = backlog; }

  // Monotonic session start, before converting the configuration time to VRS seconds.
  int64_t configTimeNs() const { return configTNs_; }

  // Time of the configuration record: the session start.
  void setConfigTime(int64_t tNs) {
    configTNs_ = tNs;
    configTimeS_ = nsToSeconds(tNs);
  }

 protected:
  const vrs::Record* createStateRecord() override {
    return createRecord(configTimeS_, vrs::Record::Type::STATE, 0);
  }
  // For streams without a configuration layout.
  const vrs::Record* createConfigurationRecord() override {
    return createRecord(configTimeS_, vrs::Record::Type::CONFIGURATION, 0);
  }

  // Declares a layout. Data records may carry a block of another type after it.
  template <typename Layout>
  void addLayout(vrs::Record::Type type, Layout& layout) {
    addRecordFormat(type, Layout::kVersion, layout.getContentBlock(), {&layout});
  }
  template <typename Layout>
  void addLayout(vrs::Record::Type type, Layout& layout, const vrs::ContentBlock& block) {
    addRecordFormat(type, Layout::kVersion, layout.getContentBlock() + block, {&layout});
  }

  template <typename Layout>
  const vrs::Record* writeConfiguration(double timeS, Layout& layout) {
    return createRecord(timeS, vrs::Record::Type::CONFIGURATION, Layout::kVersion,
                        vrs::DataSource(layout));
  }

  // Whether the writer's backlog has room for a record of this stream.
  virtual bool mayWrite() const { return backlog_->smallMayWrite(); }

  // Writes an already-constructed DataSource and counts it as written, or dropped if full.
  void writeDataSource(int64_t tNs, uint64_t samples, uint32_t formatVersion,
                       const vrs::DataSource& source) {
    if (!mayWrite()) {
      counters_.framesDropped += samples;
      return;
    }
    createRecord(nsToSeconds(tNs), vrs::Record::Type::DATA, formatVersion, source);
    backlog_->added(WriterBacklog::heldRecordBytes(source.getDataSize()));
    if (periodNs_ > 0 && counters_.lastTNs > 0 && tNs - counters_.lastTNs > periodNs_ * 3 / 2) {
      ++counters_.gaps;
    }
    counters_.framesWritten += samples;  // before the state: see updateHealth()
    changeState(ML2REC_STREAM_WAITING, ML2REC_STREAM_RUNNING);
    changeState(ML2REC_STREAM_LATE, ML2REC_STREAM_RUNNING);
    changeState(ML2REC_STREAM_LOST, ML2REC_STREAM_RUNNING);
    counters_.bytesWritten += source.getDataSize();
    counters_.lastTNs = tNs;
  }

  // Writes a data record of the layout, then the chunks, and counts it as written, or as dropped if
  // the backlog has no room.
  template <typename Layout, typename... Chunks>
  void writeData(int64_t tNs, Layout& layout, const Chunks&... chunks) {
    writeSamples(tNs, 1, layout, chunks...);
  }
  // The same, for a record that holds several samples.
  template <typename Layout, typename... Chunks>
  void writeSamples(int64_t tNs, uint64_t samples, Layout& layout, const Chunks&... chunks) {
    if (!mayWrite()) {
      counters_.framesDropped += samples;
      return;
    }
    const vrs::DataSource source(layout, chunks...);
    writeDataSource(tNs, samples, Layout::kVersion, source);
  }

  // A sensor sample taken before the session started would sort ahead of the configuration
  // record, where readers cannot decode it. Such samples are not part of the recording.
  bool beforeStart(int64_t tNs) const { return tNs < configTNs_; }

  // Only from the state given, so that a failure on another thread is not overwritten.
  void changeState(uint32_t from, uint32_t to) {
    if (counters_.state.load() == from) counters_.state.compare_exchange_strong(from, to);
  }

  // Of a stream whose records are evenly spaced; a record half a period late is a gap.
  void setPeriodNs(int64_t ns) { periodNs_ = ns; }

  WriterBacklog* backlog_ = nullptr;
  int64_t periodNs_ = 0;
  int64_t rateNs_ = 0;
  uint64_t rateWritten_ = 0;
  int64_t configTNs_ = 0;
  double configTimeS_ = 0;
  uint64_t healthWritten_ = 0;
  int64_t healthNs_ = 0;
  std::string label_;
  StreamCounters counters_;
  std::atomic<bool> incomplete_{false};
};

}  // namespace ml2rec
