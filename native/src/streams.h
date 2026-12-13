// The low-rate streams: eye gaze, gaze behaviour, head pose, `world`, time pairs, Unity frames
// and stats.
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "gaze_ring.h"
#include "record_layouts.h"
#include "stream_base.h"
#include "sampler.h"
#include "xr_reader.h"

namespace ml2rec {

// Tells a tracker sample from those written before it. Only a newer one is written: an older one
// read again would be a second record, out of order.
struct NewerSample {
  int64_t last = 0;  // XrTime of the last written
  uint64_t generation = 0;

  bool operator()(int64_t xrTime) const { return xrTime - last >= kSameSampleNs; }
  // A new OpenXR instance may count its XrTime from elsewhere.
  // True if it changed.
  bool follow(uint64_t now) {
    if (now == generation) return false;
    generation = now;
    last = 0;
    return true;
  }
};

class EyeGazeStream : public StreamBase, public Sampled {
 public:
  EyeGazeStream();
  void join(StreamHost& host) override {
    host.sampler.add(this);
    host.gaze = &ring_;
  }
  int64_t sample(const SampleTime& now) override;
  void sampleFailed() override { fail(); }

 protected:
  const vrs::Record* createConfigurationRecord() override;

 private:
  void write(const XrEyeSample& sample, const SampleTime& now);
  // Writes another configuration record, which replaces the first, once the tracker gives its limits.
  void writeStaticData(const SampleTime& now);

  layout::EyeGazeConfig config_;
  layout::EyeGaze data_;
  GazeRing ring_;
  bool staticDataWritten_ = false;
  NewerSample newer_;
};

class GazeBehaviorStream : public StreamBase, public Sampled {
 public:
  GazeBehaviorStream();
  void join(StreamHost& host) override { host.sampler.add(this); }
  int64_t sample(const SampleTime& now) override;
  void sampleFailed() override { fail(); }

 private:
  void write(const XrGazeBehaviorSample& sample);

  layout::GazeBehavior data_;
  NewerSample newer_;
};

// The head pose at evenly spaced times in the near past.
class HeadPoseStream : public StreamBase, public Sampled {
 public:
  explicit HeadPoseStream(double rateHz);
  void join(StreamHost& host) override { host.sampler.add(this); }
  int start() override;
  void stopSource() override;
  int64_t sample(const SampleTime& now) override;
  void sampleFailed() override { fail(); }

 protected:
  const vrs::Record* createConfigurationRecord() override;

 private:
  // The first pose is the one of this moment.
  void startGrid(const SampleTime& now);
  // Reads the poses up to a time, or some of them: then it returns true.
  bool readUntil(const SampleTime& now, int64_t lastTNs);
  int64_t timeOf(int64_t index) const;
  void write(const XrHeadSample& sample, int64_t tNs, int64_t queryTNs);

  const double rateHz_;
  uint64_t generation_ = 0;
  int64_t firstTNs_ = 0;  // of the grid
  int64_t next_ = 0;      // index of the next pose
  layout::HeadPoseConfig config_;
  layout::HeadPose data_;
};

// The poses the app rendered with, as it submitted them.
class RenderedPoseStream : public StreamBase, public Sampled {
 public:
  RenderedPoseStream();
  void join(StreamHost& host) override { host.sampler.add(this); }
  int start() override;
  void stopSource() override;
  void drain() override;
  int64_t sample(const SampleTime& now) override;
  void sampleFailed() override { fail(); }

 private:
  int64_t lastXrTime_ = 0;
  uint64_t generation_ = 0;
  layout::RenderedPose data_;
};

// What `world` is, every change of it the runtime announces, and the app space's link to it: at
// the start and whenever it changes.
class WorldSpaceStream : public StreamBase, public Sampled {
 public:
  WorldSpaceStream();
  void join(StreamHost& host) override { host.sampler.add(this); }
  int start() override;
  void stopSource() override { update(monotonicNs()); }
  void updateHealth(int64_t) override {}  // it has as many records as there are changes
  int64_t firstSampleTimeoutNs() const override { return 0; }
  bool eventKind() const override { return true; }
  int64_t sample(const SampleTime& now) override;
  void sampleFailed() override { fail(); }

 private:
  void update(int64_t nowNs);
  void write(layout::WorldRecordKind kind, WorldType type, int64_t tNs);

