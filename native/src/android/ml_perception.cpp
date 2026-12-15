// Magic Leap C API calls the core needs, loaded at run time so the library has no link-time
// dependency on the ML SDK: MLTime conversion, and the poses of the RGB camera and the head at a frame's time.
#include <dlfcn.h>
#include <time.h>

#include <atomic>
#include <cstdint>
#include <mutex>

#include "clock.h"
#include "logging.h"
#include "ml_time.h"
#include "thread_annotations.h"
#include "video_platform.h"
#include "xr_reader.h"

namespace ml2rec {
namespace {

// Mirrors of the ML C SDK types we use (ml_types.h, ml_coordinate_frame_uid.h, ml_head_tracking.h).
using MLResult = int32_t;
using MLHandle = uint64_t;
struct MLQuaternionf {
  float x, y, z, w;
};
struct MLVec3f {
  float x, y, z;
};
struct MLTransform {
  MLQuaternionf rotation;
  MLVec3f position;
};
struct MLCoordinateFrameUID {
  uint64_t data[2];
};
struct MLHeadTrackingStaticData {
  MLCoordinateFrameUID coord_frame_head;
};
struct MLSnapshot;

class MlPerception {
 public:
  static MlPerception& get();

  // Loads the library symbols once without starting trackers, so MLTime callbacks never dlopen.
  void preload();
  // Loads the library and starts the trackers, so the first frame's callback does not have to.
  void prepare();
  // MLTime -> CLOCK_MONOTONIC ns, or 0 when the conversion is unavailable. Does not wait.
  int64_t mlTimeToMonotonicNs(int64_t mlTime);
  // The RGB camera pose at mlTime in ML's world frame. False if unavailable.
  bool rgbCameraPose(int64_t mlTime, Vec3f* position, Quatf* orientation);
  // The head's pose at mlTime in ML's world frame.
  Pose headPose(int64_t mlTime);

 private:
  MlPerception() = default;
  void load();  // once
  bool startTrackers() REQUIRES(mutex_);

