#include "pose_thread.h"

#include <cmath>

#include "thread_guard.h"
#include "thread_name.h"
#include "video_platform.h"
#include "xr_reader.h"

namespace ml2rec {
namespace {

constexpr int64_t kWakeWatchdogNs = 200000000;

}  // namespace

FramePoses lookUpPoses(int64_t captureTNs, int64_t mlTimeNs, uint64_t spaceEpoch) {
  FramePoses p;
  p.cameraValid = rgbCameraPose(mlTimeNs, &p.cameraPosition, &p.cameraOrientation);
  p.spaceChanged = XrReader::get().headPoseAt(captureTNs, spaceEpoch, &p.headInWorld) ==
                   XrReader::HeadLookup::kSpaceChanged;
  p.headInMlworld = mlHeadPose(mlTimeNs);
  return p;
}

PoseThread::~PoseThread() {
  stop();
}

void PoseThread::start() {
  // Drain stale requests and reset take state so a stopped PoseThread can be safely restarted.
  Request stale;
  while (requests_.pop(&stale)) {
  }
  if (buffer_) buffer_->reset();
  closed_.store(false, std::memory_order_release);
  stopping_.store(false, std::memory_order_release);
  thread_ = std::thread(
      [this] { guardThread("pose thread", [this] { run(); }, [this] { failed_(); }); });
}

void PoseThread::stop() {
  closed_.store(true, std::memory_order_release);
  stopping_.store(true, std::memory_order_release);
  wake_.signal();
  if (buffer_) buffer_->close(/*discard=*/true);
  if (thread_.joinable()) {
    thread_.join();
  }
}

bool PoseThread::request(int64_t ptsUs, int64_t captureTNs, int64_t mlTimeNs, uint64_t spaceEpoch,
                         uint64_t liveId) {
  if (closed_.load(std::memory_order_acquire) ||
      !requests_.push({ptsUs, captureTNs, mlTimeNs, spaceEpoch, liveId})) {
    if (mlTimeNs != 0) {
      queueFull_.fetch_add(1, std::memory_order_relaxed);
    }
    return false;
  }
  wake_.signal();
  return true;
}

bool PoseThread::take(int64_t ptsUs, FramePoses* out) {
  return buffer_ && buffer_->take(ptsUs, out);
}

PoseCounts PoseThread::counts() const {
  PoseCounts c;
  c.queueFull = queueFull_.load();
  if (buffer_) c.notReady = buffer_->notReady();
  c.worldUnknown = worldUnknown_.load();
  c.mlFailed = mlFailed_.load();
  c.spaceChanged = spaceChanged_.load();
  return c;
}

void PoseThread::count(const FramePoses& p) {
  if (p.spaceChanged) {
    ++spaceChanged_;
  } else if (std::isnan(p.headInWorld.position.x)) {
    ++worldUnknown_;
  }
  if (!p.cameraValid || std::isnan(p.headInMlworld.position.x)) {
    ++mlFailed_;
  }
}

void PoseThread::run() {
  nameThread(threadName_);
  prepareMlPerception();
  Request r;
  while (!stopping_.load(std::memory_order_acquire)) {
    if (!requests_.pop(&r)) {
      wake_.waitForNs(kWakeWatchdogNs, [this] {
        return stopping_.load(std::memory_order_acquire) || !requests_.empty();
      });
      continue;
    }
    if (r.mlTimeNs == 0) {
      if (onPose_ && r.liveId != 0) {
        onPose_(r.ptsUs, r.liveId, false, FramePoses{});
      }
      continue;
    }
    const FramePoses poses = lookUpPoses(r.captureTNs, r.mlTimeNs, r.spaceEpoch);
    count(poses);
    if (buffer_) buffer_->put(r.ptsUs, poses);
    if (onPose_) onPose_(r.ptsUs, r.liveId, true, poses);
  }
}

}  // namespace ml2rec
