#include "session.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <stdexcept>

#include <vrs/DiskFile.h>
#include <vrs/FileSpec.h>

#include "clock.h"
#include "config.h"
#include "device_status.h"
#include "live_frames.h"
#include "logging.h"
#include "ml_time.h"
#include "stream_factory.h"
#include "thread_guard.h"
#include "thread_name.h"

namespace ml2rec {

namespace {

// Records stay in memory this long before the writer thread takes them, so late frames (the
// encoder's delay) still land in time order.
constexpr int64_t kWriteDelayNs = WriterBacklog::kProdHoldNs;
// Identifies the active Session on VRS's single background writer thread so only
// autoCollectRecords() on that thread can prove prior batches finished writing.
thread_local const Session* gWriterSession = nullptr;

// How often the housekeeping thread works.
constexpr int64_t kTickNs = 1000000000LL;
// Real-time watchdog threshold for waking VRS's EventChannel after backward CLOCK_REALTIME jumps.
constexpr int64_t kWriterKickDelayNs = 1500000000LL;

int64_t steadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Recordings share the eye tracker and the hooks of OpenXR, and one's stop would disturb another.
std::atomic<bool> gRecording{false};
// The path of that recording, or empty. A discard holds the mutex while it deletes.
std::mutex gPathMutex;
std::string gPath;

void releaseRecordingSlot() {
  {
    const std::lock_guard<std::mutex> lock(gPathMutex);
    gPath.clear();
  }
  gRecording = false;
}

}  // namespace

Session::Session(BacklogLimits limits, std::unique_ptr<vrs::WriteFileHandler> file,
                 size_t maxPartMb, int64_t syncIntervalNs, double autoWriteDelayS,
                 int64_t fileCloseBoundNs)
    : backlog_(limits, kWriteDelayNs, [this] { return writer_.getBackgroundThreadQueueByteSize(); }),
      fileCloseBoundNs_(fileCloseBoundNs),
      syncIntervalNs_(syncIntervalNs),
      autoWriteDelayS_(autoWriteDelayS) {
  if (file != nullptr) {
    diskFile_ = dynamic_cast<CheckedDiskFile*>(file.get());
    writer_.setWriteFileHandler(std::move(file));
  } else {
    auto checked = std::make_unique<CheckedDiskFile>();
    diskFile_ = checked.get();
    writer_.setWriteFileHandler(std::move(checked));
  }
  writer_.setMaxChunkSizeMB(maxPartMb);
  tags_["device_type"] = "MagicLeap2";
  tags_["ml2rec_version"] = ml2rec_version_string();
  tags_["time_domain"] = "CLOCK_MONOTONIC";
}

Session::~Session() {
  stop();
  joinCloseThread();
}

Session::EndRecording::~EndRecording() {
  if (state != State::kRunning) {
    releaseRecordingSlot();
  }
}

void Session::requireConsent() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kConfigured) return;  // the start says ERR_STATE
  const auto consent = tags_.find("consent");
  const auto protocol = tags_.find("protocol_id");
  if (consent == tags_.end() ||
      (consent->second != "obtained" && consent->second != "not_required")) {
    throw std::invalid_argument(
        "the tag consent is needed, obtained or not_required: the library never assumes consent");
  }
  if (protocol == tags_.end() || protocol->second.empty()) {
    throw std::invalid_argument("the tag protocol_id is needed");
  }
}

int Session::setTag(const std::string& key, const std::string& value) {
  if (key == "config_json") {
    throw std::invalid_argument("config_json is written by the core, from the configuration");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kNew && state_ != State::kConfigured) {
    return ML2REC_ERR_STATE;
  }
  tags_[key] = value;
  return ML2REC_OK;
}

