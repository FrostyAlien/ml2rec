// The C ABI. Every entry point catches everything: no exception crosses into C#.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <utility>

#include "camera_hub.h"
#include "clock.h"
#include "device_status.h"
#include "ml2rec/ml2rec.h"
#include "session.h"
#include "xr_reader.h"

struct ml2rec_session {
  ml2rec::Session impl;
#ifndef NDEBUG
  std::atomic<int> calls{0};
#endif
};

struct ml2rec_live_camera {
  std::shared_ptr<ml2rec::CameraHub> hub;
#ifndef NDEBUG
  std::atomic<int> calls{0};
#endif
};

namespace {

using CameraState = ml2rec::CameraHub::State;
static_assert(ML2REC_LIVE_CAMERA_IDLE == static_cast<uint32_t>(CameraState::kIdle));
static_assert(ML2REC_LIVE_CAMERA_STARTING == static_cast<uint32_t>(CameraState::kStarting));
static_assert(ML2REC_LIVE_CAMERA_RUNNING == static_cast<uint32_t>(CameraState::kRunning));
static_assert(ML2REC_LIVE_CAMERA_PAUSED == static_cast<uint32_t>(CameraState::kPaused));
static_assert(ML2REC_LIVE_CAMERA_FAILED == static_cast<uint32_t>(CameraState::kFailed));
static_assert(ML2REC_LIVE_CAMERA_STOPPED == static_cast<uint32_t>(CameraState::kStopped));

// Fixed: storing an error must not throw, even when memory has run out.
thread_local char gLastError[256];

void setLastError(const char* what, const char* detail) {
  std::snprintf(gLastError, sizeof(gLastError), "%s: %s", what, detail);
}

// Debug builds detect callers racing destruction of a handle.
template <typename Handle>
class CallOn {
 public:
#ifndef NDEBUG
  explicit CallOn(Handle* handle) : handle_(handle) { ++handle_->calls; }
  ~CallOn() { --handle_->calls; }

 private:
  Handle* handle_;
#else
  explicit CallOn(Handle*) {}
#endif
};

template <typename F>
int32_t guarded(const char* what, F&& f) {
  try {
    return f();
  } catch (const std::invalid_argument& e) {
    setLastError(what, e.what());
    return ML2REC_ERR_INVALID_ARG;
  } catch (const ml2rec::AlreadyRecording& e) {
    setLastError(what, e.what());
    return ML2REC_ERR_STATE;
  } catch (const ml2rec::InvalidStateError& e) {
    setLastError(what, e.what());
    return ML2REC_ERR_STATE;
  } catch (const ml2rec::IoError& e) {
    setLastError(what, e.what());
    return ML2REC_ERR_IO;
  } catch (const std::exception& e) {
    setLastError(what, e.what());
  } catch (...) {
    setLastError(what, "unknown exception");
  }
  return ML2REC_ERR_INTERNAL;
}

template <typename Handle, typename F>
int32_t guarded(const char* what, Handle* handle, F&& f) {
  const CallOn call(handle);
  return guarded(what, std::forward<F>(f));
}

int32_t invalidCameraArg(const char* what) {
  setLastError(what, "invalid camera argument or lease");
  return ML2REC_ERR_INVALID_ARG;
}

template <typename F>
int32_t callCamera(const char* what, ml2rec_live_camera* cam, F&& f) {
  if (!cam) return invalidCameraArg(what);
  return guarded(what, cam, [&] {
    const int32_t status = f(*cam->hub);
    if (status == ML2REC_ERR_INVALID_ARG) return invalidCameraArg(what);
    if (status == ML2REC_ERR_STATE) setLastError(what, "camera or frame unavailable");
    return status;
  });
}

}  // namespace

