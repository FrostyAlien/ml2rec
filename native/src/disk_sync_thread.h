// Keeps what VRS has written safe from a power cut: VRS itself never syncs its files to the disk.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "monotonic_condition.h"
#include "recording_parts.h"
#include "thread_annotations.h"

namespace ml2rec {

// Syncs a recording periodically, on a thread of its own: a sync can take long, and the clock pairs
// are due every second.
class DiskSyncThread {
 public:
  // Periodic fsync interval: 10 s reduces flash write amplification (~12 s worst-case power-loss
  // window with the 2 s VRS write cutoff; SIGKILL stays within ~3 s via CheckedDiskFile's flush).
  static constexpr int64_t kDefaultIntervalNs = 10000000000LL;

  ~DiskSyncThread() { stop(); }

  // Called once per session, after the file exists.
  void start(const std::string& path, int64_t intervalNs = kDefaultIntervalNs);
  // Once the file is closed: joins the thread, then syncs every part. False if a sync of the
  // recording failed, now or before.
  bool stop();
  // Any thread. Whether a sync has failed: what was written may not be on the disk.
  bool failed() const { return failed_; }

 private:
  void run();
  void sync(const std::string& path);

  std::string path_;
  std::string folder_;
  int64_t intervalNs_ = kDefaultIntervalNs;
  std::thread thread_;
  std::mutex mutex_;
  MonotonicCondition changed_;
  bool stopping_ GUARDED_BY(mutex_) = false;
  int part_ = 0;  // the one being written
  std::atomic<bool> failed_{false};
};

}  // namespace ml2rec