  uint64_t generation_ = 0;
  WorldType type_ = WorldType::kNone;
  int64_t worldTNs_ = 0;  // of the last record of `world`
  uint64_t linkVersion_ = 0;
  bool linkWritten_ = false;  // the last link record, of linkVersion_, has a link
  layout::WorldSpace data_;
};

// Pairs of (t_ns on MONOTONIC, the same instant in another clock domain), once a second.
class TimeSyncStream : public StreamBase {
 public:
  explicit TimeSyncStream(std::string domain);
  bool hasSource() const override { return false; }
  int64_t firstSampleTimeoutNs() const override { return 0; }
  void write(int64_t monotonicNs, int64_t domainNs);

 protected:
  const vrs::Record* createConfigurationRecord() override;

 private:
  std::string domain_;
  layout::TimeSyncConfig config_;
  layout::TimeSyncData data_;
  int64_t lastMonotonicNs_ = 0;
};

// A clock of the system's.
class SystemTimeStream : public TimeSyncStream, public Ticked {
 public:
  SystemTimeStream(std::string domain, int64_t (*read)());
  void join(StreamHost& host) override { host.ticked.push_back(this); }
  void tick(When when) override;
  void tickFailed() override { fail(); }

 private:
  int64_t (*const read_)();
};

class XrTimeStream : public TimeSyncStream, public Ticked {
 public:
  XrTimeStream() : TimeSyncStream("XR_TIME") {}
  void join(StreamHost& host) override { host.ticked.push_back(this); }
  void tick(When when) override;
  void tickFailed() override { fail(); }
};

class UnityTimeStream : public TimeSyncStream, public FrameDriven {
 public:
  UnityTimeStream() : TimeSyncStream("UNITY_REALTIME") {}
  void join(StreamHost& host) override { host.frameDriven.push_back(this); }
  void onFrame(const UnityFrame& frame) override;
  void drainQueued() override;

 private:
  struct TimePair {
    int64_t monoNs = 0;
    int64_t domainNs = 0;
  };
  int64_t nextNs_ = 0;
  // Separate 1 Hz anchor queue so 60/120 Hz UnityFrame bursts cannot drop clock anchors.
  SpscQueue<TimePair, 16> queue_;
};

class UnityFrameStream : public StreamBase, public FrameDriven {
 public:
  static constexpr size_t kQueueCapacity = 256;

  UnityFrameStream();
  void join(StreamHost& host) override { host.frameDriven.push_back(this); }
  void onFrame(const UnityFrame& frame) override;
  void drainQueued() override;
  bool hasSource() const override { return false; }
  int64_t firstSampleTimeoutNs() const override { return 0; }  // the app's frames write it

 private:
  // By-value copy of UnityFrame so the queue never holds a dangling reference to stack input.
  struct QueuedFrame {
    ml2rec_frame_input input{};
    int64_t tNs = 0;
    int64_t displayXrTime = 0;
    int64_t displayTNs = 0;
    float lastWriteFrameMs = layout::kNaNf;
  };
  SpscQueue<QueuedFrame, kQueueCapacity> queue_;
  layout::UnityFrame data_;
};

// The headset's fit and the eyes' calibration: when the recording starts, and every change.
class CalibrationStream : public StreamBase, public Ticked {
 public:
  CalibrationStream();
  void join(StreamHost& host) override { host.ticked.push_back(this); }
  int start() override;
  void updateHealth(int64_t) override {}  // it has as many samples as there are changes
  int64_t firstSampleTimeoutNs() const override { return 0; }
  bool eventKind() const override { return true; }
  void tick(When when) override;
  void tickFailed() override { fail(); }

 private:
  void write(const XrUserState& state);

  XrUserState initial_{};
  bool hasInitial_ = false;
  layout::Calibration data_;
};

// The battery, the thermal status, the dimmer and the free storage, every few seconds.
class DeviceStatusStream : public StreamBase, public Ticked {
 public:
  static constexpr int kInterval = 5;  // ticks: seconds

  DeviceStatusStream();
  void join(StreamHost& host) override;
  void updateHealth(int64_t) override {}  // slower than what it looks for
  int64_t firstSampleTimeoutNs() const override { return 0; }
  void tick(When when) override;
  void tickFailed() override { fail(); }
  // Any thread. False before the first read.
  bool latest(ml2rec_device_status* out) const;

