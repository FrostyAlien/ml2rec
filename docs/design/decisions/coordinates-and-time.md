# Decisions 21–23 · Coordinates and timing

[Design index](../../design.md) · [Decision directory](README.md)

[Source clocks](../streams.md) · [Frames](../session.md) · [Projection](../validity.md) · [Camera pose (18)](recording.md)

## 21. The `world` space: OpenXR everywhere

**Direction settled 2026-12-01.** Built 2026-12-03. On the headset, on the desk, `world` was UNBOUNDED (`docs/measurements/desk-2026-12-03.md`). No way was found to make `world` change on ML2 (2026-12-04): the controller's Home button only shows the Home menu, and `world` held through three losses of head tracking (the head was found within 1 cm of where it was). Verified on the headset under head motion (2026-12-20, `docs/measurements/v0.1.6-live-camera-and-projection.md`): across `26.4°` head rotation and `38.9 cm` translation (up to `75°/s`), each frame's `world`-to-`mlworld` link (`T_world_head @ T_mlworld_head.inverse()`) held constant within `0.19 µm` and `0.044 mdeg` (p95), confirming that OpenXR `VIEW` and `mlhead` share one rigid frame on ML2 OS 1.12.0. Still open: what an announced `world` change (recentre) looks like on a runtime that triggers one.
- `world` is an OpenXR reference space that the library creates itself: Unbounded if the runtime offers it, else Local. The file says which one.
- The app's space is recorded as a transform to `world`, at the start and at every change, and every change event of `world` itself (a recentre) is recorded too. Data an app logged in Unity coordinates outside the API can then still be converted offline.
- An app's space does not stay fixed to `world`. On the headset (2026-12-04), each time head tracking was lost, the app's space moved 1.18 m up against `world`, and back when tracking returned; its rotation did not change. The app's origin went from 1.22 m below the resting headset to about its height, as if the floor under the app's space was dropped while tracking was lost. Each move came with a change of a space, so a new link was recorded 8 to 55 ms after the head pose's flags changed.
  - Nothing recorded in `world` passes through the link: head pose and gaze are located in `world` or VIEW directly, and camera poses through `mlworld`. Only what is converted with the link follows the app's space: rendered poses, data an app logged in Unity coordinates, and `WorldSpace` live. That is what the app drew, and positions while tracking is lost are not tracked anyway.
  - Open: the link is located again only after a change of a space. A move that came without one would go unrecorded.
- Unity coordinates are converted in one place (Unity world, to tracking space through the XR Origin, to OpenXR axes, to `world`): `WorldSpace.TryFromUnity`, which apps call before they record a position. Nothing is stored in Unity axes.
- The live gaze and live frame poses an app gets are in `world` too, in OpenXR's axes: the recording's numbers (settled 2026-12-03). An app converts only what it draws, with `WorldSpace.TryToUnity`, so nothing goes to the app's space and back.
- Two things cannot be OpenXR: the camera pose, which comes from Magic Leap's perception API in `mlworld` and is linked to `world` per frame (decision 18), and the MLTime of Camera2, which is a clock of its own and is converted at capture.
- Rejected: using whatever space the app hands over. OpenXR cannot tell which kind of space that is, and a swap would make poses jump in the middle of a file.

## 22. The time of an IMU batch

**Settled 2026-12-01, revised 2026-12-02.**
- The IMU's clock was thought unreadable, so a batch was to carry its arrival time, with an estimate of the clock beside it. It is MLTime, which converts to CLOCK_MONOTONIC with one call.
- Every sample carries its time on CLOCK_MONOTONIC and its MLTime. The record's time is its newest sample's.
- The conversion is made per batch, from both clocks as they are then. No offset is stored anywhere.
- The counters count samples, not batches.
- Checked with head turns on the headset: the gyroscopes fit the head pose best when shifted by 0.2 ms, and explain 99.95 % of its turning.
- Rejected: estimating the clock from when batches arrive, which needs time to settle, is late by the smallest delivery delay (6.4 ms), and has to detect jumps.

## 23. Accuracy numbers are targets, not limits

**Settled 2026-12-01** for the projection of known points into the video. Measured on ML2 OS 1.12.0 (2026-12-20, `docs/measurements/v0.1.6-live-camera-and-projection.md`) on a strictly frozen held-out recording of a 14-marker ArUco board (`6DoF` rigid fit from a separate take, zero refit, zero pruning): `rgb_cv` achieved `1.58 px` static RMS and `6.44 px` moving RMS (`20–90°/s`); `rgb_mr` real-world pixels achieved `1.65 px` static RMS and `6.73 px` moving RMS (`20–90°/s`), meeting both targets with zero axis, distortion or crop faults. Virtual content composited into `rgb_mr` with OpenXR Secondary View disabled exhibits an expected left-eye parallax (`~25 px` at `1.5 m`).
- Targets at 1440×1080, where a degree is about 20 px: 5 px RMS with the head still, 10 px with the head turning at up to 90°/s, for CV and MR separately.
- The targets are set before the test. The error is measured on a recording that was not used to fit anything, and published. Missing a target does not block a release; its cause is looked for. No number is tuned until it passes.
- Gross faults (a wrong axis, distortion order or crop) are found and fixed.
