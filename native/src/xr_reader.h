// Reads the eye tracker and head pose straight from the OpenXR runtime, with no allocation.
// The C# OpenXRFeature hands over the runtime's xrGetInstanceProcAddr and its handles.
//
// Poses are located in `world`, an OpenXR reference space the reader creates itself: UNBOUNDED if
// the runtime offers it, else LOCAL. The app's own space is only linked to it: OpenXR cannot tell
// which kind of space an app hands over, and a swap would make poses jump.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include "pose.h"
#include "spsc_queue.h"
#include "thread_annotations.h"

namespace ml2rec {

struct XrPoseSample {
  bool valid = false;
  Vec3f position;
  Quatf orientation;
  int64_t xrTime = 0;
  int64_t tNs = 0;
  uint8_t confidence = 0;
};

// The runtime reports one tracker sample's time a few microseconds differently on each call, so
// times closer than this are the same sample.
constexpr int64_t kSameSampleNs = 1000000;

// One read of the eye tracker. Poses are in the OpenXR VIEW space (the head), right-handed.
struct XrEyeSample {
  int32_t posesResult = 0;
  int32_t geometricResult = 0;
  int32_t pupilResult = 0;
  XrPoseSample gaze, left, right, fixation;
  bool geometricValid[2] = {false, false};
  int64_t geometricTNs[2] = {0, 0};
  float openness[2] = {0, 0};
  float eyeInSkull[2][2] = {{0, 0}, {0, 0}};
  bool pupilValid[2] = {false, false};
  int64_t pupilTNs[2] = {0, 0};
  float pupilDiameter[2] = {0, 0};
  bool worldValid = false;
  Vec3f worldOrigin, worldDirection;
  uint64_t spaceEpoch = 0;  // the `world` it is in (spaceEpoch())
};

struct XrGazeBehaviorSample {
  int32_t result = 0;
  bool valid = false;
  int64_t xrTime = 0;
  int64_t tNs = 0;
  uint32_t type = 0;
  int64_t onsetTNs = 0;
  int64_t durationNs = 0;
  bool metaValid = false;
  float amplitude = 0, direction = 0, velocity = 0;
};

// Pose of the VIEW space in `world`.
struct XrHeadSample {
  int32_t result = 0;
  int64_t xrTime = 0;
  uint64_t locationFlags = 0;
  uint64_t velocityFlags = 0;
  Vec3f position;
  Quatf orientation;
  Vec3f linearVelocity, angularVelocity;
};

// The views the app submitted for one display time, from xrEndFrame.
struct XrRenderedSample {
  uint64_t generation = 0;
  int64_t displayXrTime = 0;
  int64_t submitTNs = 0;
  bool inAppSpace = false;
  uint64_t appLinkVersion = 0;  // XrReader::appLinkVersion() when it was submitted
  uint32_t viewCount = 0;
  struct View {
    Vec3f position;
    Quatf orientation;
    float fov[4] = {0, 0, 0, 0};  // left, right, up, down, in radians
  } views[2];
};

// How the headset sits and how well the eyes are calibrated, as OpenXR numbers them; 0 is unknown.
struct XrUserState {
  int64_t tNs = 0;  // when the app polled the event
  uint8_t headsetFit = 0;
  uint8_t eyeCalibration = 0;
};

// The kind of OpenXR reference space `world` is.
enum class WorldType : uint8_t { kNone = 0, kUnbounded = 1, kLocal = 2 };

// `world` in one generation of the OpenXR session.
struct XrWorld {
  uint64_t generation = 0;
  WorldType type = WorldType::kNone;
};

// A change of `world` the runtime announced (XrEventDataReferenceSpaceChangePending), such as a
// recentre.
struct XrWorldChange {
  int64_t tNs = 0;           // when the app polled it
  int64_t changeXrTime = 0;  // from when the runtime's poses follow it
  WorldType type = WorldType::kNone;
  Pose newFromOld = Pose::unknown();  // T_newworld_oldworld, if the runtime gave it
};

// The app's space in `world`.
struct XrAppLink {
  Pose worldFromApp;  // T_world_app
  int64_t tNs = 0;    // when it was located
  uint64_t version = 0;
  // Earliest display time at which this link is valid (0 if no pending space change).
  int64_t validFromXrTime = 0;
  int64_t validFromTNs = 0;
};

class XrReader {
 public:
  static XrReader& get();

