# ml2rec design

The design and decision log for ml2rec. This file has been the source of truth since 2026-11-29. Section 8 lists the decisions. Decisions 1–15 were settled on 2026-11-29. New ones get added there, with a recommendation in brackets until they are settled.

**Model: Project Aria.** Meta's Aria tools (the VRS format, recording profiles, projectaria_tools, the VRS health check, Rerun viewers) are the closest existing version of what ml2rec builds. We follow their concepts, with our own VRS layouts shaped to Magic Leap 2 (decision 4).

ml2rec refactors and expands earlier internal Magic Leap 2 capture code into a standalone project that is easier to maintain. The research behind these decisions is kept outside this repository. Facts marked [unverified] still need checking; what has been measured on the headset is in `docs/measurements/`.

## 1. Scope

**What it is.**
- A Unity package for ML2 that captures sensor streams through the SDK.
- Every sample is stamped on one clock and written to a documented session folder.
- A matching Python package reads, syncs and checks those sessions.

**Who uses it.** Any research app on ML2 that needs its sensor data.

**Not its job:**
- stimuli;
- trials, blocks, protocols and conditions;
- responses and ratings;
- analysis.

Apps do these themselves and pass anything they want recorded through the library's event API, on the same clock.

**Why it must be embedded in the app.** Eye tracking cannot run from an Android service, and capture stops when the app pauses. So the library has to run inside the foreground app. A separate recorder app cannot log while another app is running.

## 2. What ML2 exposes (the stream catalogue)

The versions in use are Unity 6000.0.37f1, Magic Leap SDK 2.6.0 (the last release; ML2 direct sales ended 31 Mar 2026; OS 1.12.1 is the last OS, 1.12.0 is the one measured) and OpenXR 1.14.3.

| Stream | API (SDK 2.6.0) | Rate | Source clock | Permission |
|---|---|---|---|---|
| Gaze, left and right eye poses, fixation point, 3-level confidence | `MagicLeapEyeTrackerFeature.GetPosesData` | ~60 Hz, latest sample only | XrTime | EYE_TRACKING |
| Eye openness, eye-in-skull position | `GetGeometricData` | ~60 Hz | XrTime | EYE_TRACKING |
| Pupil diameter per eye (m) | `GetPupilData` | ~60 Hz | XrTime | + PUPIL_SIZE |
| Gaze behaviour (fixation, saccade, pursuit, blink, with onset, duration, amplitude, velocity) | `GetGazeBehavior` | ~60 Hz state | XrTime | EYE_TRACKING |
| Calibration grade and headset fit | `MagicLeapUserCalibrationFeature` | events | XrTime | — |
| Facial expression, ~45 blend shapes with flags | `MagicLeapFacialExpressionFeature` (experimental) | per frame, no sample time | display time | FACIAL_EXPRESSION |
| Head pose | `xrLocateSpace` (VIEW in UNBOUNDED) at any time ≤500 ms back | any | XrTime | — |
| Controller: 6DoF pose, trigger, bumper, touchpad, menu | ML2 controller profile | display rate | Unity / XrTime | — |
| Hands, 26 joints each | XR Hands | 60 Hz | Unity / XrTime | HAND_TRACKING |
| RGB, pure world (CV stream), per-frame intrinsics with distortion and pose | `MLCamera` CV + `MLCVCamera.GetFramePose` | 15/30/60 fps ≤3 MP | MLTime | CAMERA |
| RGB, MR composite (what the wearer saw) | `MLCamera` Main | 30/60 fps | MLTime | CAMERA |
| World cameras ×3, grey 1016×1016, fisheye intrinsics, exposure | Pixel Sensor `/pixelsensor/world/*` | 30 fps per exposure stream | XrTime | CAMERA |
| Depth (ToF): radial depth, confidence, flags | Pixel Sensor `/pixelsensor/depth/center` | short range 60 Hz (0.2–0.9 m); long range 5 Hz (≤4.5–7.5 m) | XrTime | DEPTH_CAMERA |
| Eye cameras ×4, IR 400×400 | Pixel Sensor `/pixelsensor/eye/*` (experimental) | 30 Hz | XrTime | EYE_CAMERA |
| Headset IMU ×2 (accelerometer, gyro; left and right) | NDK `ASensorManager` event queue | 1024 Hz each, measured | MLTime, measured | — |
| Headset magnetometers ×2 | NDK `ASensorManager` event queue | no data while the compass is uncalibrated; untested after Compass Calibration | expected as the IMU | — |
| Headset pressure and ambient light | NDK `ASensorManager` event queue | 3.6 Hz and 4 Hz, measured | close to the IMU's (MLTime), with an offset of its own | — |
| Microphones | `MLAudioInput` / Unity `Microphone` | 16 or 48 kHz | Android audio clock | RECORD_AUDIO |
| Scene mesh with per-vertex confidence | `MagicLeapMeshingFeature` | incremental | none | SPATIAL_MAPPING |
| Markers (ArUco, AprilTag, QR) with 6DoF pose | `MagicLeapMarkerUnderstandingFeature` | 30 fps | XrTime | MARKER_TRACKING |
| Localization map, spatial anchors | `MagicLeapLocalizationMapFeature`, `MagicLeapSpatialAnchorsFeature` | events | XrTime | SPACE_MANAGER, SPATIAL_ANCHOR |
| Device status: battery, temperature, free storage, dimmer value | `MLPowerManager`, Android, `XR_ML_global_dimmer` | every 5 s | MONOTONIC | — |
| App state: Unity frame timing, pause, focus, headset removal | Unity, OpenXR session state | per frame and events | MONOTONIC | — |

**ML2 cannot give:**
- gaze faster than 60 Hz;
- a numeric calibration error;
- eye-camera intrinsics and extrinsics;
- the controller's IMU;
- guaranteed raw 4-channel microphone audio;
- any independent accuracy figure for its gaze.

**Known conflicts.** The library must know these and refuse or warn at start:
- While the app holds the CV camera, the SDK's marker tracking on the RGB camera is unavailable. Marker tracking on the world cameras is unaffected.
- Changing world-camera exposure can break controller tracking.
- MR composite and CV share exposure and frame rate.
- Which Pixel Sensor streams can run together with CV RGB is **untested**. The v0.2 stream survey tests it.

**Bandwidth.** Raw rates by arithmetic. Measured on the headset: CV and MR together at 1440×1080, 30 fps and 10 Mb/s each, with gaze and head pose, take 2.5 MB/s, about 9.2 GB per hour.

| Stream | Raw | Per hour |
|---|---|---|
| Depth, short range, float32, 60 Hz | 63 MB/s (twice that with confidence) | 226 GB |
| World cameras ×3, 30 fps | 93 MB/s | 334 GB |
| Eye cameras ×4, 30 Hz | 19 MB/s | 69 GB |
| RGB CV, JPEG q80 at 960×720 (measured on ML2) | ~1.9 MB/s | 7 GB |
| Everything non-image | well under 1 MB/s | — |

Everything raw at once is about 175 MB/s, or ~630 GB/h, against a 256 GB disk and a 4-core CPU that is also rendering. So each stream needs its own rate, resolution and encoding settings, and the library must check the total budget before it starts.

**Clocks.**
- XrTime maps to CLOCK_MONOTONIC with `MagicLeapFeature.ConvertXrTimeToSystemTime`. On the test headset the two were equal.
- The MLTime in Camera2's vendor tags is a different clock, although the SDK calls MLTime and XrTime synonymous. On the test headset it ran about 8 s ahead of CLOCK_MONOTONIC and drifted by a rate that varied between recordings (`docs/measurements/device-feasibility.md`). Never mix it with XrTime. The core converts each frame's time when it is captured, with `MLTimeConvertMLTimeToSystemTime`.
- Android sensors are documented as CLOCK_BOOTTIME (MONOTONIC plus time spent suspended). On ML2 the headset IMU's are MLTime instead: over 10 minutes its offset (29.87 s) and drift (5.3 ppm) were those of Camera2's MLTime, and converted with `MLTimeConvertMLTimeToSystemTime` every batch arrives 6.4 ms or more after its newest sample, also after a sleep (25 s, USB in) and a reboot, which changed the offset to 7.98 s. The conversion takes about 1 µs. A real suspend is untested. Camera2 reports the timestamp source UNKNOWN.
- Unity time has no documented mapping, so it is logged against MONOTONIC every frame.
- `MLTime.ConvertSystemTimeToMLTime` in SDK 2.6.0 has a nanosecond bug, so avoid it.
- The SDK wrapper evaluates eye poses at the *next predicted display time* in app space, not at the sample time (`MagicLeapEyeTracker.cs:166-167`).

## 3. Origin

ml2rec is a refactor and expansion of earlier internal ML2 capture code, moved into its own project so it is easier to maintain. v0.1 carries over that code's features (eye gaze and RGB/MR capture, with time sync), rewritten to this design and to the rules in `AGENTS.md`.

## 4. Library design

### 4.1 Principles

1. **Record raw, compute later.** The headset only captures and timestamps. Sync, projection, event detection and quality reports run offline in Python.
2. **One clock.** Every sample carries `t_ns` (CLOCK_MONOTONIC), converted at capture, plus its raw source time and the name of the source clock. `t_ns` is also the order in which records are read back. Other clocks are linked through **time-pair streams** (Aria): rows of (`monotonic_timestamp_ns`, `domain_timestamp_ns`), one stream per domain. A peer and a round-trip time come with external sync, which is not built.
   - Today that stream only holds the 1 Hz anchors between MONOTONIC, BOOTTIME, XrTime, Unity realtime and UTC.
   - A later LSL link, UDP ping or host PC writes the same rows, so the reader converts any domain by interpolating between the two bracketing pairs.
   - UTC is an anchor only, never used for durations.
3. **Timestamps say what they mean** (Aria).
   - Streams say what their timestamp marks in a `timestamp_meaning` tag, and each video frame says it in `capture_time_source` (centre of exposure, or the sensor timestamp). A time offset per stream, filled in by validation, is not built.
   - Image frames carry capture, arrival and write times.
