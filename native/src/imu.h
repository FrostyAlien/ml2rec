// The headset's accelerometers and gyroscopes, and the thread that reads them.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "record_layouts.h"
#include "sensor_platform.h"
#include "stream_base.h"
#include "thread_annotations.h"

namespace ml2rec {

// Upstream timestamp anomalies observed on the raw MLTime sequence of an IMU sensor.
struct ImuAnomalyCounts {
  uint64_t rawGaps = 0;
  uint64_t rawRepeats = 0;
  uint64_t rawReversals = 0;
};

// One accelerometer or gyroscope. A record holds the samples of one read, which came together, and has
// the newest one's time.
class ImuStream : public StreamBase {
 public:
  // The sensors that were tested on the headset. No other sensor is ever started: the compute pack's
  // have the same types.
  struct Sensor {
    const char* label;
    const char* name;
    int32_t type;  // Android's
  };
  static const std::array<Sensor, 4>& allowed();

  explicit ImuStream(const Sensor& sensor);
  void join(StreamHost& host) override;
  // ML2REC_ERR_UNSUPPORTED if the device does not have the sensor.
  int start() override;
  void drain() override;

  const SensorInfo& info() const { return info_; }
  ImuAnomalyCounts anomalyCounts() const;
  // Sensor thread. What cannot be converted to CLOCK_MONOTONIC is dropped.
  void write(const SensorSample* samples, size_t count, int64_t arrivalNs);

 protected:
  const vrs::Record* createConfigurationRecord() override;

 private:
  const Sensor sensor_;
  SensorInfo info_;
  layout::ImuConfig config_;
  layout::ImuBatch data_;
  bool hasRawTime_ = false;
  int64_t maxRawTimeNs_ = 0;
  // On the sensor thread; read after it has joined. The gaps are counters_.gaps.
  uint64_t rawRepeats_ = 0;
  uint64_t rawReversals_ = 0;
};

// Reads every sensor that was added, as their samples arrive.
class SensorThread {
 public:
  ~SensorThread() { stop(); }

  // Before start().
  void add(ImuStream* stream) { streams_.push_back(stream); }
  // Does nothing without streams. May follow a stop().
  void start();
  // What has arrived by then is read. Joins the thread.
  void stop();

 private:
  void run();
  void read(SensorQueues& queues, size_t queue);

  std::vector<ImuStream*> streams_;  // a stream's queue has its index
  std::vector<SensorSample> samples_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  SensorQueues* queues_ GUARDED_BY(mutex_) = nullptr;  // while the thread may wait
  std::thread thread_;
};

}  // namespace ml2rec
