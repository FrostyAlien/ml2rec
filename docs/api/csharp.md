# C# API

The Unity package `org.synteraction.ml2rec`, namespace `Ml2Rec`, assembly `Ml2Rec.Runtime`
(`WorldSpace` also needs `Unity.XR.CoreUtils`, which the package brings). Recording runs only in a Magic
Leap 2 player: in the Editor `new Recorder()` throws `PlatformNotSupportedException`. The
configuration classes and the resolver work in the Editor too. [The integration guide](../integration.md)
shows the calls in order; [the configuration reference](../configuration.md) lists every stream and
option. Every member below also has a doc comment in the code.

## Recorder

One recording: its file, or its files after a sleep with `resume_after_sleep`. `Recorder` is
`IDisposable`. Calls without a thread named belong on the main thread.

| Member | What it does |
|---|---|
| `Recorder()` | Makes the native session. Throws `PlatformNotSupportedException` outside a Magic Leap 2 player, and `InvalidOperationException` if the native library does not match the package. |
| `SetConsent(Consent consent, string protocolId)` | Whether the people recorded agreed, and the protocol. Required: `Start` throws `InvalidOperationException` without it. |
| `SetTag(string key, string value)` | A file tag, before `Start`. Every file of the recording gets it. |
| `ResolvedConfig Configure(RecordingConfig config)` | Resolves and sets the streams, once, before `Start`. Throws `ConfigException` with every mistake the resolver finds; a few, such as an odd video `width`, only the core finds, and those throw `InvalidOperationException`. |
| `Configure(ResolvedConfig config)` | The same, for a configuration resolved already. Also tags the file with the requested configuration, the app, Unity and OS versions and the device id. |
| `Status StartSession(string root, string label)` | Like `Start`, into a new folder under `root` named after the UTC time, the app and the label, with `recording.vrs` and `session.json`. |
| `Task<Status> StartSessionAsync(string root, string label)` | The same, with the folder made and the file opened on a background thread, so the app keeps drawing: the recommended start. Call it from the main thread. It throws at once without consent or a permission, as `Start` does; the task fails for the rest. `StopAsync` and `Dispose` wait for a start under way. |
| `Status Start(string vrsPath)` | Opens the file and starts the streams. Returns `Ok`, or the first stream failure while the session still runs (`Unsupported`, `Device`). Throws `InvalidOperationException` for `IO`, `State`, `InvalidArg` and `Internal`, without consent, when a permission a configured stream needs is not granted (naming each with its streams, before any folder or file is made), with under 256 MiB of free storage (`IO`, with no file), and while another recording runs. A camera opens in the background: watch its state. |
| `Task<Status> StartAsync(string vrsPath)` | `Start` on a background thread, as `StartSessionAsync`. |
| `string FolderPath` | The session folder, or null after `Start`. |
| `bool IsRunning` | From `Start` until a stop, a discard, or a sleep or a fault that ends the file. |
| `bool FileFailed` | True once a write to the file failed, as on a full disk; nothing more is recorded. Known about a second later. |
| `void WriteFrame()` | Records the Unity frame. Once per frame, main thread, no allocation. `RecorderDriver` calls it. |
| `double LastWriteFrameMs` | How long the last `WriteFrame` took on the main thread, in milliseconds; 0 before the first. The next frame records it as `main_thread_capture_ms`. |
| `bool Mark(string name, string payloadJson = null, long tNs = 0)` | An instant, with an optional JSON payload. Any thread, no allocation. `tNs` 0 is now; it must be within a second of now. False when not recording, after `Dispose`, and when 64 MiB of events wait for the storage (dropped and counted). Throws `ArgumentException` for a name over 256 bytes, a payload that is not JSON or over 65,536 bytes, and a time out of its limits. |
| `long BeginSpan(string name, string payloadJson = null, long tNs = 0)` | Like `Mark`, for something that lasts. Returns the span's id, or 0 when `Mark` would return false and while 4096 spans are open. |
| `bool EndSpan(long span, string payloadJson = null, long tNs = 0)` | Ends a span. False as `Mark`, and for span 0; a dropped end leaves the span open. Throws `ArgumentException` if the span is not open, as one begun in the file before a sleep is not. |
| `int StreamCount`, `string GetLabel(int stream)`, `StreamStats GetStats(int stream)` | Every stream of the session, once configured, with its counters and state. Usable after the stop, until `Dispose`. |
| `bool TryGetHealth(out Health health)` | How far the file's writer is behind and whether a write, sync or low-storage fault occurred. Any thread; usable after stop until `Dispose`. |
| `bool TryGetDeviceStatus(out DeviceStatus status)` | What the device said last: thermal status, battery and free storage, which the `device_status` stream reads every 5 s. Any thread, no allocation, no call to another process. False when not recording and before the first read. |
| `bool TryGetLatestGaze(out GazeSample sample)` | The newest gaze sample, about 20 ms old. Any thread, no allocation. |
| `bool TryGetGazeAt(long tNs, out GazeSample sample)` | The gaze at a time in the last two seconds, between the samples around it. False if one is missing, not valid or too far: nothing is guessed. So it is false for a time newer than the newest sample, such as `Clock.NowNs`. Any thread. |
| `bool TryAcquireLatestFrame(out LiveFrame frame)` | Leases the newest live frame of the RGB camera (`rgb_cv` option `live_frame_interval_frames`; works both with and without `rgb_mr`). Until a newer frame arrives, it leases the same frame again; dispose each lease. Any thread; copies no pixels. False when not recording, before the first frame and without live frames. |
| `bool TryGetLiveFrameStats(out LiveFrameStats stats)` | What became of the live frames. Any thread. |
| `void Stop()` | Stops and closes the file, blocking for most of a second when cameras run, and on a stalled disk until the file is closed. |
| `Task StopAsync()` | The same on a background thread; the task completes when the file is closed. If it has not closed 10 s after the cameras, `session.json` says `closing` meanwhile, then `complete` or `failed`. |
| `Task DiscardAsync()` | Stops and deletes the recording, with its folder; after a stop, waits for it, then deletes. |
| `void Dispose()` | Stops, waits for calls on other threads, and frees the session, or lets the last live frame returned free it. It does not wait for a file still closing after the 10 s: the stop frees the session once the file is closed. |

