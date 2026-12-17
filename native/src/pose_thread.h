// Looks up the poses of a video stream's frames at their exposure times, on a thread of its own:
// the runtime calls can stall, and a camera's callback thread must never wait (native/AGENTS.md).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "fixed_queue.h"
#include "monotonic_condition.h"
#include "spsc_queue.h"
#include "thread_annotations.h"
#include "xr_reader.h"

namespace ml2rec {

// What a frame records about where it was taken. NaN where unknown.
struct FramePoses {
  bool cameraValid = false;
  Vec3f cameraPosition;
  Quatf cameraOrientation;
  // The head in `world` and in Magic Leap's world, which link gaze to the camera.
  Pose headInWorld = Pose::unknown();
  Pose headInMlworld = Pose::unknown();
  bool spaceChanged = false;  // `world` changed after the exposure: headInWorld is unknown
};

// The runtime calls, at a frame's capture time on CLOCK_MONOTONIC and in MLTime, in `world` as it
// was at `spaceEpoch` (XrReader::spaceEpoch). They take locks.
FramePoses lookUpPoses(int64_t captureTNs, int64_t mlTimeNs, uint64_t spaceEpoch);

// What became of the lookups, since the start.
struct PoseCounts {
  uint64_t queueFull = 0;
  uint64_t notReady = 0;      // not looked up yet when the drain thread wrote the frame
  uint64_t worldUnknown = 0;  // OpenXR did not track the head, or failed
  uint64_t mlFailed = 0;      // the camera's or the head's pose in Magic Leap's world
  uint64_t spaceChanged = 0;
};

class PoseThread {
 public:
  // Called on the pose thread after each lookup is stored for take(). `hasPoses` is false for
  // live-only pass-through entries (mlTimeNs == 0). Must not throw or block.
  using PoseObserver = std::function<void(uint64_t liveId, bool hasPoses, const FramePoses&)>;

  // `failed` runs on its thread if a lookup throws; it must not throw.
  explicit PoseThread(std::function<void()> failed, PoseObserver onPose = {})
      : failed_(std::move(failed)), onPose_(std::move(onPose)) {}
  ~PoseThread();

  void start();
  // Refuses requests from then on, ends the thread after the lookup under way and frees the
  // results. Call it once no producer runs.
  void stop();

  // One producer, such as a camera's callback thread: never waits, locks or allocates. False if
  // the queue is full; the frame then gets no poses. `liveId` is non-zero when an observer tracks
  // this capture; passing `mlTimeNs == 0` with `liveId != 0` skips lookup and forwards in FIFO order.
  bool request(int64_t ptsUs, int64_t captureTNs, int64_t mlTimeNs, uint64_t spaceEpoch,
               uint64_t liveId = 0);
  // One consumer, not a callback thread. The poses of a requested frame, if they have been looked
  // up; waits up to 10 ms for them unless the last such wait was in vain. Results of the frames
  // before it are dropped, and a result that comes later is never taken.
  bool take(int64_t ptsUs, FramePoses* out);

  PoseCounts counts() const;

 private:
  struct Request {
    int64_t ptsUs = 0;
    int64_t captureTNs = 0;
    int64_t mlTimeNs = 0;
    uint64_t spaceEpoch = 0;
    uint64_t liveId = 0;
  };
  struct Result {
    int64_t ptsUs = 0;
    FramePoses poses;
  };
  void run();
  void count(const FramePoses& poses);
  void signalWake();
  void waitForRequest();

  std::function<void()> failed_;
  PoseObserver onPose_;
  // About 530 ms of frames at 30 fps (270 ms at 60 fps): absorbs brief runtime lookup stalls.
  SpscQueue<Request, 16> requests_;
#if defined(__linux__)
  // Nonblocking wake fd opened lazily in start() and closed only in ~PoseThread() after join.
  // If eventfd() fails (e.g. EMFILE), falls back to wakeMutex_ / requested_ in degraded mode.
  int wakeFd_ = -1;
  bool wakeDegradedLogged_ = false;
#endif
  std::mutex wakeMutex_;
  MonotonicCondition requested_;  // with wakeMutex_ (non-Linux hosts and Linux EMFILE fallback)
  std::mutex mutex_;
  MonotonicCondition looked_;  // with mutex_: a result came, or the thread stops
  FixedQueue<Result, 32> results_ GUARDED_BY(mutex_);
  int64_t lastTakenPtsUs_ GUARDED_BY(mutex_) = INT64_MIN;
  bool stalled_ GUARDED_BY(mutex_) = false;  // the last wait for a result was in vain
  std::atomic<bool> closed_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<uint64_t> queueFull_{0}, notReady_{0}, worldUnknown_{0}, mlFailed_{0},
      spaceChanged_{0};
  std::thread thread_;
};

}  // namespace ml2rec