int Session::configure(const char* json) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kNew) {
    return ML2REC_ERR_STATE;
  }
  const ConfigDocument config(json);
  const std::string mainCameraOwner = config.mainCameraOwner();
  const auto& classes = streamFactories();
  std::vector<std::unique_ptr<StreamBase>> streams(classes.size());
  std::optional<VideoConfig> cvConfig;
  std::optional<VideoConfig> mrConfig;
  size_t cvSlot = 0;
  size_t mrSlot = 0;
  config.forEachStream([&](const std::string& name, ConfigPart& part) {
    const auto c = std::find_if(classes.begin(), classes.end(),
                                [&](const StreamFactory& other) { return name == other.name; });
    if (c == classes.end()) {
      throw std::invalid_argument("streams." + name + ": no such stream");
    }
    if (name == "rgb_cv") {
      cvConfig = VideoConfig::read(VideoKind::kRgbCv, part);
      cvSlot = static_cast<size_t>(c - classes.begin());
      return;
    }
    if (name == "rgb_mr") {
      VideoConfig mr = VideoConfig::read(VideoKind::kRgbMr, part);
      if (mainCameraOwner != "library") {
        throw std::invalid_argument("streams.rgb_mr: needs main_camera_owner to be library");
      }
      mrConfig = mr;
      mrSlot = static_cast<size_t>(c - classes.begin());
      return;
    }
    streams[c - classes.begin()] = c->make(part);
  });
  VideoStream* liveVideo = nullptr;
  // Construct rgb_cv before rgb_mr so rgb_cv receives the lower VRS instance ID regardless of JSON
  // key order, while using rgb_mr's resolved source to decide between surface and fanout.
  if (cvConfig.has_value()) {
    const bool mrUsesCamera2 = mrConfig.has_value() && mrConfig->source == VideoSource::kCamera2;
    if (cvConfig->liveFrameIntervalFrames > 0) {
      if (mainCameraOwner != "library") {
        throw std::invalid_argument(
            "streams.rgb_cv.live_frame_interval_frames: needs main_camera_owner to be library");
      }
      if (mrUsesCamera2 && cvConfig->source == VideoSource::kCamera2) {
        cvConfig->source = VideoSource::kCamera2Fanout;
      }
    }
    auto cvStream = std::make_unique<VideoStream>(*cvConfig);
    if (cvConfig->liveFrameIntervalFrames > 0) {
      liveVideo = cvStream.get();
    }
    streams[cvSlot] = std::move(cvStream);
  }
  if (mrConfig.has_value()) {
    streams[mrSlot] = std::make_unique<VideoStream>(*mrConfig);
  }
  // The app's streams come after the recorder's, in the order declared.
  for (AppStreamDeclaration& d : config.appStreams()) {
    if (std::any_of(classes.begin(), classes.end(), [&](const StreamFactory& c) { return d.name == c.name; })) {
      throw std::invalid_argument("app_streams." + d.name + ": a recorder stream has that name");
    }
    streams.push_back(std::make_unique<AppStream>(std::move(d)));
  }
  for (auto& s : streams) {
    if (s != nullptr) streams_.push_back(std::move(s));
  }
  for (auto& s : streams_) {
    appStreams_.push_back(dynamic_cast<AppStream*>(s.get()));
    hasAppStreams_ = hasAppStreams_ || appStreams_.back() != nullptr;
  }
  liveVideo_ = liveVideo;
  tags_["config_json"] = json;
  state_ = State::kConfigured;
  return ML2REC_OK;
}

int Session::skipStream(const std::string& stream, const std::string& permission) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kConfigured) {
    return ML2REC_ERR_STATE;
  }
  const auto s = std::find_if(streams_.begin(), streams_.end(),
                              [&](const auto& other) { return other->label() == stream; });
  if (s == streams_.end()) {
    throw std::invalid_argument(stream + ": not configured");
  }
  if (!(*s)->hasSource()) {
    throw std::invalid_argument(stream + ": the recorder writes it itself, and cannot leave it out");
  }
  (*s)->skip(permission);
  return ML2REC_OK;
}

VideoStream* Session::video(int32_t stream) {
  return stream >= 0 && stream < streamCount() ? dynamic_cast<VideoStream*>(streams_[stream].get())
                                               : nullptr;
}

int Session::start(const std::string& path) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kConfigured) {
    return ML2REC_ERR_STATE;
  }
  // A start refused before anything runs leaves the session configured, without its skips: a
  // retry skips what is missing then.
  const auto unskip = [this] {
    for (auto& s : streams_) s->unskip();
  };
  const int64_t freeBytes = freeStorageBytes(path.c_str());
  if (freeBytes >= 0 && freeBytes < kMinStartFreeBytes) {
    unskip();
    char detail[128];
    std::snprintf(detail, sizeof(detail),
                  "not enough free storage (%lld MB free, need at least %lld MB)",
                  static_cast<long long>(freeBytes >> 20),
                  static_cast<long long>(kMinStartFreeBytes >> 20));
    throw IoError(detail);
  }
  if (gRecording.exchange(true)) {
    unskip();
    throw AlreadyRecording();
  }
  const EndRecording end{state_};
  {
    const std::lock_guard<std::mutex> paths(gPathMutex);
    gPath = path;
  }
  try {
    return startStreams(path);
  } catch (...) {
    // Half started: nothing may keep running, and it cannot be started again.
    state_ = State::kStopped;
    stopStreams();
    finishStreams();
    (void)closeFileAndSync();
    throw;
  }
}