`Status` (`Ok`, `InvalidArg`, `State`, `IO`, `Unsupported`, `Device`, `Internal`, `Full`, `NoSpace`, `Closing`) mirrors the
C ABI's status codes ([C ABI](c.md)).

## LiveCamera

Use a `LiveCamera` to lease CV frames before, during and between recordings. It can be
created before any `Recorder` in an Android player. Construction checks ABI 16 and allocates
four native NV12 slots. Live frames stay in memory and require no `SetConsent` call.
Every recording still requires `Recorder.SetConsent`. Enable `Ml2RecFeature` for
`T_world_camera`. Without it the transform is NaN and `LiveFrame.CameraPoseValid` is false.

`new LiveCamera()` uses the defaults of `LiveCameraConfig`. To downscale the frames for the app
while keeping the capture size, pass a config when creating the camera.

```csharp
var camera = new LiveCamera(new LiveCameraConfig { LiveWidth = 720, IntervalFrames = 2 });
driver.LiveCamera = camera;
await camera.StartAsync();
```

| Setting | Default | Meaning |
|---|---|---|
| `Width`, `Height` | 1440, 1080 | Even capture dimensions from 16 to 4096 pixels |
| `Fps` | 30 | Capture rate from 1 to 60 frames per second |
| `LiveWidth`, `LiveHeight` | 0, 0 | Keep capture size, or derive a zero dimension exactly from the other. Both resolved sides must be even, at least 16 pixels, within capture size and preserve aspect ratio. |
| `IntervalFrames` | 1 | Offer every Nth frame to the app, from 1 to 60. Recording keeps the full rate. |