4. **Every stream follows one contract.** A stream module declares:
   - a fixed stream name;
   - a schema with its own ID and version, and with each field's name, type and unit;
   - the permissions and OpenXR features it needs;
   - known conflicts;
   - nominal rate and estimated bytes per second;
   - its configuration options.

   It implements start, stop, sampling and health counters. Adding a sensor means adding one class and its registry entry (section 4.6), with no change to the core or to the C interface. Schemas only grow: readers match fields by name, tolerate added fields, and fail loudly on a type change (Aria's DataLayout rule).
5. **Every stream is optional; presets are tested starting points** (Aria's recording profiles). A recording records only the streams its config enables (section 4.6).
   - The library ships named JSON presets (`registry/presets.json`); each records which streams run, with which options, and what was measured of it. None is measured as a preset yet.
   - Any other combination is allowed. It goes through the dependency resolver, the budget check and the conflict check, and is marked as untested until a device run measures it.
   - The file stores the preset name and the fully resolved config (`config_json`). Not built: a health check that compares the recorded streams with the preset.
   - A change mid-session (for example, exposure) is to be journalled as a new config event with its `t_ns`. Nothing changes mid-session yet.
6. **The library owns the cameras; it reads the other sensors beside the app.** Apps read live samples from it instead of opening the eye tracker or the camera themselves. A camera has one client at a time, so cameras stay exclusive, and conflicts are checked in one place. Tier B sensors (hands, controller, facial expression, markers, scene mesh, magnetometers) are not owned: the native core makes its own read-only clients next to the app's, so the app keeps using them as it would without ml2rec. There is no live access to tier B samples through the library. Whether the runtime allows a second client is checked per stream in the v0.2 survey.
7. **Apps log through the same pipe.** Marks and spans go through the same clock and writers. Custom tabular streams are not built.
8. **Valid flags per field, and where each value came from** (Aria).
   - Every eye field gets its own valid flag, and ML2's raw confidence is kept as is.
   - Which fields are measured, derived, constant or not produced is in the measured table for SDK 2.6.0 (`docs/measurements/device-feasibility.md`), not in the file; a `units_unverified` stream tag lists the fields whose units the SDK does not document.
   - Thresholds are applied offline, never at capture.
9. **Fail loudly.**
   - Each stream reports its state: waiting while its source opens and for its first sample, late (no sample 10 s after its source began to open for a camera, 5 s for a caller's video, the larger of 2 s and 3 periods for the rest, with a `first_sample_late` event; event streams and those the recorder writes itself are exempt), running (only while its source is ready), lost (no sample for the larger of 2 s and 3 periods), unavailable (skipped at the start for a missing permission) or failed, with a reason. Each change of a source is in the file as a `source_state` event (`docs/format.md`). Start refuses missing consent, under 256 MiB of free storage, or a configuration over the encoder budget. A stream whose permission the app does not hold is skipped: it stays in the file, empty, `unavailable` with the reason from the start, and the recording goes on; ml2rec adds nothing to the app's manifest. `ml2rec check` warns on a skipped stream and fails one that should have recorded and did not.
   - Live counters (rate, gaps, drops, the writer's backlog) are exposed to the app and written to the `stats` stream; duplicates are counted offline by `ml2rec check`. The sample app shows them as a green, orange or red light per stream (Aria Studio does the same).
   - A stream that goes silent raises a warning; it is never quietly empty.
   - The offline health check is part of the core (section 4.4).
10. **Survive the device.**
   - VRS's background writer flushes records older than a cutoff about 2 s behind now, so late camera frames still land in order. Writes use a 128 KiB stdio buffer flushed at least once a second so a process kill (`SIGKILL`) loses at most about 3 s (the 2 s cutoff plus up to 1 s buffered), while `fsync` runs every 10 s (followed by `POSIX_FADV_DONTNEED` to keep page cache bounded) and on part rollover and stop, leaving at most about a 12 s sudden power-loss window.
   - File tags are written at start, and a JSON sidecar is finalised at stop.
   - A pause or a loss of focus is a gap in the same file, not the end of the session: the time pairs are written at both ends, every video starts again with a keyframe, and a camera lost meanwhile is reopened. Taking the headset off while it stays awake is no gap: every stream goes on, and the calibration stream records the fit. A sleep of the headset ends the file, at once and without waiting for the cameras, and the file and `session.json` say so; with the session option `resume_after_sleep` the recording goes on in the next file of the folder (decision 16).
   - A stop waits at most 2 s for the cameras to close: after a sleep the mixed reality camera took 7.9 s. They close one after the other, CV first: closed side by side, the mixed reality camera took 2 s or more, against 0.25 s after CV. One still closing is noted in the events stream, and the next camera to open waits for it. File close waits at most 10 s on a stalled disk (`ML2REC_ERR_CLOSING`, `session.json` set to `closing` if writable), while the close finishes in the background.
   - After a crash, VRS rebuilds the missing index by scanning and reports a truncated last record. VRS's auto-chunking splits files every N GB.
   - `DiscardAsync()` deletes the recording, in progress or stopped. It is the counterpart of Aria's privacy switch.

### 4.2 Device side (Unity package)

As built, in the namespace `Ml2Rec` (`docs/api/csharp.md`):

| Component | Job |
|---|---|
| `Recorder` | One recording: consent, tags, configuration, start (into a session folder or a path), stop, discard; events; live gaze and frames; stream stats and the writer's health. After a sleep with `resume_after_sleep`, the next file of the folder |
| `RecorderDriver` | The `MonoBehaviour` that calls `Recorder.WriteFrame` once per frame, passes on pauses, resumes and focus changes, keeps the headset awake while recording, and stops at quit; raises `GazeArrived`, `StreamChanged`, `EndedBySleep`, `Faulted`, `ThermalAlert` and `LowMemory` |
| `RecordingConfig`, `ResolvedConfig`, `RecordingConfigAsset`, resolver | Presets, the builder, JSON and the Inspector asset; what a config records, checked against the registry (section 4.6) |
| `Ml2RecFeature` | The OpenXR feature that hands the runtime to the native core and asks for the extensions it needs |
| `Clock`, `WorldSpace`, `Coordinates`, `Permissions` | The recording's clock and the predicted display time; Unity positions into `world`; Unity and OpenXR axes; runtime permissions |
| Native core (`libml2rec.so`) | C++: the VRS writer (vrslib cross-compiled for Android x86-64), per-stream bounded queues, the hardware H.265 encoder (`AMediaCodec`), and native capture: Camera2, the headset IMU (`ASensorManager`), and the OpenXR streams through the handed-over runtime (section 4.5). The time pairs and the Unity frame ↔ MONOTONIC tuple are written here. C# reaches it through a thin `extern "C"` shim (`docs/api/c.md`); per Unity frame, one call records that frame and makes no runtime call; image buffers go native to native, never through C# |
| Events API | `Mark(name, payload, t_ns)`, `BeginSpan` / `EndSpan`. Trials are spans the app defines; the library doesn't know what a trial is |
| Live access | `TryGetLatestGaze` (a struct copy with no allocation), the `GazeArrived` event, and `TryGetGazeAt(t_ns)`, which interpolates a short gaze ring to any time, such as a video frame's capture time. Video: CPU frame leases for RGB CV both without MR (via a Main reader) and alongside MR (via `camera2_fanout`); the app may own Main instead, and then the library records CV only (decision 7) |
| Recorder sample | A recorder on a world-space panel: pick a preset or a config asset, start, stop, discard, see what is wrong while it records and a light per stream; also driven over adb (`Samples~/Recorder`) |

Not built: a calibration block per sensor in one shape (label, serial, model name and parameters, `T_head_sensor`, time offset, valid radius, size), which only sensors with a fixed calibration need, since RGB intrinsics and pose go per frame; the optional modules (gaze validation tasks, section 5; a remote console; an LSL link), each its own decision; stream modules for the rest of the section 2 table.

### 4.3 Session: one VRS file plus derived folders

```
<UTC>_<app>_<session-label>/
  recording.vrs     every stream, raw and app-defined, in one file (Aria's video.vrs)
  recording_2.vrs   after a sleep of the headset, with resume_after_sleep: the recording goes on here
  session.json      sidecar for listing sessions without opening VRS: versions, preset, and each file's
                    streams, counters and status
  derived/<product>/            written offline, as in Aria's MPS outputs: check/ (summary.json with the
                                version, PASS/WARN/FAIL and the messages; drops.csv) and tables/
```

This is the Aria pilot dataset's pattern: one raw recording, then one folder per derived product, each keyed by the same device-time column.

**How the old manifest maps onto VRS.**
- **File tags:** device id; OS, Unity, library and app versions; the requested and the resolved config, with the preset name; consent and protocol; `device_type = "MagicLeap2"` (`docs/format.md` lists them all). The SDK version is not tagged.
- **Stream tags:** each stream's label, source clock and, where it helps, timestamp meaning, raw clock, frames and fields whose units are unverified. A time offset, field provenance and calibration per stream are not built.
- **Configuration records:** sensor settings. A change mid-session becomes a new configuration record.
- **The journal** becomes an event stream.

**Record formats** follow VRS RecordFormat:
- each record is a sequence of content blocks: `data_layout`, then `image/jpg`, `image/png`, `image/raw`, `image/video` or `audio` (Opus). Built: `data_layout`, and `image/video` for RGB;
- image size and pixel format come from VRS's DataLayout Conventions fields in the configuration record;
- record time is `t_ns` (MONOTONIC) in seconds.

**Layout policy** (settled, decision 4; revised 2026-11-29).
- **Our own layouts, shaped to what ML2 provides.** Each stream has one ml2rec layout, specified in `docs/format.md` and versioned on its own. There are no fields that ML2 never fills.
- **VRS's own pieces are kept:** its standard stream class IDs, and its DataLayout conventions for image size, pixel format, codec and key frames, which VRS's video handling relies on.
- **Labels** are snake_case and say their units (`_ns`, `_m`, `_px`, `_rad_per_s`); transforms are named `T_a_b` (mapping b into a) with `_txyz_m` and `_qxyzw` parts.
- **Frames:** `head` is OpenXR's VIEW space, `world` is an OpenXR reference space of the library's own (decision 21), the app's space is linked to it in the `world_space` stream, and `mlworld` is Magic Leap's perception world. Poses are stored as the runtime gives them, right-handed; nothing is converted to Unity's left-handed frame, and positions an app gives in Unity coordinates are converted to `world` before they are stored.
- projectaria_tools is not a target (settled 2026-11-29): it is not used to read ml2rec data. The layouts borrow Aria's naming habits, not its field sets.

**Stream map.**

| ML2 stream | VRS stream class (ID), flavor | Record format | Layout |
|---|---|---|---|
| RGB CV | `RgbCameraRecordableClass` (214-n), `magicleap2/rgb_cv` | data_layout + image/video (H.265) | `ImageConfig`, `ImageData`: capture, raw and arrival times, exposure, key frame, per-frame intrinsics and distortion, `T_mlworld_camera`, the head pose in `world` and in `mlworld` at the exposure time (decision 18) |
| MR composite | `RgbCameraRecordableClass` (214-n), `magicleap2/rgb_mr` | same | same |
| World cameras ×3 | `SlamCameraData` (1201-1..3) | data_layout + image/video or image/raw grey8 | image layouts plus exposure stream index (not built) |
| Eye cameras ×4 | `EyeCameraRecordableClass` (211-1..4) | data_layout + image/raw grey8 | image layouts (not built) |
| Depth, confidence, flags | `DepthCameraRecordableClass` (209-1..3; sibling streams with identical timestamps) | data_layout + image/png grey16 mm, or image/raw | image layouts plus range mode (not built) |
| IMU, magnetometer | `SlamImuData` (1202-n), `SlamMagnetometerData` (1203-1) | data_layout | m/s², rad/s, tesla; raw sensor time kept; an IMU batch's record time is its newest sample's (decision 22). The magnetometer is not built |
| Microphones | `StereoAudioRecordableClass` (231-1) | data_layout + audio (Opus) | per-block capture time and sample index (not built) |
| Eye gaze | `GazeRecordableClass` (373-n), `magicleap2/eye_gaze` | data_layout | `EyeGaze`: tracker and query times; combined gaze, left and right eye poses with confidence; openness, eye-in-skull position and pupil diameter per eye; fixation point; the gaze in the world |
| Gaze behaviour | `GazeRecordableClass` (373-n), `magicleap2/gaze_behavior` | data_layout | `GazeBehavior` |
| Head pose | `PoseRecordableClass` (371-n), `magicleap2/head` | data_layout | `HeadPose`: `T_world_head` at evenly spaced past times, velocities, OpenXR location flags |
| Rendered pose (off by default) | `PoseRecordableClass` (371-n), `magicleap2/rendered` | data_layout | `RenderedPose`: the views the app submitted to `xrEndFrame` |
| Hands | `PoseRecordableClass` (371), `magicleap2/hand` | data_layout | 26 joint poses, radii, validity (not built) |
| Controller | `ControllerRecordableClass` (305) | data_layout | (not built) |
| Face blend shapes | class to choose | data_layout | (not built) |
| Device status | `EventRecordableClass` (320-n), `magicleap2/device_status` | data_layout | `DeviceStatus`: battery, thermal status, dimmer, free storage; NaN or -1 where the device says nothing |
| Time pairs | `TimeRecordableClass` (285-n, one per domain), `magicleap2/time` | data_layout | `TimeSyncConfig` (domain), `TimeSyncData` (`monotonic_timestamp_ns`, `domain_timestamp_ns`) |
| Mesh | `MeshRecordableClass` (374) | data_layout + custom (PLY bytes) | (not built) |
| Calibration and fit | `EventRecordableClass` (320-n), `magicleap2/calibration` | data_layout | `Calibration` |
| The `world` space and the app's space in it | `EventRecordableClass` (320-n), `ml2rec/world_space` | data_layout | `WorldSpace` (decision 21) |
| Markers, anchors, localization | `EventRecordableClass` (320) / `PoseRecordableClass`, own flavors | data_layout | (not built) |
| Unity frame timing, stats, app marks and spans | `EventRecordableClass` (320-n), `ml2rec/unity_frame`, `ml2rec/stats`, `ml2rec/events` | data_layout | `UnityFrame`, `Stats`, `Event`. App streams through `ManualDataLayout` are not built |

**What stays ours, and why:**
- **Honest device type.** `device_type` stays `MagicLeap2`, and no flavor claims an Aria device.
- **Calibration:** ML2's RGB intrinsics change frame to frame, so they are per-frame fields. A tag of our own (`ml2_calib_json`) for sensors with a fixed calibration is not built.

**Conventions:**
- Transforms are named `T_a_b`, mapping b into a.
- Quaternion order is written into every field name (`qxyzw`).
- A pixel coordinate is the centre of a unit square.
- Unity's left-handed frame is never stored. Poses keep OpenXR's right-handed frames.
- No invented "between the eyes" frame. Gaze stays in the head (VIEW) frame, with every transform logged.

### 4.4 Offline side (Python package)

- **Reader:** built on pyvrs. The API is modelled on projectaria_tools' data provider:
  - `get(stream, t_ns, domain, BEFORE | AFTER | CLOSEST)`, with Aria's defined behaviour before the first sample and after the last;
  - `iter_all()` returns every stream in `t_ns` order, with options to trim the start and end, subsample, and pick streams;
  - one table per stream, with CSV, npz and Parquet export, and interpolation of any column to other times (`ml2rec.sync`);
  - `sample.t(domain)` for monotonic, boottime, xr, unity and utc; later `sync:<peer>`. A receipt-time domain is not built;
  - a session folder that went on after a sleep reads as one timeline (`ml2rec.Session`).
- **Sync:** resample any stream onto another's timestamps. Continuous signals are interpolated (rotations by slerp), discrete ones use as-of lookup. Other domains convert through the time-pair stream.
- **Geometry:**
  - camera models: radial-tangential pinhole for RGB (built), and later for depth, fisheye for the world cameras;
  - `project()` returns NaN plus a flag when a point falls outside the image or field of view, as Aria's does;
  - the RGB camera's model per frame, since its intrinsics change;
  - pose chains;
  - the gaze point in the RGB videos, at the vergence distance (built, not yet verified on the headset); gaze ray intersection with the mesh or depth comes with those streams.
- **Health check, part of the core:** `ml2rec check <recording or folder>`, modelled on Aria's VRS health check.
  - **Thresholds:** named, versioned JSON threshold sets; exit codes 0 PASS, 1 WARN, 2 FAIL.
  - **Drops and timing:**
    - expected count measured from the first sample;
    - a drop is a gap more than 1.2× the period;
    - a rate more than ±10% off the nominal one is an error;
    - samples missing at the start and the end, and samples whose times are far from when the core got them.
  - **Short clips:** looser bands for sessions under 60 s.
  - **Expected gaps** are counted separately from drops: the app's pauses and losses of focus, the eye tracker's samples while the headset is off the head (where its unusable gaze is not judged either), the sleeps between the files of a session, start-up.
  - **ML2 additions:**
    - gaze duplicates, because the API returns only the latest sample;
    - clock-anchor residuals;
    - write lag.
  - Not built: a comparison of the recorded streams with the preset, and gaze accuracy and precision from the validation module.
  - **Output:** `summary.json`, and each gap in `drops.csv`.
- **Viewer:** Rerun, written new for this project, with Aria-style options (`--streams`, `--subsample`, `--skip-begin/end`). It shows gaze reprojected on images, 1D plots, and a 3D view of the head path, gaze rays, the rendered views and the cameras; the mesh comes with its stream. Each MP4 export (`ml2rec export-mp4`) writes a frame-to-`t_ns` table.
- **Later, if needed:**
  - an EgoBlur pass on RGB and world frames before data is shared.

### 4.5 Performance (a hard requirement)

**The budget.**
- ML2 has 4 Zen 2 cores (8 threads), shared with Unity rendering at 60 Hz (16.7 ms per frame) and with the ML runtime's own perception stack.
- It has a 256 GB disk and an operating range of 10–30 °C.
- The logger must not drop app frames, starve perception, or overheat the device.
- The ML SDK is a C API plus OpenXR extensions, and the Unity SDK is a C# wrapper around them. The wrapper is where the cost hides.

**What the SDK 2.6.0 wrappers do** (checked in the installed source):
- **MLCamera.**
  - If anything subscribes to the main-thread `OnRawVideoFrameAvailable`, the wrapper does three things per frame:
    - allocates a new managed `byte[]` for every plane;
    - copies the pixels with `Marshal.Copy`;
    - dispatches the frame to the main thread.

    (`Bindings/MLCameraBaseNativeCallbacks.cs:158-185`, `Bindings/MLCameraBaseNativeStructs.cs:315-344`.)
  - `OnRawVideoFrameAvailable_NativeCallbackThread` delivers the same frame on the camera thread, with `DataPtr` (the native buffer) and no copy, as long as nothing subscribes to the managed event.
- **Pixel Sensor** (world, depth and eye cameras).
  - The low-level `unsafe GetSensorData(..., out XrPixelSensorFrame*)` exposes the native frame (`PixelSensors/MagicLeapPixelSensor.cs:177`).
  - The convenience API copies into a NativeArray, optionally flips it, and returns metadata as a new managed array on every call.
- **Audio.** `MLAudioBuffer` allocates a new `float[]` and copies for every buffer (`APIs/Audio/MLAudioBuffer.cs:158-161`).
- **Low-rate OpenXR reads** (eye tracker, calibration, face, head, controller, hands) are struct copies of a few hundred bytes at 60 Hz. Their cost is call overhead and any per-call allocation, not bandwidth.

**Rules:**
1. **Pixels and audio samples never enter managed memory.** They go from the SDK's native buffer to a native encoder or the VRS writer, with at most one copy, inside the callback.
2. **The native core does the heavy work.** The native core is C++ in the same `.so` as the VRS writer. It owns encoding, per-stream queues and writing, on its own threads. C# owns configuration, lifecycle and control, not data access. The core reads the low-rate OpenXR streams itself, through the runtime handles an OpenXR feature hands over.
3. **No managed allocation per sample in steady state.** That means preallocated buffers and structs, and no strings, boxing or LINQ per sample. A test reads the GC allocation counters over a minute of recording and fails if the capture path allocates anything.
4. **The main thread does only what must happen there,** and makes no runtime call per frame. Budget: ≤0.5 ms per frame, measured.
5. **Go native where the wrapper can't avoid copies:**
   - the ML C camera API or Camera2 NDK, which also gives the CentreOfExposure timestamp tag;
   - OpenXR extensions called from native code through `xrGetInstanceProcAddr`, handed over by a C# `OpenXRFeature` hook;
   - AAudio for microphones;
   - `ASensorManager` for the IMU and the other Android sensors.
6. **Never block a sensor callback.** Each stream has a bounded queue; when it is full, the frame is dropped and counted, and the count feeds the health check.
7. **Every preset is measured on the device.**
   - Measured: CPU per core, main-thread time, app frame rate, temperature over 30 min, write MB/s, queue depth, drops. No preset is measured yet (desk component runs are in `docs/measurements/desk-2026-12-03.md`).
   - Before a release, the default preset (`cv_mr`, the heaviest in v0.1) is run for 30 min. The target is its full frame rate with no recorder drops; it is a target, not a gate: the release says what the run measured. The other presets ship on their shorter runs. Each preset file says what was measured, and for how long (decision 19).

**Background recording** (direction agreed 2026-11-30, built, decision 20). Each step's details are settled when it is built. The recorder runs behind the main app, so it aims for few wakeups, few copies and no runtime calls on the main thread, without lowering its own quality.

- **Sampler thread** for polled and queryable streams (gaze, head pose): wakes every 2 ms while the eye tracker is recorded, whatever else is, so that the recorded rate is the tracker's (revised 2026-12-01). Sleeping until the next sample is due was built, measured (table below) and removed: it saved 2 % of one core.
- **Sensor thread** for pushed sensors (headset IMU and the other Android sensors): writes batches.
- **Drain threads** for encoded video, and their own threads for blocking image sensors and audio.
- **Pose threads,** one per video stream (2026-12-02; on the desk on 2026-12-03 they gave the same poses as the lookup on the callback, each ready before the encoder took its frame: `docs/measurements/desk-2026-12-03.md`; a worn run is still to come): each looks up its frames' camera and head poses at their exposure times, which the runtime answers up to 400 ms back. A lookup on the callback thread could stall it past the drain's 200 ms wait for capture metadata, and the frame was lost.
  - The camera's callback hands the metadata to the matcher at once, and queues the frame's times and the epoch of `world` for the pose thread (lock-free, 8 frames).
  - The drain thread waits up to 10 ms for a lookup under way, and not at all after such a wait was in vain, until a result comes again (a stalled runtime). A frame whose poses are not looked up by then, or that found the queue full, has NaN poses. A pose in `world` is NaN too if `world` changed (a new OpenXR session, a recentre) after the frame arrived; replacing the app's space changes nothing.
  - At stop the log counts each outcome: queue full, not ready, `world` unknown, Magic Leap failed, space changed.
- **No collector thread:** streams batch at the source and write to VRS directly.
- **Time:** raw time is always kept; IMU times are MLTime and are converted as the batch arrives (decision 22).

Tested on the headset (throwaway prototype and sensor tests, one headset, runs of 25 s to 3 min):

| Test | Result |
|---|---|
| Sampler against 2 ms polling, gaze and head | eye thread 3.66 to 2.08 % of a core, 466 to 173 wakeups/s; native `write_frame` p99 0.032 to 0.009 ms; no gaze or behaviour sample missing in either |
| Gaze behaviour read only when new gaze arrives | loses about 8 % of its samples; reading it on every poll loses none |
| Encoder wait of 100 ms instead of 10 ms, CV and MR | drain threads 366 to 187 wakeups/s, no drops; the frame-accuracy test was not rerun |
| IMU records: per batch against per sample | 0.36 against 0.53 % of a core |
| Whole-headset CPU | no measurable change |
| Headset IMUs, pressure and light together, 3 min | IMUs 1024 Hz with none missing; pressure 3.6 Hz; light 4 Hz |
| Headset magnetometers | no data; the driver asks for calibration |
| Gyroscope against head pose, 90 s of head turns, worn | delay 0.2 ms, 99.95 % of the turning explained; coherence above 0.99 to 15 Hz, 0.8 at 20 Hz, none from 40 Hz: the head hardly moved there, so it does not show whether head poses at 500 Hz hold more than noise |
| IMU clock | MLTime; drifts 1 to 17 ppm against CLOCK_MONOTONIC |
| Rendered pose | Unity submits exactly the `xrLocateViews` poses (1,498 frames); a hook on `xrEndFrame` can record them; a head-pose query matches their orientation, with a position difference of 0.24 mm median, 1.9 mm worst |

Open: whether a Unity frame's recorded display time is one frame early; whether past head poses are real samples or interpolated (the head turns too little above 20 Hz to tell); long runs, rare stalls and heat. ML2 gives no warning before a sleep: the app hears a pause, as for the home menu, and only the jump of CLOCK_BOOTTIME against CLOCK_MONOTONIC at the resume tells the two apart. What a real suspend does to the cameras and the process is not measured yet. Nor is whether a camera is taken away while the app is in front, by ML2's own capture or Device Stream: only a camera lost during a pause is reopened, at the resume; one lost in front stays Failed, which its stream's state tells the app.

**Storage I/O and flash wear.**
- **Buffering and sync cadence.** `CheckedDiskFile` buffers VRS writes through a 128 KiB stdio buffer flushed to the OS page cache at least once per second (merging small records into sequential 128 KiB writes without syncing the disk). `DiskSyncThread` calls `fsync` every 10 s (360 syncs/h instead of 3,600) plus on part rollover and close, followed by `posix_fadvise(POSIX_FADV_DONTNEED)` so clean append-only pages do not accumulate in page cache. VRS writes records sequentially, splits parts at 4096 MB, and updates headers/index only on close; `SessionFolder` writes `session.json` only at start, sleep rollover, stalled close (`closing`), and stop. No other recording path writes continuously to flash.
- **Write volume and endurance.** Sequential buffered appends with 10 s `fsync` avoid the frequent small syncs that drive SSD write amplification; for `cv_mr`, the 30-minute rollover run measured 2.67 MB/s median (~9.6 GB/h) with `ml2rec-sync` at 1.18 ms/s (`docs/measurements/device-2026-12-05.md`), while lighter presets remain to be measured in full (section 4.5, rule 7). Stretching `fsync` further widens the sudden power-loss window for little wear reduction; when lower write volume is needed, choose a lighter preset (`cv_only`, `gaze_only`) or lower the video bitrate.
- **Free space and external USB storage.** Keep generous free headroom (for example 20–30 GB on ML2's 256 GB NVMe SSD) so FTL garbage collection does not raise write amplification or tail latency; the core enforces a 256 MiB preflight at start, warns below 512 MiB and stops capture below 128 MiB. Recording directly to an external USB-C drive is not recommended: although ML2's USB-C port supports OTG host mode, Android 10 (API 29) blocks native POSIX writes to external volume roots (leaving at most the app-private `getExternalFilesDirs` path, [unverified] on ML2 OS 1.12.0), FAT32's 4 GiB − 1 B file limit conflicts with 4096 MB rollover (exFAT is required), and occupying the single USB-C port prevents charging and wired adb while risking mid-session `EIO` from cable movement. For long offline studies, record to internal NVMe and offload to an exFAT drive between sessions.

**Encoding, and whether to use VRS `image/video`.**
- **Video codecs save a lot of space.** H.264/H.265 code each frame against its neighbours, which typically makes them several times smaller than JPEG at similar quality [to measure on ML2 frames]. Only video brings all seven image streams within the disk budget. Raw world cameras alone are 93 MB/s.
- **But only a hardware encoder makes them cheap, and ML2 has one.** The ML2 media-codecs guide (https://developer-docs.magicleap.cloud/docs/guides/features/media-codecs/, version 11 Nov 2025) lists:
  - **AMD hardware encoders:** H.265 and H.264, each for 1×4K60, 2×4K30 or 8×1080p30 streams.
  - **A shared session limit:** "(4x) encode/decode sessions of 1080p@30fps + (1x) encode/decode session of 4K@30fps". Decoders count against it. On the headset 12 encoders started at once at 1080p and 4 at 4K, the most tried, so no limit was found. They were started, not run at full rate, so a preset must still be measured.
  - **Software codecs:** H.264 encoding up to 2048p, VP8 and VP9. There is **no software H.265 encoder**, so H.265 means the AMD hardware or nothing. Software encoding on the rendering CPU is never an option for us.
  - **Audio:** the platform has FLAC and AAC encoders but no Opus encoder. That doesn't matter: audio is encoded in software inside our native core (see "Audio" below).
  - The guide doesn't say how to use the encoders; it is standard Android `MediaCodec`, as described next.

**How the native core drives the AMD encoder** (NDK `libmediandk`, all available at API 29):
1. **Create** an encoder with `AMediaCodec_createEncoderByType("video/hevc")` (or `"video/avc"`). Check `AMediaCodec_getName` (API 28+) to confirm it is the AMD hardware codec and not a software one. Log the name in the stream tags.
2. **Configure** an `AMediaFormat`:
   - width, height, frame rate;
   - colour format: NV12 / `COLOR_FormatYUV420Flexible`;
   - `i-frame-interval` = 1 s;
   - bitrate mode: VBR with a bitrate set per preset (the codec advertises VBR and CBR only; API 29 has no QP keys);
   - `prepend-sps-pps-to-idr-frames` (API 29), so every keyframe can be decoded on its own. If the AMD codec ignores this key, prepend the stored codec-config buffer ourselves.
3. **Feed it, one of two ways:**
   - **Buffer input:** copy each native camera frame into `AMediaCodec_getInputBuffer`. That is the one allowed copy. Grey world and eye frames become the Y plane, with the UV plane filled with 128 once.
   - **Surface input:** `AMediaCodec_createInputSurface` gives an `ANativeWindow` that a Camera2 NDK capture session can render into directly, with zero CPU copies. This works only for the RGB camera and only on the Camera2 path. Magic Leap's Camera2 vendor tags (`ml_camera_vendor_tags.h`) list per-frame intrinsics and the CentreOfExposure time in each capture result; both arrive on the headset with every frame. RGB uses this path (decision 5).
4. **Drain** on a drain thread with `AMediaCodec_dequeueOutputBuffer`. Each output is Annex-B NAL units, a presentation time, and flags (key frame or codec config). Write each one as a VRS `data_layout + image/video` record:
   - the codec goes in the content block (`image/video/codec=H.265`);
   - the frame's own `t_ns`, keyframe timestamp and keyframe index go in the data layout, following VRS's conventions;
   - frames are matched back to their capture metadata through the presentation time, which we set to the capture `t_ns`/1000.
5. **Never block the camera callback.** If the codec has no free input buffer, drop the frame and count it. The frame's poses are looked up on the stream's pose thread, not in the callback.
6. **Stop and recover:** at stop, signal end-of-stream and drain the codec. After a crash, everything up to the last keyframe and the frames after it are still decodable. Draining must never block Unity's main thread.

**Encoding does not move frames in time, but it can break the frame ↔ metadata link.**
- A frame's time is its capture timestamp from the camera hardware (CentreOfExposure). It is taken before encoding.
- Gaze-to-frame sync uses only that time. When the encoder finishes, or when the record is written, plays no part.
- So hardware encoding adds no sync error by itself. What can go wrong is pairing an encoded frame with the wrong capture metadata, which shifts every later frame by one or more. Four rules prevent it:

1. **Match by presentation time, never by order.**
   - Each input frame's presentation time is set to its capture `t_ns`/1000 µs, and its full metadata waits in a small table keyed by that value.
   - Each output buffer looks up its own entry. A frame the encoder skipped shows up as a missing key, so it is counted as a drop and nothing shifts.
   - The VRS record time is the capture time, not the output time. The encoder's delay (a few frames) sits well inside the writer's 2 s cutoff.
2. **No B-frames.**
   - B-frames make output order differ from capture order.
   - Set `max-bframes` = 0 (an Android API 29 key) and use a low-latency profile.
   - Checked on the headset: output presentation times are exact and strictly increase.
3. **A keyframe at every start.**
   - Request a sync frame (`request-sync`) at session start, after resume, and after any reconfiguration, so no frame depends on one from before a gap.
   - Each record carries its keyframe timestamp and index, so readers decode from the right keyframe.
4. **Tile only simultaneous frames** (no stream is tiled yet).
   - Cameras are packed into one encoded image only when their capture times agree within a set tolerance (for example 1 ms).
   - Each tile keeps its own capture time in the data layout.
   - Otherwise the streams get separate sessions or another encoder.

**Readers must decode properly.**
- A P-frame is a difference against earlier frames; it still shows its own capture instant, with compression error but no content from other times.
- A reader that seeks has to decode forward from the keyframe. Returning the nearest keyframe image instead would look like desync.
- The Python reader decodes sequentially and caches; its tests compare random-access decoding against sequential decoding frame by frame.
- MP4 exports are variable-frame-rate and always come with the frame-to-`t_ns` table, so playback at a nominal rate can't drift unnoticed.

**The frame-accuracy test (v0.0, and again in v0.3 for the tiled streams).** Point the RGB camera at a screen showing a frame counter and an ArUco timecode at 60 Hz. Record H.265 while also saving every 10th source frame as a raw copy. Pass if all of these hold:
- the presentation time of every output frame exactly matches its input;
- outputs = inputs − counted drops;
- every raw copy matches its own decoded frame by image similarity, and not a neighbour;
- the decoded timecode agrees with the capture `t_ns` within one display frame.

It passed for CV on the headset on 2026-11-29 and again on 2026-12-03 (`tools/device/frame_accuracy_check.py`; `docs/measurements/`). MR frames have no raw copy to compare with.

**The session budget.** Sessions, not pixels, are the scarce resource, and ML2's own MR capture or Device Stream may take one. The resolved configuration counts its sessions (`ResolvedConfig.EncoderSessions`), and both resolvers refuse configurations over the 5-session budget. Only sessions 1 and 4 below are built. A 30 fps layout that fits 4 × 1080p + 1 × 4K:

| Session | Content | Pixels |
|---|---|---|
| 1 | RGB CV, 1440×1080 H.265 | 1.6 MP |
| 2 (the 4K one) | world cameras ×3 tiled side by side, 3048×1016 | 3.1 MP |
| 3 | eye cameras ×4 tiled 2×2, 800×800 (when enabled) | 0.6 MP |
| 4 | MR composite (when enabled) | ≤1.6 MP |
| free | one 1080p session spare, for the system or a decoder | — |

Tiling is allowed only for frames captured at the same instant. Each tile keeps its own capture time in the data layout. Whether the three world cameras expose simultaneously is [unverified] (the v0.2 stream survey checks the capture times). If they don't, each world camera needs its own session, which breaks the budget at 30 fps.
- **What `image/video` costs:**
  - Random access needs keyframes: VRS stores keyframe time and index with each frame, and we plan a group of pictures of about 1 s.
  - Compression is lossy across frames. Aria accepts QP 22 for its tracking cameras.
  - Grey cameras must be fed to the encoder as YUV420 with constant chroma.
  - Per-frame timestamps live in our own data layout, never inferred from the codec.
  - pyvrs 1.2.2 returns `image/video` blocks as encoded bytes (checked in v0.0), so the Python reader decodes them with PyAV.
- **The encoder is chosen per stream from device measurements** (v0.0 for the v0.1 streams, v0.2 and v0.3 for the rest). The options, in order:
  1. AMD hardware H.265 (`image/video`), within the session budget. H.264 is not recorded for now (2026-11-29): it is larger at the same quality, and its encoder leaves the colours unspecified;
  2. libjpeg-turbo on a worker thread, for low-rate or overflow streams (not built);
  3. raw + zstd (not built).

  Depth always stays lossless (16-bit PNG, or raw + zstd).

**Audio: Opus, encoded in software in the native core** (settled 2026-11-29: no PCM; a fast software encoder is acceptable). Not built.
- **Why Opus.** VRS has `AudioFormat::OPUS` (`vrs/RecordFormat.h`) and ships an Opus compression handler: `vrs/utils/AudioBlockOpus.cpp`, a libopus multistream encoder, VBR, 96 kb/s by default. Aria Gen 2 stores its microphones as Opus in the same layout. So it is the one compressed format that VRS, vrsplayer, pyvrs and projectaria_tools all decode. AAC or FLAC would need a custom content block that none of them can play.
- **How.**
  - libopus (BSD, plain C, built for real-time voice on phones) is cross-compiled into `libml2rec.so`.
  - Microphone buffers arrive natively (AAudio, or the ML audio C API); the C# `MLAudioBuffer` path allocates per buffer.
  - Samples are cut into 20 ms frames (960 samples at 48 kHz, as in Aria's template), copied without blocking into a bounded ring in the real-time audio callback, and encoded on a dedicated worker thread.
  - Opus accepts 8, 12, 16, 24 or 48 kHz, which matches ML2's 16 kHz voice and 48 kHz capture modes.
  - Default 128 kb/s stereo (~58 MB/h, about 12× smaller than PCM), or 32–64 kb/s for mono voice. Set per preset; the encoder complexity is tunable.
- **Timing.**
  - Each record keeps Aria's per-block hardware capture time and sample index.
  - Opus has a fixed algorithmic delay (pre-skip). The reader removes it, so a decoded sample lines up with its capture time.
  - **The audio check (v0.3):** clap or tap in view of the RGB camera. Audio onset and video frame must agree within one frame. Also measure the encoder's CPU per preset.
- **Limit.** Opus is lossy. If a later study ever needs bit-exact samples, PCM is the only other format these tools read.

### 4.6 Configuration and dependencies

Every stream is optional, and a recording contains only what its config enables. But some data needs several sensors working together. The gaze point in RGB video, for example, needs gaze, head pose, RGB frames, per-frame intrinsics and the camera pose at each exposure, all on one clock. So dependencies are declared, checked before recording, and written into the file.

**Configuring a recording should be easy.** There are three equivalent ways:
- **A `RecordingConfig` asset** (ScriptableObject) in the Unity Inspector, with one section per stream: enabled, rate, resolution, encoder and so on.
- **A code builder:** `RecordingConfig.FromPreset("cv_mr").Disable(Streams.RgbMr).Set(Streams.HeadPose, "rate_hz", 120)`.
- **A JSON file** with the same schema, for adb-driven runs and presets.

The document (version 1):

```json
{"version": 1, "preset": "cv_mr", "main_camera_owner": "library", "outputs": ["gaze_ray_in_world"],
 "streams": {"rgb_mr": {"enabled": false}, "head_pose": {"rate_hz": 120}}}
```

A stream is recorded if it has an entry that does not say `"enabled": false`; options it leaves out have the registry's defaults. With a preset, the entries change the preset's. The resolver turns this into the **resolved** document: every stream with every option, what was added and why (`added`), the outputs (`outputs`: wanted, supported, unsupported with what they lack) and `warnings`. The core reads `version` and `streams` of it, strictly, and stores it whole.

**One config document reaches the core.** All three ways produce the same JSON document. After the resolver has run, C# hands the resolved config to the native core in a single call, and each stream class reads its own part. Adding a stream therefore adds no function to the C interface. The resolved document is stored in the file tag `config_json`, the requested one in `requested_config_json`. The core names the key when a value is wrong (decision 17).

The Inspector shows, live:
- the resolved stream list;
- the outputs this config supports;
- missing requirements and conflicts;
- the budget: encoder sessions, MB/s and GB/h, estimated from the registry. A measured CPU cost is not shown: no combination is measured yet.

**The registry** is one hand-written JSON file, `registry/registry.json` (decision 17). It describes every stream and every output. Each package ships a copy of it and of `registry/presets.json`; tests fail if a copy differs from the source, or if a native stream class disagrees with its entry.

| Key of a stream | Means |
|---|---|
| `description` | what it records; options, session options and outputs have one too |
| `vrs_class`, `flavor`, `source_clock` | what the native class says too (tested) |
| `options` | each with its type (`number`, `integer`, `choice` or `boolean`, which the Inspector shows as a checkbox), default and limits or choices (tested against the class) |
| `always` | in every recording, and cannot be switched off |
| `sensitive` | never switched on unasked |
| `needs_streams` | added with it |
| `needs_session` | a session option that must have this value, such as `main_camera_owner` |
| `same_options` | options that must equal another stream's, if that is recorded |
| `option_needs` | what an option needs when it is not at its default: session values (`session`), and streams it cannot be recorded beside, with the reason (`not_with`) |
| `permissions`, `openxr_extensions` | what it needs of the system |
| `rate_hz`, or `rate_option`: the option that is its rate | its nominal rate; a stream without one has none |
| `bytes_per_sample`, or `default_bits_per_pixel` for a video without a bitrate | for the budget |
| `encoder_sessions` | for the budget |

An output has `needs` and `improved_by`. The registry lists what can be recorded today. Live frames are the `rgb_cv` option `live_frame_interval_frames`. `tools/registry_doc.py` writes the configuration reference (`docs/configuration.md`) from the registry and the presets, and a test fails when the page differs from what it writes.

**Tier B in the registry (v0.2, not built).** Settled 2026-12-09.
- **Presets are tested configurations, not one per stream.** No preset is added: the three stay `cv_mr` (default), `cv_only` and `gaze_only`.
- **On in every preset:** hands, the controller and both magnetometers, as the IMU is. The magnetometers only if the v0.2 survey gets data from them. Hand tracking is a normal permission, granted at install: the app declares it, and without it the hands are skipped, named.
- **Off by default:** markers, facial expression and the scene mesh. A config adds them to any preset; each is tested once beside `cv_mr`.
- **Sensitive:** facial expression and hands, as RGB, MR and gaze are: data about the wearer's body. Markers and the mesh need a permission but are not sensitive.
- **A default-on stream that cannot record is `unavailable`, not failed.** Three states:
  - *not tracked* (the controller off or out of view, hands out of view): recorded as such; `ml2rec check` passes it;
  - *unavailable*: skipped at the start because the app lacks a permission the stream needs (hands without `HAND_TRACKING`). The start goes on, the stream records an `unavailable` state with the permission, its light is orange, and `ml2rec check` warns by name. A source that is there but gives nothing (no controller interaction profile in the app, no compass calibration) stays waiting, then late; a stream gets an `unavailable` state of its own during a recording only when its probe shows the cause;
  - *failed* (a source that worked and stopped): as for any stream.

**Three kinds of dependency**, declared in that registry, which both the Unity package and the Python package read, so the two sides can't disagree:
1. **Stream requirements** (capture time): a stream can't be recorded correctly without something else. RGB frame pose needs Perception Snapshots and the Unbounded tracking origin. Gaze in world coordinates needs head pose. MR composite needs Main owned by the library (decision 7).
2. **Output needs** (offline): a derived product needs certain streams and fields.
3. **Enhancers:** optional streams that improve an output (`improved_by`). Mesh or depth would give a true projection depth for gaze in RGB; neither is built, so the vergence point is used, and samples beyond ~1 m are flagged. No output has an enhancer in the registry yet.

**Capture-time data can't be recovered offline.** Examples: the camera pose per frame (`GetFramePose` only reaches about 500 ms back), per-frame intrinsics, and exposure-centre timestamps. When a wanted output needs one of them, it is recorded.

**The v0.1 outputs:**

| Output | Needs | Improves with | Capture-time items |
|---|---|---|---|
| Gaze ray in world | eye poses, head pose | — | head pose at the eye sample time; Unbounded origin |
| Gaze point in RGB CV video | gaze ray in world; RGB CV frames; per-frame intrinsics and distortion; `T_world_camera` per frame | mesh or depth (later tiers); otherwise the vergence point | frame pose looked up at the exposure time while the frame is captured (Perception Snapshots, Unbounded); intrinsics per frame; the head pose in `world` and in `mlworld` at the exposure time, which links the camera pose to the frame gaze uses (decision 18) |
| Gaze point in MR video | gaze ray in world; MR frames; MR intrinsics and pose | same | MR reuses the CV pose call, which returns a valid pose for MR frames; it is not checked against a real target |
| Live frame leases | RGB CV recorded by the library with `main_camera_owner` = `library` (decision 7) | — | — |
| Health check | whatever was recorded | — | — |

The registry lists the first three; live frames are an option of `rgb_cv`, and the health check needs nothing.

**The resolver** runs in the Inspector, at session start and in Python. It is one small function over the registry, written once in C# and once in Python. One shared file of cases (a config in; the resolved config or an error out) runs in both test suites, so the two cannot drift apart (decision 17).
- **Adds non-sensitive requirements automatically** and says why, for example "head pose added: needed by gaze ray in world". This covers settings and metadata such as frame pose, intrinsics and clock anchors.
- **Never auto-enables a sensitive stream** (RGB or MR video, the eye tracker, eye images, audio; from v0.2, facial expression and hands). The config fails with a fix hint instead, so turning on a camera or microphone is always explicit (decision 15).
- **Fails on conflicts,** such as MR requested while the app owns Main, or RGB marker tracking requested while CV is held. A stream switched off (`"enabled": false`) that another stream or a wanted output needs is a conflict too: it is never switched back on.
- **Warns** when an enhancer is missing.
- **Writes into the file** (file tags): the requested config, the resolved config with the reason for each addition, the outputs the recording supports, and the outputs it can't support, each with the piece that's missing.
- **The Python tools read that list.** `ml2rec` refuses to compute an output the recording can't support, and names the missing stream or field. A stream skipped at the start for a missing permission counts as missing, and the refusal names it and the permission (`ml2rec.sources.skipped_in`).

## 5. Validity: what the library guarantees, and what studies add

**Recorded automatically for every session:**
- the device id (Unity's `deviceUniqueIdentifier`), and the OS, Unity, app and library versions;
- per sample: raw source time, `t_ns`, and every field the API returns; arrival times for video and the IMU;
- per frame: exposure-centre time where available, camera pose at that time, full intrinsics and distortion, exposure and gain, SDK frame number, and a clean image with no overlay;
- the calibration and fit timeline;
- dimmer value, battery and temperature;
- health counters and clock anchors.

**Left to each study (the optional validation module helps):**
- the validation protocol and exclusion thresholds;
- trial structure;
- room lux and eyewear;
- consent and ethics.

**Gaze validation module** (not built). These are starting defaults; each study fixes its own thresholds before its first session.
- **Tasks:**
  - V1: 13-point head-locked grid over ±15° × ±10° at 1.5–2 m; 2 s per point, analysing 0.5–1.5 s.
  - V2: 9 points on a physical ArUco board at each depth used.
  - V3: five head oscillations while fixating one point. This measures accuracy under head motion and the residual sync lag.
- **Accuracy:** central median ≤1.0° is good, 1–2° is flagged, >2° means recalibrate.
- **Precision:** RMS sample-to-sample >1.0° with the head still is flagged.

**Sync budget.** Head turns reach ~90°/s, so pairing gaze to the nearest frame costs up to 1.5–3° in image space. The offline sync interpolates; the target is ≤5 ms residual, with a hard limit of 8 ms.

**Projection.** Assign gaze to regions in 3D, as the angle between the gaze ray and the region. This avoids camera parallax. Projection into an image uses a real depth: a mesh or depth hit first, then the vergence point within ~1 m, otherwise the sample is flagged. A fixed depth of 1.5 m errs by 3.8° at 0.5 m and 0.95° at 1 m.

**Rolling shutter** [unverified]. A frame's time is its centre of exposure. If the RGB sensor reads its rows one after another, rows away from the centre belong to a slightly different moment, and the error grows with head speed. No stream records it: the SDK calls the frame's other vendor times "not useful for applications". The moving-head projection test shows how much remains.

**Eye pose timing** (settled 2026-11-29, measured on the headset). Every gaze pose belongs to the tracker's sample time (`tracker_timestamp_ns`), whatever time it was asked for.
- The core asks for the poses at the moment of the poll, about 20 ms after the sample, and gets the newest sample in the head frame (VIEW space).
- Asking at the sample's own time returns the sample before it (one step, 16.7 ms, older), so the core does not do that.
- The runtime's gaze in the app space equals the head pose at the sample time times the head-frame gaze (median 0.04-0.11 deg; 0.48 deg with the head pose at the time of the poll). To place gaze in the world offline, interpolate the head pose to the sample time.
- A constant offset of a few milliseconds is not excluded.

**Privacy.** Eye data are biometric, and video and audio capture bystanders. ML2 policy requires notice, affirmative consent and a visible indicator whenever eye data leave the device.

## 6. Releases

Settled 2026-11-29. v0.0 is a feasibility stage, not a release, that lands as many small commits before the first public release; it is never one init commit. Each release ships the Python side of what it adds.

| Release | Deliverable | Done when |
|---|---|---|
| v0.0 | **Feasibility: measured** (`docs/measurements/device-feasibility.md`). VRS runs on ML2; the AMD encoder and Camera2 record CV and MR; the eye-pose rule and the eye-field table are settled. The production code is on `main`; the probes and test streams stay on the spike branch | Met 2026-11-29, by a 10-min recording of gaze + RGB CV (H.265) + MR (H.265) that opens in pyvrs, a mid-recording kill test, the frame-accuracy test (CV) and the measured table |
| v0.1 | **The first public release (MVP).**<br>Core: clock and time pairs, session lifecycle, VRS writer, presets, live health, events API, `DiscardAsync()`.<br>Streams: eye gaze (every field ML2 gives), calibration and fit, head pose, RGB CV and MR composite (H.265, per-frame intrinsics and pose), the headset IMU (1024 Hz), device status, app state and Unity frame timing.<br>Python: reader with time queries, sync, projection, `ml2rec check`, a rewritten Rerun viewer, MP4 export with a frame-time table.<br>Code: the features of the earlier internal capture code, rewritten to the AGENTS.md rules. Docs and AGENTS.md complete | The v0.1 preset runs 30 min at 60 fps with no drops. ≥54 unique valid gaze/s; RGB ≥29.5 fps with every drop counted; interpolated sync residual ≤5 ms; the reprojection error of tag corners is measured and reported against its targets (decision 23). A pause is recorded as a gap, and the headset taken off as a journal entry. `ml2rec check` passes a good file and fails a deliberately broken one. A new app can integrate by following the docs alone. Then tag v0.1.0 and, with approval, make the repo public |
| v0.2 | **Stream survey and tier B.** Open every remaining stream once, alone and beside `cv_mr` (to confirm the stream contract), and measure which combinations run together, including whether the world cameras expose simultaneously. Then markers, controller, hands, facial expression, scene mesh and both magnetometers, read beside the app (principle 6). Hands, the controller and the magnetometers join every preset; markers, face and the mesh are off by default; no new preset (section 4.6) | Each passes its start check and its scenario run beside `cv_mr` on the headset; the presets are measured again with the new streams (30 min only for the default preset, decision 19) |
| v0.3 | **Tier C:** depth, world cameras (tiled H.265), eye cameras, audio (Opus), MR extras, localization and anchors. Also `ml2rec blur` (EgoBlur) for sharing, with the world cameras (moved from v0.2, 2026-12-09) | Same as v0.2, within the encoder session budget; EgoBlur checked on a labelled set of ML2 frames |
| v0.4 | **External sync** (required): a two-way Wi-Fi ping and/or LSL writing to the time-pair stream, plus a multi-device session file. **Remote console**: a laptop dashboard for live health, start/stop and multi-device control. **Optional modules:** gaze validation tasks | Sync: a residual against a shared reference event (for example a flash seen by both devices) within a budget set when work on it starts; optional modules per module |

Where v0.1 stands: its streams, core, Python tools, 10-minute worn run, 30-minute 4 GiB rollover run, and lifecycle/contention/permission checks are done (`docs/measurements/device-2026-12-05.md`). Still open on the headset: the gaze-to-video sync residual, the reprojection error of tag corners, and full preset runs of `cv_only` and `gaze_only`.


## 7. Repository

Settled 2026-11-29: an independent GitHub project, **`ml2rec`** (GitHub `Synteraction-Lab/ml2rec`, public as of v0.1.0). It is independent of any one study; studies depend on its Unity and Python packages.

```
ml2rec/
  AGENTS.md, CLAUDE.md      agent and contributor rules (Firefox-style), including the hard requirements
  README.md
  docs/design.md            this design, as the source of truth from 2026-11-29
  registry/                 every stream and output, the presets, and the cases the resolvers share
  unity/                    Unity package (Packages/), its recorder sample and the device test app; apps add the package by path
  native/                   libml2rec.so: VRS writer, encoders, queues, native capture, the C shim
  python/                   the ml2rec package: reader, sync, geometry, check, viewer
```

A schema change and its reader change land in one commit.

## 8. Decisions (in dependency order)

Open decisions show the current recommendation in brackets.

1. **Scope.** **Settled 2026-11-29:** a reusable ML2 logging library for any study that needs ML2 sensor data, across every stream the SDK exposes, all time-synced. Stimuli and trials are not its job.
2. **Delivery form.** **Settled 2026-11-29:** a Unity package (UPM, added by git URL) plus a sample recorder app, in one repo with the Python package. Rejected: a template project each study copies (fixes don't flow back to the copies) and a standalone recorder app (it cannot record while another app runs; section 1).
3. **Stream coverage and order.** **Settled 2026-11-29:**
   - **v0.1 (the MVP)** is eye gaze and RGB video (CV and MR composite) plus the full core: clocks and time sync, presets, health, events, VRS. Calibration and fit, head pose, device status and app state count as core, because gaze in world coordinates and frame poses need them.
   - **After v0.1**, the other streams come in tiers: v0.2 (face, controller, hands, both magnetometers, mesh, markers), then v0.3 (depth, world and eye cameras, audio, anchors). Revised 2026-12-09: each v0.2 stream is tested in the configurations it ships in, not as a preset of its own. Hands, the controller and the magnetometers join every preset; face, the mesh and markers are off by default (section 4.6). The headset IMU moved into v0.1 on 2026-11-30 (decision 20).
   - **The stream contract** is designed from the documented APIs for every stream, and the v0.2 survey opens each one before tier B is built.
4. **Storage format.** **Settled 2026-11-29: VRS, written on the headset.**
   - **Layout rule** (revised 2026-11-29): our own layouts, shaped to ML2's data and specified in `docs/format.md`, on VRS's standard class IDs and DataLayout conventions. projectaria_tools is not a target. Until then Aria's layouts were used as supersets so projectaria_tools could read the files; v0.0 showed it refuses a gaze stream without an Aria calibration, and it is not used to read ml2rec data anyway. The stream map is in section 4.3.
   - **Gate:** a v0.0 build spike, passed on the headset (`docs/measurements/device-feasibility.md`). Had VRS not run on ML2, the fallback was per-stream CSV + a simple frame container (per-record time, length and CRC) + WAV.
   - **Facts checked in the VRS and projectaria_tools source (main branches, 2026-11-29):**
     - `ManualDataLayout` supports defining layouts in code at runtime.
     - The fixed-size fields are one contiguous buffer (`getFixedData()`), so each record needs only one P/Invoke call.
     - The writer core needs lz4, zstd, xxHash, fmt, RapidJSON and Boost headers. The top-level CMake also requires libpng and libjpeg.
     - The build scripts accept an Android toolchain, but there is no Android CI, prebuilt library or vcpkg port.
     - pyvrs 1.2.2 has wheels for macOS arm64 (macOS 14+) and Linux x86-64, Python 3.9–3.12.
     - VRS RecordFormat: records are content blocks; fields match by type and label; there are no nested containers beyond `DataLayoutStruct`; optional field groups are fixed per file.
   - **Rejected:** our own CSV + frame-container format as the main format (it stays as the fallback), and MCAP (no C# writer either, and no Aria tooling).
5. **Native/managed boundary.** **Settled 2026-11-29: a hybrid split.**
   - Native C++ core: the VRS writer, encoders and queues, plus every high-bandwidth stream (RGB, world, depth and eye cameras, audio, IMU). Pixels and samples never enter managed memory.
   - C#: configuration, lifecycle and control only, not data access (revised 2026-11-29). The core reads the low-rate OpenXR streams itself, through the runtime handles an OpenXR feature hands over, on a sampler thread (section 4.5). The eye tracker keeps only its latest sample, so reading once per frame repeats some samples and misses others. The SDK's managed eye-tracker wrapper allocates on every call.
   - For each high-bandwidth stream, a device test decides between a fully native capture path and the SDK's zero-copy native-thread callback. RGB is captured through Camera2 NDK only (2026-11-29). The SDK's `MLCamera` was tested and dropped: it cannot record MR as YUV, gives no exposure time or gain, copies every frame, and what its timestamp marks is unknown.
   - Rejected: reading the low-rate streams in C#, which costs managed copies for no gain.
6. **Image encoding.** **Settled 2026-11-29.**
   - **v0.1:** RGB CV and MR composite are both encoded as AMD hardware H.265 (VRS `image/video`), using two of the 1080p sessions.
   - **Later tiers:** H.265 for world cameras (tiled) and eye cameras (tiled), within the 4 × 1080p + 1 × 4K budget (section 4.5). Overflow or low-rate streams use libjpeg-turbo. Depth is always lossless, and audio is Opus.
   - Software video encoding is never used on the device.
7. **Live data access and camera ownership.** **Settled 2026-11-29.**
   - **The library owns only the sensors its preset records.** Everything else stays free for the app to open itself.
   - **The RGB camera is one physical camera with two logical streams:** Main (Camera2 id 0, or id 3 for MR composite, which evicts Main) and CV (id 1). They can be open together, but they share frame rate and exposure.
   - **The app developer chooses who owns Main**, through a session option (`MainCameraOwner = Library | App`):
     - **Library** (default; v0.1 preset `cv_mr`): the library records RGB CV *and* MR composite, and may also hand out live CV frames alongside MR through `camera2_fanout` (below). The app must not open Main or CV while they are recorded: on Android 10 (API 29) each logical camera ID is single-client, so an external client opening CV mid-session evicts the recorder (its `source_state` turns `failed`), and reopening on resume evicts the external client back.
     - **App** (v0.1 preset `cv_only`): the app opens Main for its own preview, capture or MR, and **the library does not record Main/MR**. It records CV only. Because the two streams share frame rate and exposure, any change the app makes shows up in the per-frame exposure, gain and timing data, and is journalled as a config event.
     - Either way, holding CV disables the SDK's marker tracking on the RGB camera; world-camera marker tracking is unaffected.
   - **Start check.** If a camera the preset needs is already held (by the app, the system recorder or Device Stream), the start check fails loudly and names the holder. It never records a black or stolen feed.
   - **Low-rate live samples:** `TryGetLatest(out T)`, a per-frame event, and `TryGetGazeAt(t_ns)`. The last one interpolates a short gaze ring buffer to any time, such as a frame's capture time.
   - **CPU frame leases for RGB CV** (revised 2026-12-11 after `camera2_fanout` device measurements):
     - **Opt-in, zero-copy when off:** with `live_frame_interval_frames = 0`, CV recording stays `camera2_surface` (zero CPU copies).
     - **Without MR (`rgb_mr` off):** CV stays `camera2_surface` and a reader on the Main camera (id 0) copies every Nth frame into the four-slot native ring. Main shares the physical sensor and exact sensor timestamps with CV.
     - **Alongside MR (`rgb_mr` on):** opening MR (id 3) shuts down id 0, and a two-target session on CV (id 1) leaves the encoder surface black (`docs/measurements/spike-2026-12-11-cv-mr-live-fanout.md`). Instead, CV switches automatically to `camera2_fanout`: Camera2 streams CV (id 1) into a single `AImageReader`, and the gated image callback copies selected frames once from gralloc into a cached `LiveFrameRing` slot and feeds the AMD hardware H.265 encoder's buffer input from cached RAM (unselected or ring-full frames copy directly from gralloc to the encoder).
     - `TryAcquireLatestFrame(out LiveFrame)` returns read-only `NativeArray<byte>` views of the NV12 planes in a ring of four frames. The metadata (`t_ns`, intrinsics, distortion, the poses the recorded frame has, and `T_world_camera` derived from them) comes from the CV camera's capture result of the same sensor timestamp, reusing CV's `PoseThread` lookup so each frame's poses are queried once. A lookup that finishes after the drain thread's 10 ms wait still reaches the live frame, so a live frame can carry poses that its recorded frame has as NaN. `frame.Dispose()` returns the slot.
     - **Never blocks recording.** Leases held past the ring's capacity (or mutex contention in `camera2_fanout`) skip the live frame and count `frames_skipped` while recording continues without dropping video frames.
     - Apps never get managed `byte[]` frames.
   - **Later:** unified 2× downscaled live frames across both Main and `camera2_fanout`, a standalone always-on live camera hub across recording starts/stops (pending MR cycling and standby thermal probes), and a GPU texture path on the same ring.
8. **Event API.** **Settled 2026-11-29: generic, with no trial concept.**
   - **Marks:** `Mark(name, payload, t_ns?)`, a single instant with an optional JSON payload.
   - **Spans:** `BeginSpan(name, payload, t_ns?) → id` and `EndSpan(id, payload, t_ns?)`, for anything with a duration. Studies decide what spans mean (trials, blocks, rests); the library doesn't.
   - **Typed app streams:** `RecordingConfig.RegisterStream<T>(name, rateHz)` declares a struct's fields (name and type; units go in the names) in the configuration's `app_streams`, which native configure checks; each becomes its own VRS stream through `ManualDataLayout`. `AppStream<T>.Write` copies a record into the stream's bounded ring with one native call, on any thread, never waiting; `ml2rec-maint` writes it (`docs/format.md`, App streams).
   - **Timing:** `t_ns` defaults to now (MONOTONIC). Events tied to what the wearer sees, such as stimulus onsets, should pass `Clock.PredictedDisplayTimeNs`, the time the frame actually appears.
   - **Storage:** marks and spans go to an `EventRecordableClass` stream. A payload is serialised only when the app passes one.
   - **Positions:** an app converts a position from Unity's coordinates to OpenXR `world` with `WorldSpace.TryFromUnity` before it puts it in a mark, a span or an app stream (decision 21).
   - A trial helper (`BeginTrial`, `Response`, ...) is left to study packages built on spans.
9. **External sync with other devices** (EEG, a laptop, a second headset). **Settled 2026-11-29: required, but not in v0.1.**
   - **v0.1** defines the time-pair stream: Aria's `TimeSyncMetadata` layout, `TimeRecordableClass`, one instance per clock domain, with the domain in a stream tag. Only the local 1 Hz anchors write to it (MONOTONIC ↔ BOOTTIME, XrTime, Unity time, UTC). The reader already converts between domains by interpolating between bracketing pairs, so external sources add writers, not format changes.
   - **A later release (v0.4)** adds external sync as a planned feature, not an optional extra: a two-way Wi-Fi ping (Aria Gen 1's TICSync-style exchange reached <1 ms after ~45 s) and/or an LSL link (whether it runs on ML2 is [unverified]).
     - Each source must provide N time pairs within 10 s of start, or the start check fails, as in Aria's multi-device rule.
     - A session file lists the devices and their roles.
10. **Control and monitoring.** **Settled 2026-11-29: the host app and adb in v0.1.**
   - **The host app** drives the API: start, stop, discard, preset choice.
   - **The sample app** puts the same controls on the headset, with a green, orange or red health light per stream.
   - **adb:** the recorder sample takes broadcasts (`adb shell am broadcast -a io.github.frostyalien.ml2rec.COMMAND --es ml2rec_cmd start ...`), which do not pause the app as a second `am start` would; the device test app takes intent extras. Both serve scripted bench and measurement runs (`tools/device/README.md`).
   - **A remote console** (a laptop dashboard over Wi-Fi with live health and multi-device control) comes in v0.4, alongside external sync.
11. **Optional modules.** **Settled 2026-11-29:**
   - **The health check (`ml2rec check`) is core**, and ships in v0.1.
   - **The gaze validation tasks come in v0.4**, as an optional module in their own assembly: V1 (head-locked 13-point grid), V3 (head oscillation), then V2 (ArUco board). Until then, v0.1 recordings carry the SDK's calibration grade and fit, but no measured accuracy figure.
   - **The remote console and external sync** also come in v0.4 (decisions 9 and 10).
12. **Privacy defaults.** **Settled 2026-11-29, for v0.1:**
   - **A required consent tag.** The app sets `consent` (`obtained` or `not_required`) and a `protocol_id` before start, or the start check fails. Each study makes the call explicitly; the library never assumes it.
   - **`DiscardAsync()`** deletes the recording, in progress or stopped (Aria's privacy-switch behaviour).
   - **A recording indicator for the wearer** in the sample app. Whether ML2 has a bystander-facing recording light is [unverified], so bystander notice is part of each study's protocol.
   - **Sensitive later-tier streams are off by default:** eye images and audio must be enabled explicitly in a preset.
   - **From v0.2 (revised 2026-12-09), facial expression and hands are sensitive too:** the resolver never switches them on. Face is off by default. Hands are in every preset, so the preset enables them explicitly (section 4.6). Markers and the mesh are not sensitive.
   - **EgoBlur comes later (v0.3, moved from v0.2 on 2026-12-09, with the world cameras):** an `ml2rec blur` command (EgoBlur Gen 2, Apache-2.0) blurs faces and licence plates in RGB and world-camera frames before data is shared. Its accuracy on ML2 imagery is [unverified] and gets checked then. Until then, video and exports show bystanders unblurred; each study's notice and access rules cover them.
   - Raw recordings stay access-controlled.
13. **Repository name and location.** **Settled 2026-11-29:** `ml2rec`, an independent GitHub project, private until v0.1 (section 7).
14. **License.** **Settled 2026-11-29: Apache-2.0**, the same as VRS and projectaria_tools, with a patent grant. libopus (BSD-3-Clause) is compatible with it. FFmpeg (LGPL) is used only on the host and is not shipped. The Magic Leap SDK is never redistributed; users get it from Magic Leap.
15. **Resolving a wanted output that needs a stream that isn't enabled.** **Settled 2026-11-29:**
   - Non-sensitive requirements (settings, metadata, head pose, clock anchors) are added automatically, each with a visible reason.
   - Sensitive streams (RGB/MR video, eye images, audio; from v0.2, facial expression and hands) are never auto-enabled. The config fails with a fix hint that says what to enable.
   - Rejected: always auto-adding (it could switch on a camera or microphone silently), and never auto-adding (configs get long and fragile).
16. **Background recording.** **Direction settled 2026-11-30;** details are settled step by step (section 4.5, decision 20).
   - Performance and low resource use come first; quality is never lowered. No numeric CPU budget yet.
   - Every sensor is in the architecture and is built and tested class by class; compute pack sensors stay off.
   - Current choices: head pose off the main thread at 60 Hz by default, IMU at 1024 Hz, rendered pose optional and off by default, headset sleep ends the recording, no collector thread.
   - **Settled 2026-12-03:** a sleep ends the file; the session option `resume_after_sleep` (off by default, and not tested on the headset until a real suspend is recorded) goes on in the next file of the folder. A pause or a loss of focus without a sleep is a gap in the same file. The headset taken off while awake is no gap. The package keeps the headset awake while it records.
17. **Registry, config and resolver.** **Settled 2026-11-30** (section 4.6).
   - **Registry:** one hand-written JSON file at the repository root is the source of every stream's description and every output's needs. Each package ships a copy, and tests check the copies and the native stream classes against it. Rejected: generating it from the native classes, which adds a build step and still leaves outputs and conflicts in a hand-written file.
   - **Config:** the resolved config reaches the native core as one JSON document in a single call (`ml2rec_session_configure`), and each stream class reads its own part. Rejected: one C struct and function per stream kind, which grows the C interface, the C# mirrors and the size tests with every sensor.
   - **Resolver:** written twice, in C# and in Python, and held together by one shared file of cases. The dependency data stays single; only the small function over it exists twice. Rejected: one C++ resolver, which would need a macOS build for the Editor and a native Python wheel.
18. **The camera pose in the frame gaze uses.** **Settled 2026-11-30.** Built 2026-12-02: on the headset, unworn, both calls answered for every camera frame, up to 400 ms back; the call for Magic Leap's world takes MLTime. A worn check is still to come.
   - Gaze and head pose are in `world`; frame poses are in `mlworld`. The two differ by a turn and a shift that change per session.
   - Every video frame also records the head pose in both frames at its exposure time, so the link is known per frame and survives a recentre or a tracking jump.
   - Fallback, if Magic Leap's pose call does not answer for past times: one link per second as its own small stream.
   - Rejected: solving the link offline from head motion, which fails when the wearer sits still.
19. **Which presets get the long run.** **Settled 2026-11-30:** only the default preset needs the 30-minute run before a release (section 4.5, rule 7). Since 2026-12-03 what that run must reach is a target, not a gate: the release reports it. v0.1 ships four presets: `cv_mr` (default), `cv_only`, `cv_only_live` (if live frames ship) and `gaze_only`. The headset IMU is on in all four. Built: three; live frames are the `rgb_cv` option `live_frame_interval_frames`, with no preset of their own.
20. **Order of work for v0.1.** **Settled 2026-11-30.** The background-recording restructure (decision 16, section 4.5) is built first, in four steps, each measured on the headset before the next:
   - lifecycle and a bounded writer backlog;
   - the sampler thread, with head pose off the main thread;
   - the sensor thread, with the headset IMU, which brings the IMU into v0.1;
   - the longer encoder wait.

   The registry, presets, events and the other v0.1 work follow. Image sensors, audio and the remaining streams keep their later releases.
21. **The `world` space: OpenXR everywhere.** **Direction settled 2026-12-01.** Built 2026-12-03. On the headset, on the desk, `world` was UNBOUNDED (`docs/measurements/desk-2026-12-03.md`). Still to check on the headset: what a change of `world` announces (its type, time and link) and what poses near it look like, and whether each frame's link between `world` and `mlworld` holds while the head moves. No way was found to make `world` change on ML2 (2026-12-04): the controller's Home button only shows the Home menu, and `world` held through three losses of head tracking (the head was found within 1 cm of where it was).
   - `world` is an OpenXR reference space that the library creates itself: Unbounded if the runtime offers it, else Local. The file says which one.
   - The app's space is recorded as a transform to `world`, at the start and at every change, and every change event of `world` itself (a recentre) is recorded too. Data an app logged in Unity coordinates outside the API can then still be converted offline.
   - An app's space does not stay fixed to `world`. On the headset (2026-12-04), each time head tracking was lost, the app's space moved 1.18 m up against `world`, and back when tracking returned; its rotation did not change. The app's origin went from 1.22 m below the resting headset to about its height, as if the floor under the app's space was dropped while tracking was lost. Each move came with a change of a space, so a new link was recorded 8 to 55 ms after the head pose's flags changed.
     - Nothing recorded in `world` passes through the link: head pose and gaze are located in `world` or VIEW directly, and camera poses through `mlworld`. Only what is converted with the link follows the app's space: rendered poses, data an app logged in Unity coordinates, and `WorldSpace` live. That is what the app drew, and positions while tracking is lost are not tracked anyway.
     - Open: the link is located again only after a change of a space. A move that came without one would go unrecorded.
   - Unity coordinates are converted in one place (Unity world, to tracking space through the XR Origin, to OpenXR axes, to `world`): `WorldSpace.TryFromUnity`, which apps call before they record a position. Nothing is stored in Unity axes.
   - The live gaze and live frame poses an app gets are in `world` too, in OpenXR's axes: the recording's numbers (settled 2026-12-03). An app converts only what it draws, with `WorldSpace.TryToUnity`, so nothing goes to the app's space and back.
   - Two things cannot be OpenXR: the camera pose, which comes from Magic Leap's perception API in `mlworld` and is linked to `world` per frame (decision 18), and the MLTime of Camera2, which is a clock of its own and is converted at capture.
   - Rejected: using whatever space the app hands over. OpenXR cannot tell which kind of space that is, and a swap would make poses jump in the middle of a file.
22. **The time of an IMU batch.** **Settled 2026-12-01, revised 2026-12-02.**
   - The IMU's clock was thought unreadable, so a batch was to carry its arrival time, with an estimate of the clock beside it. It is MLTime, which converts to CLOCK_MONOTONIC with one call.
   - Every sample carries its time on CLOCK_MONOTONIC and its MLTime. The record's time is its newest sample's.
   - The conversion is made per batch, from both clocks as they are then. No offset is stored anywhere.
   - The counters count samples, not batches.
   - Checked with head turns on the headset: the gyroscopes fit the head pose best when shifted by 0.2 ms, and explain 99.95 % of its turning.
   - Rejected: estimating the clock from when batches arrive, which needs time to settle, is late by the smallest delivery delay (6.4 ms), and has to detect jumps.
23. **Accuracy numbers are targets, not limits.** **Settled 2026-12-01** for the projection of known points into the video.
   - Targets at 1440×1080, where a degree is about 20 px: 5 px RMS with the head still, 10 px with the head turning at up to 90°/s, for CV and MR separately.
   - The targets are set before the test. The error is measured on a recording that was not used to fit anything, and published. Missing a target does not block a release; its cause is looked for. No number is tuned until it passes.
   - Gross faults (a wrong axis, distortion order or crop) are found and fixed.
