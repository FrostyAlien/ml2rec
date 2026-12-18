# 4.2 Device side (Unity package)

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Streams](streams.md) · [Resolver](dependencies.md) · [Threads](performance.md) · [Encoding](encoding.md) · [Live access (7)](decisions/apps.md) · [Gaze validation](validity.md)

## Components

As built, in the namespace `Ml2Rec` (`docs/api/csharp.md`):

| Component | Job |
|---|---|
| `Recorder` | One recording: consent, tags, configuration, start (into a session folder or a path), stop, discard; events; live gaze and frames; stream stats and the writer's health. After a sleep with `resume_after_sleep`, the next file of the folder |
| `LiveCamera` | Holds CV between recordings, leases NV12 frames and reports state, attachment and live counters. A recording with `rgb_cv` can share its native `CameraHub` |
| `RecorderDriver` | The `MonoBehaviour` that calls `Recorder.WriteFrame` once per frame, forwards app and XR pauses and resumes to the recorder and live camera, reports focus changes to the recorder, keeps the headset awake only while recording, and stops the recorder before the camera at quit; raises `GazeArrived`, `StreamChanged`, `EndedBySleep`, `Faulted`, `ThermalAlert` and `LowMemory` |
| `RecordingConfig`, `ResolvedConfig`, `RecordingConfigAsset`, resolver | Presets, the builder, JSON and the Inspector asset; what a config records, checked against the registry (section 4.6) |
| `Ml2RecFeature` | The OpenXR feature that hands the runtime to the native core and asks for the extensions it needs |
| `Clock`, `WorldSpace`, `Coordinates`, `Permissions` | The recording's clock and the predicted display time; Unity positions into `world`; Unity and OpenXR axes; runtime permissions |
| Native core (`libml2rec.so`) | C++: the VRS writer (vrslib cross-compiled for Android x86-64), per-stream bounded queues, the hardware H.265 encoder (`AMediaCodec`), and native capture: Camera2, the headset IMU (`ASensorManager`), and the OpenXR streams through the handed-over runtime (section 4.5). The time pairs and the Unity frame ↔ MONOTONIC tuple are written here. C# reaches it through a thin `extern "C"` shim (`docs/api/c.md`); per Unity frame, one call records that frame and makes no runtime call; image buffers go native to native, never through C# |
| Events API | `Mark(name, payload, t_ns)`, `BeginSpan` / `EndSpan`. Trials are spans the app defines; the library doesn't know what a trial is |
| Live access | `TryGetLatestGaze` (a struct copy with no allocation), the `GazeArrived` event, and `TryGetGazeAt(t_ns)`, which interpolates a short gaze ring to any time, such as a video frame's capture time. Without a persistent camera, recording-time CV leases use `camera2_fanout` when the app owns Main or Camera2 records MR. Otherwise a Main reader supplies the pixels (decision 7) |
| Recorder sample | A recorder on a world-space panel: pick a preset or a config asset, start, stop, discard, see what is wrong while it records and a light per stream; also driven over adb (`Samples~/Recorder`) |

## Persistent CV and Main

`LiveCamera` owns CV (id 1) in the process. Its camera worker opens and closes the reader.
A separate worker looks up exposure poses once for both the app and an attached recording.
A standby pause closes CV in the background. An attached recording keeps the camera open
on pause. If it detaches while still paused, standby closes CV. Resume can reopen a lost
camera. Check the [ownership rules](decisions/apps.md#7-live-data-access-and-camera-ownership)
before starting capture.

The [ML2 camera probes](../measurements/spike-2026-12-16-v015-camera-probes.md) measured
20 MR cycles beside continuous CV (P1). CV had no sequence gaps, but MR close p95 was
684.8 ms, above the 500 ms target. Allow for MR teardown when timing repeated stops.
With app-owned Main (id 0), prefer a fixed frame rate. Switching Main fps can leave
roughly 230 ms between CV outputs during reconfiguration. P2-C saw 229.481 and 240.659 ms
PTS intervals across the run despite zero gaps in the settled windows. Those windows
cannot establish how many exposures were lost during transitions. These probes predate
the persistent API. Measure standby power and attach latency separately.

## Not built

`RegisterStream(schema)` for app-defined tables; a calibration block per sensor in one shape (label, serial, model name and parameters, `T_head_sensor`, time offset, valid radius, size), which only sensors with a fixed calibration need, since RGB intrinsics and pose go per frame; the optional modules (gaze validation tasks, section 5; a remote console; an LSL link), each its own decision; stream modules for the rest of the section 2 table.
