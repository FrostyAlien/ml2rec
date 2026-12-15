#include "disk_sync_thread.h"

#include <unistd.h>

#include "disk_sync.h"
#include "thread_guard.h"
#include "thread_name.h"

namespace ml2rec {
namespace {

bool exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

}  // namespace

void DiskSyncThread::start(const std::string& path, int64_t intervalNs) {
  path_ = path;
  intervalNs_ = intervalNs > 0 ? intervalNs : kDefaultIntervalNs;
  const size_t slash = path.rfind('/');
  folder_ = slash == std::string::npos ? "." : path.substr(0, slash + 1);
  part_ = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = false;
  }
  failed_ = false;
  // A thread that stops syncing leaves the recording open to a power cut, like a failed sync.
  thread_ = std::thread(
      [this] { guardThread("sync", [this] { run(); }, [this] { failed_ = true; }); });
}

bool DiskSyncThread::stop() {
  if (!thread_.joinable()) {
    return !failed_;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  changed_.notifyAll();
  thread_.join();
  // Closing changes the first part too.
  const std::vector<std::string> parts = partPaths(path_);
  for (const std::string& part : parts) {
    sync(part);
  }
  if (parts.size() > static_cast<size_t>(part_) + 1) {
    sync(folder_);  // it lists parts the thread has not seen
  }
  return !failed_;
}

void DiskSyncThread::sync(const std::string& path) {
  if (!syncToDisk(path)) {
    failed_ = true;
  }
}

void DiskSyncThread::run() {
  nameThread("ml2rec-sync");
  // Once, so that a new file is not lost whole.
  sync(folder_);
  for (;;) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (changed_.waitForNs(mutex_, intervalNs_,
                             [this]() REQUIRES(mutex_) { return stopping_; })) {
        break;
      }
    }
    // A part is complete once the next one exists, and the folder lists a new file.
    while (exists(partPath(path_, part_ + 1))) {
      sync(partPath(path_, part_++));
      sync(folder_);
    }
    sync(partPath(path_, part_));
  }
}

}  // namespace ml2rec