extern "C" {

ML2REC_API uint32_t ml2rec_abi_version(void) { return ML2REC_ABI_VERSION; }
// The project version in native/CMakeLists.txt.
ML2REC_API const char* ml2rec_version_string(void) { return ML2REC_VERSION; }
ML2REC_API const char* ml2rec_last_error(void) { return gLastError; }

ML2REC_API uint32_t ml2rec_struct_size(uint32_t id) {
  switch (id) {
    case ML2REC_STRUCT_IMAGE_FRAME:
      return sizeof(ml2rec_image_frame);
    case ML2REC_STRUCT_ENCODED_FRAME:
      return sizeof(ml2rec_encoded_frame);
    case ML2REC_STRUCT_FRAME_INPUT:
      return sizeof(ml2rec_frame_input);
    case ML2REC_STRUCT_STREAM_STATS:
      return sizeof(ml2rec_stream_stats);
    case ML2REC_STRUCT_XR_HANDLES:
      return sizeof(ml2rec_xr_handles);
    case ML2REC_STRUCT_HEALTH:
      return sizeof(ml2rec_health);
    case ML2REC_STRUCT_GAZE_SAMPLE:
      return sizeof(ml2rec_gaze_sample);
    case ML2REC_STRUCT_LIVE_FRAME:
      return sizeof(ml2rec_live_frame);
    case ML2REC_STRUCT_LIVE_FRAME_STATS:
      return sizeof(ml2rec_live_frame_stats);
    case ML2REC_STRUCT_DEVICE_STATUS:
      return sizeof(ml2rec_device_status);
    case ML2REC_STRUCT_LIVE_CAMERA_CONFIG:
      return sizeof(ml2rec_live_camera_config);
    default:
      return 0;
  }
}

ML2REC_API int64_t ml2rec_clock_monotonic_ns(void) { return ml2rec::monotonicNs(); }
ML2REC_API int64_t ml2rec_clock_boottime_ns(void) { return ml2rec::boottimeNs(); }
ML2REC_API int64_t ml2rec_clock_realtime_ns(void) { return ml2rec::realtimeNs(); }

ML2REC_API void* ml2rec_xr_hook_get_instance_proc_addr(void* runtime) {
  try {
    return ml2rec::XrReader::get().hookGetInstanceProcAddr(runtime);
  } catch (...) {
    return runtime;
  }
}

ML2REC_API int32_t ml2rec_xr_set_handles(const ml2rec_xr_handles* h) {
  if (h == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("xr_set_handles", [&] {
    return ml2rec::XrReader::get().setHandles(h->instance, h->session, h->app_space);
  });
}

ML2REC_API int32_t ml2rec_xr_world_from_app(float* outTxyzM, float* outQxyzw) {
  if (outTxyzM == nullptr || outQxyzw == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("xr_world_from_app", [&] {
    ml2rec::XrAppLink link;
    if (!ml2rec::XrReader::get().appInWorld(&link)) return ML2REC_ERR_STATE;
    const ml2rec::Pose& p = link.worldFromApp;
    const float t[3] = {p.position.x, p.position.y, p.position.z};
    const float q[4] = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
    std::copy(t, t + 3, outTxyzM);
    std::copy(q, q + 4, outQxyzw);
    return ML2REC_OK;
  });
}

ML2REC_API int32_t ml2rec_xr_predicted_display_time(int64_t* outXr, int64_t* outTNs) {
  return guarded("xr_predicted_display_time", [&] {
    int64_t xrTime = 0, tNs = 0;
    ml2rec::XrReader::get().predictedDisplayTime(&xrTime, &tNs);
    if (outXr) *outXr = xrTime;
    if (outTNs) *outTNs = tNs;
    return ML2REC_OK;
  });
}

ML2REC_API int32_t ml2rec_android_set_context(void* javaVm, void* context) {
  return guarded("android_set_context", [&] {
    ml2rec::setAndroidContext(javaVm, context);
    return ML2REC_OK;
  });
}

ML2REC_API int32_t ml2rec_session_create(ml2rec_session** out) {
  if (out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_create", [&] {
    *out = new ml2rec_session();
    return ML2REC_OK;
  });
}

ML2REC_API void ml2rec_session_destroy(ml2rec_session* s) {
#ifndef NDEBUG
  if (s != nullptr && s->calls != 0) {
    std::fprintf(stderr, "ml2rec_session_destroy: another call on the session is running\n");
    std::abort();
  }
#endif
  try {
    delete s;
  } catch (...) {
  }
}

ML2REC_API int32_t ml2rec_session_set_tag(ml2rec_session* s, const char* key, const char* value) {
  if (s == nullptr || key == nullptr || value == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_set_tag", s, [&] { return s->impl.setTag(key, value); });
}

ML2REC_API int32_t ml2rec_session_configure(ml2rec_session* s, const char* json) {
  if (s == nullptr || json == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_configure", s, [&] { return s->impl.configure(json); });
}

ML2REC_API int32_t ml2rec_session_start(ml2rec_session* s, const char* path) {
  if (s == nullptr || path == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_start", s, [&] {
    s->impl.requireConsent();
    return s->impl.start(path);
  });
}

ML2REC_API int32_t ml2rec_session_stop(ml2rec_session* s) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_stop", s, [&] { return s->impl.stop(); });
}

ML2REC_API int32_t ml2rec_session_stop_after_sleep(ml2rec_session* s) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_stop_after_sleep", s, [&] { return s->impl.stopAfterSleep(); });
}

ML2REC_API int32_t ml2rec_session_wait_closed(ml2rec_session* s) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_wait_closed", s, [&] { return s->impl.waitClosed(); });
}

