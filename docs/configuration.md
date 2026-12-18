# Configuration reference

<!-- Written by tools/registry_doc.py from registry/registry.json and registry/presets.json.
     Do not edit: change the registry, then run `python tools/registry_doc.py`. -->

What a recording records is one JSON document. It comes from code (`RecordingConfig`), from a
`RecordingConfigAsset` in the Inspector, or from a file; [the integration guide](integration.md)
shows each way. This page lists everything the document can say. It is written from
`registry/registry.json` and `registry/presets.json`, which the Unity package, the Python package
and the native core's tests all read.

```json
{"version": 1, "preset": "cv_mr", "main_camera_owner": "library", "outputs": ["gaze_ray_in_world"],
 "streams": {"rgb_mr": {"enabled": false}, "head_pose": {"rate_hz": 120}}}
```

- `version`: always 1.
- `preset`: a [preset](#presets) to start from; the other keys change it.
- `streams`: one entry per stream. An entry records the stream with the options it gives;
  options it leaves out take their defaults. `{"enabled": false}` switches a stream off.
- `outputs`: [outputs](#outputs) the recording must support. What they need is added, or the
  configuration is refused with the reason.
- `app_streams`: the app's own typed streams ([format](format.md#app-streams)). Declare them in
  code with `RecordingConfig.RegisterStream<T>`: the Unity package refuses them in a JSON document,
  while `ml2rec resolve` passes them through unchecked and the core checks them.
- the [session options](#session-options), which hold for the whole recording.

The resolver turns the document into the configuration the core records: every stream with every
option, plus what it added and why. It adds streams that others need, and the streams that are in
every recording, but never a sensitive stream (a camera or the eye tracker): it asks for that
instead. Check a configuration file on your computer with `ml2rec resolve config.json`.

An `integer` option takes a whole number only (`20000000`, not `20000000.0`); a `number` option takes
either. In C#, `RecordingConfig.Set` has a `long` overload for the first and a `double` overload for
the second, and an `int` literal picks `long`, which suits both.

Each stream is of a kind, which sets how it is judged, live and by `ml2rec check`. A `periodic`
stream (the default) has a record every period while its source is ready. An `event` stream has a
record per change or event, and none for a long time is normal.

A video stream in a file's `config_json` may also have `"source"`. It is not an option of this page,
and the resolver refuses it: only programs that call the C ABI themselves and bring their own frames
set it ([C ABI](api/c.md)), as ml2rec's synthetic test recording does.

## Session options

| Option | Type | Default | Limits | What it does |
|---|---|---|---|---|
| `main_camera_owner` | choice | `library` | `library`, `app` | With `library`, the recorder may use Main for live CV frames or record `rgb_mr`. With `app`, the recorder refuses only `rgb_mr` and delivers live frames through CV's `camera2_fanout` without opening Main (id 0). |
| `resume_after_sleep` | boolean | `false` | true or false | Whether a recording that a sleep of the headset ended goes on, once the headset wakes, in the next file of its folder: recording_2.vrs, then recording_3.vrs and so on. Off: the recording ends with the sleep. Not tested on the headset yet: no real suspend has been recorded with it. |

## Streams

A recording may use at most 5 hardware encoder sessions across its streams.

| Stream | In every recording | Rate | About, at the defaults |
|---|---|---|---|
| [`rgb_cv`](#rgb_cv) |  | the option `fps` | 1.25 MB/s |
| [`rgb_mr`](#rgb_mr) |  | the option `fps` | 1.25 MB/s |
| [`eye_gaze`](#eye_gaze) |  | 60 Hz | 18.1 kB/s |
| [`gaze_behavior`](#gaze_behavior) |  | 60 Hz | 3.1 kB/s |
| [`head_pose`](#head_pose) |  | the option `rate_hz` | 5.8 kB/s |
| [`rendered_pose`](#rendered_pose) |  | no fixed rate | varies |
| [`calibration`](#calibration) |  | a record per change or event | varies |
| [`imu_left_accelerometer`](#imu_left_accelerometer) |  | 1024 Hz | 30.7 kB/s |
| [`imu_left_gyroscope`](#imu_left_gyroscope) |  | 1024 Hz | 30.7 kB/s |
| [`imu_right_accelerometer`](#imu_right_accelerometer) |  | 1024 Hz | 30.7 kB/s |
| [`imu_right_gyroscope`](#imu_right_gyroscope) |  | 1024 Hz | 30.7 kB/s |
| [`world_space`](#world_space) | yes | a record per change or event | varies |
| [`unity_frame`](#unity_frame) | yes | no fixed rate | varies |
| [`time_BOOTTIME`](#time_boottime) | yes | 1 Hz | 16 B/s |
| [`time_REALTIME`](#time_realtime) | yes | 1 Hz | 16 B/s |
| [`time_UNITY_REALTIME`](#time_unity_realtime) | yes | 1 Hz | 16 B/s |
| [`time_XR_TIME`](#time_xr_time) |  | 1 Hz | 16 B/s |
| [`device_status`](#device_status) | yes | 0.2 Hz | 10 B/s |
| [`events`](#events) | yes | a record per change or event | varies |
| [`stats`](#stats) | yes | 1 Hz | 600 B/s |

### `rgb_cv`

The RGB camera's own picture, without virtual content (Camera2's CV stream), encoded as H.265 by the hardware encoder. Each frame has its capture time (the centre of its exposure), exposure, gain, intrinsics and distortion, the camera's pose, and the head's pose at the exposure.

- VRS stream class 214, flavor `magicleap2/rgb_cv`; its samples' own clock: MLTIME.
- Rate: the option `fps`. Size: 0.21433 bits a pixel while `bitrate_bps` is 0; about 1.25 MB/s at the defaults.
- Hardware encoder sessions: 1.
- Sensitive: the resolver never adds it by itself.
- Recorded with `rgb_mr`, these options must equal its own: `fps`.
- Android permissions: `android.permission.CAMERA`.

| Option | Type | Default | Limits | What it does |
|---|---|---|---|---|
| `width` | integer | `1440` | 16 to 4096 | The picture's width, in pixels. |
| `height` | integer | `1080` | 16 to 4096 | The picture's height, in pixels. |
| `fps` | number | `30` | 1 to 60 | Frames per second. rgb_cv and rgb_mr share the camera: recorded together, they must have the same. |
| `bitrate_bps` | integer | `0` | 0 to 80000000 | The encoder's target, in bits per second. 0 picks 10 Mb/s at 1440x1080 and 30 fps, scaled with the pixel rate and capped at 40 Mb/s. On the headset the encoder met targets up to 40 Mb/s; at 80 Mb/s its rate control broke down. |
| `keyframe_interval_frames` | integer | `0` | 0 to 1000 | Frames from one keyframe to the next. 0 for one second. |
| `live_frame_interval_frames` | integer | `0` | 0 to 60 | Set N to lease every Nth CV frame with Recorder.TryAcquireLatestFrame. Zero disables delivery and keeps zero-copy surface capture. With `main_camera_owner = app` or Camera2 MR capture, CV uses internal `camera2_fanout` without opening Main (id 0). Otherwise a separate Main reader supplies live frames. |
| `live_width` | integer | `0` | 0 to 4096 | Live NV12 width in pixels. 0 uses the recording width or derives it from a nonzero live_height. Both resulting dimensions must be even, at least 16, no larger than the recording and exactly proportional to width x height. |
| `live_height` | integer | `0` | 0 to 4096 | Live NV12 height in pixels. 0 uses the recording height or derives it from a nonzero live_width. Both resulting dimensions must be even, at least 16, no larger than the recording and exactly proportional to width x height. |

### `rgb_mr`

What the wearer saw: the RGB camera's picture with the app's virtual content (Magic Leap's mixed reality capture), as H.265, with the same per-frame data as rgb_cv. Its camera pose comes from the same call as rgb_cv's and is not checked against a real target.

- VRS stream class 214, flavor `magicleap2/rgb_mr`; its samples' own clock: MLTIME.
- Rate: the option `fps`. Size: 0.21433 bits a pixel while `bitrate_bps` is 0; about 1.25 MB/s at the defaults.
- Hardware encoder sessions: 1.
- Sensitive: the resolver never adds it by itself.
- Needs the session option `main_camera_owner` to be `library`.
- Android permissions: `android.permission.CAMERA`.

| Option | Type | Default | Limits | What it does |
|---|---|---|---|---|
| `width` | integer | `1440` | 16 to 4096 | The picture's width, in pixels. |
| `height` | integer | `1080` | 16 to 4096 | The picture's height, in pixels. |
| `fps` | number | `30` | 1 to 60 | Frames per second. rgb_cv and rgb_mr share the camera: recorded together, they must have the same. |
| `bitrate_bps` | integer | `0` | 0 to 80000000 | The encoder's target, in bits per second. 0 picks 10 Mb/s at 1440x1080 and 30 fps, scaled with the pixel rate and capped at 40 Mb/s. On the headset the encoder met targets up to 40 Mb/s; at 80 Mb/s its rate control broke down. |
| `keyframe_interval_frames` | integer | `0` | 0 to 1000 | Frames from one keyframe to the next. 0 for one second. |
| `capture_mode` | choice | `mixed_reality` | `mixed_reality`, `virtual_only`, `camera_only` | What the video shows: the camera with the virtual content (`mixed_reality`), the virtual content alone (`virtual_only`), or the camera alone (`camera_only`). |

### `eye_gaze`

Every sample of the eye tracker: the combined gaze, each eye's pose and confidence, the fixation point, and per eye the openness, eye-in-skull position and pupil diameter, which have times of their own. Also the combined gaze in `world`, as the runtime places it.

- VRS stream class 373, flavor `magicleap2/eye_gaze`; its samples' own clock: XR_TIME.
- Rate: 60 Hz. Size: 301 bytes a sample; about 18.1 kB/s at the defaults.
- Sensitive: the resolver never adds it by itself.
- Needs `time_XR_TIME`, `calibration`, which the resolver adds with it.
- Android permissions: `com.magicleap.permission.EYE_TRACKING`, `com.magicleap.permission.PUPIL_SIZE`.
- OpenXR extensions: `XR_ML_eye_tracker`.

### `gaze_behavior`

What the eye tracker says the eyes do: fixation, saccade, pursuit, blink or eyes closed, with onset, duration, amplitude, direction and velocity. The SDK does not document the units of the last three.

- VRS stream class 373, flavor `magicleap2/gaze_behavior`; its samples' own clock: XR_TIME.
- Rate: 60 Hz. Size: 51 bytes a sample; about 3.1 kB/s at the defaults.
- Sensitive: the resolver never adds it by itself.
- Needs `time_XR_TIME`, which the resolver adds with it.
- Android permissions: `com.magicleap.permission.EYE_TRACKING`.
- OpenXR extensions: `XR_ML_eye_tracker`.

### `head_pose`

The head (OpenXR's VIEW space) in `world`, with its linear and angular velocity, located at evenly spaced times that have passed.

- VRS stream class 371, flavor `magicleap2/head`; its samples' own clock: XR_TIME.
- Rate: the option `rate_hz`. Size: 96 bytes a sample; about 5.8 kB/s at the defaults.
- Needs `time_XR_TIME`, which the resolver adds with it.

| Option | Type | Default | Limits | What it does |
|---|---|---|---|---|
| `rate_hz` | number | `60` | 1 to 1000 | Poses per second, on an even grid of times. |

### `rendered_pose`

The two views and fields of view the app submitted to `xrEndFrame`, once per frame: a prediction for the display time, not a measured pose.

- VRS stream class 371, flavor `magicleap2/rendered`; its samples' own clock: XR_TIME.
- Rate: no fixed rate. Size: 117 bytes a sample.
- Needs `time_XR_TIME`, which the resolver adds with it.

### `calibration`

The headset's fit (not worn, good or bad) and the eye calibration (none, coarse or fine), when the recording starts and at each change.

- VRS stream class 320, flavor `magicleap2/calibration`; its samples' own clock: MONOTONIC.
- Rate: a record per change or event. Size: 10 bytes a sample.
- An event stream: none for a long time is normal.
- OpenXR extensions: `XR_ML_user_calibration`.

### `imu_left_accelerometer`

The headset's left accelerometer, gravity included, in m/s². A record holds the samples that arrived together, each with its time on CLOCK_MONOTONIC and in MLTime.

- VRS stream class 1202, flavor `magicleap2/imu_left_accelerometer`; its samples' own clock: MLTIME.
- Rate: 1024 Hz. Size: 30 bytes a sample; about 30.7 kB/s at the defaults.

### `imu_left_gyroscope`

The headset's left gyroscope, in rad/s. A record holds the samples that arrived together, each with its time on CLOCK_MONOTONIC and in MLTime.

- VRS stream class 1202, flavor `magicleap2/imu_left_gyroscope`; its samples' own clock: MLTIME.
- Rate: 1024 Hz. Size: 30 bytes a sample; about 30.7 kB/s at the defaults.

### `imu_right_accelerometer`

The headset's right accelerometer, gravity included, in m/s². A record holds the samples that arrived together, each with its time on CLOCK_MONOTONIC and in MLTime.

- VRS stream class 1202, flavor `magicleap2/imu_right_accelerometer`; its samples' own clock: MLTIME.
- Rate: 1024 Hz. Size: 30 bytes a sample; about 30.7 kB/s at the defaults.

### `imu_right_gyroscope`

The headset's right gyroscope, in rad/s. A record holds the samples that arrived together, each with its time on CLOCK_MONOTONIC and in MLTime.

- VRS stream class 1202, flavor `magicleap2/imu_right_gyroscope`; its samples' own clock: MLTIME.
- Rate: 1024 Hz. Size: 30 bytes a sample; about 30.7 kB/s at the defaults.

### `world_space`

Which OpenXR space `world` is (UNBOUNDED or LOCAL), each change of it that the runtime announces (a recentre), and where the app's space lies in it.

- VRS stream class 320, flavor `ml2rec/world_space`; its samples' own clock: MONOTONIC.
- Rate: a record per change or event. Size: 80 bytes a sample.
- An event stream: none for a long time is normal.
- In every recording: it cannot be switched off.

### `unity_frame`

One record per Unity frame: the frame count, Unity's clock beside CLOCK_MONOTONIC, the predicted display time, CPU and GPU frame times, the recorder's own time on the main thread, and the size of the managed heap.

- VRS stream class 320, flavor `ml2rec/unity_frame`; its samples' own clock: MONOTONIC.
- Rate: no fixed rate. Size: 72 bytes a sample.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

### `time_BOOTTIME`

Pairs of CLOCK_BOOTTIME and CLOCK_MONOTONIC times, once a second and when the app pauses and resumes.

- VRS stream class 285, flavor `magicleap2/time`; its samples' own clock: MONOTONIC.
- Rate: 1 Hz. Size: 16 bytes a sample; about 16 B/s at the defaults.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

### `time_REALTIME`

Pairs of UTC (CLOCK_REALTIME) and CLOCK_MONOTONIC times, once a second and when the app pauses and resumes.

- VRS stream class 285, flavor `magicleap2/time`; its samples' own clock: MONOTONIC.
- Rate: 1 Hz. Size: 16 bytes a sample; about 16 B/s at the defaults.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

### `time_UNITY_REALTIME`

Pairs of Unity's Time.realtimeSinceStartupAsDouble and CLOCK_MONOTONIC times, once a second, from the Unity frames.

- VRS stream class 285, flavor `magicleap2/time`; its samples' own clock: MONOTONIC.
- Rate: 1 Hz. Size: 16 bytes a sample; about 16 B/s at the defaults.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

### `time_XR_TIME`

Pairs of OpenXR's XrTime and CLOCK_MONOTONIC times, once a second and when the app pauses and resumes.

- VRS stream class 285, flavor `magicleap2/time`; its samples' own clock: MONOTONIC.
- Rate: 1 Hz. Size: 16 bytes a sample; about 16 B/s at the defaults.
- Written by the recorder itself: it has no source and no `source_state`.

### `device_status`

The battery's level, temperature, voltage and current, whether it is plugged in, Android's thermal status, the global dimmer and the free storage, every 5 s.

- VRS stream class 320, flavor `magicleap2/device_status`; its samples' own clock: MONOTONIC.
- Rate: 0.2 Hz. Size: 48 bytes a sample; about 10 B/s at the defaults.
- In every recording: it cannot be switched off.

### `events`

The app's marks and spans, what happened to the app (pause, resume, focus lost and gained), and what the recorder did (each change of a stream's source, such as a camera lost and reopened; a camera still closing at a stop; a video not drained).

- VRS stream class 320, flavor `ml2rec/events`; its samples' own clock: MONOTONIC.
- Rate: a record per change or event. Size: 100 bytes a sample.
- An event stream: none for a long time is normal.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

### `stats`

The recorder's counters for every stream once a second (samples in, written and dropped, bytes), the writer's queue, the process's CPU time and peak memory, and, in the last record, how the recording ended.

- VRS stream class 320, flavor `ml2rec/stats`; its samples' own clock: MONOTONIC.
- Rate: 1 Hz. Size: 600 bytes a sample; about 600 B/s at the defaults.
- Written by the recorder itself: it has no source and no `source_state`.
- In every recording: it cannot be switched off.

## Permissions

ml2rec adds nothing to the app's manifest: the app declares the permissions its streams need (Project Settings > Magic Leap > Permissions, or its own manifest). A stream whose permission is not granted at the start is skipped: it stays in the file, empty, and its `source_state` says `unavailable`, `permission_missing`, with the permission. Android grants a declared normal permission (hand tracking, markers) at install, never an undeclared one, and asks for a dangerous one (camera, eye tracking, pupil size, facial expression, the scene mesh) at run time.

## Source states

Each stream whose source the recorder opens says, in the events stream's `source_state` records, when it was opening, ready or failed, or unavailable from the start ([format](format.md)). The reason is `permission_missing` (a skip; the detail names the permission) or `error` (the detail gives the runtime's result code); `ml2rec_stream_stats.reason` gives it as `ml2rec_source_reason`.

## Outputs

What the Python tools compute from a recording, and the streams each needs. `ml2rec` refuses an output that the recording cannot support.

| Output | Needs | Better with | What it is |
|---|---|---|---|
| `gaze_ray_in_world` | `eye_gaze`, `head_pose` |  | The gaze as rays in `world`, at the eye tracker's sample times (ml2rec.gaze.gaze_in_world). |
| `gaze_point_in_rgb_cv` | `eye_gaze`, `head_pose`, `rgb_cv` |  | The point looked at in each rgb_cv frame (ml2rec.gaze.gaze_in_video). Not yet verified on the headset. |
| `gaze_point_in_rgb_mr` | `eye_gaze`, `head_pose`, `rgb_mr` |  | The point looked at in each rgb_mr frame (ml2rec.gaze.gaze_in_video). Not yet verified on the headset. |

## Presets

The streams that are in every recording, and those the streams need, come with each preset.

| Preset | Session options | Streams | Measured on the headset |
|---|---|---|---|
| `cv_mr` |  | `rgb_cv`, `rgb_mr`, `eye_gaze`, `gaze_behavior`, `head_pose`, `imu_left_accelerometer`, `imu_left_gyroscope`, `imu_right_accelerometer`, `imu_right_gyroscope` | 30 min desk across 4 GiB rollover (2.67 MB/s, 0.38 cores, SoC 61-62 C) and 10 min worn (55.6 usable gaze/s) on ML2 OS 1.12.0 (docs/measurements/device-2026-12-05.md) |
| `cv_only` | `main_camera_owner` = `app` | `rgb_cv`, `eye_gaze`, `gaze_behavior`, `head_pose`, `imu_left_accelerometer`, `imu_left_gyroscope`, `imu_right_accelerometer`, `imu_right_gyroscope` | not measured as a preset yet; CV with live frames measured 10 min on desk (docs/measurements/desk-2026-12-03.md) |
| `gaze_only` |  | `eye_gaze`, `gaze_behavior`, `head_pose`, `imu_left_accelerometer`, `imu_left_gyroscope`, `imu_right_accelerometer`, `imu_right_gyroscope` | short desk checks only (heap and 30 s kill recovery, docs/measurements/device-2026-12-05.md); full preset run not measured yet |