| Member | What it does |
|---|---|
| `Status Start()`, `Task<Status> StartAsync()` | Check `Permissions.Camera` on the calling thread. Missing permission or a busy CV camera throws `InvalidOperationException`. The async form starts the workers off-thread. Success means opening has begun. |
| `LiveCameraState State`, `bool IsRecordingAttached`, `LiveCameraState GetState(out bool recordingAttached)` | Read either value or both in one call. States are `Idle`, `Starting`, `Running`, `Paused`, `Failed` and `Stopped`. A failed open or eviction shows as `Failed`. |
| `bool TryAcquireLatestFrame(out LiveFrame frame)` | Lease the latest frame if available. Use the same read-only `Y` and `UV` views as a recorder lease. Dispose each lease promptly to return its slot. |
| `bool GetStats(out LiveFrameStats stats)` | Read cumulative counters and `ReaderFailed`. False after disposal. |
| `void Pause()`, `long Resume()` | Pause closes CV in the background in standby. An attached recording keeps CV open. Resume returns time asleep in nanoseconds or zero and reopens CV when needed. It only acts after a pause, so to recover a foreground eviction (`Failed`), call `Pause()` then `Resume()` or attach a recording. |
| `void Stop()`, `Task StopAsync()` | Stop once, waiting up to 2 s for camera closure. Create another camera to start again. |
| `void Dispose()` | Stop and free native memory after the last lease returns. Frames remain valid across stop and disposal until returned. |

Frame and stats queries, state reads and lease returns work on any thread without managed
allocation in steady state. Holding all slots skips live frames without blocking recording.

Start the camera first. A Camera2 `rgb_cv` recording attaches automatically with matching
capture dimensions, the same rounded frame rate and `live_frame_interval_frames = 0`.
Camera2 `rgb_mr` must match the rounded frame rate too. Keep leasing through `LiveCamera`.
Stop the recorder before the camera. Stopping the camera mid-recording fails `rgb_cv` and
records `camera_hub_stopped`. Other streams continue.

## RecorderDriver

A `MonoBehaviour` that runs first in each frame (`DefaultExecutionOrder(-1000)`). Set
`RecorderDriver.LiveCamera`, `RecorderDriver.Recorder` or both. The driver pauses and resumes
the recorder first, then the camera. On quit it stops the recorder before stopping the camera.
Only a running recorder requests `SleepTimeout.NeverSleep`. If you disable the driver during
a pause, call `LiveCamera.Resume()` yourself on return.

The driver calls `Recorder.WriteFrame` every frame and records app pauses, resumes,
focus changes and OpenXR session states in the events stream. A pause starts when the
app pauses or OpenXR enters `stopping`, `loss_pending` or `exiting`. OpenXR ends its pause
at `synchronized`, `visible` or `focused`. The driver resumes each component once both pauses
have ended. The app owns disposal, including after a stop at quit.

`Recorder` may be set to the next recording's recorder, or to null, at any time. A stopped or disposed
recorder left in it is safe: the driver does nothing with it. Destroying the driver does not stop the
recording. Its events come on the main thread, from the driver's `Update`.

| Event | When |
|---|---|
| `GazeArrived(GazeSample)` | A new gaze sample, at most once per frame: the newest. |
| `StreamChanged(string label, StreamState before, StreamState now)` | A stream's state changed. Checked once a second. A stream with no sample long after the start goes from `Waiting` to `Late`. |
| `EndedBySleep(SleepEnd)` | A sleep of the headset ended the file, after the resume. `SleepEnd` has `AsleepS`, `Closed` (the file closed cleanly) and `Resumed` (the recording goes on in the next file). Without `Resumed` the recorder has stopped: dispose it. With it, span ids start again in the next file, so spans begun before cannot be ended there. |
| `ThermalAlert(int)` | The headset is hot: Android's thermal status (read every 5 s) rose to 2, moderate, or above, or changed while there; 5 is an emergency, 6 a shutdown. The recording goes on. Checked once a second. |
| `LowMemory()` | Android said memory is low. The recording goes on; the events stream has `low_memory`. |
| `Faulted(FaultEnd)` | Free storage fell under 128 MiB, so the recording ended. The core stopped capture at once; the recorder stopped at the next frame or during sleep hand-over (firing `Faulted` instead of `EndedBySleep`) and closed the file. `FaultEnd` has `Reason` (`storage_low`) and `Closed` (the file closed cleanly). `session.json` says `ended_by_fault`. Dispose the recorder. |

## Configuration