ML2REC_API int32_t ml2rec_session_discard(ml2rec_session* s) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_discard", s, [&] { return s->impl.discard(); });
}

ML2REC_API int32_t ml2rec_session_write_frame(ml2rec_session* s, const ml2rec_frame_input* in) {
  if (s == nullptr || in == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_write_frame", s, [&] { return s->impl.writeFrame(*in); });
}

ML2REC_API int32_t ml2rec_session_mark(ml2rec_session* s, const char* name, const char* payload,
                                       int64_t tNs) {
  if (s == nullptr || name == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_mark", s, [&] { return s->impl.mark(name, payload, tNs); });
}

ML2REC_API int32_t ml2rec_session_begin_span(ml2rec_session* s, const char* name, const char* payload,
                                             int64_t tNs, int64_t* outId) {
  if (s == nullptr || name == nullptr || outId == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_begin_span", s, [&] { return s->impl.beginSpan(name, payload, tNs, outId); });
}

ML2REC_API int32_t ml2rec_session_end_span(ml2rec_session* s, int64_t id, const char* payload,
                                           int64_t tNs) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_end_span", s, [&] { return s->impl.endSpan(id, payload, tNs); });
}

ML2REC_API int32_t ml2rec_session_note_state(ml2rec_session* s, const char* name, const char* payload) {
  if (s == nullptr || name == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_note_state", s, [&] { return s->impl.noteState(name, payload); });
}

ML2REC_API int32_t ml2rec_session_pause(ml2rec_session* s) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_pause", s, [&] { return s->impl.pause(); });
}

ML2REC_API int32_t ml2rec_session_resume(ml2rec_session* s, int64_t* out_asleep_ns) {
  if (s == nullptr || out_asleep_ns == nullptr) return ML2REC_ERR_INVALID_ARG;
  *out_asleep_ns = 0;
  return guarded("session_resume", s, [&] { return s->impl.resume(out_asleep_ns); });
}

ML2REC_API int32_t ml2rec_video_submit_frame(ml2rec_session* s, int32_t stream,
                                             const ml2rec_image_frame* f) {
  if (s == nullptr || f == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("video_submit_frame", s, [&] { return s->impl.submitFrame(stream, *f); });
}

ML2REC_API int32_t ml2rec_video_write_encoded(ml2rec_session* s, int32_t stream,
                                              const ml2rec_encoded_frame* f) {
  if (s == nullptr || f == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("video_write_encoded", s, [&] { return s->impl.writeEncoded(stream, *f); });
}

ML2REC_API int32_t ml2rec_session_stream_count(ml2rec_session* s) {
  if (s == nullptr) return 0;
  const CallOn call(s);
  return s->impl.streamCount();
}

ML2REC_API int32_t ml2rec_session_stream_label(ml2rec_session* s, int32_t stream, char* out,
                                               uint32_t capacity) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_stream_label", s,
                 [&] { return s->impl.streamLabel(stream, out, capacity); });
}

ML2REC_API int32_t ml2rec_session_get_stats(ml2rec_session* s, int32_t stream,
                                            ml2rec_stream_stats* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_get_stats", s, [&] { return s->impl.stats(stream, out); });
}

ML2REC_API int32_t ml2rec_session_get_health(ml2rec_session* s, ml2rec_health* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_get_health", s, [&] { return s->impl.health(out); });
}

ML2REC_API int32_t ml2rec_session_get_device_status(ml2rec_session* s, ml2rec_device_status* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_get_device_status", s, [&] { return s->impl.deviceStatus(out); });
}

ML2REC_API int32_t ml2rec_session_latest_gaze(ml2rec_session* s, ml2rec_gaze_sample* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_latest_gaze", s, [&] { return s->impl.latestGaze(out); });
}

ML2REC_API int32_t ml2rec_session_gaze_at(ml2rec_session* s, int64_t tNs, ml2rec_gaze_sample* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_gaze_at", s, [&] { return s->impl.gazeAt(tNs, out); });
}

ML2REC_API int32_t ml2rec_session_acquire_live_frame(ml2rec_session* s, ml2rec_live_frame* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_acquire_live_frame", s, [&] { return s->impl.acquireLiveFrame(out); });
}

ML2REC_API int32_t ml2rec_session_release_live_frame(ml2rec_session* s, uint64_t lease) {
  if (s == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_release_live_frame", s, [&] { return s->impl.releaseLiveFrame(lease); });
}

ML2REC_API int32_t ml2rec_session_live_frame_stats(ml2rec_session* s, ml2rec_live_frame_stats* out) {
  if (s == nullptr || out == nullptr) return ML2REC_ERR_INVALID_ARG;
  return guarded("session_live_frame_stats", s, [&] { return s->impl.liveFrameStats(out); });
}

ML2REC_API int32_t ml2rec_live_camera_create(const ml2rec_live_camera_config* config,
                                             ml2rec_live_camera** out) {
  if (!out) return invalidCameraArg("live_camera_create");
  *out = nullptr;
  if (!config) return invalidCameraArg("live_camera_create");
  return guarded("live_camera_create", [&] {
    ml2rec::VideoConfig cfg;
    cfg.width = config->width;
    cfg.height = config->height;
    cfg.fps = config->fps;
    cfg.liveWidth = config->live_width;
    cfg.liveHeight = config->live_height;
    cfg.liveFrameIntervalFrames = config->interval_frames;
    *out = new ml2rec_live_camera{std::make_shared<ml2rec::CameraHub>(cfg)};
    return ML2REC_OK;
  });
}

ML2REC_API int32_t ml2rec_live_camera_start(ml2rec_live_camera* cam) {
  return callCamera("live_camera_start", cam, [](auto& hub) { return hub.start(); });
}

ML2REC_API int32_t ml2rec_live_camera_stop(ml2rec_live_camera* cam) {
  return callCamera("live_camera_stop", cam, [](auto& hub) { return hub.stop(); });
}

ML2REC_API int32_t ml2rec_live_camera_pause(ml2rec_live_camera* cam) {
  return callCamera("live_camera_pause", cam, [](auto& hub) { return hub.pause(); });
}

ML2REC_API int32_t ml2rec_live_camera_resume(ml2rec_live_camera* cam, int64_t* outAsleepNs) {
  return callCamera("live_camera_resume", cam, [&](auto& hub) { return hub.resume(outAsleepNs); });
}

ML2REC_API int32_t ml2rec_live_camera_acquire_frame(ml2rec_live_camera* cam,
                                                    ml2rec_live_frame* out) {
  if (!cam || !out) return invalidCameraArg("live_camera_acquire_frame");
  return guarded("live_camera_acquire_frame", cam, [&] { return cam->hub->acquireFrame(out); });
}

ML2REC_API int32_t ml2rec_live_camera_release_frame(ml2rec_live_camera* cam, uint64_t lease) {
  return callCamera("live_camera_release_frame", cam,
                    [&](auto& hub) { return hub.releaseFrame(lease); });
}

ML2REC_API int32_t ml2rec_live_camera_stats(ml2rec_live_camera* cam, ml2rec_live_frame_stats* out) {
  return callCamera("live_camera_stats", cam, [&](auto& hub) { return hub.stats(out); });
}

ML2REC_API int32_t ml2rec_live_camera_get_state(ml2rec_live_camera* cam, uint32_t* outState,
                                                uint32_t* outRecordingAttached) {
  return callCamera("live_camera_get_state", cam, [&](auto& hub) {
    return hub.getState(outState, outRecordingAttached);
  });
}

ML2REC_API void ml2rec_live_camera_destroy(ml2rec_live_camera* cam) {
  if (!cam) return;
#ifndef NDEBUG
  if (cam->calls != 0) {
    std::fprintf(stderr, "ml2rec_live_camera_destroy: another call on the camera is running\n");
    std::abort();
  }
#endif
  // An attached pipeline can retain the hub until drain. Stop on the owner's thread.
  guarded("live_camera_destroy", [&] { return cam->hub->stop(); });
  delete cam;
}

}  // extern "C"
