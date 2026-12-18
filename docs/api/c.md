# C ABI

`native/include/ml2rec/ml2rec.h` is the interface of `libml2rec.so`, the native core. The Unity
package calls it through `Ml2Rec.Native.NativeMethods`; most apps never use it directly. The header
is the reference: every function and struct field has its comment there. This page says how it fits
together.

## Conventions

- Every function returns `ML2REC_OK` (0) or a negative `ml2rec_status`, and never lets a C++
  exception escape. `ml2rec_last_error()` holds the most recent error message on the calling thread.
  An empty live camera poll leaves that message unchanged.
- `ML2REC_ERR_FULL` means there was no room: what was offered is dropped and counted in its stream's
  stats.
- `ML2REC_ERR_NO_SPACE`, from `ml2rec_session_write_frame`, means free storage fell under 128 MiB:
  capture has stopped, and the caller stops the session. The file's end reason says so.
- `ML2REC_ERR_CLOSING`, from a stop, means the file did not close within 10 s, as on a stalled disk:
  the close goes on in the background, and `ml2rec_session_wait_closed` waits for its result.
- Times are `int64_t` nanoseconds on CLOCK_MONOTONIC unless a name says otherwise.
- Poses, positions and directions are in OpenXR's axes: x right, y up, z backwards.
- Structs are plain data, mirrored field by field in C#. `ml2rec_abi_version()` (now 16) and
  `ml2rec_struct_size(id)` let a mirror check its layout at start-up.
- The library exports only `ml2rec_*` functions.

## Lifecycle of a session

Lifecycle calls on a session must not overlap, and queries and events may run on any thread as documented.

```c
ml2rec_session* s;
ml2rec_session_create(&s);
ml2rec_session_set_tag(s, "consent", "obtained");          /* or "not_required": needed */
ml2rec_session_set_tag(s, "protocol_id", "p01");          /* needed; any other tags too */
ml2rec_session_configure(s, resolved_config_json);         /* once */
ml2rec_session_start(s, "/path/recording.vrs");
/* once per app frame, on the main thread: */
ml2rec_session_write_frame(s, &frame_input);
/* ... */
ml2rec_session_stop(s);                                    /* or ml2rec_session_discard(s) */
ml2rec_session_destroy(s);
```

- A start needs the tags `consent` (`obtained` or `not_required`) and `protocol_id`: without them it
  is `ERR_INVALID_ARG`. The library never assumes consent.
- A session records one file. One recording runs at a time: a second start gives `ERR_STATE` until
  the first one's file is closed, when its stop has returned, or after `ERR_CLOSING`, when its close
  has ended.
- `ml2rec_session_configure` takes the resolved configuration as JSON
  ([configuration reference](../configuration.md)). A mistake is `ERR_INVALID_ARG`, with the path of
  the key in the error message.
- `ml2rec_session_start` returns `ERR_UNSUPPORTED` if the device lacks what a stream needs; the
  session keeps running. Cameras open in the background, so a camera that fails shows as
  `ML2REC_STREAM_FAILED` in its stats, not in the return value.
