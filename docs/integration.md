# Recording from your own app

This guide takes a Unity app from nothing to a recording that you read in Python. Every stream and
option is in [the configuration reference](configuration.md), every call in the API pages
([C#](api/csharp.md), [Python](api/python.md)), and what a field means in
[the recording format](format.md); why things are as they are is in [the design](design.md).

## 1. Set up the project

ml2rec is installed from a clone of its repository, by path (prebuilt `libml2rec.so` binaries are attached to GitHub Releases).

```bash
git clone https://github.com/FrostyAlien/ml2rec.git
```

- **Unity 6000.0** with the Android build target.
- **Magic Leap's Unity SDK 2.6.0** comes from Magic Leap's scoped registry, which the project's
  `Packages/manifest.json` needs before it can add ml2rec (ml2rec depends on the SDK):

  ```json
  "scopedRegistries": [
    {"name": "Magic Leap", "url": "https://registry.npmjs.org", "scopes": ["com.magicleap"]}
  ]
  ```

- **Build the native library once**, on macOS or Linux: `unity/build_native.sh` in the clone. It needs
  CMake, Ninja and the Android NDK that Unity 6000.0.37f1 ships; the script looks for it where Unity Hub
  installs it on macOS, so set `ANDROID_NDK` on Linux or for any other NDK. Magic Leap's C SDK 1.12.0
  (MLSDK) is optional: the build reads one OpenXR header from it at `~/MagicLeap/mlsdk/v1.12.0` (or set
  `ML2REC_MLSDK_DIR`), and otherwise uses the copy vendored in `native/third_party/openxr`. The script
  puts `libml2rec.so` into the package.
- **Add the package by path**, from the clone where you built the library: in *Window > Package
  Manager*, *+ > Install package from disk*, pick
  `unity/Packages/org.synteraction.ml2rec/package.json`. Or add this line to the dependencies in
  your project's `Packages/manifest.json`:
  `"org.synteraction.ml2rec": "file:<clone>/unity/Packages/org.synteraction.ml2rec"`.
  A git URL does not work yet: the library is built into your clone and is not in git. The package
  brings with it Magic Leap's Unity SDK 2.6.0, OpenXR 1.14.3, XR Core Utils 2.3.0 and Newtonsoft JSON.
  Its code is the assembly `Ml2Rec.Runtime`, which scripts outside an assembly definition see by
  themselves. An assembly definition of yours references `Ml2Rec.Runtime`, and `Unity.XR.CoreUtils`
  too if it calls `WorldSpace`.
- **Player settings** (Android). Magic Leap's
  [Configure Project Settings](https://developer-docs.magicleap.cloud/docs/guides/unity-openxr/getting-started/configure-unity-settings/)
  page has the full list. ml2rec is tested with these, which the repository's own project sets in
  `unity/Assets/Editor/ProjectSetup.cs`: IL2CPP; target architecture x86-64 only; minimum and target
  API level 29; application entry point *Activity*, not *GameActivity*; *Auto Graphics API* off with
  Vulkan only; DXT texture compression; *Frame Timing Stats* on, for the frame times `unity_frame`
  records.
- **XR Plug-in Management**, Android tab: OpenXR on, *Initialize XR on Startup* on. Under *OpenXR*,
  enable the features *Magic Leap 2 Support*, *Magic Leap 2 Rendering Extensions* and *ml2rec recorder* (and
  the *Magic Leap 2 Controller Interaction Profile* if you use the controller). *ml2rec recorder* hands
  the runtime to the recorder and asks for the extensions it needs, the eye tracker's and the user
  calibration's among them. Leave Magic Leap's *Magic Leap 2 Eye Tracker* and *Magic Leap 2 User
  Calibration* features off: ml2rec is tested without them, and it opens the eye tracker itself.
- **A camera that follows the head**, for example a *Tracked Pose Driver* (Input System) on the main
  camera with `<XRHMD>/centerEyePosition` and `<XRHMD>/centerEyeRotation`, as the sample has. An *XR
  Origin* is optional: if the camera sits under one, pass it to `WorldSpace` (step 6). Without one,
  pass null, which takes the camera's parents, if it has any, to sit unmoved at the scene's origin.

## 2. Choose what to record

Start from a preset and change it:

| Preset | Records |
|---|---|
| `cv_mr` | the camera image, the mixed reality view, gaze, head pose and the IMU |
| `cv_only` | CV video, gaze, head pose and the IMU. Your app owns Main and can request [live CV frames](#7-use-the-camera-image-live). |
| `gaze_only` | gaze, head pose and the IMU |

Every recording also has the clocks' time pairs, the app's frames, which space `world` is, device
status, events and the recorder's own statistics.

```csharp
using Ml2Rec;

var config = RecordingConfig.FromPreset("cv_mr")
    .Disable(Streams.RgbMr)                     // no mixed reality view
    .Set(Streams.HeadPose, "rate_hz", 120)
    .Set(Streams.RgbCv, "bitrate_bps", 20000000)
    .Want("gaze_point_in_rgb_cv");              // fails now if the recording could not support it
ResolvedConfig resolved = config.Resolve();     // throws a ConfigException that lists every mistake
```

The same configuration can be JSON (`RecordingConfig.FromJson`), for example from a file:

```json
{"version": 1, "preset": "cv_mr", "streams": {"rgb_mr": {"enabled": false}, "head_pose": {"rate_hz": 120}}}
```

To check such a file on your computer before you build, run `ml2rec resolve config.json` (with `--json` for
everything the resolver gives). It lists the streams, what it added and why, the outputs the
recording can support, the permissions to ask for, and an estimate of the bytes per second and encoder
sessions. If the configuration cannot be recorded, it lists every mistake and exits with 2.

[The configuration reference](configuration.md) lists every stream with its options and limits. The
resolver adds what a stream or a wanted output needs (it says why in `resolved.Added`), but it never
switches on a camera or the eye tracker by itself: it tells you to.

## 3. Ask for the permissions

`resolved.Permissions` is a `string[]` of the Android permissions the streams need. After a prompt,
`Request` calls back on Android's thread, not Unity's main thread; with nothing to ask, it calls back
at once, on yours. So wait for the answer on the main thread, in a coroutine for example:

```csharp
HashSet<string> granted = null;
Permissions.Request(resolved.Permissions, g => granted = g);
while (granted == null) yield return null;
foreach (string p in resolved.Permissions)
    if (!granted.Contains(p)) Debug.LogWarning("denied: " + p);
```

`Start` refuses to start while a permission the streams need is not granted: it throws
`InvalidOperationException`, naming each missing permission and the streams that need it, before it
makes any folder or file. Leave those streams out of the configuration, or ask again. After a prompt,
wait a second for the eye tracker to start, as the sample does; an eye stream that still has no
sample 2 s after the start is `Late` (step 8).

If the wearer denies the camera, Android also blocks it in its app-ops. This undoes that:

```bash
adb shell appops set --uid <your.package.name> CAMERA allow
```

## 4. Record

Check the headset first: [before each session](#before-each-session).

```csharp
var recorder = new Recorder();
recorder.SetConsent(Consent.Obtained, "my-protocol-2026");   // else the start throws InvalidOperationException
recorder.SetTag("participant", "p01");                       // any tags you need
recorder.Configure(resolved);
await recorder.StartSessionAsync(Application.persistentDataPath, "p01");
var driver = gameObject.AddComponent<RecorderDriver>();
driver.Recorder = recorder;                                  // one call per frame, no allocation
```

`StartSessionAsync` makes a folder named after the UTC time, the app and the label, such as
`20261202T124019Z_com_example_study_p01`, with `recording.vrs` and `session.json`;
`recorder.FolderPath` gives it. It opens the file on a background thread, so the app keeps drawing;
call it from the main thread, and from a coroutine wait for its task with
`yield return new WaitUntil(() => task.IsCompleted)`. `StartSession` does the same on the calling
thread. Both throw at once, before making anything, without consent or a permission (step 3).
Large recordings are split into `recording.vrs_1` and so on; readers open them by the first. The
writer holds about the last 2 s, and the file is synced to the disk every 10 s: a power cut can lose
about the last 12 s.

Stop on a background thread so the app keeps drawing, then free the recorder:

```csharp
await recorder.StopAsync();    // or recorder.DiscardAsync() to delete everything, also after a stop
recorder.Dispose();
```

The recorder runs on the headset only: in the Editor `new Recorder()` throws
`PlatformNotSupportedException`.

**The driver across recordings.** A `Recorder` is one recording; make a new one for the next. The
driver can stay: set its `Recorder` field to the next recorder, or to null. A stopped or disposed
recorder is safe to leave in it, as the driver then does nothing with it. Destroying the driver does
not stop the recording, but the app's frames, pauses and sleeps then go unseen: stop first. When one driver serves
several recordings, it resets its per-stream state for the new recorder, so `StreamChanged` begins
from `Idle`.

**Quit.** In `OnApplicationQuit` the driver stops the recording, which blocks for most of a second when
cameras run; it does not dispose the recorder. On a stalled disk it waits at most 10 s for the file to close, and
`session.json` can then stay at `recording` or `closing`. Unity does not order `OnApplicationQuit` across components, so to
end your spans first, end them and stop the recorder in your own `OnApplicationQuit`: the driver then
finds it stopped. `Stop` has no such bound and waits on a stalled disk until the file closes, so to keep
one there, wait on `StopAsync()` with a timeout instead. A span still open at the stop stays open in the file (`ml2rec.events.spans` gives it no
end). Disposing the recorder afterwards, in `OnDestroy` for example, is fine. When Android kills the
app, nothing is called: `session.json` stays at `recording`, and the file holds what was written up to
about three seconds before.

When the app pauses, for the home menu for example, the recording goes on: the pause is a gap in the same
file, and `ml2rec check` counts the samples missing there apart from drops. A sleep of the headset ends
the recording instead. At the resume the driver closes the file without waiting for the cameras, marks it
as ended by a sleep (in the file and in `session.json`), and then tells your app:

```csharp
driver.EndedBySleep += end => Debug.Log($"a sleep of {end.AsleepS:F0} s ended the recording");
```

Without `Resumed` the recorder has stopped: dispose it. Spans open at the sleep stay open in its file.

With `RecordingConfig.ResumeAfterSleep()` (`"resume_after_sleep": true` in JSON, a checkbox in the
Inspector; not tested on the headset yet, as no real suspend has been recorded with it) the recording goes
on instead, in `recording_2.vrs` of the same folder, then `recording_3.vrs`
and so on: the same configuration and tags, and the tag `continues_file` naming the file before.
`end.Resumed` says whether it did. Its counters start again from zero, and so do the file's span ids. A
span begun before the sleep stays open in the file before: `EndSpan` throws `ArgumentException` for it,
and no span of the next file is ended by mistake. Begin such spans again after the resume.
A stop, discard, quit or `Dispose` while the sleep's file is still closing ends the recording there: the
next file does not go on, or, if it had just started, is stopped at once. In Python, `Session` reads the
folder as one recording; `ml2rec export`, `export-mp4` and `view`, and `gaze_in_world` and
`gaze_in_video`, read one file at a time.

One recording at a time. The driver keeps the headset awake while it records (`Screen.sleepTimeout`); a
sleep forced with the power button still comes.

A recording needs 256 MiB of free storage to start. When less than 128 MiB is left, it ends: capture stops
at once, the recorder closes the file at the next frame, the file and `session.json` (`ended_by_fault`,
with `"fault": "storage_low"`) say why, and the driver tells your app:

```csharp
driver.Faulted += end => Debug.LogWarning($"the recording ended: {end.Reason}");
```

## 5. Mark what happens

```csharp
// Something drawn: its time is when the frame is shown.
recorder.Mark("stimulus_on", "{\"id\": 3}", Clock.PredictedDisplayTimeNs);
long trial = recorder.BeginSpan("trial", "{\"condition\": \"A\"}");
// ...
recorder.EndSpan(trial, "{\"answer\": 2}");
```

Marks and spans take any thread and allocate nothing. An event's time must be within a second of
`Clock.NowNs`. `Clock.PredictedDisplayTimeNs` is 0 when it is not known, before the first frame for
example; `Mark` reads a time of 0 as now, so the call above needs no check. The driver records the
app's pauses and focus changes by itself. Events are written even when the storage falls behind, up
to 64 MiB of them waiting; past that, `Mark` returns false and the event is counted as dropped. So is a
span begun while 4096 are open.

## 6. Use the gaze live

`GazeArrived` comes on the main thread, from the driver's `Update`, which runs before your scripts'.
To show the gaze in the headset, draw it, with a `LineRenderer` for example (`Debug.DrawRay` draws only
in the Editor's Scene view):

```csharp
// xrOrigin: the scene's XR Origin (Unity.XR.CoreUtils), or null if the camera has none
// line: a LineRenderer with two positions and useWorldSpace on
driver.GazeArrived += gaze => {
    if (gaze.Valid && gaze.WorldValid
        && WorldSpace.TryToUnity(new Ray(gaze.OriginInWorld, gaze.DirectionInWorld), xrOrigin, out Ray ray)) {
        line.SetPosition(0, ray.GetPoint(0.3f));   // beyond the camera's near plane
        line.SetPosition(1, ray.GetPoint(3f));
        line.enabled = true;
    } else {
        line.enabled = false;
    }
};
```

Samples have the recording's numbers: OpenXR's axes, and the world ray in `world`. To draw at one,
`WorldSpace.TryToUnity` puts it in Unity's world through your XR Origin (pass null without one). With an
origin it reads its Transform, so call it on the main thread; from another thread pass
`WorldSpace.TrackingSpaceToUnity(origin)`, taken on the main thread, in its place. Do not open the eye
tracker yourself.

`TryGetLatestGaze` gives the newest sample from any thread. A sample reaches the library about 20 ms
after its time (measured on the headset), so the newest is that old. `TryGetGazeAt(tNs, ...)` gives the
gaze at a time of the last two seconds, between the samples around it: `tNs` is on `Clock`'s clock, such
as a live frame's `TNs` (step 7) or an event's time. It returns false when there is no sample after
`tNs` yet, so `Clock.NowNs` and `Clock.PredictedDisplayTimeNs` are too new for it; ask again a frame
later.

## 7. Use the camera image live

### Keep CV open between recordings

Use one `LiveCamera` when the app needs images before, during and after recording. Ask
for `Permissions.Camera` as in [step 3](#3-ask-for-the-permissions) and wait for the grant
on the main thread. Enable `Ml2RecFeature` for exposure poses. Without it,
`T_world_camera` contains NaNs. Check `frame.CameraPoseValid` before using the pose.

```csharp
var driver = gameObject.AddComponent<RecorderDriver>();
var camera = new LiveCamera(new LiveCameraConfig {
    Width = 1440, Height = 1080, Fps = 30,
    LiveWidth = 640, LiveHeight = 480, IntervalFrames = 1
});
driver.LiveCamera = camera;
await camera.StartAsync();
```

Keep both objects for the whole run. `StartAsync` starts opening CV. Watch `camera.State`
for `Running` or `Failed` and read frames with `camera.TryAcquireLatestFrame(out LiveFrame frame)`.
Return each lease with `frame.Dispose()`, including repeated reads. `camera.GetStats(out LiveFrameStats stats)`
counts publication and skips across files. Four slots stay in memory. The camera writes
nothing to disk, needs no `SetConsent()` call and never requests `SleepTimeout.NeverSleep`.
Show the wearer separate camera and recording indicators.

For each recording, follow [step 4](#4-record) with the **same driver**. Call
`Recorder.SetConsent()`, configure the recorder, start it and assign `driver.Recorder`.
Leave `rgb_cv.live_frame_interval_frames = 0` and choose the live size and interval on
the camera. Match the capture width, height and fps. Camera2 MR must also match the
camera's fps. Rates are compared after rounding to whole fps. The default `cv_only`
and `cv_mr` presets match this example. A compatible CV recording attaches automatically
(`camera.IsRecordingAttached`, VRS tag `capture_source = camera2_hub`). Keep reading
from the camera. A recording without CV leaves the camera independent.

The driver handles app and XR pauses. Standby releases CV on pause and reopens it on
resume. An attached recording keeps CV open during an ordinary pause. Stop each recorder
before stopping the camera. At the end of the last recording, shut down in order.

```csharp
await recorder.StopAsync();
driver.Recorder = null;
recorder.Dispose();
await camera.StopAsync();
driver.LiveCamera = null;
camera.Dispose();
```

For another file, keep the camera running and replace just the recorder. A stopped camera
cannot restart. Leases remain readable after disposal until returned. If you stop the camera
mid-recording, `rgb_cv` fails and logs `camera_hub_stopped`. Other streams continue.
If both stops overlap after the recorder has ended image input, late capture results can
miss the encoder drain. The recorder counts unmatched trailing outputs as dropped and
keeps `frames_in = frames_written + frames_dropped` without failing the ending stream.

### Acquire frames only during recording

Without a persistent camera, set a positive live-frame interval on `rgb_cv`. Use `cv_only` if your app needs Main.
This preset sets `main_camera_owner = app`, so the recorder leaves Main (id 0) free and
uses CV's internal `camera2_fanout` for both recording and live frames. The only stream
this ownership setting rules out is `rgb_mr`.

```csharp
var config = RecordingConfig.FromPreset("cv_only")
    .Set(Streams.RgbCv, "live_frame_interval_frames", 1)
    .Set(Streams.RgbCv, "live_width", 640);
```

This records 1440×1080 H.265 with the original calibration and leases 640×480 NV12.
To record mixed reality too, use `cv_mr` with the same live options. The library must own
Main and both streams must use the same frame rate. CV still uses fanout. If you disable
MR and keep library ownership, a separate Main reader supplies live frames while CV records
on its zero-copy surface.

Set `live_frame_interval_frames` to 3 for every third frame or 0 to disable delivery.
`live_width` and `live_height` default to 0. Two zeros keep recording size. One zero derives
the missing side exactly, so `live_height = 540` alone gives 720×540. The native core checks
the size even when delivery is disabled. Both dimensions must be even, at least 16 pixels,
within the recording size and exactly proportional to it. No rounding, stretching or cropping
is applied.

### Read a leased frame

Both sources return the same frame layout. For persistent capture, use `camera` in place
of `recorder` for acquisition and query gaze only while recording it.

Check `frame.Native.IntrinsicsValid` before using `Intrinsics`. With `s = live width / recording width`,
the live values start with `width, height, fx*s, fy*s, (cx+0.5)*s-0.5, (cy+0.5)*s-0.5`.
These use pixel centers with the top-left center at (0, 0). Field of view and distortion
stay unchanged. Missing, nonfinite or size-mismatched source geometry leaves the scaled
calibration invalid. Use the live values directly for projection.

```csharp
// lastTNs: a long field of your script
if (recorder.TryAcquireLatestFrame(out LiveFrame frame)) {
    using (frame) {
        if (frame.TNs != lastTNs) {                                   // the same frame comes back until a newer one
            lastTNs = frame.TNs;
            byte luma = frame.Y[y * frame.Width + x];                // NV12, rows of Width bytes
            recorder.TryGetGazeAt(frame.TNs, out GazeSample gaze);   // the gaze at the exposure
            if (frame.CameraPoseValid) { /* frame.CameraPositionInWorld, frame.CameraRotationInWorld */ }
        }
    }
}
```

`frame.Y` and `frame.UV` are `NativeArray<byte>.ReadOnly` views of the library's memory, not copies.
`Width` and `Height` are `int`s. The pixels are NV12, full range, with no padding: `Y` is `Height` rows
of `Width` bytes, and `UV` is `Height / 2` rows of `Width` bytes, U and V in turn, so the chroma of pixel
(x, y) is `UV[(y / 2) * Width + (x / 2) * 2]` (U) and the byte after it (V). `TryAcquireLatestFrame`
leases the newest frame each time: until a newer one arrives it gives the same frame again (the same
`TNs`), and each lease is disposed on its own.

`TryGetGazeAt` at a frame's time needs a gaze sample after that time. In a desk run, recorded camera
frames reached the file's writer 35-41 ms after their capture time, and gaze samples arrive about 20 ms
after theirs, so the sample should usually be there; how often it is missing for live frames was not
measured. When it is, ask again on the next Unity frame: the time stays usable for two seconds.

`frame.TNs` is the capture time the recorded frame has, and `frame.Native` holds the rest: the sensor
timestamp, the intrinsics and the poses. A pose lookup that finishes after the recorder stopped
waiting for it (10 ms) still reaches the live frame, so its poses can be known where the recorded
frame's are NaN. The camera's pose is in `world` with OpenXR's axes, like the
live gaze, so the two go together; `WorldSpace.TryToUnity` puts either in Unity's world. Dispose each frame soon. The frames sit
in a ring of four: while your app holds three older ones, newer frames are skipped for it, and
`recorder.TryGetLiveFrameStats` or `camera.GetStats` counts them. If the reader breaks, or does not open, `TryAcquireLatestFrame`
returns false and the stats say `ReaderFailed`. Failure of a separate Main reader leaves CV
recording active. Losing the shared fanout reader interrupts both CV recording and live delivery.
The recording never loses a frame to the ring. A frame may be held past `Stop`; the recorder's `Dispose`
frees the session once the last frame is back. Keep pixels in native memory. With no persistent camera and recording-time delivery off,
no live reader is opened and no live pixels are copied.

### Upload live NV12 to a RenderTexture

For a GPU consumer, create a material with the shader `Live/NV12` and a live-sized
`RenderTexture` with `GraphicsFormat.R8G8B8A8_UNorm` and no depth or mipmaps.
Keep both across frames. The destination stores camera RGB code values without sRGB
conversion. Leave any model-specific preprocessing to the consumer.

Run the bridge on Unity's main thread. Call `LiveUpload.Setup(width, height, material)` once per live
size. Call `LiveUpload.Upload(frame, material, target)` inside the lease for each new timestamp. Enable unsafe
code in the app assembly. The [pointer overload](https://docs.unity3d.com/6000.0/Documentation/ScriptReference/Texture2D.LoadRawTextureData.html)
copies into reusable texture storage without a managed pixel array or per-frame GC allocation.
The GPU upload still costs bandwidth. Profile it separately from acquisition. Call `LiveUpload.Release()`
at teardown or before changing size.

```csharp
using System;
using Ml2Rec;
using UnityEngine;
using UnityEngine.Experimental.Rendering;

static class LiveUpload
{
    static Texture2D y, uv;

    static Texture2D Plane(int w, int h, GraphicsFormat format) =>
        new Texture2D(w, h, format, TextureCreationFlags.None) {
            filterMode = FilterMode.Point, wrapMode = TextureWrapMode.Clamp
        };

    internal static void Setup(int width, int height, Material material)
    {
        y = Plane(width, height, GraphicsFormat.R8_UNorm);
        uv = Plane(width / 2, height / 2, GraphicsFormat.R8G8_UNorm);
        material.SetTexture("_UV", uv);
    }

    internal static unsafe void Upload(in LiveFrame frame, Material material, RenderTexture target)
    {
        if (frame.Width != y.width || frame.Height != y.height) return;
        int n = frame.Width * frame.Height;
        y.LoadRawTextureData((IntPtr)frame.Native.Data, n);
        uv.LoadRawTextureData((IntPtr)(frame.Native.Data + n), n / 2);
        y.Apply(false, false);
        uv.Apply(false, false);
        var previous = RenderTexture.active;
        Graphics.Blit(y, target, material, 0);
        RenderTexture.active = previous;
    }

    internal static void Release()
    {
        UnityEngine.Object.Destroy(y);
        UnityEngine.Object.Destroy(uv);
        y = uv = null;
    }
}
```

The first uploaded row is the camera's top row at texture `v = 0`. Flip both planes once
for an upright Unity image with the top at `v = 1`. Point sampling selects one U,V pair
per 2×2 luma block. The [ML2 camera format](format.md) uses full-range BT.601, so neutral
chroma is 128/255 and luma needs no limited-range expansion.

```hlsl
Shader "Live/NV12" {
    Properties {
        _MainTex ("Y", 2D) = "black" {}
        _UV ("UV", 2D) = "gray" {}
    }
    SubShader {
        Cull Off ZWrite Off ZTest Always
        Pass {
            CGPROGRAM
            #pragma target 3.5
            #pragma vertex vert_img
            #pragma fragment frag
            #include "UnityCG.cginc"
            Texture2D _MainTex, _UV;
            SamplerState sampler_MainTex, sampler_UV;

            float4 frag(v2f_img i) : SV_Target {
                float2 p = float2(i.uv.x, 1.0 - i.uv.y);
                float y = _MainTex.Sample(sampler_MainTex, p).r;
                float2 c = _UV.Sample(sampler_UV, p).rg - 128.0 / 255.0;
                float3 rgb = y + float3(1.402 * c.y,
                    -0.344136 * c.x - 0.714136 * c.y, 1.772 * c.x);
                return float4(saturate(rgb), 1.0);
            }
            ENDCG
        }
    }
}
```

## 8. Watch the recording's health

`StreamChanged` comes on the main thread, from the driver's `Update`, once a second at most.

```csharp
driver.StreamChanged += (label, before, now) => Debug.Log($"{label}: {before} -> {now}");
for (int i = 0; i < recorder.StreamCount; ++i) {
    StreamStats s = recorder.GetStats(i);   // rate, gaps, drops, state
}
recorder.TryGetHealth(out Health health);  // how far the file's writer is behind
```

A stream is `Waiting` until its first sample, `Late` if it has none 5 s after the start (a video stream) or
2 s (the rest; streams the recorder writes itself and `unity_frame` are never late), `Lost` if samples stop for about 2 s, and `Failed` if its source failed. A failed
stream stays so, but for a lost camera, which the next resume reopens: its stream is `Waiting` again. `RecorderDriver.StreamChanged` tells each change.

The driver also tells when the headset is hot and when Android is low on memory. Neither stops the
recording; the events stream has both too.

```csharp
driver.ThermalAlert += status => Debug.LogWarning($"thermal status {status}");  // 2 moderate ... 6 shutdown
driver.LowMemory += () => Debug.LogWarning("low memory");
```

## 9. Read the recording

The session folder is under `Application.persistentDataPath`, which on the headset is
`/sdcard/Android/data/<your.package.name>/files`. Copy it to your computer over USB with adb:

```bash
adb shell ls /sdcard/Android/data/<your.package.name>/files     # the session folders
adb pull /sdcard/Android/data/<your.package.name>/files/<session> .
```

Then install the Python package from the clone (macOS arm64 or Linux x86-64, Python 3.10-3.12;
[Python API](api/python.md)) and check the recording:

```bash
pip install -e "ml2rec/python[view]"
ml2rec check <session>/recording.vrs           # PASS, WARN or FAIL; details in <session>/derived/check
ml2rec view <session>/recording.vrs --save view.rrd
ml2rec export <session>/recording.vrs           # each stream as a table, in <session>/derived/tables
```

```python
from ml2rec.reader import Recording
from ml2rec.gaze import gaze_in_world, gaze_in_video
from ml2rec.events import marks, spans

rec = Recording("recording.vrs")
rays = gaze_in_world(rec)                # gaze rays in the world, at the eye tracker's times
points = gaze_in_video(rec, "rgb_cv")    # the gaze point in each frame, in pixels (see below)
for trial in spans(rec, "trial"):
    image, i = rec.video("rgb_cv").frame_at(trial.begin_ns)   # the closest frame, RGB (H, W, 3)
```

The gaze point in the video is not yet verified on the headset. It assumes that OpenXR's head frame and
Magic Leap's are the same; if they are not, every point is off by a constant amount.

A folder that went on after a sleep reads as one recording, with the sleep a gap:

```python
from ml2rec import Session
from ml2rec.lifecycle import not_worn

session = Session("<session>")           # recording.vrs, recording_2.vrs, ...
gaze = session.table("eye_gaze")
gaps = session.gaps()                    # pauses, losses of focus, and the sleeps between the files
off = not_worn(session.recordings[0])    # when the headset was off the head
```

`ml2rec check <session>` checks each file of a folder.

Times are nanoseconds on the headset's CLOCK_MONOTONIC. `rec.get(label, t_ns, domain, query)` also takes
UTC, the boot clock, OpenXR's and Unity's times.

## Before each session

- **Calibrate the eyes** in the headset's settings (Custom Fit) for each wearer. On the test headset,
  with one wearer looking at one dot, gaze was about 3 degrees off without it and about 1 degree with
  it. `ml2rec check` warns when the calibration was missing or coarse, or the headset sat badly.
- **Keep the headset awake.** A sleep ends the recording's file. The driver keeps the headset awake
  while it records. Before that, the headset sleeps after the time set in *Settings > Display*, and the
  power button puts it to sleep at any time.
- **Light the room.** Tracking needs light. In a dark room the headset shows "head pose lost", and XR
  apps wait at their start.
- **Grant the permissions** before the first recording, or be ready to answer the prompts in the
  headset (step 3). After the camera was denied, run the `appops` command of step 3 too.

## Try the recorder sample

The package comes with a sample: a recorder app on a panel that you point at with the controller or a hand.
Import it from *Package Manager > ml2rec > Samples > Recorder*, open `RecorderSample.unity` and build it for the
headset. It also needs:

- the *Unity UI* and *Input System* packages, with *Project Settings > Player > Active Input Handling* set to
  *Input System Package* or *Both*;
- the OpenXR feature *Magic Leap 2 Controller Interaction Profile*, next to those of step 1;
- for hands, the OpenXR feature *Hand Interaction Profile* and the permission
  `com.magicleap.permission.HAND_TRACKING` in your Android manifest (*Project Settings > Magic Leap >
  Permissions* adds it). Without them the sample takes the controller only.

To keep CV open, enable **Persistent Camera** on `RecorderSample` before building.
The sample requests camera permission on startup. Green **LIVE CAM** means starting or
running, amber **LIVE CAM FAILED** signals a problem, and red **REC** means recording.
With the option off, the sample asks for permissions when you record.

The sample reads the controller through the Input System with the bindings `<MagicLeapController>/trigger`,
`/pointerPosition`, `/pointerRotation` and `/isTracked`, and each hand with `<HandInteraction>{LeftHand}` and
`<HandInteraction>{RightHand}`: `/pointerPosition` and `/pointerRotation` (the aim pose), `/pinchValue` and
`/isTracked`. Every pointer also reads `/trackingState`. It takes no controller button for anything else, leaving them to your app. On ML2 a hand's
`pinchValue` rests anywhere from 0 to about 0.8 between pinches, so the sample takes a pinch as a rise of 0.2 to at
least 0.8, not a crossing of a fixed point (`SwingPress`); your app may need the same.

Point the controller or a hand at the panel, and pull the trigger or pinch to press a button. While the sample is
not recording, the panel comes back in front of you when it has been out of view for 3 s. A hand next to the
controller, as when it holds it, has no ray of its own. A hand's ray is steadied, and a pinch presses the control
the ray was on even when the fingers move the ray a little as they close and open. The sign beside the name says
READY, or what the sample is busy with: asking for permissions, starting, saving or deleting. The panel offers the
presets and the config assets listed on `RecorderSample` (an example comes with it), and says what each records,
what it costs, how long the free storage lasts at its rate and which permissions it asks for, with the consent and
protocol the recording will carry. While it records, the panel shrinks to a chip with a stop button and the time,
which stays at the top left of your view as the recording's sign; a count of problems joins it only when something
needs your notice, such as a stream that keeps dropping samples, not one dropped now and then. Press the stop
button, the red dot at its left end, to stop the recording. Press the rest of the chip to open the panel in front of
you, with Stop and only what is wrong; *Hide*, or looking away from it for 3 s, shrinks it back to the chip. Once
the recording is saved, the panel says how long it is and its size, the folder it is in under `recordings/`, and how
it went: every stream OK, with how many samples were dropped in all, or the worst problem. *Discard*, under it,
deletes it, on a second press within 3 s. *Details* lists the streams the chosen preset records and why each is in
it, asked for or added by the resolver, until there is a recording; then it shows a light per stream and one for the
file's writer; past 12 streams the list scrolls: hold the trigger or a pinch on it and move the ray. *Show
performance*, on the panel and in *Details*, turns on a card for developers, pinned at the top right of your view:
the app's frame rate and main-thread time, the main thread's time in `WriteFrame`, the data rate, the writer's
backlog, drops, the managed heap, storage and the battery. Unity's `FrameTiming` has no GPU time on ML2. While the
card is hidden, the sample does no work for it. Set the consent and the protocol on `RecorderSample`, where your app
would set them from its study protocol. `RecorderSample.cs` holds every call to ml2rec but the configuration choices, which `ConfigChoices.cs` turns
into a `RecordingConfig`; `RecorderPanel`,
`PanelPlace` and `RayPointer` only draw the panel, place it and point at it. The sample also starts and stops over
adb, with broadcasts that a small receiver (`Plugins/Android/CommandReceiver.java`) keeps for it: a broadcast does
not pause the app, as a second `am start` would (`tools/device/README.md`). The receiver hears only senders that
hold the `DUMP` permission, as adb's shell does and other apps cannot; keep that if you copy it into your app, or
leave the receiver out. A pause of the app, for the home menu, leaves the recording running; the panel says when a
sleep of the headset ended it.

The sample records into `recordings/` under `Application.persistentDataPath`:
`adb pull /sdcard/Android/data/<its.package.name>/files/recordings/ .` copies every recording.