  void* hookGetInstanceProcAddr(void* runtimeGetInstanceProcAddr);
  int setHandles(uint64_t instance, uint64_t session, uint64_t appSpace);

  // The latest predicted display time from xrWaitFrame, as XrTime and as t_ns; 0 if unknown.
  void predictedDisplayTime(int64_t* xrTime, int64_t* tNs) const;
  // Calls nothing in the runtime: uses the offset cached by the latest time conversion. 0 if none.
  int64_t cachedMonotonicNs(int64_t xrTime) const;
  // Returns 0 when no conversion is available; refreshes the cached offset.
  int64_t xrTimeToMonotonicNs(int64_t xrTime);
  // Returns 0 when no conversion is available; refreshes the cached offset.
  int64_t monotonicNsToXrTime(int64_t tNs);

  // Counts the OpenXR instances and sessions. Take it before the times a read uses: a read for a
  // generation that has passed gives nothing, and a sample from one is not written.
  uint64_t generation() const { return generation_.load(); }
  // Changes with the generation and whenever `world` changes (a recentre): a pose located after
  // it is in another space. Never waits.
  uint64_t spaceEpoch() const { return spaceEpoch_.load(); }
  // Changes whenever the app space or `world` may have moved against the other: a link found
  // before it no longer holds. Never waits.
  uint64_t appLinkVersion() const { return appLinkVersion_.load(); }
  XrWorld world();
  // T_world_app, located again if appLinkVersion() changed since it was found: a runtime call then,
  // at most every 50 ms while the runtime cannot locate it. Not from the app's hooks. False if it
  // is unknown.
  bool appInWorld(XrAppLink* out);

  // Whether the eye tracker of this generation exists; tries to create it at most once a second.
  bool eyeTrackerCreated(uint64_t generation);
  // The XrTime of the tracker's latest gaze sample, from one cheap call; 0 when there is none.
  int64_t latestGazeXrTime(uint64_t generation, int64_t xrTime);
  // Each returns false when OpenXR or the eye tracker is not ready yet.
  bool readEye(uint64_t generation, int64_t xrTime, XrEyeSample* out);
  // If `afterXrTime` is positive and the tracker returns the same sample (within kSameSampleNs),
  // skips both OpenXR time conversions and leaves `out->tNs` zero.
  bool readGazeBehavior(uint64_t generation, XrGazeBehaviorSample* out, int64_t afterXrTime = 0);
  bool readHead(uint64_t generation, int64_t xrTime, XrHeadSample* out);
  // The head's pose in `world` at a time on CLOCK_MONOTONIC; unknown unless it was tracked.
  Pose headPoseAt(int64_t tNs);
  enum class HeadLookup { kTracked, kUntracked, kSpaceChanged };
  // The same, in `world` as it was at `spaceEpoch`. Unknown if it has changed since, even while
  // the pose was located.
  HeadLookup headPoseAt(int64_t tNs, uint64_t spaceEpoch, Pose* out);
  bool staticData(uint64_t generation, float* eyeWidthMax, float* eyeHeightMax);
  // The next read starts the tracker again.
  void releaseEyeTracker();

  // While on, the frames the app submits wait for nextRendered(). One stream at a time.
  void captureRendered(bool on);
  // False when none waits. One thread at a time.
  bool nextRendered(XrRenderedSample* out);
  // Frames that found no room, since the last call.
  uint64_t takeRenderedDrops() { return renderedDrops_.exchange(0); }

  // The state now. Every change from here on waits for nextUserState(). One stream at a time.
  XrUserState captureUserState();
  // False when none waits. One thread at a time.
  bool nextUserState(XrUserState* out) { return userStates_.pop(out); }
  // Changes that found no room, since the last call.
  uint64_t takeUserStateDrops() { return userStateDrops_.exchange(0); }