int Session::startStreams(const std::string& path) {
  const int64_t t0 = monotonicNs();
  StreamHost host{
      sampler_,
      sensors_,
      ticked_,
      frameDriven_,
      streams_,
      [this] { return writer_.getBackgroundThreadQueueByteSize(); },
      path,
      [this](int32_t thermalStatus, int64_t freeBytes) { onDeviceStatus(thermalStatus, freeBytes); },
  };
  for (size_t i = 0; i < streams_.size(); ++i) {
    StreamBase& s = *streams_[i];
    s.setConfigTime(t0);
    s.setBacklog(&backlog_);
    s.setSourceNotes(&sourceNotes_, static_cast<int32_t>(i));
    if (!s.skipped()) s.join(host);
    writer_.addRecordable(&s);
  }
  appStartNs_.store(t0, std::memory_order_relaxed);
  events_ = host.events;
  stats_ = host.stats;
  gaze_ = host.gaze;
  deviceStatus_ = host.deviceStatus;
  for (const auto& [key, value] : tags_) {
    writer_.setTag(key, value);
  }
  writer_.trackBackgroundThreadQueueByteSize();
  writer_.setInitCreatedThreadCallback([this](std::thread&, vrs::ThreadRole role, int) {
    if (role == vrs::ThreadRole::Writer) {
      nameThread("ml2rec-writer");
      gWriterSession = this;
    }
  });

  // Preload MLTime/perception symbols off sensor and camera callback threads before producers start.
  preloadMlPerception();
  // Streams start before the file exists, so what they learn on start (an encoder's name) is in
  // their configuration records. Records made meanwhile wait in memory for the writer.
  // Fast streams start before slow cameras so initial state (calibration, world) is captured at t0.
  int result = ML2REC_OK;
  for (auto& s : streams_) {
    if (s->skipped()) {
      s->noteSkipped();
    } else {
      s->sourceOpening();
    }
  }
  for (bool slow : {false, true}) {
    for (auto& s : streams_) {
      if (s->slowToStop() != slow || s->skipped()) continue;
      const int st = s->start();
      if (st != ML2REC_OK && result == ML2REC_OK) {
        result = st;  // the session keeps running; the stream reports its failure in its stats
      }
    }
  }
  path_ = path;
  // Buffered 128 KiB stdio avoids ~500 unbuffered write(2)/s; CheckedDiskFile flushes every 1 s
  // so low-rate recordings reach the OS page cache promptly and latches rollover addChunk() errors.
  vrs::FileSpec spec;
  spec.fileHandlerName = vrs::DiskFile::staticName();
  spec.chunks = {path};
  spec.extras["io_buffer_size"] = "131072";
  const int status = writer_.createFileAsync(spec.toJson());
  if (status != 0) {
    state_ = State::kStopped;
    stopStreams();
    finishStreams();
    return ML2REC_ERR_IO;
  }
  diskSync_.start(path, syncIntervalNs_);
  lastAutoCollectSteadyNs_.store(steadyNowNs(), std::memory_order_relaxed);
  lastWriterKickSteadyNs_ = 0;
  writer_.autoWriteRecordsAsync(
      [this] {
        if (gWriterSession == this) {
          lastAutoCollectSteadyNs_.store(steadyNowNs(), std::memory_order_relaxed);
          return nsToSeconds(backlog_.collectFromWriter());
        }
        return nsToSeconds(backlog_.cutoffNs());
      },
      autoWriteDelayS_);
  state_ = State::kRunning;
  sampler_.start();
  sensors_.start();
  gate_.open();
  inputGate_.open();
  // Last: its first tick reads the device status, and a fault stop then must find the producers
  // started.
  housekeeping_ = std::thread([this] {
    guardThread("housekeeping", [this] { housekeeping(); },
                [this] {
                  // Not ticked at the end either: a stop that is not clean must not say it is.
                  for (Ticked*& t : ticked_) {
                    if (t != nullptr) t->tickFailed();
                    t = nullptr;
                  }
                });
  });
  // After the thread that writes app records is running: a failed start never admits one. A fault
  // its first tick finds has ended admission already.
  {
    const std::lock_guard<std::mutex> lock(admissionMutex_);
    if (!admissionEnded_) appGate_.open();
  }
  return result;
}

// Stops all capture producers and drains in-flight encoded frames. Safe to run from ml2rec-fault
// without joining ml2rec-maint, and idempotent with Session::stopStreams().
void Session::stopProducers() {
  std::lock_guard<std::mutex> lock(producersMutex_);
  if (producersStopped_) {
    return;
  }
  producersStopped_ = true;
  inputGate_.close();
  sampler_.stop();
  sensors_.stop();
  // The streams that stop at once go first: all end together. Then the cameras, one after the
  // other: closed side by side, ML2's mixed reality camera took 2 s or more to close, against
  // 0.25 s after the CV camera. All of them together wait no longer than the bound.
  const int64_t deadlineNs = monotonicNs() + closeBoundNs_.load();
  // A skipped stream never started: there is nothing to stop.
  for (auto& s : streams_) {
    if (!s->slowToStop() && !s->skipped()) s->stopSource();
  }
  for (auto& s : streams_) {
    if (!s->slowToStop() || s->skipped()) continue;
    s->stopSource();
    if (!s->awaitSource(deadlineNs)) noteSlowSource(*s);
  }
  for (auto& s : streams_) {
    if (!s->slowToStop() && !s->skipped() && !s->awaitSource(deadlineNs)) noteSlowSource(*s);
  }
  for (auto& s : streams_) {
    if (!s->skipped()) s->drain();
  }
  for (auto& s : streams_) {
    if (s->stoppedIncomplete()) noteNotDrained(*s);
  }
}

