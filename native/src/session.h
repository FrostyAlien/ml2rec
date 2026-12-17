// A recording session: one VRS file, its streams, the housekeeping thread, the sampler and the sensor thread.
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <vrs/RecordFileWriter.h>
#include <vrs/WriteFileHandler.h>

#include "app_stream.h"
#include "call_gate.h"
#include "checked_disk_file.h"
#include "disk_sync_thread.h"
#include "monotonic_condition.h"
#include "recording_parts.h"
#include "imu.h"
#include "sampler.h"
#include "source_state.h"
#include "stop_event.h"
#include "streams.h"
#include "thread_annotations.h"
#include "video_stream.h"

namespace ml2rec {

// Another session of this process is recording, or its file is not closed yet.
struct AlreadyRecording : std::runtime_error {
  AlreadyRecording() : std::runtime_error("another recording is running or still stopping") {}
};

// A storage or I/O precondition failed (reported as ML2REC_ERR_IO with ml2rec_last_error).
struct IoError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Session {
 public:
  static constexpr size_t kMaxPartMb = 4096;
  // Minimum free storage required before creating a recording file.
  static constexpr int64_t kMinStartFreeBytes = 256LL << 20;
  // Free storage warning and emergency-stop thresholds during recording.
  static constexpr int64_t kLowStorageWarnBytes = 512LL << 20;
  static constexpr int64_t kMinRunFreeBytes = 128LL << 20;
  // Android PowerManager thermal status thresholds (2 = MODERATE, 5 = EMERGENCY).
  static constexpr int32_t kThermalWarnStatus = 2;
  static constexpr int32_t kThermalEmergencyStatus = 5;
  // How long a stop waits for the cameras to close. After a sleep ML2's mixed reality camera
  // took 7.9 s.
  static constexpr int64_t kCameraCloseBoundNs = 2000000000LL;
  // How long stop() waits for VRS file close and sync before returning ML2REC_ERR_IO while
  // keeping closeThread_ owned until ~Session() or discard().
  static constexpr int64_t kFileCloseBoundNs = 10000000000LL;
  // `file`: what the recording is written through; null for CheckedDiskFile.
  // `maxPartMb`: a larger recording is split into files of about this size.
  explicit Session(BacklogLimits limits = {}, std::unique_ptr<vrs::WriteFileHandler> file = nullptr,
                   size_t maxPartMb = kMaxPartMb,
                   int64_t syncIntervalNs = DiskSyncThread::kDefaultIntervalNs,
                   double autoWriteDelayS = 0.5,
                   int64_t fileCloseBoundNs = kFileCloseBoundNs);
  ~Session();

  int setTag(const std::string& key, const std::string& value);
  // Throws std::invalid_argument unless the tags say whether the people recorded agreed
  // (`consent`: obtained or not_required) and under which protocol (`protocol_id`): the C API's
  // start needs them.
  void requireConsent();
  // Makes the streams. Throws std::invalid_argument, and may then be called again.
  int configure(const char* json);
  // Leaves a configured stream out (ml2rec_session_skip_stream). Throws std::invalid_argument.
  int skipStream(const std::string& stream, const std::string& permission);
  // Throws AlreadyRecording, and may then be called again later.
  int start(const std::string& path);
  int stop();
  // A stop that does not wait for the cameras, for a recording that a sleep ended.
  int stopAfterSleep();
  // After a stop, the result of the file's close, which a stop returning ML2REC_ERR_CLOSING left
  // under way: waits for it with no bound.
  int waitClosed();
  // Stops if it runs, and deletes the file. After a stop too, unless another session records there
  // now.
  int discard();

  int writeFrame(const ml2rec_frame_input& input);
  // Any thread. ML2REC_ERR_UNSUPPORTED if events are not recorded.
  int mark(const char* name, const char* payload, int64_t tNs);
  int beginSpan(const char* name, const char* payload, int64_t tNs, int64_t* outId);
  int endSpan(int64_t id, const char* payload, int64_t tNs);
  int noteState(const char* name, const char* payload);
  // Any thread. The device slept if CLOCK_BOOTTIME moved this much more than CLOCK_MONOTONIC.
  static constexpr int64_t kSleptNs = 100000000LL;
  int pause();
  int resume(int64_t* outAsleepNs);
  int submitFrame(int32_t stream, const ml2rec_image_frame& frame);
  // Any thread; never waits, allocates or locks (ml2rec_app_stream_write).
  int appStreamWrite(int32_t stream, int64_t tNs, const void* data, uint32_t size);
  int writeEncoded(int32_t stream, const ml2rec_encoded_frame& frame);
  int32_t streamCount() const { return static_cast<int32_t>(streams_.size()); }
  int streamLabel(int32_t stream, char* out, uint32_t capacity) const;
  int stats(int32_t stream, ml2rec_stream_stats* out);
  int health(ml2rec_health* out);
  int deviceStatus(ml2rec_device_status* out);
  int latestGaze(ml2rec_gaze_sample* out);
  int gazeAt(int64_t tNs, ml2rec_gaze_sample* out);
  // Any thread. ML2REC_ERR_UNSUPPORTED without live frames.
  int acquireLiveFrame(ml2rec_live_frame* out);
  int releaseLiveFrame(uint64_t lease);
  int liveFrameStats(ml2rec_live_frame_stats* out);

 private:
  enum class State { kNew, kConfigured, kRunning, kStopped };
  // At the end of a scope: unless the session is running, another one may start.
  struct EndRecording {
    const std::atomic<State>& state;
    ~EndRecording();
  };

