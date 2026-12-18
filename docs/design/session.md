# 4.3 Session: one VRS file plus derived folders

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Layouts](../format.md) · [Reader](offline.md) · [VRS (4)](decisions/foundations.md) · [Camera pose (18)](decisions/recording.md) · [World space and IMU time (21, 22)](decisions/coordinates-and-time.md)

## Session folder

```
<UTC>_<app>_<session-label>/
  recording.vrs     every stream, raw and app-defined, in one file (Aria's video.vrs); past 4096 MiB VRS
                    goes on in recording.vrs_1, recording.vrs_2 and so on, which readers open with it
  recording_2.vrs   after a sleep of the headset, with resume_after_sleep: the recording goes on here
  session.json      sidecar for listing sessions without opening VRS: versions, preset, and each file's
                    streams, counters and status
  derived/<product>/            written offline, as in Aria's MPS outputs: check/ (summary.json with the
                                version, PASS/WARN/FAIL and the messages; drops.csv) and tables/
```

This is the Aria pilot dataset's pattern: one raw recording, then one folder per derived product, each keyed by the same device-time column.

## How the old manifest maps onto VRS

- **File tags:** device id; OS, Unity, library and app versions; the requested and the resolved config, with the preset name; consent and protocol; `device_type = "MagicLeap2"` (`docs/format.md` lists them all). The SDK version is not tagged.
- **Stream tags:** each stream's label, source clock and, where it helps, timestamp meaning, raw clock, frames and fields whose units are unverified. A time offset, field provenance and calibration per stream are not built.
- **Configuration records:** sensor settings. A change mid-session becomes a new configuration record.
- **The journal** becomes an event stream.

## Record formats follow VRS RecordFormat

- each record is a sequence of content blocks: `data_layout`, then `image/jpg`, `image/png`, `image/raw`, `image/video` or `audio` (Opus). Built: `data_layout`, and `image/video` for RGB;
- image size and pixel format come from VRS's DataLayout Conventions fields in the configuration record;
- record time is `t_ns` (MONOTONIC) in seconds.

## Layout policy (settled, decision 4; revised 2026-11-29)

- **Our own layouts, shaped to what ML2 provides.** Each stream has one ml2rec layout, specified in `docs/format.md` and versioned on its own. There are no fields that ML2 never fills.
- **VRS's own pieces are kept:** its standard stream class IDs, and its DataLayout conventions for image size, pixel format, codec and key frames, which VRS's video handling relies on.
- **Labels** are snake_case and say their units (`_ns`, `_m`, `_px`, `_rad_per_s`); transforms are named `T_a_b` (mapping b into a) with `_txyz_m` and `_qxyzw` parts.
- **Frames:** `head` is OpenXR's VIEW space, `world` is an OpenXR reference space of the library's own (decision 21), the app's space is linked to it in the `world_space` stream, and `mlworld` is Magic Leap's perception world. Poses are stored as the runtime gives them, right-handed; nothing is converted to Unity's left-handed frame, and positions an app gives in Unity coordinates are converted to `world` before they are stored.
- projectaria_tools is not a target (settled 2026-11-29): it is not used to read ml2rec data. The layouts borrow Aria's naming habits, not its field sets.

## Stream map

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
| Unity frame timing, stats, app marks and spans | `EventRecordableClass` (320-n), `ml2rec/unity_frame`, `ml2rec/stats`, `ml2rec/events` | data_layout | `UnityFrame`, `Stats`, `Event` |
| Typed app streams | `AnnotationRecordableClass` (400-n), `ml2rec/app` | data_layout | `ManualDataLayout` built from the declaration (`docs/format.md`, App streams) |

## What stays ours, and why

- **Honest device type.** `device_type` stays `MagicLeap2`, and no flavor claims an Aria device.
- **Calibration:** ML2's RGB intrinsics change frame to frame, so they are per-frame fields. A tag of our own (`ml2_calib_json`) for sensors with a fixed calibration is not built.

## Conventions

- Transforms are named `T_a_b`, mapping b into a.
- Quaternion order is written into every field name (`qxyzw`).
- A pixel coordinate is the centre of a unit square.
- Unity's left-handed frame is never stored. Poses keep OpenXR's right-handed frames.
- No invented "between the eyes" frame. Gaze stays in the head (VIEW) frame, with every transform logged.