void Session::triggerFaultStop() {
  endAdmission();
  if (faultStopTriggered_.exchange(true)) {
    return;
  }
  try {
    // Runs on a dedicated thread so ml2rec-maint never blocks or joins itself.
    faultStopThread_ = std::thread([this] {
      nameThread("ml2rec-fault");
      guardThread("fault stop", [this] { stopProducers(); }, [] {});
    });
  } catch (...) {
    LOGW("failed to start fault stop thread; producers stop on session stop");
  }
}

void Session::onDeviceStatus(int32_t thermalStatus, int64_t freeBytes) {
  if (state_ != State::kRunning) {
    return;
  }
  if (thermalStatus >= kThermalWarnStatus && thermalStatus != lastAlertedThermal_) {
    lastAlertedThermal_ = thermalStatus;
    LOGW("thermal status alert: %d", thermalStatus);
    if (events_ != nullptr) {
      char payload[64];
      std::snprintf(payload, sizeof(payload), "{\"thermal_status\": %d}", thermalStatus);
      events_->recorder(
          thermalStatus >= kThermalEmergencyStatus ? "thermal_emergency" : "thermal_alert",
          payload);
    }
  } else if (thermalStatus >= 0 && thermalStatus < kThermalWarnStatus) {
    lastAlertedThermal_ = -1;
  }
  if (freeBytes >= 0 && freeBytes < kMinRunFreeBytes) {
    if (!storageLow_.load()) {
      endAdmission();  // before the fault can be seen: no app record is admitted once it can
      storageLow_ = true;
      LOGW("free storage critically low: %lld MB", static_cast<long long>(freeBytes >> 20));
      if (events_ != nullptr) {
        char payload[64];
        std::snprintf(payload, sizeof(payload), "{\"free_bytes\": %lld}",
                      static_cast<long long>(freeBytes));
        events_->recorder("storage_low", payload);
      }
      // The recording ends here: capture stops now, and the stop that the app makes next closes the
      // file, whose end reason says why. The streams did not fail.
      triggerFaultStop();
    }
  } else if (freeBytes >= 0 && freeBytes < kLowStorageWarnBytes) {
    if (!storageWarned_) {
      storageWarned_ = true;
      LOGW("free storage low: %lld MB", static_cast<long long>(freeBytes >> 20));
      if (events_ != nullptr) {
        char payload[64];
        std::snprintf(payload, sizeof(payload), "{\"free_bytes\": %lld}",
                      static_cast<long long>(freeBytes));
        events_->recorder("storage_low_warning", payload);
      }
    }
  } else if (freeBytes >= kLowStorageWarnBytes) {
    storageWarned_ = false;
  }
}

// The order of every stop: nothing more is accepted, the sources stop, what is in flight is written.
void Session::stopStreams() {
  gate_.close();
  stopProducers();
  // Last: a camera can take seconds to close, and the clock pairs are due once a second.
  stopHousekeeping_ = true;
  wakeHousekeeping_.set();
  if (housekeeping_.joinable()) {
    housekeeping_.join();
  }
  if (faultStopThread_.joinable()) {
    faultStopThread_.join();
  }
  // Drain Unity frame queues strictly after producers and housekeeping have joined,
  // and before StatsStream's final kEnd tick and finishStreams().
  drainFrameQueues();
  drainAppStreams(SIZE_MAX);  // all of it: no writer is left inside
}

void Session::drainAppStreams(size_t maxPerStream) {
  if (!hasAppStreams_) return;
  const int64_t nowNs = monotonicNs();
  for (AppStream* a : appStreams_) {
    if (a != nullptr) a->drainRing(nowNs, maxPerStream);
  }
}

void Session::endAdmission() {
  const std::lock_guard<std::mutex> lock(admissionMutex_);
  admissionEnded_ = true;
  appGate_.shut();
}

void Session::drainFrameQueues() {
  writeSourceStates();
  for (FrameDriven* f : frameDriven_) {
    f->drainQueued();
  }
}

void Session::writeSourceStates() {
  SourceNote note;
  while (sourceNotes_.pop(&note)) {
    if (events_ == nullptr ||
        events_->recorder("source_state", sourceStateJson(streams_[note.stream]->label(), note)) !=
            ML2REC_OK) {
      sourceNotes_.countLost();
    }
  }
}

void Session::noteSlowSource(const StreamBase& stream) {
  if (events_ == nullptr) return;
  char payload[128];
  std::snprintf(payload, sizeof(payload), "{\"stream\": \"%s\", \"waited_s\": %.3f}",
                stream.label().c_str(), nsToSeconds(closeBoundNs_.load()));
  events_->recorder("camera_still_closing", payload);
}

void Session::noteLate(const StreamBase& stream) {
  LOGW("%s: no sample %.0f s after the start", stream.label().c_str(),
       nsToSeconds(stream.firstSampleTimeoutNs()));
  if (events_ == nullptr) return;
  char payload[128];
  std::snprintf(payload, sizeof(payload), "{\"stream\": \"%s\", \"waited_s\": %.3f}",
                stream.label().c_str(), nsToSeconds(stream.firstSampleTimeoutNs()));
  events_->recorder("first_sample_late", payload);
}