  template <typename Write>
  int writeEvent(Write&& write);
  VideoStream* video(int32_t stream);  // null if it is not a video stream
  int startStreams(const std::string& path) REQUIRES(mutex_);
  int end(layout::EndReason reason);
  void stopProducers();
  void triggerFaultStop();
  void onDeviceStatus(int32_t thermalStatus, int64_t freeBytes);
  int frameStatus() const;  // what writeFrame returns: a fault, or ML2REC_OK
  struct CloseOutcome {
    int status = -1;
    bool synced = false;
  };
  void stopStreams();
  void drainFrameQueues();
  CloseOutcome closeFileAndSync() noexcept;
  void joinCloseThread();
  int closeResult() const REQUIRES(closeMutex_);  // once closeFinished_
  void noteSlowSource(const StreamBase& stream);
  // A stream with no sample yet, past its time after the start.
  void noteLate(const StreamBase& stream);
  // A video whose encoder did not end its stream in time: its last frames are lost.
  void noteNotDrained(const StreamBase& stream);
  void finishStreams();
  // ml2rec-maint, then the stop: writes what the app streams' rings hold.
  void drainAppStreams(size_t maxPerStream);
  // A pause, a stop, a discard, a fault: no app record is admitted from now on, without waiting.
  void endAdmission();
  // ml2rec-maint, or the stop once it has ended: writes the sources' changes noted so far.
  void writeSourceStates();
  void checkFile();
  void kickStalledWriter();
  void housekeeping();
  void tick(Ticked::When when);
  // A pair of each clock, now.
  void tickClocks();

  std::mutex mutex_ ACQUIRED_BEFORE(producersMutex_);
  std::mutex stopMutex_ ACQUIRED_BEFORE(mutex_, producersMutex_,
                                        closeMutex_);  // held for a whole stop
  std::mutex producersMutex_;
  bool producersStopped_ GUARDED_BY(producersMutex_) = false;
  std::atomic<State> state_{State::kNew};  // written under mutex_, read by any thread
  CallGate gate_;       // open while running: session queries, events, pause
  CallGate inputGate_;  // open while producers run: frames, video input, camera resume
  // Open while recording and not paused: app stream records. A writer inside finishes into this file.
  CallGate appGate_;
  std::mutex admissionMutex_;
  // The session's start, for app records' times; 0 until it started (written once, before admission).
  std::atomic<int64_t> appStartNs_{0};
  bool admissionEnded_ GUARDED_BY(admissionMutex_) = false;  // a stop, discard, fault or sleep came
  std::map<std::string, std::string> tags_ GUARDED_BY(mutex_);
  WriterBacklog backlog_;
  std::vector<std::unique_ptr<StreamBase>> streams_;
  std::vector<AppStream*> appStreams_;  // by stream index; null for the others
  bool hasAppStreams_ = false;
  SourceNotes sourceNotes_;

  std::vector<Ticked*> ticked_;
  std::vector<FrameDriven*> frameDriven_;
  EventStream* events_ = nullptr;
  StatsStream* stats_ = nullptr;
  const GazeRing* gaze_ = nullptr;
  const DeviceStatusStream* deviceStatus_ = nullptr;
  VideoStream* liveVideo_ = nullptr;  // the stream with live frames
  float lastWriteFrameMs_ = layout::kNaNf;
  std::atomic<int64_t> closeBoundNs_{kCameraCloseBoundNs};
  int64_t fileCloseBoundNs_ = kFileCloseBoundNs;
  int64_t syncIntervalNs_ = DiskSyncThread::kDefaultIntervalNs;
  double autoWriteDelayS_ = 0.5;
  std::atomic<int64_t> lastAutoCollectSteadyNs_{0};
  int64_t lastWriterKickSteadyNs_ = 0;

  vrs::RecordFileWriter writer_;
  CheckedDiskFile* diskFile_ = nullptr;  // owned by writer_ when using default or CheckedDiskFile
  std::string path_;
  bool discarded_ GUARDED_BY(stopMutex_) = false;
  std::atomic<bool> fileFailed_{false};  // a write failed: nothing more reaches the file
  std::atomic<bool> storageLow_{false};  // free storage fell below kMinRunFreeBytes: the file's end
  bool storageWarned_ = false;           // housekeeping thread only
  int32_t lastAlertedThermal_ = -1;      // housekeeping thread only
  std::atomic<bool> faultStopTriggered_{false};
  std::thread faultStopThread_;
  std::thread housekeeping_;
  DiskSyncThread diskSync_;
  Sampler sampler_;
  SensorThread sensors_;
  // Wakes the housekeeping thread, to stop or for clock pairs: no other thread calls the runtime.
  StopEvent wakeHousekeeping_;
  std::atomic<bool> stopHousekeeping_{false};
  std::atomic<bool> pairsWanted_{false};
  std::mutex pauseMutex_;
  bool paused_ GUARDED_BY(pauseMutex_) = false;
  int64_t pausedClockOffsetNs_ GUARDED_BY(pauseMutex_) =
      0;  // CLOCK_BOOTTIME minus CLOCK_MONOTONIC at the pause
  std::mutex closeMutex_;
  MonotonicCondition closeDone_;
  bool closeFinished_ GUARDED_BY(closeMutex_) = false;
  int closeStatus_ GUARDED_BY(closeMutex_) = 0;
  bool closeSynced_ GUARDED_BY(closeMutex_) = false;
  std::thread closeThread_ GUARDED_BY(stopMutex_);
};

}  // namespace ml2rec