  // Drops the changes of `world` that wait. Those from here on wait for nextWorldChange(). One
  // stream at a time.
  void captureWorldChanges();
  // False when none waits. One thread at a time.
  bool nextWorldChange(XrWorldChange* out) { return worldChanges_.pop(out); }
  // Changes that found no room, since the last call.
  uint64_t takeWorldChangeDrops() { return worldChangeDrops_.exchange(0); }

  bool capturesRendered() const { return captureRendered_; }

  // Called by the hooks. They never wait: the app calls the runtime there.
  void onHeadsetFit(uint8_t fit);
  void onEyeCalibration(uint8_t calibration);
  void onEndFrame(uint64_t session, int64_t displayXrTime, uint64_t space,
                  XrRenderedSample* sample);
  // `oldFromNew`: the new origin in the old space, if `poseValid`.
  void onSpaceChange(uint64_t session, int32_t referenceSpaceType, int64_t changeXrTime,
                     bool poseValid, const Pose& oldFromNew);
  void onWaitFrame(int64_t predictedDisplayTime) { predictedDisplayTime_.store(predictedDisplayTime); }

 private:
  typedef std::shared_mutex SharedMutex CAPABILITY("mutex");
  class SharedLock;

  XrReader() = default;
  bool eyeTrackerReady() REQUIRES_SHARED(handles_) REQUIRES(eyeMutex_);
  void pushUserState();
  int64_t toMonotonicNs(int64_t xrTime) REQUIRES_SHARED(handles_);
  int64_t toXrTime(int64_t tNs) REQUIRES_SHARED(handles_);
  bool readHeadLocked(int64_t xrTime, XrHeadSample* out) REQUIRES_SHARED(handles_);

  struct Impl;
  struct EyeImpl;
  const Impl& impl() REQUIRES_SHARED(handles_);
  Impl& implMut() REQUIRES(handles_);
  EyeImpl& eyeImpl() REQUIRES(eyeMutex_);

  // Shared while the runtime is called, exclusive while the handles change: no call is under way
  // when an instance or session goes away.
  SharedMutex handles_ ACQUIRED_BEFORE(eyeMutex_, linkMutex_);
  // One thread at a time in the eye calls.
  std::mutex eyeMutex_;
  std::atomic<int64_t> predictedDisplayTime_{0};
  static constexpr int64_t kNoOffset = INT64_MIN;
  std::atomic<int64_t> xrMinusMonotonicNs_{kNoOffset};
  std::atomic<uint64_t> session_{0};
  std::atomic<uint64_t> appSpace_{0};
  std::atomic<int32_t> worldReferenceType_{0};  // XrReferenceSpaceType; 0 while there is none
  std::atomic<uint8_t> worldType_{0};           // WorldType
  std::atomic<bool> captureRendered_{false};
  std::atomic<uint64_t> renderedDrops_{0};
  std::atomic<uint8_t> headsetFit_{0};
  std::atomic<uint8_t> eyeCalibration_{0};
  SpscQueue<XrUserState, 32> userStates_;
  std::atomic<uint64_t> userStateDrops_{0};
  SpscQueue<XrRenderedSample, 64> rendered_;
  SpscQueue<XrWorldChange, 16> worldChanges_;
  std::atomic<uint64_t> worldChangeDrops_{0};
  std::atomic<uint64_t> generation_{0};  // changes while handles_ is held exclusively
  std::atomic<uint64_t> spaceEpoch_{0};  // also on a change of `world`, from the hook
  std::atomic<uint64_t> appLinkVersion_{0};  // the same, and on any change of a space
  // Odd while setHandles() updates (generation_, session_, appSpace_, appLinkVersion_) together.
  std::atomic<uint64_t> handleSeq_{0};
  // The last link located, for appLinkVersion_ == link_.version.
  std::mutex linkMutex_;
  XrAppLink link_ GUARDED_BY(linkMutex_);
  bool linkKnown_ GUARDED_BY(linkMutex_) = false;
  int64_t nextLinkAttemptNs_ GUARDED_BY(linkMutex_) = 0;
  // A change announced ahead of its time holds from then: no link is located before it.
  std::atomic<int64_t> linkNotBeforeNs_{0};
  std::atomic<int64_t> linkNotBeforeXrTime_{0};
};

}  // namespace ml2rec