void Session::noteNotDrained(const StreamBase& stream) {
  if (events_ == nullptr) return;
  events_->recorder("video_not_drained", "{\"stream\": \"" + stream.label() + "\"}");
}

void Session::finishStreams() {
  for (auto& s : streams_) {
    s->finish();
  }
}

int Session::stop() { return end(layout::EndReason::kStopped); }

int Session::stopAfterSleep() { return end(layout::EndReason::kSleep); }

Session::CloseOutcome Session::closeFileAndSync() noexcept {
  CloseOutcome outcome;
  try {
    outcome.status = writer_.waitForFileClosed();
  } catch (const std::exception& e) {
    LOGW("waitForFileClosed failed with exception: %s", e.what());
  } catch (...) {
    LOGW("waitForFileClosed failed with unknown exception");
  }
  try {
    outcome.synced = diskSync_.stop();
  } catch (const std::exception& e) {
    LOGW("diskSync_.stop failed with exception: %s", e.what());
  } catch (...) {
    LOGW("diskSync_.stop failed with unknown exception");
  }
  return outcome;
}

void Session::joinCloseThread() {
  const std::lock_guard<std::mutex> stopping(stopMutex_);
  if (closeThread_.joinable()) {
    closeThread_.join();
  }
}

int Session::end(layout::EndReason reason) {
  const std::lock_guard<std::mutex> stopping(stopMutex_);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != State::kRunning) {
      return ML2REC_ERR_STATE;
    }
    state_ = State::kStopped;
  }
  bool slotHandedToClose = false;
  bool fileClosed = false;
  struct SlotGuard {
    Session& session;
    bool& handed;
    bool& closed;
    ~SlotGuard() {
      if (!handed) {
        if (!closed) {
          (void)session.closeFileAndSync();
        }
        releaseRecordingSlot();
      }
    }
  } slotGuard{*this, slotHandedToClose, fileClosed};

  // No app record is admitted from here; those inside finish into this file. A sleep or a fault may
  // have ended admission already.
  endAdmission();
  appGate_.close();
  // After a sleep the file is closed at once: ML2's mixed reality camera then took 7.9 s to close.
  closeBoundNs_ = reason == layout::EndReason::kSleep ? 0 : kCameraCloseBoundNs;
  stopStreams();  // its last drains write what the sources noted last, and the app's records
  if (const uint64_t lost = sourceNotes_.lost(); lost > 0 && events_ != nullptr) {
    char payload[48];
    std::snprintf(payload, sizeof(payload), "{\"count\": %llu}", static_cast<unsigned long long>(lost));
    events_->recorder("source_notes_lost", payload);
  }
  // Housekeeping has ended: a storage fault, which ended the recording before this stop, is known.
  if (stats_ != nullptr) {
    stats_->setEndReason(storageLow_ ? layout::EndReason::kStorageLow : reason);
  }
  tick(Ticked::When::kEnd);
  finishStreams();
  for (AppStream* a : appStreams_) {
    if (a != nullptr) a->release();
  }

  // Bound the caller's wait on a stalled disk without abandoning in-flight kernel I/O:
  // closeThread_ stays owned by Session and is joined in discard() and ~Session().
  try {
    closeThread_ = std::thread([this] {
      nameThread("ml2rec-close");
      const CloseOutcome outcome = closeFileAndSync();
      releaseRecordingSlot();
      {
        std::lock_guard<std::mutex> lock(closeMutex_);
        closeStatus_ = outcome.status;
        closeSynced_ = outcome.synced;
        closeFinished_ = true;
      }
      closeDone_.notifyAll();
    });
    slotHandedToClose = true;
  } catch (...) {
    const CloseOutcome outcome = closeFileAndSync();
    fileClosed = true;
    std::lock_guard<std::mutex> lock(closeMutex_);
    closeStatus_ = outcome.status;
    closeSynced_ = outcome.synced;
    closeFinished_ = true;
    return closeResult();
  }

  bool finished = false;
  int status = 0;
  bool synced = false;
  {
    std::unique_lock<std::mutex> lock(closeMutex_);
    finished = closeDone_.waitForNs(lock, fileCloseBoundNs_, [this] { return closeFinished_; });
    if (finished) {
      status = closeStatus_;
      synced = closeSynced_;
    }
  }
  if (finished) {
    if (closeThread_.joinable()) {
      closeThread_.join();
    }
    return status != 0 || !synced ? ML2REC_ERR_IO : ML2REC_OK;
  }
  LOGW("file close did not finish within %.1f s; I/O continues until completion",
       nsToSeconds(fileCloseBoundNs_));
  return ML2REC_ERR_CLOSING;
}

int Session::waitClosed() {
  joinCloseThread();
  const std::lock_guard<std::mutex> lock(closeMutex_);
  return closeFinished_ ? closeResult() : ML2REC_ERR_STATE;
}

int Session::closeResult() const {
  return closeStatus_ != 0 || !closeSynced_ ? ML2REC_ERR_IO : ML2REC_OK;
}