- `ml2rec_session_stop` takes most of a second with cameras, and waits at most 2 s for them. It may
  run on any thread. It waits at most 10 s for the file to close, returning `ERR_CLOSING` if still
  closing (`ml2rec_session_wait_closed` waits for the close's result), or `ERR_IO` if a write or a
  sync of the file failed.
- `ml2rec_session_discard` deletes every part of the file, also after a stop.
- `ml2rec_session_destroy` stops first if needed. No other call on the session may run during it or
  after it.

## Functions

| Group | Functions | Notes |
|---|---|---|
| Library | `ml2rec_abi_version`, `ml2rec_version_string`, `ml2rec_last_error`, `ml2rec_struct_size` | |
| Clocks | `ml2rec_clock_monotonic_ns`, `ml2rec_clock_boottime_ns`, `ml2rec_clock_realtime_ns` | Now on each clock. |
| OpenXR | `ml2rec_xr_hook_get_instance_proc_addr`, `ml2rec_xr_set_handles`, `ml2rec_xr_predicted_display_time`, `ml2rec_xr_world_from_app` | The C# OpenXR feature hands the runtime over, so the core reads the eye tracker and head pose itself. `ml2rec_xr_world_from_app` gives `T_world_app`, the app's space in `world`. |
| Android | `ml2rec_android_set_context` | The Java VM and a Context, for the device status. Once. |
| Session | `ml2rec_session_create`, `_destroy`, `_set_tag`, `_configure`, `_start`, `_stop`, `_stop_after_sleep`, `_wait_closed`, `_discard` | As above. `_stop_after_sleep` does not wait for the cameras and marks the file as ended by a sleep. `_start` refuses with `ERR_IO`, making no file, when less than 256 MiB of storage is free. A stop waits at most 10 s for the file to close; `ERR_CLOSING` then, and `_wait_closed` gives the close's result. `_destroy` waits for a file still closing. |
| Per frame | `ml2rec_session_write_frame` | One call per app frame, on the main thread, with `ml2rec_frame_input`. `ERR_IO` once a write to the file has failed; `ERR_NO_SPACE` once free storage fell under 128 MiB (read every 5 s): stop the session then. |
| Events | `ml2rec_session_mark`, `_begin_span`, `_end_span`, `_note_state` | Any thread. A name of at most 256 bytes, a JSON payload of at most 65536 bytes, a time within a second of now and not before the start (0 for now). `ERR_FULL` when 64 MiB of events wait for the storage, or a span begins while 4096 are open. |
| Pauses | `ml2rec_session_pause`, `_resume` | From the app's pause and resume. `_resume` gives how long the device slept, 0 without a sleep. |
| Video input (host tests and custom sources) | `ml2rec_video_submit_frame`, `ml2rec_video_write_encoded` | For callers that bring their own frames: a video stream configured with `"source": "buffer"` or `"encoded"`. The Unity package does not use them; the core's host tests and its synthetic test recording do. |
| Health | `ml2rec_session_stream_count`, `_stream_label`, `_get_stats`, `_get_health`, `_get_device_status` | Per stream: `ml2rec_stream_stats` (counters, rate, gaps, state, a video's frames written before their poses were looked up, and frames dropped because no encoder input buffer was free). For the file: `ml2rec_health` (the writer's backlog, write/sync failures and low-storage stop; valid after stop until destroy). For the device: `ml2rec_device_status`, what the `device_status` stream read last (every 5 s): thermal status, battery and free storage. |
| Live samples | `ml2rec_session_latest_gaze`, `_gaze_at` | Any thread; copies, never waits. The gaze in `world`, as the recording has it. |
| Live frames | `ml2rec_session_acquire_live_frame`, `_release_live_frame`, `_live_frame_stats` | Enable with `rgb_cv.live_frame_interval_frames`. Each lease holds one of four ring slots until released. |

## Persistent CV camera

An opaque `ml2rec_live_camera` owns Camera2 CV (id 1) independently of any session.
It leaves Main available and keeps four NV12 slots in memory. Obtain Android CAMERA
permission before starting. A session still needs its consent and protocol tags.

`ml2rec_live_camera_config` is 24 bytes. Its struct id is `ML2REC_STRUCT_LIVE_CAMERA_CONFIG`
(12). Set all six fields in declaration order.

| Field | Type | Range |
|---|---|---|
| `width`, `height` | `uint32_t` | Even capture dimensions from 16 to 4096 pixels |
| `fps` | `float` | 1 to 60 frames per second |
| `live_width`, `live_height` | `uint32_t` | Zero for both keeps capture size. One zero derives that side exactly. The result must preserve aspect ratio, be even, be at least 16 pixels per side and fit within capture size. |
| `interval_frames` | `uint32_t` | Offer every Nth capture to the app, from 1 to 60. Recording keeps the full rate. |

| Call | Contract |
|---|---|
| `ml2rec_live_camera_create(config, out)` | Validates and copies the settings and allocates the ring. Invalid settings return `ML2REC_ERR_INVALID_ARG`. |
| `ml2rec_live_camera_start(cam)` | Starts opening asynchronously. Another CV owner gives `ML2REC_ERR_STATE`. Check state for open failure. |
| `ml2rec_live_camera_get_state(cam, out_state, out_recording_attached)` | Reads two atomic values, the state and a 0 or 1 attachment flag. Both outputs are required. |
| `ml2rec_live_camera_pause(cam)` | Requests background closure in standby. A recording keeps CV open until it detaches. |
| `ml2rec_live_camera_resume(cam, out_asleep_ns)` | Pairs with pause. Reports sleep in nanoseconds or zero and requests reopening when needed. |
| `ml2rec_live_camera_acquire_frame(cam, out)` | Leases the latest matched `ml2rec_live_frame`. If the camera is not running or no frame is available, returns `ML2REC_ERR_STATE` and leaves `ml2rec_last_error()` unchanged. |
| `ml2rec_live_camera_release_frame(cam, lease)` | Returns one lease to the camera that issued it, including after stop. An unknown lease gives `ML2REC_ERR_INVALID_ARG`. |
| `ml2rec_live_camera_stats(cam, out)` | Reads cumulative `ml2rec_live_frame_stats`, including `reader_failed`. |
| `ml2rec_live_camera_stop(cam)` | Idempotent. Waits up to 2 s for hardware closure. If it takes longer, logs a warning, returns success and leaves the close running in the background. |
| `ml2rec_live_camera_destroy(cam)` | Explicitly stops CV even if a recording still holds the camera. Return every lease and finish all calls before destroying the handle. |

`ml2rec_live_camera_state` values are `ML2REC_LIVE_CAMERA_IDLE` (0), `ML2REC_LIVE_CAMERA_STARTING`
(1), `ML2REC_LIVE_CAMERA_RUNNING` (2), `ML2REC_LIVE_CAMERA_PAUSED` (3),
`ML2REC_LIVE_CAMERA_FAILED` (4) and `ML2REC_LIVE_CAMERA_STOPPED` (5). Create a new handle after
stop. State reads are lock-free. Stats and lease operations use the ring's own synchronization.
All four calls work on any thread without taking the recording attachment lock.

Start the camera before the recording. A Camera2 `rgb_cv` session automatically shares it
as `camera2_hub` when capture dimensions match, frame rates round to the same integer and
`live_frame_interval_frames` is zero. Camera2 `rgb_mr` must also match the rounded frame rate.
A mismatch gives `ML2REC_ERR_INVALID_ARG` before a file is made. Acquire frames through the
camera handle. Stop the session first to preserve the end of its video. Stopping the camera
during recording fails `rgb_cv` and reports `camera_hub_stopped` while other streams continue.

## Live CV resolution

Without a persistent camera, set `rgb_cv.live_frame_interval_frames` to a positive interval for Camera2 CV.
With `main_camera_owner = app`, the recorder refuses `rgb_mr` and uses `camera2_fanout`
for live CV without opening Main (id 0). With `library`, Camera2 MR capture also selects
fanout. Otherwise a separate Main reader supplies live frames. Zero keeps CV on its
zero-copy encoder surface with either owner.

The optional `live_width` and `live_height` default to zero. Two zeros keep the recording size.
One zero derives that side exactly from the recording aspect ratio. Both resulting dimensions
must be even, at least 16 pixels and within the recording size. Configuration rejects an
aspect ratio change or fractional result even with delivery disabled. For `buffer` and
`encoded` sources leave both zero or omit them.

Use `ml2rec_live_frame.width` and `height` for the tightly packed NV12 lease. The UV plane
starts at `data + width * height`. Check `intrinsics_valid` before projection. For a smaller
lease, `intrinsics[0..5]` gives the live dimensions, focal lengths multiplied by the width
ratio `s`, and principal coordinates transformed by `(c + 0.5) * s - 0.5`. The field of view,
distortion, capture time and poses keep their source values. The H.265 recording retains
its configured size and calibration.

## Stream states

`ml2rec_stream_stats.state` is one of:

| State | Means |
|---|---|
| `ML2REC_STREAM_IDLE` | not started, or stopped without a problem |
| `ML2REC_STREAM_WAITING` | started, no sample yet |
| `ML2REC_STREAM_LATE` | started, and still no sample 5 s after the start for a video stream (including caller-fed `buffer` and `encoded`), 2 s for the rest, as with a device in use; the events stream says `first_sample_late`, and the first sample may still come. Streams the recorder writes itself (`events`, `stats`, `device_status`, `calibration`, `world_space`, `time_*`) and `unity_frame` are never late |
| `ML2REC_STREAM_RUNNING` | giving samples |
| `ML2REC_STREAM_LOST` | gave samples, but none for about 2 s or more; may come back |
| `ML2REC_STREAM_FAILED` | did not start, or its camera or encoder failed; stays so, but for a lost camera, which the next resume reopens |

## Not verified

- The video input functions are tested on the host only. On the headset the core opens the cameras
  itself.