| Type | Members |
|---|---|
| `RecordingConfig` | `FromPreset(string)`, `FromJson(string)`, `Presets`; `Enable` and `Disable` (one stream or several), `Set(stream, option, double / long / string)`, `Want(output)`, `AppOwnsMainCamera()`, `ResumeAfterSleep(bool on = true)`, `ToJson()`, `Resolve()`. The builders return the configuration, so calls chain. |
| `Streams` | The stream names as constants (`Streams.RgbCv`, `Streams.EyeGaze`, ...), and `Streams.Imu`, the four IMU streams. |
| `ResolvedConfig` | What `Resolve` gives and `Recorder.Configure` takes: `Json` (what the file keeps), `RequestedJson`, `Streams`, `Preset`, `Added` (each stream the resolver added, with the reason), `SupportedOutputs`, `UnsupportedOutputs` (with what each lacks), `Warnings`, `Permissions` (the Android permissions the streams need), `BytesPerSecond` and `EncoderSessions` (estimates from the registry, not measurements), `ResumeAfterSleep`. |
| `ConfigException` | Thrown by `Resolve`; `Errors` has one line per mistake, starting with the key's path. |
| `RecordingConfigAsset` | A `ScriptableObject` (*Create > ml2rec > Recording Config*). Its `Json` holds the configuration; its Inspector shows each stream with its options, what it records and costs, and any mistake. `ToConfig()` gives a `RecordingConfig`. |

## Live data

| Type | What it is |
|---|---|
| `GazeSample` | `TNs`, `Valid`, `Confidence` (0 low, 1 medium, 2 high); `OriginInHead`, `DirectionInHead`, in the head's frame; `OriginInWorld`, `DirectionInWorld` and `WorldValid`, in `world`; per eye `LeftOpenness`, `RightOpenness`, `LeftPupilDiameter`, `RightPupilDiameter` (NaN if not valid, about 80 ms older than the gaze). In OpenXR's axes, the recording's numbers. |
| `LiveFrame` | A leased frame: `Y` and `UV` (`NativeArray<byte>.ReadOnly`) are views of NV12 pixels in the library's memory, full range, with no padding: `Y` is `Height` rows of `Width` bytes, `UV` is `Height / 2` rows of `Width` bytes, U and V in turn. `Width`, `Height` (`int`), `TNs` (`long`, the recorded frame's capture time), `CameraPoseValid`, `CameraPositionInWorld`, `CameraRotationInWorld` (in `world`, OpenXR's axes), and `Native` with everything else (sensor timestamp, intrinsics, exposure, poses in OpenXR's axes). `Dispose()` returns its slot. Any thread. |
| `Clock` | `NowNs`, the recording's clock (CLOCK_MONOTONIC), and `PredictedDisplayTimeNs`, when the frame being made will be shown (0 if not known): pass it to `Mark` for something drawn, which reads 0 as now. |
| `Coordinates` | `Convert(Vector3)` and `Convert(Quaternion)` between OpenXR's axes and Unity's, either way. |
| `WorldSpace` | `TryFromUnity(Vector3, XROrigin, out Vector3)` and `TryFromUnity(Pose, XROrigin, out Pose)`: a position or pose in Unity's world, in `world`, with OpenXR's axes, ready to store in an event's payload. `TryToUnity` the other way, for a position, a pose or a ray (the gaze), to draw at it. False while OpenXR cannot locate the app's space. On the main thread with an XR Origin, which they read; on another thread pass `TrackingSpaceToUnity(origin)`, a `Matrix4x4` taken on the main thread, in place of the origin. |

`RecordingConfig.AppOwnsMainCamera()` and the `cv_only` preset reserve Main (id 0) for
the app. Both allow live CV frames and rule out `rgb_mr`. With a positive
`live_frame_interval_frames`, the recorder uses CV's `camera2_fanout` when the app owns
Main or Camera2 records MR. Otherwise it opens a separate Main reader.

