// Looks up the poses of a video stream's frames at their exposure times, on a thread of its own:
// the runtime calls can stall, and a camera's callback thread must never wait (native/AGENTS.md).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <thread>
#include <utility>

#include "pose_buffer.h"
#include "spsc_queue.h"
#include "wake_signal.h"

namespace ml2rec {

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

// Looks up frame poses on a single worker in request order.
class PoseThread {
  static constexpr char kDefaultName[] = "ml2rec-pose";

 public:
  // Every lookup reaches the observer, even without a live id. Live-only entries without
  // MLTime pass through with hasPoses false. Runs on the pose thread and must not throw.
  using PoseObserver =
      std::function<void(int64_t ptsUs, uint64_t liveId, bool hasPoses, const FramePoses&)>;

  // Disable buffering when only the observer consumes results. The failure handler must not throw.
  // A negative waitTimeoutNs disables the idle watchdog.
  template <size_t N = sizeof(kDefaultName)>
  explicit PoseThread(std::function<void()> failed, PoseObserver onPose = {},
                      bool bufferResults = true, const char (&threadName)[N] = kDefaultName,
                      int64_t waitTimeoutNs = 200000000)
      : failed_(std::move(failed)), onPose_(std::move(onPose)), waitTimeoutNs_(waitTimeoutNs) {
    static_assert(N <= sizeof(threadName_), "thread name exceeds 15 characters");
    std::copy_n(threadName, N - 1, threadName_);
    if (bufferResults) buffer_.emplace();
  }
  ~PoseThread();

  // Start or restart with an empty request queue.
  void start();
  // Refuses requests from then on, ends the thread after the lookup under way and frees the
  // results. Call it once no producer runs.
  void stop();

  // One producer. Only the degraded wake can lock. A full queue rejects the request.
  // Without MLTime only a nonzero live id reaches the observer, in FIFO order.
  bool request(int64_t ptsUs, int64_t captureTNs, int64_t mlTimeNs, uint64_t spaceEpoch,
               uint64_t liveId = 0);
  // One drain consumer. Waits up to 10 ms for this PTS unless the last wait timed out.
  // Returns false immediately with buffering disabled.
  bool take(int64_t ptsUs, FramePoses* out);

  // Cumulative outcomes across restarts.
  PoseCounts counts() const;

 private:
  struct Request {
    int64_t ptsUs = 0;
    int64_t captureTNs = 0;
    int64_t mlTimeNs = 0;
    uint64_t spaceEpoch = 0;
    uint64_t liveId = 0;
  };
  void run();
  void count(const FramePoses& poses);

  std::function<void()> failed_;
  PoseObserver onPose_;
  const int64_t waitTimeoutNs_;
  // About 530 ms of frames at 30 fps (270 ms at 60 fps): absorbs brief runtime lookup stalls.
  SpscQueue<Request, 16> requests_;
  WakeSignal wake_;
  std::optional<PoseBuffer> buffer_;
  char threadName_[16]{};
  std::atomic<bool> closed_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<uint64_t> queueFull_{0}, worldUnknown_{0}, mlFailed_{0}, spaceChanged_{0};
  std::thread thread_;
};

}  // namespace ml2rec
