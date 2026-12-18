# C# API

The Unity package `io.github.frostyalien.ml2rec`, namespace `Ml2Rec`, assembly `Ml2Rec.Runtime`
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
| `SetTag(string key, string value)` | A file tag, before `Start`. Every file of the recording gets it. Throws `InvalidOperationException` once started, and for the key `config_json`, which the core writes. |
| `ResolvedConfig Configure(RecordingConfig config)` | Resolves and sets the streams, once, before `Start`. Throws `ConfigException` with every mistake the resolver finds; a few, such as an odd video `width` or an app stream's name, only the core finds, and those throw `InvalidOperationException`. |
| `Configure(ResolvedConfig config)` | The same, for a configuration resolved already. Also tags the file with the requested configuration, the app, Unity and OS versions and the device id. |
| `Status StartSession(string root, string label)` | Like `Start`, into a new folder under `root` named after the UTC time, the app and the label, with `recording.vrs` and `session.json`. |
| `Task<Status> StartSessionAsync(string root, string label)` | The same, with the folder made and the file opened on a background thread, so the app keeps drawing: the recommended start. Call it from the main thread. It throws at once without consent, as `Start` does; the task fails for the rest. `StopAsync` and `Dispose` wait for a start under way. |
| `Status Start(string vrsPath)` | Opens the file and starts the streams. Returns `Ok`, or the first stream failure while the session still runs (`Unsupported`, `Device`). Throws `InvalidOperationException` for `IO`, `State`, `InvalidArg` and `Internal`, without consent (before any folder or file is made), with under 256 MiB of free storage (`IO`, with no file), and while another recording runs. A camera opens in the background: watch its state. |
| `Task<Status> StartAsync(string vrsPath)` | `Start` on a background thread, as `StartSessionAsync`. |
| `string FolderPath` | The session folder, or null after `Start`. |
| `bool IsRunning` | From `Start` until a stop, a discard, or a sleep or a fault that ends the file. |
| `bool FileFailed` | True once a write to the file failed, as on a full disk; nothing more is recorded. Known about a second later. |
| `void WriteFrame()` | Records the Unity frame. Once per frame, main thread, no allocation. `RecorderDriver` calls it. |
| `double LastWriteFrameMs` | How long the last `WriteFrame` took on the main thread, in milliseconds; 0 before the first. The next frame records it as `main_thread_capture_ms`. |
| `bool Mark(string name, string payloadJson = null, long tNs = 0)` | An instant, with an optional JSON payload. Any thread, no allocation. `tNs` 0 is now; it must be within a second of now. False when not recording, after `Dispose`, and when 63 MiB of events wait for the storage (dropped and counted; the last of the 64 MiB is kept for the recorder's own). Throws `ArgumentException` for a name over 256 bytes, a payload that is not JSON or over 65,536 bytes, and a time out of its limits. |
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

## RecorderDriver

A `MonoBehaviour` that runs first in each frame (`DefaultExecutionOrder(-1000)`). Set its `Recorder`
field. Every frame it calls `WriteFrame`; it records the app's pauses, resumes and focus changes, and
each OpenXR session state, in the events stream, keeps the headset awake while recording
(`Screen.sleepTimeout`; the power button still puts it to sleep), and stops the recording when the app
quits: a stop in its `OnApplicationQuit` that waits at most 10 s for a file on a stalled disk, without `Dispose`. A pause begins at the app's pause or at
OpenXR's `stopping`, `loss_pending` or `exiting`; the two are tracked separately, an OpenXR pause
ends at `synchronized`, `visible` or `focused`, and the recording resumes once both have ended.

`Recorder` may be set to the next recording's recorder, or to null, at any time. A stopped or disposed
recorder left in it is safe: the driver does nothing with it. Destroying the driver does not stop the
recording. Its events come on the main thread, from the driver's `Update`.

| Event | When |
|---|---|
| `GazeArrived(GazeSample)` | A new gaze sample, at most once per frame: the newest. |
| `StreamChanged(string label, StreamState before, StreamState now)` | A stream's state changed. Checked once a second. A stream with no sample long after its source began to open goes from `Waiting` to `Late`. |
| `EndedBySleep(SleepEnd)` | A sleep of the headset ended the file, after the resume. `SleepEnd` has `AsleepS`, `Closed` (the file closed cleanly) and `Resumed` (the recording goes on in the next file). Without `Resumed` the recorder has stopped: dispose it. With it, span ids start again in the next file, so spans begun before cannot be ended there. |
| `ThermalAlert(int)` | The headset is hot: Android's thermal status (read every 5 s) rose to 2, moderate, or above, or changed while there; 5 is an emergency, 6 a shutdown. The recording goes on. Checked once a second. |
| `LowMemory()` | Android said memory is low. The recording goes on; the events stream has `low_memory`. |
| `Faulted(FaultEnd)` | Free storage fell under 128 MiB, so the recording ended. The core stopped capture at once; the recorder stopped at the next frame or during sleep hand-over (firing `Faulted` instead of `EndedBySleep`) and closed the file. `FaultEnd` has `Reason` (`storage_low`) and `Closed` (the file closed cleanly). `session.json` says `ended_by_fault`. Dispose the recorder. |

## Configuration

| Type | Members |
|---|---|
| `RecordingConfig` | `FromPreset(string)`, `FromJson(string)`, `Presets`; `Enable` and `Disable` (one stream or several), `Set(stream, option, double / long / string)`, `Want(output)`, `AppOwnsMainCamera()`, `ResumeAfterSleep(bool on = true)`, `RegisterStream<T>(name, rateHz = 0)` (an app stream, below), `ToJson()`, `Resolve()`. The builders return the configuration, so calls chain. A JSON configuration with its own `app_streams` is refused: app streams are declared in code. |
| `Streams` | The stream names as constants (`Streams.RgbCv`, `Streams.EyeGaze`, ...), and `Streams.Imu`, the four IMU streams. |
| `ResolvedConfig` | What `Resolve` gives and `Recorder.Configure` takes: `Json` (what the file keeps), `RequestedJson`, `Streams`, `Preset`, `Added` (each stream the resolver added, with the reason), `SupportedOutputs`, `UnsupportedOutputs` (with what each lacks), `Warnings`, `Permissions` (the Android permissions the streams need), `MissingPermissions()` (those missing now, each with the streams that need it: start skips those streams), `BytesPerSecond` and `EncoderSessions` (estimates from the registry, not measurements; an app stream counts its rate × its record's bytes and 8), `ResumeAfterSleep`, `AppStreams` (their names, in the order registered). |
| `ConfigException` | Thrown by `Resolve`; `Errors` has one line per mistake, starting with the key's path. |
| `RecordingConfigAsset` | A `ScriptableObject` (*Create > ml2rec > Recording Config*). Its `Json` holds the configuration; its Inspector shows each stream with its options, what it records and costs, and any mistake. `ToConfig()` gives a `RecordingConfig`. |

### App streams

A stream the app writes itself, a struct at a time:

```csharp
[StructLayout(LayoutKind.Sequential)]
struct TrialState                // fields in order of falling alignment
{
    public long TrialId;
    public Vector3 TargetInWorldM;  // in world, OpenXR axes: recorded as f32[3]
    public float ElapsedS;
    public byte Phase;              // never bool
}

var config = RecordingConfig.FromPreset("cv_mr").RegisterStream<TrialState>("app_trial_state");  // rateHz 0: when something happens
recorder.Configure(config);
AppStream<TrialState> trials = recorder.AppStream<TrialState>("app_trial_state");
Status s = trials.Write(in state);                 // stamped now
Status t = trials.Write(in state, displayTimeNs);  // a time the app has
```

- `RegisterStream<T>(name, rateHz = 0)`: `name` is `app_` then a lowercase letter and up to 31
  lowercase letters, digits or `_`. `T` is a sequential struct (not `Pack = 1`) of `sbyte byte short
  ushort int uint long ulong float double`, `Vector3` (f32[3]), `Quaternion` (f32[4], its name ending
  in `Qxyzw`) and fixed float buffers (f32[N]), in order of falling alignment so that its only padding
  is at its end; at most 64 fields and 4096 bytes. Field names become snake_case by one rule: an `_`
  before each capital that does not follow one (`TargetInWorldM` is `target_in_world_m`, `Pos2D` is
  `pos2_d`), and a name starting `T_` keeps its `T` (`T_WorldHead` is `T_world_head`). Throws
  `ArgumentException` for a field it cannot map, a wrong order and a name registered twice; the core
  checks the rest at `Configure`.
- `Recorder.AppStream<T>(name)`: after `Configure`, the handle for the type registered under that
  name (`ArgumentException` for another type or name). One handle serves every file of the recording.
- `AppStream<T>.Write(in T value)` stamps now; `Write(in T value, long tNs)` takes a time on `Clock`'s
  clock within 1 s of now and not before the start (0 is `InvalidArg`). Any thread, about 1 µs, no
  allocation, never throws. It returns `Ok` once the record is admitted to the file; `InvalidArg` for a
  time out of bounds; `NoSpace` or `IO` once storage or a write ended capture, until the recording
  ends; `State` while not recording, paused, between a sleep's files or once a stop or discard is
  asked for (a refused record is never moved to the next file); `Full` when the stream's ring is full
  (counted as dropped).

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

`LiveFrame.Width` and `Height` follow `rgb_cv.live_width` and `live_height`. Two zeros keep the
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
| `StreamState` | `Idle` (not started, or stopped cleanly), `Waiting` (started, no sample yet), `Late` (still no sample 10 s after its source began to open for a camera, 5 s for a caller's video, the larger of 2 s and 3 periods for the rest; may still come; never for event streams, app streams, `device_status` or those the recorder writes itself), `Running`, `Lost` (no sample for the larger of 2 s and 3 periods; may come back; never for event streams or `device_status`), `Unavailable` (skipped at the start for a missing permission; stays so, and the recording goes on), `Failed` (for `StreamStats.Reason`, which is `None` when the file failed rather than the source; stays so, but for a lost camera, which the next resume reopens, and an OpenXR source in a new OpenXR session). |
| `StreamStats` | `FramesIn`, `FramesWritten`, `FramesDropped` (samples, not records), `BytesWritten`, `LastTNs`, `Gaps` (samples much later than the rate says), `RateHz` (over the last second), `State`, `FramesWithoutPoses` (a video's frames written before their poses were looked up), `FramesInputBusy` (a video's frames dropped before encoding with no free encoder input buffer; included in `FramesDropped`), `Reason` (a `SourceReason`: why it is `Unavailable` or `Failed`). |
| `SourceReason` | `None`, `PermissionMissing` (skipped), `Error` (the runtime or the device reported one), as `ml2rec_source_reason`. |
| `Health` | `WriterBacklogBytes`, `WriterLimitBytes` (video is dropped from there on), and the bools `FileFailed`, `SyncFailed` (a power cut may lose data) and `StorageLow` (free storage fell below the recorder's reserve). |
| `DeviceStatus` | `TNs` (when it was read), `FreeStorageBytes` (where the file is), `BatteryPercent`, `BatteryTemperatureDegC`, `Plugged` (Android's: 0 no, 1 charger, 2 USB), `ThermalStatus` (Android's `PowerManager`: 0 none to 6 shutdown). NaN or -1 where the device did not say. |
| `LiveFrameStats` | `FramesIn`, `FramesPublished`, `FramesSkipped` (the app held every other slot), `FramesUnmatched` (no capture result came), `FramesInvalid` (rejected for bad dimensions, strides or plane lengths), `ReaderFailed` (the reader broke or did not open: no new frame comes until a resume opens it again). |

## Permissions and consent

- The app declares the permissions; the package adds none to the manifest. A Project Validation rule
  names those a recording config asset needs that the main manifest lacks.
- `Permissions.Request(string[] wanted, Action<HashSet<string>> done)` asks Android for those the app
  does not hold, and calls `done` once with those granted. Android refuses an undeclared one at once.
  After a prompt `done` runs on Android's thread, not Unity's main thread; with nothing to ask it runs
  at once on the caller's. The constants `Camera`, `EyeTracking`, `PupilSize`, `HandTracking`,
  `MarkerTracking`, `FacialExpression` and `SpatialMapping` name them (hand tracking and markers are
  normal permissions, granted at install once declared); `ResolvedConfig.Permissions`, a `string[]`,
  lists what a configuration needs.
- At each start, and at each start after a sleep, a stream whose permission is missing is skipped: in the
  file, empty, `Unavailable` with the reason. `ResolvedConfig.MissingPermissions()`
  lists what is missing now, each with its streams
  ([the integration guide](../integration.md#3-declare-and-ask-for-the-permissions)).
- `Consent` is `Obtained` or `NotRequired`, for `Recorder.SetConsent`.

## OpenXR feature

`Ml2RecFeature` (*ml2rec recorder* in the OpenXR settings) hands the runtime to the native core and
asks for the extensions it needs: `XR_ML_eye_tracker`, `XR_ML_user_calibration`,
`XR_KHR_convert_timespec_time` and `XR_MSFT_unbounded_reference_space`. Enable it beside *Magic Leap
2 Support*. Do not open the eye tracker yourself; ml2rec is tested with Magic Leap's *Magic Leap 2 Eye
Tracker* and *Magic Leap 2 User Calibration* features off.

## Ml2Rec.Native

`NativeMethods` declares the C ABI, and `NativeLiveFrame`, `NativeGazeSample`, `FrameInput` and
`XrHandles` mirror its structs. `NativeMethods.CheckAbi()` compares the ABI version, and every
mirrored struct's size and field offsets, with the library's, before any other native call. Apps need none of it but `LiveFrame.Native`.
