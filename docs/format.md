# ml2rec recording format

Version 1, 2026-11-29. A recording is one VRS file, split into files of 4 GB (`path`, `path_1`, ...) that readers open by the first. This page specifies every stream's layout; the
code that writes them is `native/src/record_layouts.h` (an app stream's layout is built from its declaration, in `native/src/app_stream.cpp`), and a test reads every field back. Starting at `1.0.0`, a layout never
changes a field's type, unit or meaning: new fields are added and the layout's version goes up. Before `1.0.0`, layouts and the C ABI evolve cleanly in a single atomic commit without backward-compatibility shims.

## Conventions

- **Time.** Every `*_timestamp_ns` is CLOCK_MONOTONIC on the headset, in nanoseconds, unless the name
  says otherwise (`*_xr_time_ns` is OpenXR's XrTime; `raw_capture_timestamp_ns` is in the clock the
  stream tag `raw_time_clock` describes). A record's VRS timestamp is its sample time in seconds on the
  same clock; an IMU record's is its newest sample's. Time-pair streams map the other clocks.
- **Frames.** `head` is OpenXR's VIEW space. `world` is an OpenXR reference space the core makes
  itself: UNBOUNDED if the runtime offers it, else LOCAL. `app` is the space the app renders in,
  which Unity's tracking space is. All three are right-handed, in metres. The `world_space` stream
  says which space `world` is, records each change of it, and links `app` to it. `mlworld` is Magic
  Leap's perception world. Every file has a `world_space` stream, and its poses in `world` hold from
  `ml2rec_version` 0.1.0 on. `T_a_b` maps b into a and is stored as `T_a_b_txyz_m` plus `T_a_b_qxyzw`.
  Directions are unit vectors along the pose's -Z axis.
- **Axes are OpenXR's, not Unity's.** In `head`, `world` and `app`, x is right, y is up and z points
  backwards. Unity is left-handed, with z forwards; nothing is stored in its axes. To convert, in
  either direction:
  - positions, directions and linear velocities: (x, y, z) to (x, y, -z);
  - quaternions: (x, y, z, w) to (-x, -y, z, w);
  - angular velocities: (x, y, z) to (-x, -y, z).

  The result is in Unity's tracking space, which is `app`: `T_world_app` in `world_space` puts it in
  `world` (`ml2rec.world.unity_to_world` does both steps). Unity world coordinates also need the XR
  Origin's transform (with its camera offset), which is not recorded. The Unity package's
  `WorldSpace.TryFromUnity` does all of it on the headset: apps convert positions before they record
  them, as the device test does for `target_position_in_world_m`. Anything still in Unity coordinates
  says so in its name (`_unity_m`).
- **Names** are snake_case with units (`_ns`, `_s`, `_m`, `_px`, `_deg`, `_m_per_s`, `_rad_per_s`).
  Fields named after VRS's DataLayout conventions (`image_*`) keep VRS's names.
- **Tags.** File tags: `device_type` = `MagicLeap2`, `ml2rec_version`, `time_domain`, `config_json` (the document the session was
  configured with: its streams and options, why each was added, the outputs it supports),
  `requested_config_json` (what that was made from), `app_id`, `app_version`, `unity_version`, `os_version`,
  `device_id` (Unity's `deviceUniqueIdentifier`), `consent` (`obtained` or `not_required`), `protocol_id`, `continues_file` (in a file that goes on after a sleep of the headset: the name of the file before it, in the same folder), and what the app
  sets. Every stream has a `label` tag, which readers use to find it, a `source_clock` tag (`XR_TIME`,
  `MLTIME`, `MONOTONIC`, or `CALLER` for frames that the app brought), and tags for its frames and timestamp meaning.
- IMU streams have the tags `raw_time_clock`, `timestamp_meaning` (what a record's time is) and `axes`.
- `units_unverified` stream tags list fields whose units the SDK does not document yet.

## The session folder

`Recorder.StartSession` records into a folder named after the UTC time, the app and a label, each
character other than a letter, a digit or `-` made `_`: `20261202T124019Z_com_example_study_p01`. An app
that passes `Application.persistentDataPath` as the root finds it on the headset in
`/sdcard/Android/data/<package>/files/`, from where `adb pull` copies it. It holds
`recording.vrs` (with its parts `recording.vrs_1` and so on) and `session.json`. When a sleep of the headset
ends the file and the session option `resume_after_sleep` is on, the recording goes on in `recording_2.vrs`,
then `recording_3.vrs`, each with the tag `continues_file`. `session.json` (version 2) has the app, the
preset, the label, `started_utc`, `status` (that of the last file), `files` (every file of the
recordings) and `recordings`, one entry per file in order: `file`, `continues` (the file before, if any),
`started_utc`, `stopped_utc`, `status` (`recording`, `closing`, `complete`, `ended_by_sleep`,
`ended_by_fault` or `failed`; a file left at `recording` was cut off, and one left at `closing` was stopped
but not seen closed, as when the app quit while a stalled disk held the close up), `asleep_s` after a
sleep, `fault` after a fault (`storage_low`), `parts`, and `streams` with each stream's final counters.

## The RGB camera's model

`T_mlworld_camera` is in OpenXR's axes like the other poses: x right, y up, the camera looks along -Z
(measured, `docs/measurements/device-feasibility.md`). For OpenCV's camera axes, turn it by 180 degrees
about x: (x, y, z) to (x, -y, -z).

A point (X, Y, Z) in camera axes is projected with x = X / -Z, y = -Y / -Z, r² = x² + y² and Magic Leap's
distortion coefficients, which are in OpenCV's order:

    radial = 1 + k1 r² + k2 r⁴ + k3 r⁶
    u = fx (x radial + 2 p1 x y + p2 (r² + 2 x²)) + cx
    v = fy (y radial + p1 (r² + 2 y²) + 2 p2 x y) + cy

Pixel (0, 0) is the centre of the top left pixel. Not verified: that the intrinsics use the same pixel
centres (half a pixel), and the order of p1 and p2, which are so small on the test headset that swapping
them changes nothing measurable.

## Streams

| Label | Stream ID | Flavor | Configuration | Data |
|---|---|---|---|---|
| `eye_gaze` | 373-n | `magicleap2/eye_gaze` | `EyeGazeConfig` | `EyeGaze` |
| `gaze_behavior` | 373-n | `magicleap2/gaze_behavior` | none | `GazeBehavior` |
| `head_pose` | 371-n | `magicleap2/head` | `HeadPoseConfig` | `HeadPose` |
| `rendered_pose` | 371-n | `magicleap2/rendered` | none | `RenderedPose` (only if asked for) |
| `rgb_cv`, `rgb_mr` | 214-n | `magicleap2/rgb_cv`, `magicleap2/rgb_mr` | `ImageConfig` | `ImageData` + `image/video` (H.265, Annex-B; keyframes start with their parameter sets; camera frames are full range BT.601, 0-255, cropped to the picture size, and H.265 streams are labelled so) |
| `imu_left_accelerometer`, `imu_left_gyroscope`, `imu_right_accelerometer`, `imu_right_gyroscope` | 1202-n | `magicleap2/<label>` | `ImuConfig` | `ImuAccelerometer` or `ImuGyroscope`, one record for the samples that arrived together |
| `time_<DOMAIN>` | 285-n | `magicleap2/time` | `TimeSyncConfig` | `TimeSyncData` (once a second; all but `time_UNITY_REALTIME` also when the app pauses and resumes) |
| `unity_frame` | 320-n | `ml2rec/unity_frame` | none | `UnityFrame` |
| `calibration` | 320-n | `magicleap2/calibration` | none | `Calibration` (one when the recording starts, then one for each change) |
| `world_space` | 320-n | `ml2rec/world_space` | none | `WorldSpace` (when the recording starts, then for each change) |
| `device_status` | 320-n | `magicleap2/device_status` | none | `DeviceStatus` (every 5 s) |
| `events` | 320-n | `ml2rec/events` | none | `Event` |
| `stats` | 320-n | `ml2rec/stats` | `StatsConfig` | `Stats` (once a second; vectors are indexed like `stream_labels`) |
| `app_<name>` | 400-n | `ml2rec/app` | none | the app's own: [App streams](#app-streams) |

Convert Unity time with `unity_frame`, which has both clocks on every frame, rather than with the pairs
(single frames read the clock late). The Python reader does this.

Time domains: `BOOTTIME`, `REALTIME` (UTC), `UNITY_REALTIME` (`Time.realtimeSinceStartupAsDouble`),
`XR_TIME`. Stream IDs within a class are assigned in the order streams are added; find streams by
their `label`.

## Layouts

### ImageConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `device_type` | string |  |
| `camera2_id` | uint32 |  |
| `nominal_rate_hz` | float64 |  |
| `image_width` | uint32 | The picture's size. The encoder may pad its frames beyond it on the right and bottom (ML2's H.265 encoder pads 1440 to 1472); H.265 streams written here carry the matching crop. Crop frames of other streams to this size. |
| `image_height` | uint32 |  |
| `image_pixel_format` | uint32 |  |
| `image_codec_name` | string |  |
| `encoder_name` | string |  |
| `capture_source` | string | `camera2_surface` (zero-copy Camera2 input surface), `camera2_fanout` (one Camera2 CV `AImageReader` feeding live frames and buffer-input H.265 when the app owns Main or Camera2 records MR), `frames_from_caller`, or `encoded_by_caller`. |
| `bitrate_bps` | uint32 | The encoder's target; 0 for frames the caller encoded without giving one. |
| `description` | string |  |

### ImageData (version 2)

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 |  |
| `capture_time_source` | uint8 | What `capture_timestamp_ns` is: 0 given by the caller, 1 centre of exposure (Magic Leap's Camera2 vendor tag), 2 Camera2's sensor timestamp (used when the vendor tag is missing; on ML2 about 30 ms later than the centre of exposure). |
| `capture_mltime_ns` | int64 | The MLTime `capture_timestamp_ns` was converted from; 0 if it was not. A different clock from CLOCK_MONOTONIC and XrTime: do not compare it with other times. |
| `raw_capture_timestamp_ns` | int64 | The camera's own timestamp, described by the stream tag raw_time_clock. |
| `arrival_timestamp_ns` | int64 |  |
| `write_timestamp_ns` | int64 |  |
| `frame_number` | uint64 |  |
| `exposure_duration_s` | float64 |  |
| `gain` | float64 |  |
| `image_key_frame_timestamp` | float64 | The record time, in seconds, of the keyframe this frame decodes from. |
| `image_key_frame_index` | uint32 | Frames since that keyframe: 0 on a keyframe. |
| `encoder_pts_us` | int64 |  |
| `intrinsics_valid` | bool |  |
| `intrinsics_image_size_px` | float32[2] |  |
| `focal_length_px` | float32[2] |  |
| `principal_point_px` | float32[2] |  |
| `field_of_view_deg` | float32 |  |
| `distortion_k1_k2_p1_p2_k3` | float32[5] | See the RGB camera's model. |
| `pose_valid` | bool |  |
| `T_mlworld_camera_txyz_m` | float32[3] |  |
| `T_mlworld_camera_qxyzw` | float32[4] |  |
| `T_world_head_txyz_m` | float32[3] | The head at the frame's capture time. With the next pose it links `world` to `mlworld`: `T_world_camera = T_world_head * inverse(T_mlworld_head) * T_mlworld_camera`. NaN if the head was not tracked, for frames without an MLTime, and if `world` changed between the capture and the lookup, which can be 270 ms later. |
| `T_world_head_qxyzw` | float32[4] |  |
| `T_mlworld_head_txyz_m` | float32[3] | The same head at the same time, as Magic Leap's perception gives it. |
| `T_mlworld_head_qxyzw` | float32[4] |  |

### EyeGazeConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `source` | string |  |
| `nominal_rate_hz` | float64 |  |
| `eye_width_max` | float32 | NaN until the tracker reports it. If that is after the session started, a second configuration record carries it: use the latest one. |
| `eye_height_max` | float32 |  |

### EyeSide (per-eye group in EyeGaze)

| Field | Type | Notes |
|---|---|---|
| `pose_valid` | bool |  |
| `confidence` | uint8 | 0 low, 1 medium, 2 high |
| `pose_timestamp_ns` | int64 |  |
| `origin_in_head_m` | float32[3] |  |
| `direction_in_head` | float32[3] |  |
| `qxyzw_in_head` | float32[4] |  |
| `geometric_valid` | bool |  |
| `geometric_timestamp_ns` | int64 | The time of the openness and eye-in-skull values, not of the gaze: 83 ms older in the headset tests (median). |
| `openness` | float32 |  |
| `eye_in_skull_xy` | float32[2] |  |
| `pupil_valid` | bool |  |
| `pupil_timestamp_ns` | int64 | The time of the pupil values, not of the gaze: 83 ms older in the headset tests (median). |
| `pupil_diameter` | float32 | unit not documented by the SDK |

### EyeGaze (version 1)

| Field | Type | Notes |
|---|---|---|
| `tracker_timestamp_ns` | int64 | The tracker's sample time, which every gaze pose belongs to, and the time the poses were queried for (the moment of the poll). |
| `tracker_xr_time_ns` | int64 |  |
| `query_timestamp_ns` | int64 |  |
| `query_xr_time_ns` | int64 |  |
| `write_timestamp_ns` | int64 |  |
| `gaze_valid` | bool | The combined gaze. |
| `gaze_confidence` | uint8 |  |
| `gaze_origin_in_head_m` | float32[3] |  |
| `gaze_direction_in_head` | float32[3] |  |
| `gaze_qxyzw_in_head` | float32[4] |  |
| `left/*` | EyeSide | every EyeSide field, prefixed with `left/` |
| `right/*` | EyeSide | every EyeSide field, prefixed with `right/` |
| `fixation_valid` | bool |  |
| `fixation_confidence` | uint8 |  |
| `fixation_point_in_head_m` | float32[3] |  |
| `gaze_in_world_valid` | bool | The combined gaze in `world`, placed by the runtime with the head pose at the tracker's sample time (measured in the app's space). False also if the runtime already gave the next sample for it. |
| `gaze_origin_in_world_m` | float32[3] |  |
| `gaze_direction_in_world` | float32[3] |  |
| `poses_xr_result` | int32 |  |
| `geometric_xr_result` | int32 |  |
| `pupil_xr_result` | int32 |  |

### GazeBehavior (version 1)

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 |  |
| `xr_time_ns` | int64 |  |
| `valid` | bool |  |
| `behavior_type` | uint8 | 0 unknown, 1 eyes closed, 2 blink, 3 left blink, 4 right blink, 5 fixation, 6 pursuit, 7 saccade (`XrEyeTrackerGazeBehaviorTypeML`) |
| `onset_timestamp_ns` | int64 |  |
| `duration_s` | float64 |  |
| `meta_valid` | bool |  |
| `amplitude` | float32 | Units are not documented by the SDK; the stream tag says so until they are measured on the device. |
| `direction` | float32 |  |
| `velocity` | float32 |  |
| `xr_result` | int32 |  |

### HeadPoseConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `nominal_rate_hz` | float64 | The poses lie on a grid of this rate, to a nanosecond. A new OpenXR session starts a new grid. |
| `query_delay_s` | float64 | Each pose is asked for at least this long after its time, except those of this long before a stop. |

### HeadPose (version 2)

Each pose is located at a time that has passed, not predicted. Whether the runtime keeps real samples or
interpolates between them is not known. A pose is in `world` as it was when the pose was asked for: one
whose time is before a change of `world` and whose `query_timestamp_ns` is after it may be in the new
`world`.

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 | The time the pose was located at. |
| `xr_time_ns` | int64 |  |
| `query_timestamp_ns` | int64 | When it was asked for. |
| `xr_location_flags` | uint64 |  |
| `xr_velocity_flags` | uint64 |  |
| `T_world_head_txyz_m` | float32[3] |  |
| `T_world_head_qxyzw` | float32[4] |  |
| `linear_velocity_in_world_m_per_s` | float32[3] |  |
| `angular_velocity_in_world_rad_per_s` | float32[3] |  |
| `xr_result` | int32 | Of `xrLocateSpace`. If it failed, the flags are 0 and the pose is not set. |

### RenderedPose (version 2)

The two views the app submitted to `xrEndFrame`, in its first projection layer. They are a prediction for
the display time, not the measured head pose, and the runtime may not have shown them. In `world` only if
`in_world` is true; otherwise in the space the app rendered in.

The recorder converts the submitted display XrTime on the worker that drains the views.
If conversion fails, it drops and counts the sample. The render hook makes no conversion call.

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 | The display time they were rendered for. |
| `xr_time_ns` | int64 |  |
| `submit_timestamp_ns` | int64 |  |
| `in_world` | bool | Whether the app rendered in `app` and its link to `world` held from the submission to the record. |
| `view_count` | uint32 |  |
| `T_world_leftview_txyz_m` | float32[3] |  |
| `T_world_leftview_qxyzw` | float32[4] |  |
| `leftview_fov_left_right_up_down_rad` | float32[4] | Angles from the view's axis, as OpenXR gives them. |
| `T_world_rightview_txyz_m` | float32[3] |  |
| `T_world_rightview_qxyzw` | float32[4] |  |
| `rightview_fov_left_right_up_down_rad` | float32[4] |  |

### ImuConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `sensor_name` | string |  |
| `sensor_vendor` | string |  |
| `android_sensor_type` | int32 | 1 accelerometer, 4 gyroscope |
| `nominal_rate_hz` | float64 | Measured on the headset; Android says 1000. |
| `min_delay_us` | int32 | The shortest time between samples, as Android says. |
| `resolution` | float32 | The smallest step of the values, as Android says. |

### ImuAccelerometer (version 1)

The vectors hold one element per sample. Now and then the sensor gives an old sample again, with its old
time, in place of a new one; it is kept here, and the Python reader's `samples` has it once. A record may
start with samples from shortly before the session.

Only the newest sample's time is converted: the others are stepped back from it by MLTime, so the spacing
inside a record is the sensor's, and between records it varies by the conversion's error (up to 0.2 ms).
Integrate over `capture_mltime_ns`, which is even. The axes are the sensor's: x right, y forwards, z up, so in
`head` a vector is (x, z, -y). On the test headset the true rotations are 1.0 and 1.4 degrees from that,
and 0.9 degrees from each other; `tools/device/gyro_match.py` finds them.

| Field | Type | Notes |
|---|---|---|
| `arrival_timestamp_ns` | int64 | When the samples were read from the sensor's queue, all together. |
| `capture_timestamp_ns` | vector<int64> | On CLOCK_MONOTONIC, converted from MLTime when the samples arrived. |
| `capture_mltime_ns` | vector<int64> | The sensor's own time, what `capture_timestamp_ns` was converted from. |
| `acceleration_m_per_s2` | vector<float32[3]> | With gravity: a still headset measures it upwards. |

### ImuGyroscope (version 1)

As `ImuAccelerometer`.

| Field | Type | Notes |
|---|---|---|
| `arrival_timestamp_ns` | int64 |  |
| `capture_timestamp_ns` | vector<int64> |  |
| `capture_mltime_ns` | vector<int64> |  |
| `angular_velocity_rad_per_s` | vector<float32[3]> | Without bias correction by ml2rec. |

### TimeSyncConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `domain` | string |  |
| `sample_rate_hz` | float64 |  |

### TimeSyncData (version 1)

| Field | Type | Notes |
|---|---|---|
| `monotonic_timestamp_ns` | int64 |  |
| `domain_timestamp_ns` | int64 |  |

### UnityFrame (version 2)

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 |  |
| `unity_frame_count` | int64 |  |
| `unity_realtime_s` | float64 |  |
| `delta_time_s` | float32 |  |
| `predicted_display_timestamp_ns` | int64 | Estimate using the last observed OpenXR clock offset, or 0 if unavailable. |
| `predicted_display_xr_time_ns` | int64 |  |
| `cpu_main_thread_ms` | float32 |  |
| `cpu_render_thread_ms` | float32 |  |
| `gpu_frame_ms` | float32 |  |
| `main_thread_capture_ms` | float32 | What the app measured around the whole recording call of the frame before. |
| `last_native_write_frame_ms` | float32 | The native part of it: `ml2rec_session_write_frame` of the frame before (enqueueing off the main thread; VRS record creation runs asynchronously on housekeeping). NaN in the first. |
| `gc_allocated_bytes` | int64 | The managed heap's size, read once a second. |

### StatsConfig (version 1)

| Field | Type | Notes |
|---|---|---|
| `stream_labels` | vector<string> |  |

### Stats (version 4)

When the writer backlog exceeds the small-stream limit, the recorder keeps the next 60
regular snapshots to show what was dropped. It then skips regular snapshots until the backlog
recovers. The next snapshot includes the skipped ticks in the stats stream's own
`frames_in` and `frames_dropped`. The final stop snapshot is exempt from this limit.

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 |  |
| `frames_in` | vector<uint64> | Samples, as the other counters: an IMU record holds several. |
| `frames_written` | vector<uint64> | Samples handed to the file's writer, which writes them about 2 s later. After a kill or a write error the file holds fewer. |
| `frames_dropped` | vector<uint64> |  |
| `bytes_written` | vector<uint64> | The records' contents, before compression. |
| `frames_without_poses` | vector<uint64> | Video frames written before their poses were looked up, so their poses are NaN; 0 for other streams. Frames whose lookup found no pose are not counted. |
| `frames_input_busy` | vector<uint64> | Video frames dropped before encoding because no encoder input buffer was free (`camera2_fanout` or caller `buffer` input; included in `frames_dropped`); 0 for surface-input video and other streams. |
| `writer_queue_bytes` | uint64 | Bytes handed to the writer thread and not yet written. Records younger than 2 s wait elsewhere and are not counted. |
| `process_user_cpu_s` | float64 |  |
| `process_system_cpu_s` | float64 |  |
| `process_max_rss_kb` | int64 |  |
| `clean_stop` | bool | True only in the record written when the recording was stopped. A file without one was cut off (a crash, a kill, a full disk) or lost its end. A video whose encoder did not end its stream in time does not change it: the events stream says `video_not_drained`. |
| `end_reason` | uint8 | 0 in every record but the one written when the recording ended; there 1 if the app stopped it, 2 if a sleep of the device ended it, 3 if free storage fell under 128 MiB (capture then stopped at once, and the app's stop closed the file). After a sleep the file is closed without waiting for the cameras. |

### Event (version 1)

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 | The event's time, as the app gave it: for something drawn, when it was shown. |
| `write_timestamp_ns` | int64 | When it was written. |
| `kind` | uint8 | 0 a mark, 1 the beginning of a span, 2 its end, 3 what happened to the app (`pause`; `resume`, after a sleep with the payload `asleep_s`, how long the device slept; `focus_lost`, `focus_gained`; `low_memory`, when the platform said memory was low; `xr_session_state`, each change of the OpenXR session's state, with the payload `state` and `before`, OpenXR's names in lower case such as `synchronized` or `loss_pending`), 4 what the recorder did: `source_state` and `source_notes_lost`, below; `first_sample_late` (payload `stream` and `waited_s`) when a stream had no sample that long after its source began to open, 10 s for a camera, 5 s for a caller's `buffer` or `encoded` video and the larger of 2 s and 3 periods for the rest, as with a device in use (event streams, app streams, `device_status` and those the recorder writes itself are never late; its first sample may still come); `camera_still_closing` (payload `stream` and `waited_s`) when a stop waited that long for a camera to close and closed the file without it; `video_not_drained` (payload `stream`) when a stop gave up waiting for that video's encoder to end its stream, or the encoder failed during stop teardown/drain, leaving the drain incomplete (any outstanding frames are counted as dropped); `thermal_alert` (payload `thermal_status`) when Android's thermal status rose to 2 or above, or changed while there, and `thermal_emergency` from 5 on, which do not stop the recording; `storage_low_warning` (payload `free_bytes`) when free storage fell under 512 MiB; `storage_low` (payload `free_bytes`) when it fell under 128 MiB, which ends the recording |
| `span_id` | int64 | Of a span, from 1 in each file; 0 for the others. A span without an end was open when the recording stopped, or when a sleep ended its file. |
| `name` | string | The end of a span has its span's name. |
| `payload_json` | string | What the app passed: valid JSON (the core refuses anything else), or empty. |

**Source states.** Every stream whose source the recorder opens (all but those the registry marks `"source_state": false`: `events`, `stats`, the `time_*` pairs and `unity_frame`) has a recorder event `source_state` at each change of its source, written by `ml2rec-maint` (at a stop, the last of them by the thread that stops the session, once the readers have ended), never on a reader's thread:

```json
{"stream": "head_pose", "state": "failed", "reason": "error", "detail": "-2", "observed_ns": 1234567890}
```

- `stream`: the stream's label.
- `state`: `opening`, `ready`, `failed`, or `unavailable` (skipped at the start, below).
- `reason`: `permission_missing` (a skip) or `error` (the runtime or the device reported one); empty for `opening` and `ready`.
- `detail`: what the reason names: the permission, or the runtime's result code; may be empty.
- `observed_ns`: when the source changed, on CLOCK_MONOTONIC. The record's own time is when it was written; order a stream's states by `observed_ns`.

A source goes from opening to ready or failed, and from ready to failed. A lost camera, which the next resume reopens, and the OpenXR sources in a new OpenXR session go from ready or failed to opening again. A source that never finishes opening is `LATE` live, and `check` fails it as never opened. What "ready" means per stream: a camera's capture session runs; a caller's `buffer` video has its encoder running and an `encoded` one admits frames; the eye tracker was created; the user calibration's first state was read; the spaces of `head_pose` and `world_space` exist; the frame hook saw a frame; a sensor started; the device status read the free storage. Pauses are not a state: the app's `pause` and `resume` say when they were.

The sources note their changes into one queue of 64. A note the queue or the events' byte budget had no room for is lost; if any was, the stop writes one recorder event `source_notes_lost` (payload `count`), after every source has stopped and before the last `stats` record.

**Skipped streams.** A stream left out at the start for a missing permission (`ml2rec_session_skip_stream`) keeps its place: its label, its configuration record (a video's with zero width and height), no data records, and one `source_state`, `unavailable` at the start with no `opening` before it, reason `permission_missing`, detail the permission. Nothing else in the file lists the skips; `config_json` keeps what was asked. Python reads the skips from those records (`ml2rec.sources.skipped_in`), and refuses an output that needs a skipped stream, by name.

`ml2rec check` folds each stream's states into intervals and judges its edges, gaps and rate over its ready time. A failed interval outside a pause, or one still failed after the resume settles, fails it; a source that never opened fails; a skipped stream warns; `source_notes_lost` fails the file.

### App streams

A stream the app declares and writes itself. The configuration (`config_json`) holds the
declarations, written by the core from what it was given:

```json
"app_streams": {"app_trial_state": {"rate_hz": 0, "fields": [
  {"name": "trial_id", "type": "i64"}, {"name": "target_in_world_m", "type": "f32[3]"},
  {"name": "elapsed_s", "type": "f32"}, {"name": "phase", "type": "u8"}]}}
```

- Names: `app_`, then a lowercase letter and up to 31 lowercase letters, digits or `_`. No recorder
  stream is named so. At most 16 streams.
- Fields: 1 to 64, each `name` and `type`. A name is lowercase snake_case of up to 48 characters, or
  a transform `T_a_b…`; `capture_timestamp_ns` and `record_timestamp_s` are the reader's own. Units
  go in the name, positions are in `world` with OpenXR's axes. Types: `i8 u8 i16 u16 i32 u32 i64 u64
  f32 f64`, and `f32[N]`, 1 ≤ N ≤ 64. Fields come in order of falling alignment (8-byte types, then
  4, 2, 1), at most 4096 bytes in all. No two columns are the same once an `f32[N]` is flattened to
  `name_0` … `name_N-1`.
- `rate_hz`: 0.1 to 1000 for a stream written at a rate, 0 (or none) for records that come when
  something happens.

The data record is `capture_timestamp_ns` (int64, CLOCK_MONOTONIC: the time the app gave, or when the
core admitted the record) followed by the fields, as `DataPieceValue` and `DataPieceArray<float>`
pieces, packed. A record whose time was more than 1.5 s old when it reached the writer is dropped
and counted. `stats` counts each app stream's records in, written and dropped; at the end of a file
in = written + dropped. A file after a sleep has the same declarations. `ml2rec check` expects every
declared stream; it judges a stream with a rate against that rate, warning on a rate or a gap off it
(the app owns its rate), and fails a counted drop or a record out of time order. App streams do not
count for when the recording ran (`span_ns`).

### Calibration (version 1)

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 | When the app polled the change, so up to a frame late; OpenXR's own event time is not usable. |
| `headset_fit` | uint8 | 0 unknown, 1 not worn, 2 good, 3 bad (`XrHeadsetFitStatusML`) |
| `eye_calibration` | uint8 | 0 unknown, 1 none, 2 coarse, 3 fine (`XrEyeCalibrationStatusML`) |

### WorldSpace (version 1)

One record for each thing the core sees, by `kind`. Fields that another kind fills are NaN or 0.

- 0, `world`: which space `world` is, when the recording starts and for each new OpenXR session.
- 1, a change of `world`, such as a recentre, as the runtime announced it
  (`XrEventDataReferenceSpaceChangePending`). Poses jump there.
- 2, where `app` lies in `world`: when the recording starts, after another app space or a change of
  any space, and once the runtime can locate it. It holds until the next record of any kind; between a
  change and the next link there is none. A record whose link is NaN says that the link before it has
  ended and the new one is not known yet: the app's space changed and cannot be located, or a change
  announced ahead of its time does not hold yet. No link is located before a change's time.

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 | When the core saw it: a change, when the app polled it. |
| `kind` | uint8 | 0 `world`, 1 a change of `world`, 2 the link of `app` |
| `world_space_type` | string | `UNBOUNDED` or `LOCAL` |
| `change_timestamp_ns` | int64 | A change: from when the runtime's poses follow it, as it said; 0 if unknown. |
| `change_xr_time_ns` | int64 | The same, as XrTime. |
| `T_newworld_oldworld_txyz_m` | float32[3] | A change: the old `world` in the new one. NaN if the runtime did not say. |
| `T_newworld_oldworld_qxyzw` | float32[4] |  |
| `T_world_app_txyz_m` | float32[3] | The link: `app` in `world`. |
| `T_world_app_qxyzw` | float32[4] |  |

### DeviceStatus (version 1)

NaN or -1 for what the device does not say.

| Field | Type | Notes |
|---|---|---|
| `capture_timestamp_ns` | int64 |  |
| `battery_percent` | float32 |  |
| `battery_temperature_deg_c` | float32 |  |
| `battery_voltage_v` | float32 |  |
| `battery_current_a` | float32 | Into the battery: negative while it is used. |
| `plugged` | int32 | Android's: 0 no, 1 charger, 2 USB |
| `thermal_status` | int32 | Android's: 0 none, 1 light, 2 moderate, 3 severe, 4 critical, 5 emergency, 6 shutdown |
| `dimmer_level` | int32 | The global dimmer, 0 to 255, as the system setting `global_dimmer_level` says. Whether it follows a dimmer that an app sets is not known. |
| `free_storage_bytes` | int64 | Where the recording is written. |
