# 4.2 Device side (Unity package)

[Design index](../design.md) · [Architecture](../design.md#architecture-and-cross-module-changes) · [Reading by task](../design.md#reading-by-task) · [All decisions](../design.md#8-decisions-in-dependency-order)

[Streams](streams.md) · [Resolver](dependencies.md) · [Threads](performance.md) · [Encoding](encoding.md) · [Live access (7)](decisions/apps.md) · [Gaze validation](validity.md)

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

Not built: `RegisterStream(schema)` for app-defined tables; a calibration block per sensor in one shape (label, serial, model name and parameters, `T_head_sensor`, time offset, valid radius, size), which only sensors with a fixed calibration need, since RGB intrinsics and pose go per frame; the optional modules (gaze validation tasks, section 5; a remote console; an LSL link), each its own decision; stream modules for the rest of the section 2 table.
