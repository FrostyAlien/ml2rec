# 2. What ML2 exposes (the stream catalogue)

[Design index](../design.md) · [Architecture](../design.md#architecture-and-cross-module-changes) · [Reading by task](../design.md#reading-by-task) · [All decisions](../design.md#8-decisions-in-dependency-order)

[Clock anchors](principles.md) · [Sampling](performance.md) · [Eye pose timing](validity.md) · [IMU time (22)](decisions/coordinates-and-time.md) · [Conflicts](dependencies.md)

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
- Which Pixel Sensor streams can run together with CV RGB is **untested**. The M2 stream survey tests it.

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