int Session::discard() {
  stop();
  const std::lock_guard<std::mutex> stopping(stopMutex_);  // a stop on another thread has ended
  if (closeThread_.joinable()) {
    closeThread_.join();
  }
  if (state_ != State::kStopped || discarded_) {
    return ML2REC_ERR_STATE;
  }
  const std::lock_guard<std::mutex> paths(gPathMutex);
  if (gPath == path_) {
    return ML2REC_ERR_STATE;  // another session records there now
  }
  // Last to first: after a crash in between, the parts left still start with the first.
  std::vector<std::string> parts = partPaths(path_);
  bool deleted = true;
  for (auto part = parts.rbegin(); part != parts.rend(); ++part) {
    deleted = std::remove(part->c_str()) == 0 && deleted;
  }
  discarded_ = deleted;
  return deleted ? ML2REC_OK : ML2REC_ERR_IO;
}

void Session::tick(Ticked::When when) {
  for (Ticked*& t : ticked_) {
    if (t == nullptr) continue;
    guardThread("tick", [&] { t->tick(when); },
                [&] {
                  t->tickFailed();
                  t = nullptr;
                });
  }
}

// After a failed write VRS throws every later record away, so no stream is being recorded any more.
void Session::checkFile() {
  if (!fileFailed_ && writer_.getFileError() != 0) {
    endAdmission();  // before the fault can be seen
    fileFailed_ = true;
    for (auto& s : streams_) {
      s->markFailed();  // the file failed, not the source
    }
    triggerFaultStop();
  }
}

// On Android API 29, VRS's EventChannel waits on CLOCK_REALTIME (pthread_cond_clockwait is API 30+).
// If wall time jumps backward while the writer thread is idle, kick it from this CLOCK_MONOTONIC
// thread without collecting during an active disk stall.
void Session::kickStalledWriter() {
  if (state_ != State::kRunning || fileFailed_) return;
  const int64_t now = steadyNowNs();
  const int64_t lastProgress =
      std::max(lastAutoCollectSteadyNs_.load(std::memory_order_relaxed), lastWriterKickSteadyNs_);
  if (now - lastProgress < kWriterKickDelayNs) return;
  if (writer_.getBackgroundThreadQueueByteSize() > 0) return;
  if (diskFile_ != nullptr && diskFile_->isBusy()) return;
  lastWriterKickSteadyNs_ = now;
  writer_.writeRecordsAsync(nsToSeconds(backlog_.cutoffNs()));
}

void Session::housekeeping() {
  nameThread("ml2rec-maint");
  // Refresh the cached OpenXR-to-monotonic offset off the caller's thread at session start.
  XrReader::get().monotonicNsToXrTime(monotonicNs());
  tick(Ticked::When::kStart);
  constexpr int64_t kFrameDrainNs = 500000000LL;
  // About 2,500 records a second for each app stream, a ring of 256 each pass.
  constexpr int64_t kAppDrainNs = 100000000LL;
  constexpr size_t kAppDrainRecords = 256;
  const int64_t startNs = monotonicNs();
  int64_t dueNs = startNs + kTickNs;
  int64_t drainNs = startNs + kFrameDrainNs;
  int64_t appDrainNs = hasAppStreams_ ? startNs + kAppDrainNs : INT64_MAX;
  while (true) {
    wakeHousekeeping_.waitUntilNs(std::min({dueNs, drainNs, appDrainNs}));
    wakeHousekeeping_.reset();  // the flags say why: a wake that comes after this is not lost
    if (stopHousekeeping_) break;
    if (pairsWanted_.exchange(false)) tickClocks();
    const int64_t afterNs = monotonicNs();
    if (afterNs >= drainNs || afterNs >= dueNs) {
      drainFrameQueues();
      drainNs = afterNs + kFrameDrainNs;
    }
    if (afterNs >= appDrainNs) {  // after the frame and clock queues
      drainAppStreams(kAppDrainRecords);
      appDrainNs = afterNs + kAppDrainNs;
    }
    if (afterNs < dueNs) continue;
    if (state_ == State::kRunning) {  // streams that are stopping give no data, rightly
      for (auto& s : streams_) {
        s->updateRate(afterNs);
        s->updateHealth(afterNs);
        if (s->firstSampleLate(afterNs)) noteLate(*s);
      }
    }
    backlog_.update();
    checkFile();
    kickStalledWriter();
    tick(Ticked::When::kRegular);
    dueNs = monotonicNs() + kTickNs;
  }
}

void Session::tickClocks() {
  // Refresh the cached OpenXR clock offset on pause/resume even when time_XR_TIME is disabled.
  XrReader::get().monotonicNsToXrTime(monotonicNs());
  for (Ticked*& t : ticked_) {
    if (t == nullptr || dynamic_cast<TimeSyncStream*>(t) == nullptr) continue;
    guardThread("tick", [&] { t->tick(Ticked::When::kRegular); },
                [&] {
                  t->tickFailed();
                  t = nullptr;
                });
  }
}