  std::mutex mutex_;
  std::once_flag loaded_;
  void* lib_ = nullptr;
  void* convertTime_ = nullptr;
  void* headCreate_ = nullptr;
  void* cvCreate_ = nullptr;
  void* framePose_ = nullptr;
  void* headStaticData_ = nullptr;
  void* getSnapshot_ = nullptr;
  void* releaseSnapshot_ = nullptr;
  void* getTransform_ = nullptr;
  MLCoordinateFrameUID headFrame_{};
  std::atomic<bool> headFrameKnown_{false};
  uint64_t head_ GUARDED_BY(mutex_) = 0;
  uint64_t cv_ GUARDED_BY(mutex_) = 0;
  int64_t nextTrackerAttemptNs_ GUARDED_BY(mutex_) = 0;
};

constexpr int32_t kMLCVCameraID_ColorCamera = 0;

using ConvertFn = MLResult (*)(int64_t, timespec*);
using CreateFn = MLResult (*)(MLHandle*);
using FramePoseFn = MLResult (*)(MLHandle, MLHandle, int32_t, int64_t, MLTransform*);
using StaticDataFn = MLResult (*)(MLHandle, MLHeadTrackingStaticData*);
using SnapshotFn = MLResult (*)(int64_t, MLSnapshot**);
using ReleaseFn = MLResult (*)(MLSnapshot*);
using TransformFn = MLResult (*)(const MLSnapshot*, const MLCoordinateFrameUID*, MLTransform*);

}  // namespace

MlPerception& MlPerception::get() {
  static MlPerception instance;
  return instance;
}

void MlPerception::load() {
  std::call_once(loaded_, [this] {
    lib_ = dlopen("libperception.magicleap.so", RTLD_NOW | RTLD_LOCAL);
    if (lib_ == nullptr) {
      LOGW("libperception.magicleap.so: %s", dlerror());
      return;
    }
    convertTime_ = dlsym(lib_, "MLTimeConvertMLTimeToSystemTime");
    headCreate_ = dlsym(lib_, "MLHeadTrackingCreate");
    cvCreate_ = dlsym(lib_, "MLCVCameraTrackingCreate");
    framePose_ = dlsym(lib_, "MLCVCameraGetFramePose");
    headStaticData_ = dlsym(lib_, "MLHeadTrackingGetStaticData");
    getSnapshot_ = dlsym(lib_, "MLPerceptionGetPredictedSnapshot");
    releaseSnapshot_ = dlsym(lib_, "MLPerceptionReleaseSnapshot");
    getTransform_ = dlsym(lib_, "MLSnapshotGetTransform");
  });
}

void MlPerception::preload() { load(); }

int64_t MlPerception::mlTimeToMonotonicNs(int64_t mlTime) {
  load();
  if (convertTime_ == nullptr || mlTime <= 0) {
    return 0;
  }
  timespec ts{};
  if (reinterpret_cast<ConvertFn>(convertTime_)(mlTime, &ts) != 0) {
    return 0;
  }
  return timespecToNs(ts);
}

void MlPerception::prepare() {
  std::lock_guard<std::mutex> lock(mutex_);
  load();
  startTrackers();
}

bool MlPerception::startTrackers() {
  if (framePose_ == nullptr || headCreate_ == nullptr || cvCreate_ == nullptr) {
    return false;
  }
  // Trackers can fail to start until permissions are granted, and the head's static data right after
  // its tracker starts; retry once a second.
  const bool headFrameMissing =
      !headFrameKnown_.load(std::memory_order_relaxed) && headStaticData_ != nullptr;
  if ((head_ == 0 || cv_ == 0 || headFrameMissing) && monotonicNs() >= nextTrackerAttemptNs_) {
    nextTrackerAttemptNs_ = monotonicNs() + 1000000000LL;
    if (head_ == 0) {
      if (reinterpret_cast<CreateFn>(headCreate_)(&head_) != 0) head_ = 0;
    }
    MLHeadTrackingStaticData data{};
    if (head_ != 0 && headFrameMissing &&
        reinterpret_cast<StaticDataFn>(headStaticData_)(head_, &data) == 0) {
      headFrame_ = data.coord_frame_head;
      headFrameKnown_.store(true, std::memory_order_release);
    }
    if (cv_ == 0) {
      if (reinterpret_cast<CreateFn>(cvCreate_)(&cv_) != 0) cv_ = 0;
    }
  }
  return head_ != 0 && cv_ != 0;
}

bool MlPerception::rgbCameraPose(int64_t mlTime, Vec3f* position, Quatf* orientation) {
  std::lock_guard<std::mutex> lock(mutex_);
  load();
  if (!startTrackers()) {
    return false;
  }
  MLTransform t{};
  if (reinterpret_cast<FramePoseFn>(framePose_)(cv_, head_, kMLCVCameraID_ColorCamera, mlTime,
                                                &t) != 0) {
    return false;
  }
  *position = {t.position.x, t.position.y, t.position.z};
  *orientation = {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w};
  return true;
}

Pose MlPerception::headPose(int64_t mlTime) {
  // headFrameKnown_ is released once, after load() set the symbols and startTrackers() headFrame_,
  // and never cleared: seeing it with acquire makes both visible, so the steady state takes no
  // lock. rgbCameraPose keeps mutex_, which serializes MLCVCameraGetFramePose on the same handles.
  if (!headFrameKnown_.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    startTrackers();
    if (!headFrameKnown_.load(std::memory_order_relaxed)) return Pose::unknown();
  }
  if (getSnapshot_ == nullptr || releaseSnapshot_ == nullptr || getTransform_ == nullptr) {
    return Pose::unknown();
  }
  MLSnapshot* snapshot = nullptr;
  if (reinterpret_cast<SnapshotFn>(getSnapshot_)(mlTime, &snapshot) != 0 || snapshot == nullptr) {
    return Pose::unknown();
  }
  MLTransform t{};
  const MLResult result = reinterpret_cast<TransformFn>(getTransform_)(snapshot, &headFrame_, &t);
  reinterpret_cast<ReleaseFn>(releaseSnapshot_)(snapshot);
  if (result != 0) {
    return Pose::unknown();
  }
  return {{t.position.x, t.position.y, t.position.z},
          {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}};
}

void preloadMlPerception() { MlPerception::get().preload(); }
void prepareMlPerception() { MlPerception::get().prepare(); }
int64_t mlTimeToMonotonicNs(int64_t mlTime) {
  return MlPerception::get().mlTimeToMonotonicNs(mlTime);
}
bool rgbCameraPose(int64_t mlTime, Vec3f* position, Quatf* orientation) {
  return MlPerception::get().rgbCameraPose(mlTime, position, orientation);
}
Pose mlHeadPose(int64_t mlTime) { return MlPerception::get().headPose(mlTime); }

}  // namespace ml2rec
