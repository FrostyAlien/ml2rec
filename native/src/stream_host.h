// The session as a stream sees it (StreamHost), and two of the ways a stream without a thread of
// its own is driven: once a second on the housekeeping thread (Ticked), or every Unity frame
// (FrameDriven). The third, a poll when the stream asks for it, is Sampled, in sampler.h.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ml2rec/ml2rec.h"

namespace ml2rec {

class DeviceStatusStream;
class EventStream;
class GazeRing;
class StatsStream;
class Sampler;
class SensorThread;
class StreamBase;

// A stream that the housekeeping thread calls once a second.
class Ticked {
 public:
  enum class When {
    kStart,    // as soon as the thread runs
    kRegular,
    kEnd,      // once, when every stream has stopped cleanly
  };
  virtual ~Ticked() = default;
  virtual void tick(When when) = 0;
  // tick() threw, and is not called again.
  virtual void tickFailed() = 0;
};

struct UnityFrame {
  const ml2rec_frame_input& input;
  int64_t tNs;
  int64_t displayXrTime;
  int64_t displayTNs;
  float lastWriteFrameMs;  // the whole native call of the frame before
};

// A stream that gets every Unity frame, on the app's main thread: no runtime call, no wait.
class FrameDriven {
 public:
  virtual ~FrameDriven() = default;
  virtual void onFrame(const UnityFrame& frame) = 0;
  // Drains samples queued by onFrame() into VRS; called only on housekeeping or after it joins.
  virtual void drainQueued() {}
};

// The session, as a stream sees it. Outlives the streams' threads.
struct StreamHost {
  Sampler& sampler;
  SensorThread& sensors;
  std::vector<Ticked*>& ticked;
  std::vector<FrameDriven*>& frameDriven;
  const std::vector<std::unique_ptr<StreamBase>>& streams;
  std::function<uint64_t()> writerQueueBytes;
  std::string path;  // of the file
  std::function<void(int32_t thermalStatus, int64_t freeBytes)> onDeviceStatus;
  // The stream that has one sets it.
  EventStream* events = nullptr;
  DeviceStatusStream* deviceStatus = nullptr;
  GazeRing* gaze = nullptr;
  StatsStream* stats = nullptr;
};

}  // namespace ml2rec
