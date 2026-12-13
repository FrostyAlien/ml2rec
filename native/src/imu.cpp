#include "imu.h"

#include <algorithm>

#include "clock.h"
#include "logging.h"
#include "ml_time.h"
#include "thread_guard.h"
#include "thread_name.h"

namespace ml2rec {
namespace {

// Android's sensor types.
constexpr int32_t kAccelerometer = 1;
constexpr int32_t kGyroscope = 4;
// Measured. Android says 1000.
constexpr double kRateHz = 1024;
// Upstream raw MLTime gap threshold (> 1.5x nominal 976.56 us period).
constexpr int64_t kRawGapNs = 1500000;

constexpr size_t kReadSamples = 64;
constexpr int64_t kMaxWaitNs = 200000000;

}  // namespace

const std::array<ImuStream::Sensor, 4>& ImuStream::allowed() {
  static const std::array<Sensor, 4> sensors{{
      {"imu_left_accelerometer", "Headset Left Accelerometer Sensor", kAccelerometer},
      {"imu_left_gyroscope", "Headset Left Gyroscope Sensor", kGyroscope},
      {"imu_right_accelerometer", "Headset Right Accelerometer Sensor", kAccelerometer},
      {"imu_right_gyroscope", "Headset Right Gyroscope Sensor", kGyroscope},
  }};
  return sensors;
}

ImuStream::ImuStream(const Sensor& sensor)
    : StreamBase(vrs::RecordableTypeId::SlamImuData, std::string("magicleap2/") + sensor.label,
                 sensor.label, "MLTIME"),
      sensor_(sensor),
      data_(sensor.type == kGyroscope ? "angular_velocity_rad_per_s" : "acceleration_m_per_s2") {
  setTag("raw_time_clock", "MLTime (Android's SensorEvent.timestamp; not BOOTTIME)");
  setTag("timestamp_meaning", "a record's time is its newest sample's");
  setTag("axes", "the sensor's: x right, y forwards, z up, to 1.5 degrees (one headset)");
  addLayout(vrs::Record::Type::CONFIGURATION, config_);
  addLayout(vrs::Record::Type::DATA, data_);
}

void ImuStream::join(StreamHost& host) { host.sensors.add(this); }

int ImuStream::start() {
  for (const SensorInfo& info : listSensors()) {
    if (info.name == sensor_.name && info.type == sensor_.type) {
      info_ = info;
      return StreamBase::start();
    }
  }
  fail(kSourceError, "no such sensor");
  return ML2REC_ERR_UNSUPPORTED;
}

void ImuStream::drain() {
  const ImuAnomalyCounts a = anomalyCounts();
  if (a.rawGaps > 0 || a.rawRepeats > 0 || a.rawReversals > 0) {
    LOGI("%s: upstream raw MLTime anomalies: gaps %llu, repeats %llu, reversals %llu",
         label().c_str(), static_cast<unsigned long long>(a.rawGaps),
         static_cast<unsigned long long>(a.rawRepeats),
         static_cast<unsigned long long>(a.rawReversals));
  }
}

ImuAnomalyCounts ImuStream::anomalyCounts() const {
  return {rawGaps_.load(), rawRepeats_.load(), rawReversals_.load()};
}

const vrs::Record* ImuStream::createConfigurationRecord() {
  config_.sensorName.stage(info_.name);
  config_.sensorVendor.stage(info_.vendor);
  config_.sensorType.set(sensor_.type);
  config_.nominalRateHz.set(kRateHz);
  config_.minDelayUs.set(info_.minDelayUs);
  config_.resolution.set(info_.resolution);
  return writeConfiguration(configTimeS_, config_);
}

void ImuStream::write(const SensorSample* samples, size_t count, int64_t arrivalNs) {
  // Not always the last: at times the sensor gives an old sample again, with its old time.
  int64_t newest = samples[0].sensorTimeNs;
  for (size_t i = 1; i < count; ++i) newest = std::max(newest, samples[i].sensorTimeNs);
  const int64_t newestTNs = mlTimeToMonotonicNs(newest);
  if (newestTNs != 0 && beforeStart(newestTNs)) {
    return;
  }
  counters_.framesIn += count;
  if (newestTNs == 0) {
    counters_.framesDropped += count;
    return;
  }
  auto& times = data_.captureTimestampNs.stagedValues();
  auto& rawTimes = data_.captureMlTimeNs.stagedValues();
  auto& values = data_.values.stagedValues();
  times.clear();
  rawTimes.clear();
  values.clear();
  for (size_t i = 0; i < count; ++i) {
    const int64_t raw = samples[i].sensorTimeNs;
    if (hasRawTime_) {
      if (raw == maxRawTimeNs_) {
        ++rawRepeats_;
      } else if (raw < maxRawTimeNs_) {
        ++rawReversals_;
      } else {
        if (raw - maxRawTimeNs_ > kRawGapNs) {
          ++rawGaps_;
          ++counters_.gaps;
        }
        maxRawTimeNs_ = raw;
      }
    } else {
      hasRawTime_ = true;
      maxRawTimeNs_ = raw;
    }
    times.push_back(newestTNs - (newest - raw));
    rawTimes.push_back(raw);
    values.emplace_back(samples[i].x, samples[i].y, samples[i].z);
  }
  data_.arrivalTimestampNs.set(arrivalNs);
  writeSamples(newestTNs, count, data_);
}

void SensorThread::start() {
  streams_.erase(std::remove_if(streams_.begin(), streams_.end(),
                                [](ImuStream* s) {
                                  return s->counters().state == ML2REC_STREAM_FAILED;
                                }),
                 streams_.end());
  if (!streams_.empty()) {
    stopping_ = false;
    samples_.resize(kReadSamples);
    thread_ = std::thread([this] {
      guardThread("sensor thread", [this] { run(); },
                  [this] {
                    for (ImuStream* s : streams_) s->fail();
                  });
    });
  }
}

void SensorThread::stop() {
  stopping_ = true;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queues_ != nullptr) queues_->wake();
  }
  if (thread_.joinable()) {
    thread_.join();
  }
}