For recorder leases, `LiveFrame.Width` and `Height` follow `rgb_cv.live_width` and `live_height`. Two zeros keep the
recording size. A single nonzero dimension determines the other exactly. The native core
requires even dimensions of at least 16, no enlargement and the recording aspect ratio.
When `frame.Native.IntrinsicsValid` is nonzero, `frame.Native.Intrinsics` uses live pixel centers.
Downscaling by a width ratio `s` multiplies both focal lengths by `s` and maps each principal
coordinate to `(c + 0.5) * s - 0.5`. Field of view and distortion stay unchanged.
See [live CV integration](../integration.md#7-use-the-camera-image-live) for configuration and GPU upload.

Live poses have the recording's numbers: the gaze's world ray and a live frame's camera pose are in
`world`, in OpenXR's axes, so they go together and match the file. Only what the app draws needs
Unity's space: `WorldSpace.TryToUnity` puts it there, and `TryFromUnity` brings a position from Unity
into `world` before it is recorded.

## Status types

All are plain structs that mirror the C ABI's, read with no allocation.

| Type | Fields |
|---|---|
| `StreamState` | `Idle` (not started, or stopped cleanly), `Waiting` (started, no sample yet), `Late` (still no sample 5 s after the start for a video stream, 2 s for the rest; may still come; never for streams the recorder writes itself or `unity_frame`), `Running`, `Lost` (no sample for about 2 s; may come back), `Failed` (stays so, but for a lost camera, which the next resume reopens). |
| `StreamStats` | `FramesIn`, `FramesWritten`, `FramesDropped` (samples, not records), `BytesWritten`, `LastTNs`, `Gaps` (samples much later than the rate says), `RateHz` (over the last second), `State`, `FramesWithoutPoses` (a video's frames written before their poses were looked up), `FramesInputBusy` (a video's frames dropped before encoding with no free encoder input buffer; included in `FramesDropped`). |
| `Health` | `WriterBacklogBytes`, `WriterLimitBytes` (video is dropped from there on), and the bools `FileFailed`, `SyncFailed` (a power cut may lose data) and `StorageLow` (free storage fell below the recorder's reserve). |
| `DeviceStatus` | `TNs` (when it was read), `FreeStorageBytes` (where the file is), `BatteryPercent`, `BatteryTemperatureDegC`, `Plugged` (Android's: 0 no, 1 charger, 2 USB), `ThermalStatus` (Android's `PowerManager`: 0 none to 6 shutdown). NaN or -1 where the device did not say. |
| `LiveFrameStats` | `FramesIn`, `FramesPublished`, `FramesSkipped` (the app held every other slot), `FramesUnmatched` (no capture result came), `FramesInvalid` (rejected for bad dimensions, strides or plane lengths), `ReaderFailed` (the reader broke or did not open: no new frame comes until a resume opens it again). |

## Permissions and consent

- `Permissions.Request(string[] wanted, Action<HashSet<string>> done)` asks for the missing ones and
  calls `done` once with those granted, a denied one left out. After a prompt `done` runs on Android's
  thread, not Unity's main thread; with nothing missing it runs at once on the caller's. The constants
  `Permissions.Camera`, `EyeTracking` and `PupilSize` name them; `ResolvedConfig.Permissions`, a
  `string[]`, lists what a configuration needs. The package declares all three in the Android manifest.
  `Start` refuses to start while one of them is not granted
  ([the integration guide](../integration.md#3-ask-for-the-permissions)).
- `Consent` is `Obtained` or `NotRequired`, for `Recorder.SetConsent`.

## OpenXR feature

`Ml2RecFeature` (*ml2rec recorder* in the OpenXR settings) hands the runtime to the native core and
asks for the extensions it needs: `XR_ML_eye_tracker`, `XR_ML_user_calibration`,
`XR_KHR_convert_timespec_time` and `XR_MSFT_unbounded_reference_space`. Enable it beside *Magic Leap
2 Support*. Do not open the eye tracker yourself; ml2rec is tested with Magic Leap's *Magic Leap 2 Eye
Tracker* and *Magic Leap 2 User Calibration* features off.

## Ml2Rec.Native

`NativeMethods` declares the C ABI, and `NativeLiveCameraConfig`, `NativeLiveFrame`, `NativeGazeSample`, `FrameInput` and
`XrHandles` mirror its structs. `NativeMethods.CheckAbi()` compares every struct's size with the
library's. Apps need none of it but `LiveFrame.Native`.
