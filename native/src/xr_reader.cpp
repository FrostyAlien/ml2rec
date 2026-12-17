#include "xr_reader.h"

#include <time.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <XR_ML_eye_tracker.h>

#include "clock.h"

namespace ml2rec {
namespace {

PFN_xrGetInstanceProcAddr gRuntimeGetInstanceProcAddr = nullptr;
PFN_xrWaitFrame gRuntimeWaitFrame = nullptr;
PFN_xrEndFrame gRuntimeEndFrame = nullptr;
PFN_xrPollEvent gRuntimePollEvent = nullptr;

Vec3f toVec(const XrVector3f& v) { return {v.x, v.y, v.z}; }
Quatf toQuat(const XrQuaternionf& q) { return {q.x, q.y, q.z, q.w}; }
Pose toPose(const XrPosef& p) {
  return {toVec(p.position), toQuat(p.orientation)};
}

// The poses of two reference spaces are fixed to each other: valid is all that can be asked.
constexpr XrSpaceLocationFlags kLocated =
    XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
// A failed link is looked for again after this long.
constexpr int64_t kLinkRetryNs = 50000000;

XRAPI_ATTR XrResult XRAPI_CALL hookedWaitFrame(XrSession session, const XrFrameWaitInfo* info,
                                               XrFrameState* state) {
  const XrResult result = gRuntimeWaitFrame(session, info, state);
  if (XR_SUCCEEDED(result) && state != nullptr) {
    XrReader::get().onWaitFrame(state->predictedDisplayTime);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hookedEndFrame(XrSession session, const XrFrameEndInfo* info) {
  const bool capture = info != nullptr && XrReader::get().capturesRendered();
  for (uint32_t i = 0; capture && i < info->layerCount; ++i) {
    const XrCompositionLayerBaseHeader* layer = info->layers[i];
    if (layer == nullptr || layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
      continue;
    }
    const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
    XrRenderedSample sample;
    sample.viewCount = projection->viewCount < 2 ? projection->viewCount : 2;
    for (uint32_t v = 0; v < sample.viewCount; ++v) {
      const XrCompositionLayerProjectionView& view = projection->views[v];
      sample.views[v].position = toVec(view.pose.position);
      sample.views[v].orientation = toQuat(view.pose.orientation);
      const float fov[4] = {view.fov.angleLeft, view.fov.angleRight, view.fov.angleUp,
                            view.fov.angleDown};
      std::memcpy(sample.views[v].fov, fov, sizeof(fov));
    }
    XrReader::get().onEndFrame(reinterpret_cast<uint64_t>(session), info->displayTime,
                               reinterpret_cast<uint64_t>(projection->space), &sample);
    break;  // the first is the app's own
  }
  return gRuntimeEndFrame(session, info);
}

XRAPI_ATTR XrResult XRAPI_CALL hookedPollEvent(XrInstance instance, XrEventDataBuffer* event) {
  const XrResult result = gRuntimePollEvent(instance, event);
  if (result == XR_SUCCESS && event != nullptr) {
    if (event->type == XR_TYPE_EVENT_DATA_HEADSET_FIT_CHANGED_ML) {
      // Its time is not an OpenXR time (measured).
      const auto* fit = reinterpret_cast<const XrEventDataHeadsetFitChangedML*>(event);
      XrReader::get().onHeadsetFit(static_cast<uint8_t>(fit->status));
    } else if (event->type == XR_TYPE_EVENT_DATA_EYE_CALIBRATION_CHANGED_ML) {
      const auto* calibration = reinterpret_cast<const XrEventDataEyeCalibrationChangedML*>(event);
      XrReader::get().onEyeCalibration(static_cast<uint8_t>(calibration->status));
    } else if (event->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
      const auto* change = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(event);
      XrReader::get().onSpaceChange(
          reinterpret_cast<uint64_t>(change->session), change->referenceSpaceType,
          change->changeTime, change->poseValid == XR_TRUE, toPose(change->poseInPreviousSpace));
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL hookedGetInstanceProcAddr(XrInstance instance, const char* name,
                                                         PFN_xrVoidFunction* function) {
  const XrResult result = gRuntimeGetInstanceProcAddr(instance, name, function);
  if (XR_SUCCEEDED(result) && name != nullptr && std::strcmp(name, "xrWaitFrame") == 0) {
    gRuntimeWaitFrame = reinterpret_cast<PFN_xrWaitFrame>(*function);
    *function = reinterpret_cast<PFN_xrVoidFunction>(&hookedWaitFrame);
  }
  if (XR_SUCCEEDED(result) && name != nullptr && std::strcmp(name, "xrEndFrame") == 0) {
    gRuntimeEndFrame = reinterpret_cast<PFN_xrEndFrame>(*function);
    *function = reinterpret_cast<PFN_xrVoidFunction>(&hookedEndFrame);
  }
  if (XR_SUCCEEDED(result) && name != nullptr && std::strcmp(name, "xrPollEvent") == 0) {
    gRuntimePollEvent = reinterpret_cast<PFN_xrPollEvent>(*function);
    *function = reinterpret_cast<PFN_xrVoidFunction>(&hookedPollEvent);
  }
  return result;
}

}  // namespace

// libc++ does not describe shared_lock to Clang.
class SCOPED_CAPABILITY XrReader::SharedLock {
 public:
  explicit SharedLock(SharedMutex& mutex) ACQUIRE_SHARED(mutex) : lock_(mutex) {}
  ~SharedLock() RELEASE() = default;

 private:
  std::shared_lock<SharedMutex> lock_;
};

struct XrReader::Impl {
  XrInstance instance = XR_NULL_HANDLE;
  XrSession session = XR_NULL_HANDLE;
  XrSpace appSpace = XR_NULL_HANDLE;
  XrSpace viewSpace = XR_NULL_HANDLE;
  XrSpace worldSpace = XR_NULL_HANDLE;
  XrReferenceSpaceType worldType = XR_REFERENCE_SPACE_TYPE_MAX_ENUM;

  PFN_xrCreateReferenceSpace createReferenceSpace = nullptr;
  PFN_xrLocateSpace locateSpace = nullptr;
  PFN_xrConvertTimeToTimespecTimeKHR timeToTimespec = nullptr;
  PFN_xrConvertTimespecTimeToTimeKHR timespecToTime = nullptr;
  PFN_xrCreateEyeTrackerML createEyeTracker = nullptr;
  PFN_xrDestroyEyeTrackerML destroyEyeTracker = nullptr;
  PFN_xrGetEyeTrackerStaticDataML getStaticData = nullptr;
  PFN_xrGetEyeTrackerGeometricDataML getGeometricData = nullptr;
  PFN_xrGetEyeTrackerPupilDataML getPupilData = nullptr;
  PFN_xrGetEyeTrackerGazeBehaviorML getGazeBehavior = nullptr;
  PFN_xrGetEyeTrackerPosesML getPoses = nullptr;

  XrResult poses(XrEyeTrackerML eyeTracker, XrSpace space, XrTime time,
                 XrEyeTrackerPoseFlagsML flags, XrEyeTrackerPosesML* out) const;
  XrSpace createSpace(XrReferenceSpaceType type) const;

  template <typename F>
  void resolve(const char* name, F* out) {
    PFN_xrVoidFunction fn = nullptr;
    if (gRuntimeGetInstanceProcAddr != nullptr &&
        XR_SUCCEEDED(gRuntimeGetInstanceProcAddr(instance, name, &fn))) {
      *out = reinterpret_cast<F>(fn);
    }
  }
};

struct XrReader::EyeImpl {
  XrEyeTrackerML eyeTracker = XR_NULL_HANDLE;
  int64_t nextEyeTrackerAttemptNs = 0;
};

XrReader& XrReader::get() {
  static XrReader reader;
  return reader;
}

const XrReader::Impl& XrReader::impl() {
  static Impl storage;
  return storage;
}

XrReader::Impl& XrReader::implMut() {
  return const_cast<Impl&>(impl());
}

XrReader::EyeImpl& XrReader::eyeImpl() {
  static EyeImpl storage;
  return storage;
}

void* XrReader::hookGetInstanceProcAddr(void* runtimeGetInstanceProcAddr) {
  gRuntimeGetInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(runtimeGetInstanceProcAddr);
  return reinterpret_cast<void*>(&hookedGetInstanceProcAddr);
}

int XrReader::setHandles(uint64_t instance, uint64_t session, uint64_t appSpace) {
  std::lock_guard<SharedMutex> lock(handles_);
  Impl& x = implMut();
  const bool instanceChanged = x.instance != reinterpret_cast<XrInstance>(instance);
  const bool sessionChanged = instanceChanged || x.session != reinterpret_cast<XrSession>(session);
  const bool appSpaceChanged =
      !sessionChanged && x.appSpace != reinterpret_cast<XrSpace>(appSpace);
  const uint64_t nextSession = instance == 0 ? 0 : session;
  const uint64_t nextAppSpace = instance == 0 ? 0 : appSpace;

  // Publish all handle-linked snapshot fields inside one contiguous seqlock block before any
  // OpenXR runtime call so onEndFrame() never observes torn (session, generation, appSpace, version).
  struct SeqGuard {
    std::atomic<uint64_t>& seq;
    explicit SeqGuard(std::atomic<uint64_t>& s) : seq(s) {
      seq.fetch_add(1, std::memory_order_acq_rel);
      // Order relaxed payload writes after the odd-sequence store on weak architectures (e.g. arm64).
      std::atomic_thread_fence(std::memory_order_release);
    }
    ~SeqGuard() { seq.fetch_add(1, std::memory_order_release); }
  };
  {
    const SeqGuard seq(handleSeq_);
    if (instanceChanged) {
      xrMinusMonotonicNs_.store(kNoOffset, std::memory_order_relaxed);
    }
    if (sessionChanged) {
      generation_.fetch_add(1, std::memory_order_relaxed);
      spaceEpoch_.fetch_add(1, std::memory_order_relaxed);
      appLinkVersion_.fetch_add(1, std::memory_order_relaxed);
      predictedDisplayTime_.store(0, std::memory_order_relaxed);
      linkNotBeforeNs_.store(0, std::memory_order_relaxed);
      linkNotBeforeXrTime_.store(0, std::memory_order_relaxed);
    } else if (appSpaceChanged) {
      appLinkVersion_.fetch_add(1, std::memory_order_relaxed);
    }
    session_.store(nextSession, std::memory_order_relaxed);
    appSpace_.store(nextAppSpace, std::memory_order_relaxed);
  }

  if (instanceChanged) {
    x = Impl{};
    x.instance = reinterpret_cast<XrInstance>(instance);
    {
      std::lock_guard<std::mutex> eyeLock(eyeMutex_);
      eyeImpl() = EyeImpl{};
    }
    headsetFit_ = 0;  // until the new instance reports it
    eyeCalibration_ = 0;
  }
  if (x.instance == XR_NULL_HANDLE) {
    x = Impl{};
    {
      std::lock_guard<std::mutex> eyeLock(eyeMutex_);
      eyeImpl() = EyeImpl{};
    }
    worldReferenceType_ = 0;
    worldType_ = static_cast<uint8_t>(WorldType::kNone);
    return 0;
  }
  if (x.locateSpace == nullptr) {
    x.resolve("xrCreateReferenceSpace", &x.createReferenceSpace);
    x.resolve("xrLocateSpace", &x.locateSpace);
    x.resolve("xrConvertTimeToTimespecTimeKHR", &x.timeToTimespec);
    x.resolve("xrConvertTimespecTimeToTimeKHR", &x.timespecToTime);
    x.resolve("xrCreateEyeTrackerML", &x.createEyeTracker);
    x.resolve("xrDestroyEyeTrackerML", &x.destroyEyeTracker);
    x.resolve("xrGetEyeTrackerStaticDataML", &x.getStaticData);
    x.resolve("xrGetEyeTrackerGeometricDataML", &x.getGeometricData);
    x.resolve("xrGetEyeTrackerPupilDataML", &x.getPupilData);
    x.resolve("xrGetEyeTrackerGazeBehaviorML", &x.getGazeBehavior);
    x.resolve("xrGetEyeTrackerPosesML", &x.getPoses);
    // The runtime then reports the current state, as the first events.
    PFN_xrEnableUserCalibrationEventsML enableCalibration = nullptr;
    x.resolve("xrEnableUserCalibrationEventsML", &enableCalibration);
    if (enableCalibration != nullptr) {
      XrUserCalibrationEnableEventsInfoML info{XR_TYPE_USER_CALIBRATION_ENABLE_EVENTS_INFO_ML};
      info.enabled = XR_TRUE;
      enableCalibration(x.instance, &info);
    }
    toXrTime(monotonicNs());  // for a display time asked for before the first recording
  }
  if (x.session != reinterpret_cast<XrSession>(session)) {
    // A new session. The runtime destroyed the old one's space and tracker with it.
    x.session = reinterpret_cast<XrSession>(session);
    x.viewSpace = XR_NULL_HANDLE;
    x.worldSpace = XR_NULL_HANDLE;
    x.worldType = XR_REFERENCE_SPACE_TYPE_MAX_ENUM;
    std::lock_guard<std::mutex> eyeLock(eyeMutex_);
    eyeImpl() = EyeImpl{};
  }
  x.appSpace = reinterpret_cast<XrSpace>(appSpace);
  if (x.session != XR_NULL_HANDLE && x.viewSpace == XR_NULL_HANDLE) {
    x.viewSpace = x.createSpace(XR_REFERENCE_SPACE_TYPE_VIEW);
  }
  if (x.session != XR_NULL_HANDLE && x.worldSpace == XR_NULL_HANDLE) {
    // UNBOUNDED needs XR_MSFT_unbounded_reference_space, which the app may not have enabled.
    for (const XrReferenceSpaceType type :
         {XR_REFERENCE_SPACE_TYPE_UNBOUNDED_MSFT, XR_REFERENCE_SPACE_TYPE_LOCAL}) {
      x.worldSpace = x.createSpace(type);
      if (x.worldSpace != XR_NULL_HANDLE) {
        x.worldType = type;
        break;
      }
    }
  }
  const bool unbounded = x.worldType == XR_REFERENCE_SPACE_TYPE_UNBOUNDED_MSFT;
  worldReferenceType_ = x.worldSpace != XR_NULL_HANDLE ? static_cast<int32_t>(x.worldType) : 0;
  worldType_ = static_cast<uint8_t>(x.worldSpace == XR_NULL_HANDLE ? WorldType::kNone
                                    : unbounded                    ? WorldType::kUnbounded
                                                                   : WorldType::kLocal);
  return 0;
}

XrSpace XrReader::Impl::createSpace(XrReferenceSpaceType type) const {
  XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  info.referenceSpaceType = type;
  info.poseInReferenceSpace.orientation.w = 1.0f;
  XrSpace space = XR_NULL_HANDLE;
  if (createReferenceSpace == nullptr || XR_FAILED(createReferenceSpace(session, &info, &space))) {
    return XR_NULL_HANDLE;
  }
  return space;
}

XrWorld XrReader::world() {
  SharedLock lock(handles_);
  return {generation_, static_cast<WorldType>(worldType_.load())};
}

bool XrReader::appInWorld(XrAppLink* out) {
  const uint64_t version = appLinkVersion_.load(std::memory_order_acquire);
  {
    std::lock_guard<std::mutex> lock(linkMutex_);
    if (link_.version == version && (linkKnown_ || monotonicNs() < nextLinkAttemptNs_)) {
      *out = link_;
      return linkKnown_;
    }
  }
  const int64_t notBefore = linkNotBeforeNs_.load(std::memory_order_acquire);
  const int64_t notBeforeXr = linkNotBeforeXrTime_.load(std::memory_order_acquire);
  if (monotonicNs() < notBefore) {
    // Located now, the link would be the old one, kept under the new version.
    std::lock_guard<std::mutex> lock(linkMutex_);
    link_ = {Pose::unknown(), monotonicNs(), version, notBeforeXr, notBefore};
    linkKnown_ = false;
    nextLinkAttemptNs_ = notBefore;
    *out = link_;
    return false;
  }
  SharedLock lock(handles_);
  const Impl& x = impl();
  if (x.appSpace == XR_NULL_HANDLE || x.worldSpace == XR_NULL_HANDLE || x.locateSpace == nullptr) {
    return false;
  }
  const int64_t tNs = monotonicNs();
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  const XrTime xrTime = toXrTime(tNs);
  const bool located = xrTime > 0 &&
                       XR_SUCCEEDED(x.locateSpace(x.appSpace, x.worldSpace, xrTime, &location)) &&
                       (location.locationFlags & kLocated) == kLocated;
  std::lock_guard<std::mutex> linkLock(linkMutex_);
  if (appLinkVersion_.load(std::memory_order_acquire) != version) {
    return false;  // a space changed while it was located, and the hook does not wait for this lock
  }
  link_ = {located ? toPose(location.pose) : Pose::unknown(), tNs, version, notBeforeXr, notBefore};
  linkKnown_ = located;
  nextLinkAttemptNs_ = tNs + kLinkRetryNs;
  *out = link_;
  return located;
}

void XrReader::captureWorldChanges() {
  XrWorldChange old;
  while (worldChanges_.pop(&old)) {
  }
  worldChangeDrops_ = 0;
}

void XrReader::onSpaceChange(uint64_t session, int32_t referenceSpaceType, int64_t changeXrTime,
                             bool poseValid, const Pose& oldFromNew) {
  if (session == 0 || session != session_.load(std::memory_order_acquire)) {
    return;
  }
  // Read first: a link located after the change is then no older than it.
  const int64_t tNs = monotonicNs();
  const int64_t holdsNs = cachedMonotonicNs(changeXrTime);
  int64_t notBefore = linkNotBeforeNs_.load(std::memory_order_relaxed);
  while (holdsNs > notBefore && !linkNotBeforeNs_.compare_exchange_weak(
                                    notBefore, holdsNs, std::memory_order_acq_rel,
                                    std::memory_order_relaxed)) {
  }
  int64_t notBeforeXr = linkNotBeforeXrTime_.load(std::memory_order_relaxed);
  while (changeXrTime > notBeforeXr && !linkNotBeforeXrTime_.compare_exchange_weak(
                                           notBeforeXr, changeXrTime, std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
  }
  appLinkVersion_.fetch_add(1, std::memory_order_release);  // the app's space may be of that type
  if (referenceSpaceType != worldReferenceType_) {
    return;
  }
  ++spaceEpoch_;
  XrWorldChange change;
  change.tNs = tNs;
  change.changeXrTime = changeXrTime;
  change.type = static_cast<WorldType>(worldType_.load());
  if (poseValid) {
    change.newFromOld = inverse(oldFromNew);
  }
  if (!worldChanges_.push(change)) {
    ++worldChangeDrops_;
  }
}

// Only the eye streams come here: a session without them must not start the eye tracker.
bool XrReader::eyeTrackerReady() {
  const Impl& x = impl();
  EyeImpl& eye = eyeImpl();
  if (x.session == XR_NULL_HANDLE || x.viewSpace == XR_NULL_HANDLE) {
    return false;
  }
  // Creating the tracker fails until the eye-tracking permission is granted; retry once a second.
  if (eye.eyeTracker == XR_NULL_HANDLE && x.createEyeTracker != nullptr &&
      monotonicNs() >= eye.nextEyeTrackerAttemptNs) {
    XrEyeTrackerCreateInfoML info{XR_TYPE_EYE_TRACKER_CREATE_INFO_ML};
    if (XR_FAILED(x.createEyeTracker(x.session, &info, &eye.eyeTracker))) {
      eye.eyeTracker = XR_NULL_HANDLE;
      eye.nextEyeTrackerAttemptNs = monotonicNs() + 1000000000LL;
    }
  }
  return eye.eyeTracker != XR_NULL_HANDLE;
}

void XrReader::predictedDisplayTime(int64_t* xrTime, int64_t* tNs) const {
  *xrTime = predictedDisplayTime_.load();
  *tNs = cachedMonotonicNs(*xrTime);
}

int64_t XrReader::cachedMonotonicNs(int64_t xrTime) const {
  const int64_t offset = xrMinusMonotonicNs_.load();
  return xrTime > 0 && offset != kNoOffset ? xrTime - offset : 0;
}

int64_t XrReader::toMonotonicNs(int64_t xrTime) {
  const Impl& x = impl();
  if (x.timeToTimespec == nullptr || xrTime <= 0) {
    return 0;
  }
  timespec ts{};
  if (XR_FAILED(x.timeToTimespec(x.instance, xrTime, &ts))) {
    return 0;
  }
  const int64_t monoNs = timespecToNs(ts);
  xrMinusMonotonicNs_ = xrTime - monoNs;
  return monoNs;
}

int64_t XrReader::xrTimeToMonotonicNs(int64_t xrTime) {
  SharedLock lock(handles_);
  return toMonotonicNs(xrTime);
}

int64_t XrReader::monotonicNsToXrTime(int64_t tNs) {
  SharedLock lock(handles_);
  return toXrTime(tNs);
}

int64_t XrReader::toXrTime(int64_t tNs) {
  const Impl& x = impl();
  if (x.timespecToTime == nullptr) {
    return 0;
  }
  timespec ts{};
  ts.tv_sec = static_cast<time_t>(tNs / 1000000000LL);
  ts.tv_nsec = static_cast<long>(tNs % 1000000000LL);
  XrTime out = 0;
  if (XR_FAILED(x.timespecToTime(x.instance, &ts, &out))) {
    return 0;
  }
  xrMinusMonotonicNs_ = out - tNs;
  return out;
}

XrResult XrReader::Impl::poses(XrEyeTrackerML eyeTracker, XrSpace space, XrTime time,
                               XrEyeTrackerPoseFlagsML flags, XrEyeTrackerPosesML* out) const {
  XrEyeTrackerPosesGetInfoML info{XR_TYPE_EYE_TRACKER_POSES_GET_INFO_ML};
  info.baseSpace = space;
  info.time = time;
  info.poseFlags = flags;
  *out = {XR_TYPE_EYE_TRACKER_POSES_ML};
  for (auto& p : out->pose) {
    p.type = XR_TYPE_EYE_TRACKER_POSE_ML;
  }
  return getPoses(eyeTracker, &info, out);
}

bool XrReader::staticData(uint64_t generation, float* eyeWidthMax, float* eyeHeightMax) {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  const Impl& x = impl();
  if (generation != generation_ || !eyeTrackerReady() || x.getStaticData == nullptr) {
    return false;
  }
  XrEyeTrackerStaticDataGetInfoML info{XR_TYPE_EYE_TRACKER_STATIC_DATA_GET_INFO_ML};
  XrEyeTrackerStaticDataML data{XR_TYPE_EYE_TRACKER_STATIC_DATA_ML};
  if (XR_FAILED(x.getStaticData(eyeImpl().eyeTracker, &info, &data))) {
    return false;
  }
  *eyeWidthMax = data.eyeWidthMax;
  *eyeHeightMax = data.eyeHeightMax;
  return true;
}

void XrReader::captureRendered(bool on) {
  if (on) {  // what an earlier recording left
    XrRenderedSample old;
    while (nextRendered(&old)) {
    }
    renderedDrops_ = 0;
  }
  captureRendered_ = on;
}

XrUserState XrReader::captureUserState() {
  XrUserState old;
  while (userStates_.pop(&old)) {
  }
  userStateDrops_ = 0;
  return {monotonicNs(), headsetFit_, eyeCalibration_};
}

void XrReader::onHeadsetFit(uint8_t fit) {
  headsetFit_ = fit;
  pushUserState();
}

void XrReader::onEyeCalibration(uint8_t calibration) {
  eyeCalibration_ = calibration;
  pushUserState();
}

void XrReader::pushUserState() {
  if (!userStates_.push({monotonicNs(), headsetFit_, eyeCalibration_})) {
    ++userStateDrops_;
  }
}

bool XrReader::nextRendered(XrRenderedSample* out) { return rendered_.pop(out); }

void XrReader::onEndFrame(uint64_t session, int64_t displayXrTime, uint64_t space,
                          XrRenderedSample* sample) {
  uint64_t snapSession = 0, snapGeneration = 0, snapAppSpace = 0, snapVersion = 0;
  bool consistent = false;
  for (int attempt = 0; attempt < 64; ++attempt) {
    const uint64_t s1 = handleSeq_.load(std::memory_order_acquire);
    if ((s1 & 1u) != 0) {
      continue;
    }
    snapSession = session_.load(std::memory_order_acquire);
    snapGeneration = generation_.load(std::memory_order_acquire);
    snapAppSpace = appSpace_.load(std::memory_order_acquire);
    snapVersion = appLinkVersion_.load(std::memory_order_acquire);
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t s2 = handleSeq_.load(std::memory_order_acquire);
    if (s1 == s2) {
      consistent = true;
      break;
    }
  }
  const bool matched = consistent && space != 0 && session != 0 && session == snapSession &&
                       space == snapAppSpace;
  sample->generation = consistent ? snapGeneration : generation_.load(std::memory_order_acquire);
  sample->displayXrTime = displayXrTime;
  sample->submitTNs = monotonicNs();
  sample->inAppSpace = matched;
  sample->appLinkVersion = matched ? snapVersion : 0;
  if (!rendered_.push(*sample)) {
    ++renderedDrops_;
  }
}

void XrReader::releaseEyeTracker() {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  const Impl& x = impl();
  EyeImpl& eye = eyeImpl();
  if (eye.eyeTracker != XR_NULL_HANDLE && x.destroyEyeTracker != nullptr) {
    x.destroyEyeTracker(eye.eyeTracker);
  }
  eye.eyeTracker = XR_NULL_HANDLE;
  eye.nextEyeTrackerAttemptNs = 0;
}

int64_t XrReader::latestGazeXrTime(uint64_t generation, int64_t xrTime) {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  const Impl& x = impl();
  if (generation != generation_ || !eyeTrackerReady() || x.getPoses == nullptr || xrTime <= 0) {
    return 0;
  }
  XrEyeTrackerPosesML poses;
  if (XR_FAILED(x.poses(eyeImpl().eyeTracker, x.viewSpace, xrTime, XR_EYE_TRACKER_POSE_GAZE_BIT_ML,
                        &poses))) {
    return 0;
  }
  return poses.pose[XR_EYE_TRACKER_POSE_TYPE_GAZE_ML].time;
}

bool XrReader::eyeTrackerCreated(uint64_t generation) {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  return generation == generation_ && eyeTrackerReady();
}

bool XrReader::readEye(uint64_t generation, int64_t xrTime, XrEyeSample* out) {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  const Impl& x = impl();
  if (generation != generation_ || !eyeTrackerReady() || x.getPoses == nullptr || xrTime <= 0) {
    return false;
  }
  const XrEyeTrackerML eyeTracker = eyeImpl().eyeTracker;
  *out = XrEyeSample{};
  // The poses, eyes and pupils of one tracker sample share its XrTime: convert each distinct time
  // once per read. Only exact, successful conversions are reused; nothing outlives this call.
  struct Converted {
    int64_t xrTime;
    int64_t monoNs;
  };
  Converted converted[4];
  int convertedCount = 0;
  const auto toMonotonic = [&](int64_t t) REQUIRES_SHARED(handles_) {
    for (int i = 0; i < convertedCount; ++i) {
      if (converted[i].xrTime == t) return converted[i].monoNs;
    }
    const int64_t monoNs = toMonotonicNs(t);
    if (t > 0 && monoNs != 0 && convertedCount < 4) converted[convertedCount++] = {t, monoNs};
    return monoNs;
  };

  XrEyeTrackerPosesML poses;
  out->posesResult =
      x.poses(eyeTracker, x.viewSpace, xrTime,
              XR_EYE_TRACKER_POSE_GAZE_BIT_ML | XR_EYE_TRACKER_POSE_LEFT_BIT_ML |
                  XR_EYE_TRACKER_POSE_RIGHT_BIT_ML | XR_EYE_TRACKER_POSE_FIXATION_BIT_ML,
              &poses);
  if (XR_SUCCEEDED(out->posesResult)) {
    XrPoseSample* targets[4] = {&out->gaze, &out->left, &out->right, &out->fixation};
    for (int i = 0; i < 4; ++i) {
      const XrEyeTrackerPoseML& p = poses.pose[i];
      targets[i]->valid = p.valid == XR_TRUE;
      targets[i]->position = toVec(p.pose.position);
      targets[i]->orientation = toQuat(p.pose.orientation);
      targets[i]->xrTime = p.time;
      targets[i]->tNs = toMonotonic(p.time);
      targets[i]->confidence = static_cast<uint8_t>(p.confidence);
    }
    if (x.worldSpace != XR_NULL_HANDLE) {
      XrEyeTrackerPosesML inWorld;
      out->spaceEpoch = spaceEpoch_;
      if (XR_SUCCEEDED(x.poses(eyeTracker, x.worldSpace, xrTime, XR_EYE_TRACKER_POSE_GAZE_BIT_ML,
                               &inWorld)) &&
          inWorld.pose[0].valid == XR_TRUE &&
          // The next sample can have arrived between the two calls.
          std::llabs(inWorld.pose[0].time - poses.pose[0].time) < kSameSampleNs &&
          out->spaceEpoch == spaceEpoch_) {  // nor did `world` change meanwhile
        out->worldValid = true;
        out->worldOrigin = toVec(inWorld.pose[0].pose.position);
        out->worldDirection = forward(toQuat(inWorld.pose[0].pose.orientation));
      }
    }
  }

  if (x.getGeometricData != nullptr) {
    XrEyeTrackerGeometricDataGetInfoML ginfo{XR_TYPE_EYE_TRACKER_GEOMETRIC_DATA_GET_INFO_ML};
    XrEyeTrackerGeometricDataML geo[2] = {{XR_TYPE_EYE_TRACKER_GEOMETRIC_DATA_ML},
                                          {XR_TYPE_EYE_TRACKER_GEOMETRIC_DATA_ML}};
    uint32_t count = 0;
    out->geometricResult = x.getGeometricData(eyeTracker, &ginfo, 2, &count, geo);
    if (XR_SUCCEEDED(out->geometricResult)) {
      for (uint32_t i = 0; i < count && i < 2; ++i) {
        const int eye = geo[i].eye == XR_EYE_RIGHT_ML ? 1 : 0;
        out->geometricValid[eye] = geo[i].valid == XR_TRUE;
        out->geometricTNs[eye] = toMonotonic(geo[i].time);
        out->openness[eye] = geo[i].eyeOpenness;
        out->eyeInSkull[eye][0] = geo[i].eyeInSkullPosition.x;
        out->eyeInSkull[eye][1] = geo[i].eyeInSkullPosition.y;
      }
    }
  }
  if (x.getPupilData != nullptr) {
    XrEyeTrackerPupilDataGetInfoML pinfo{XR_TYPE_EYE_TRACKER_PUPIL_DATA_GET_INFO_ML};
    XrEyeTrackerPupilDataML pupil[2] = {{XR_TYPE_EYE_TRACKER_PUPIL_DATA_ML},
                                        {XR_TYPE_EYE_TRACKER_PUPIL_DATA_ML}};
    uint32_t count = 0;
    out->pupilResult = x.getPupilData(eyeTracker, &pinfo, 2, &count, pupil);
    if (XR_SUCCEEDED(out->pupilResult)) {
      for (uint32_t i = 0; i < count && i < 2; ++i) {
        const int eye = pupil[i].eye == XR_EYE_RIGHT_ML ? 1 : 0;
        out->pupilValid[eye] = pupil[i].valid == XR_TRUE;
        out->pupilTNs[eye] = toMonotonic(pupil[i].time);
        out->pupilDiameter[eye] = pupil[i].pupilDiameter;
      }
    }
  }
  return true;
}

bool XrReader::readGazeBehavior(uint64_t generation, XrGazeBehaviorSample* out,
                                int64_t afterXrTime) {
  SharedLock lock(handles_);
  std::lock_guard<std::mutex> eyeLock(eyeMutex_);
  const Impl& x = impl();
  if (generation != generation_ || !eyeTrackerReady() || x.getGazeBehavior == nullptr) {
    return false;
  }
  XrEyeTrackerGazeBehaviorGetInfoML info{XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_GET_INFO_ML};
  XrEyeTrackerGazeBehaviorMetaDataML meta{XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_META_DATA_ML};
  XrEyeTrackerGazeBehaviorML data{XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_ML};
  data.next = &meta;
  *out = XrGazeBehaviorSample{};
  out->result = x.getGazeBehavior(eyeImpl().eyeTracker, &info, &data);
  if (XR_FAILED(out->result)) {
    return true;
  }
  out->xrTime = data.time;
  if (afterXrTime > 0 && data.time - afterXrTime < kSameSampleNs) {
    // The runtime repeats the last behaviour across 2 ms polls; skip both OpenXR conversions.
    return true;
  }
  out->valid = data.valid == XR_TRUE;
  out->tNs = toMonotonicNs(data.time);
  out->type = static_cast<uint32_t>(data.gazeBehaviourType);
  out->onsetTNs = toMonotonicNs(data.onsetTime);
  out->durationNs = data.duration;
  out->metaValid = meta.valid == XR_TRUE;
  out->amplitude = meta.amplitude;
  out->direction = meta.angle;
  out->velocity = meta.velocity;
  return true;
}

bool XrReader::readHead(uint64_t generation, int64_t xrTime, XrHeadSample* out) {
  SharedLock lock(handles_);
  return generation == generation_ && readHeadLocked(xrTime, out);
}

bool XrReader::readHeadLocked(int64_t xrTime, XrHeadSample* out) {
  const Impl& x = impl();
  if (x.session == XR_NULL_HANDLE || x.viewSpace == XR_NULL_HANDLE ||
      x.worldSpace == XR_NULL_HANDLE || x.locateSpace == nullptr || xrTime <= 0) {
    return false;
  }
  XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  location.next = &velocity;
  *out = XrHeadSample{};
  out->xrTime = xrTime;
  out->result = x.locateSpace(x.viewSpace, x.worldSpace, xrTime, &location);
  if (XR_SUCCEEDED(out->result)) {
    out->locationFlags = location.locationFlags;
    out->velocityFlags = velocity.velocityFlags;
    out->position = toVec(location.pose.position);
    out->orientation = toQuat(location.pose.orientation);
    out->linearVelocity = toVec(velocity.linearVelocity);
    out->angularVelocity = toVec(velocity.angularVelocity);
  }
  return true;
}

Pose XrReader::headPoseAt(int64_t tNs) {
  Pose pose;
  headPoseAt(tNs, spaceEpoch(), &pose);
  return pose;
}

XrReader::HeadLookup XrReader::headPoseAt(int64_t tNs, uint64_t spaceEpoch, Pose* out) {
  constexpr XrSpaceLocationFlags kTracked =
      XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
      XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
  *out = Pose::unknown();
  SharedLock lock(handles_);
  if (spaceEpoch != spaceEpoch_) {
    return HeadLookup::kSpaceChanged;
  }
  XrHeadSample sample;
  if (!readHeadLocked(toXrTime(tNs), &sample) || (sample.locationFlags & kTracked) != kTracked) {
    return HeadLookup::kUntracked;
  }
  // A change of `world` comes from the app's thread, without handles_.
  if (spaceEpoch != spaceEpoch_) {
    return HeadLookup::kSpaceChanged;
  }
  *out = {sample.position, sample.orientation};
  return HeadLookup::kTracked;
}

}  // namespace ml2rec