void SensorThread::run() {
  nameThread("ml2rec-sensor");
  const std::unique_ptr<SensorQueues> queues = createSensorQueues();
  for (size_t i = 0; i < streams_.size(); ++i) {
    if (queues == nullptr || !queues->start(i, streams_[i]->info())) {
      streams_[i]->fail();
    } else {
      streams_[i]->sourceReady();
    }
  }
  if (queues == nullptr) {
    return;
  }
  struct Wakeable {  // by stop(), as long as the queues exist
    SensorThread& thread;
    Wakeable(SensorThread& t, SensorQueues* queues) : thread(t) { set(queues); }
    ~Wakeable() { set(nullptr); }
    void set(SensorQueues* queues) {
      std::lock_guard<std::mutex> lock(thread.mutex_);
      thread.queues_ = queues;
    }
  } wakeable(*this, queues.get());
  while (!stopping_) {
    const int queue = queues->wait(kMaxWaitNs);
    if (queue == SensorQueues::kBroken) {
      for (ImuStream* s : streams_) s->fail();
      break;
    }
    if (queue >= 0) read(*queues, static_cast<size_t>(queue));
  }
  wakeable.set(nullptr);
  for (size_t i = 0; i < streams_.size(); ++i) {
    read(*queues, i);
    queues->stop(i);
  }
}

void SensorThread::read(SensorQueues& queues, size_t queue) {
  ImuStream* stream = streams_[queue];
  if (stream->counters().state == ML2REC_STREAM_FAILED) {
    queues.stop(queue);  // a queue that nobody reads would end every wait
    return;
  }
  int count;
  while ((count = queues.read(queue, samples_.data(), samples_.size())) > 0) {
    stream->write(samples_.data(), static_cast<size_t>(count), monotonicNs());
  }
  if (count < 0) {
    LOGW("%s cannot be read any more", stream->label().c_str());
    stream->fail();
  }
}

}  // namespace ml2rec