 private:
  std::string path_;
  std::function<void(int32_t, int64_t)> onStatus_;
  int ticks_ = 0;
  layout::DeviceStatus data_;
  mutable std::mutex latestMutex_;
  ml2rec_device_status latest_{};  // under latestMutex_
  bool read_ = false;              // under latestMutex_
};

// What the app marks, and what happens to it.
class EventStream : public StreamBase {
 public:
  // The longest name and payload.
  static constexpr size_t kMaxName = 256;
  static constexpr size_t kMaxPayload = 65536;
  // An event's time must be this close to now: later and earlier ones would be out of order in the file.
  static constexpr int64_t kMaxOffsetNs = 1000000000LL;
  // The spans open at once: far more than an app needs. Each keeps its name until it ends, so they
  // take under 2 MB.
  static constexpr size_t kMaxOpenSpans = 4096;

  EventStream();
  void join(StreamHost& host) override { host.events = this; }
  bool hasSource() const override { return false; }
  bool eventKind() const override { return true; }
  // It waits for nothing, and is never lost: the app may have nothing to say.
  int start() override { counters_.state = ML2REC_STREAM_RUNNING; return ML2REC_OK; }
  void updateHealth(int64_t) override {}
  int64_t firstSampleTimeoutNs() const override { return 0; }

  // Strict iterative JSON syntax validation using a stack-backed RapidJSON pool allocator.
  // If `outHeapFallbacks` is non-null, reports how many times the pool fell back to malloc/realloc.
  static bool validateJson(std::string_view text, uint64_t* outHeapFallbacks = nullptr);

  // Any thread. `payload` is JSON, or null or empty; `tNs` 0 for now. ML2REC_ERR_INVALID_ARG for
  // what is out of limits, ML2REC_ERR_FULL (dropped and counted) for what finds no room.
  int mark(const char* name, const char* payload, int64_t tNs);
  // ML2REC_ERR_FULL also if kMaxOpenSpans are open.
  int beginSpan(const char* name, const char* payload, int64_t tNs, int64_t* outId);
  // ML2REC_ERR_INVALID_ARG also if no such span is open.
  int endSpan(int64_t id, const char* payload, int64_t tNs);
  int state(const char* name, const char* payload);
  // What the recorder did. Any thread, also while the session stops. It may use the reserve of the
  // events' budget that the app's events cannot.
  int recorder(std::string_view name, std::string_view payload);

 protected:
  // Even in a storage stall: no later record replaces an event, and the app is told whether it was
  // recorded. The events' own budget limits them instead (BacklogLimits).
  bool mayWrite() const override { return true; }

 private:
  struct OpenSpan {
    int64_t id = 0;
    uint16_t nameLen = 0;
    bool active = false;
    char name[kMaxName]{};
  };

  int writeEvent(layout::EventKind kind, std::string_view name, std::string_view payload,
                 int64_t tNs);
  int writeLocked(layout::EventKind kind, int64_t spanId, std::string_view name,
                  std::string_view payload, int64_t tNs);

  std::mutex mutex_;
  std::vector<OpenSpan> open_;  // flat table of open spans with inline owned names
  size_t openCount_ = 0;
  int64_t nextId_ = 1;
  layout::Event data_;
};

// The counters of every stream of the session.
class StatsStream : public StreamBase, public Ticked {
 public:
  StatsStream();
  void join(StreamHost& host) override;
  bool hasSource() const override { return false; }
  int64_t firstSampleTimeoutNs() const override { return 0; }
  void tick(When when) override;
  // Before the stop's tick: what the record it writes says.
  void setEndReason(layout::EndReason reason) { endReason_ = reason; }
  void tickFailed() override { fail(); }

 protected:
  // One small record a second, and it says what the others dropped.
  bool mayWrite() const override { return true; }
  const vrs::Record* createConfigurationRecord() override;
  const layout::Stats& data() const { return data_; }

 private:
  const std::vector<std::unique_ptr<StreamBase>>* streams_ = nullptr;
  std::function<uint64_t()> writerQueueBytes_;
  layout::StatsConfig config_;
  layout::Stats data_;
  std::atomic<layout::EndReason> endReason_{layout::EndReason::kNone};
};

}  // namespace ml2rec