int Session::writeFrame(const ml2rec_frame_input& in) {
  const int64_t start = monotonicNs();
  const CallGate::Pass sessionPass(gate_);
  if (!sessionPass) {
    return ML2REC_ERR_STATE;
  }
  const CallGate::Pass inputPass(inputGate_);
  if (!inputPass) {
    return frameStatus();
  }
  int64_t displayXr = 0, displayTNs = 0;
  XrReader::get().predictedDisplayTime(&displayXr, &displayTNs);

  const UnityFrame frame{in, start, displayXr, displayTNs, lastWriteFrameMs_};
  for (FrameDriven* f : frameDriven_) {
    f->onFrame(frame);
  }
  lastWriteFrameMs_ = static_cast<float>(monotonicNs() - start) * 1e-6f;
  return frameStatus();
}

int Session::frameStatus() const {
  return storageLow_ ? ML2REC_ERR_NO_SPACE : fileFailed_ ? ML2REC_ERR_IO : ML2REC_OK;
}

template <typename Write>
int Session::writeEvent(Write&& write) {
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  return events_ != nullptr ? write(*events_) : ML2REC_ERR_UNSUPPORTED;
}

int Session::mark(const char* name, const char* payload, int64_t tNs) {
  return writeEvent([&](EventStream& e) { return e.mark(name, payload, tNs); });
}

int Session::beginSpan(const char* name, const char* payload, int64_t tNs, int64_t* outId) {
  return writeEvent([&](EventStream& e) { return e.beginSpan(name, payload, tNs, outId); });
}

int Session::endSpan(int64_t id, const char* payload, int64_t tNs) {
  return writeEvent([&](EventStream& e) { return e.endSpan(id, payload, tNs); });
}

int Session::noteState(const char* name, const char* payload) {
  return writeEvent([&](EventStream& e) { return e.state(name, payload); });
}

int Session::pause() {
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  appGate_.shut();  // first: no app record is admitted while paused
  {
    const std::lock_guard<std::mutex> lock(pauseMutex_);
    if (paused_) return ML2REC_OK;
    paused_ = true;
    pausedClockOffsetNs_ = boottimeNs() - monotonicNs();
  }
  pairsWanted_ = true;
  wakeHousekeeping_.set();
  if (events_ != nullptr) events_->state("pause", nullptr);
  return ML2REC_OK;
}

int Session::resume(int64_t* outAsleepNs) {
  *outAsleepNs = 0;
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  int64_t offsetNs = 0;
  {
    const std::lock_guard<std::mutex> lock(pauseMutex_);
    if (!paused_) return ML2REC_OK;
    paused_ = false;
    offsetNs = pausedClockOffsetNs_;
  }
  // Only a suspend moves CLOCK_BOOTTIME ahead of CLOCK_MONOTONIC.
  const int64_t asleepNs = boottimeNs() - monotonicNs() - offsetNs;
  *outAsleepNs = asleepNs >= kSleptNs ? asleepNs : 0;
  // No sleep: app records are admitted again, unless a stop, a discard, a fault or a sleep came first.
  // After a sleep they wait for the next file, even if this one sees another pause and resume.
  if (*outAsleepNs == 0) {
    const std::lock_guard<std::mutex> lock(admissionMutex_);
    if (!admissionEnded_) appGate_.open();
  } else {
    endAdmission();
  }
  pairsWanted_ = true;
  wakeHousekeeping_.set();
  if (events_ != nullptr) {
    char payload[64] = "";
    if (*outAsleepNs > 0) {
      std::snprintf(payload, sizeof(payload), "{\"asleep_s\": %.3f}", nsToSeconds(*outAsleepNs));
    }
    events_->state("resume", payload);
  }
  // After a sleep the file is about to close: do not reopen cameras or request a keyframe.
  if (*outAsleepNs == 0) {
    if (const CallGate::Pass inputPass(inputGate_); inputPass) {
      for (int32_t i = 0; i < streamCount(); ++i) {
        VideoStream* v = video(i);
        if (v == nullptr || v->skipped()) continue;
        v->reopenLostCamera();  // its source_state says so
        v->requestSync();
      }
    }
  }
  return ML2REC_OK;
}

int Session::submitFrame(int32_t stream, const ml2rec_image_frame& frame) {
  const CallGate::Pass pass(inputGate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  VideoStream* v = video(stream);
  return v != nullptr ? v->submitFrame(frame) : ML2REC_ERR_INVALID_ARG;  // a skipped one has no pipeline
}

int Session::appStreamWrite(int32_t stream, int64_t tNs, const void* data, uint32_t size) {
  AppStream* a = stream >= 0 && stream < static_cast<int32_t>(appStreams_.size()) ? appStreams_[stream]
                                                                                  : nullptr;
  if (a == nullptr || data == nullptr || size != a->payloadBytes()) {
    return ML2REC_ERR_INVALID_ARG;
  }
  if (tNs != 0) {
    const int64_t now = monotonicNs();
    if (tNs < now - EventStream::kMaxOffsetNs || tNs > now + EventStream::kMaxOffsetNs ||
        tNs < appStartNs_.load(std::memory_order_relaxed)) {
      return ML2REC_ERR_INVALID_ARG;
    }
  }
  // A fault before the state: admission ended at it, and the app is told why until the session ends.
  const CallGate::Pass pass(appGate_);
  if (storageLow_) return ML2REC_ERR_NO_SPACE;
  if (fileFailed_) return ML2REC_ERR_IO;
  if (!pass) return ML2REC_ERR_STATE;
  return a->push(tNs != 0 ? tNs : monotonicNs(), data);  // 0: when the core admits it
}

int Session::writeEncoded(int32_t stream, const ml2rec_encoded_frame& frame) {
  const CallGate::Pass pass(inputGate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  VideoStream* v = video(stream);
  // A stream with its own encoder is written by that encoder's thread.
  if (v == nullptr || v->source() != VideoSource::kEncoded) {
    return ML2REC_ERR_INVALID_ARG;
  }
  if (v->skipped()) return ML2REC_ERR_STATE;
  v->counters().framesIn++;
  FrameMeta meta;
  meta.captureTNs = frame.capture_t_ns;
  meta.rawTimeNs = frame.raw_capture_time_ns;
  meta.arrivalTNs = monotonicNs();
  meta.frameNumber = frame.frame_number;
  return v->writeEncoded(frame.data, frame.size, frame.is_keyframe != 0, frame.capture_t_ns / 1000,
                         meta);
}

int Session::streamLabel(int32_t stream, char* out, uint32_t capacity) const {
  if (stream < 0 || stream >= streamCount() || streams_[stream]->label().size() >= capacity) {
    return ML2REC_ERR_INVALID_ARG;
  }
  std::strcpy(out, streams_[stream]->label().c_str());
  return ML2REC_OK;
}

int Session::stats(int32_t stream, ml2rec_stream_stats* out) {
  if (stream < 0 || stream >= static_cast<int32_t>(streams_.size())) {
    return ML2REC_ERR_INVALID_ARG;
  }
  streams_[stream]->counters().fill(out);
  return ML2REC_OK;
}

int Session::health(ml2rec_health* out) {
  const State s = state_.load();
  if (s != State::kRunning && s != State::kStopped) {
    return ML2REC_ERR_STATE;
  }
  *out = {};
  out->writer_backlog_bytes = backlog_.bytes();
  out->writer_limit_bytes = backlog_.videoLimitBytes();
  out->file_failed = fileFailed_ ? 1 : 0;
  out->sync_failed = diskSync_.failed() ? 1 : 0;
  out->storage_low = storageLow_ ? 1 : 0;
  out->reserved = 0;
  return ML2REC_OK;
}

int Session::deviceStatus(ml2rec_device_status* out) {
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  if (deviceStatus_ == nullptr) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  return deviceStatus_->latest(out) ? ML2REC_OK : ML2REC_ERR_STATE;
}

int Session::latestGaze(ml2rec_gaze_sample* out) {
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  if (gaze_ == nullptr) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  return gaze_->latest(out) ? ML2REC_OK : ML2REC_ERR_STATE;
}

int Session::acquireLiveFrame(ml2rec_live_frame* out) {
  const CallGate::Pass pass(gate_);
  const bool hasLive = liveVideo_ != nullptr && !liveVideo_->skipped();  // a skipped stream has none
  if (!pass) {
    return hasLive ? ML2REC_ERR_STATE : ML2REC_ERR_UNSUPPORTED;
  }
  if (!hasLive) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  LiveFrames* live = liveVideo_->live();
  // Its last frame is not the newest any more.
  if (live->readerFailed()) {
    return ML2REC_ERR_STATE;
  }
  return live->ring().acquire(out);
}

// Not behind the gate: a lease may be returned after the stop. The ring lives until the session is freed.
int Session::releaseLiveFrame(uint64_t lease) {
  if (liveVideo_ == nullptr) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  LiveFrames* live = liveVideo_->live();
  return live != nullptr ? live->ring().release(lease) : ML2REC_ERR_INVALID_ARG;
}

int Session::liveFrameStats(ml2rec_live_frame_stats* out) {
  if (liveVideo_ == nullptr || liveVideo_->skipped()) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  LiveFrames* live = liveVideo_->live();
  *out = live != nullptr ? live->ring().stats() : ml2rec_live_frame_stats{};
  out->reader_failed = live != nullptr && live->readerFailed() ? 1 : 0;
  return ML2REC_OK;
}

int Session::gazeAt(int64_t tNs, ml2rec_gaze_sample* out) {
  const CallGate::Pass pass(gate_);
  if (!pass) {
    return ML2REC_ERR_STATE;
  }
  if (gaze_ == nullptr) {
    return ML2REC_ERR_UNSUPPORTED;
  }
  return gaze_->at(tNs, out) ? ML2REC_OK : ML2REC_ERR_STATE;
}

}  // namespace ml2rec
