# 4.5 Performance (a hard requirement)

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Encoding](encoding.md) · [Lifecycle](principles.md) · [Performance checklist](../perf-checklist.md) · [Background recording and preset runs (16, 19, 20)](decisions/recording.md) · [IMU time (22)](decisions/coordinates-and-time.md)

## The budget

- ML2 has 4 Zen 2 cores (8 threads), shared with Unity rendering at 60 Hz (16.7 ms per frame) and with the ML runtime's own perception stack.
- It has a 256 GB disk and an operating range of 10–30 °C.
- The logger must not drop app frames, starve perception, or overheat the device.
- The ML SDK is a C API plus OpenXR extensions, and the Unity SDK is a C# wrapper around them. The wrapper is where the cost hides.

## What the SDK 2.6.0 wrappers do (checked in the installed source)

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

## Rules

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
   - Measured: CPU per core, main-thread time, app frame rate, temperature over 30 min, write MB/s, queue depth, drops. Only `cv_mr` is measured as a preset: 30 min on a desk across a 4 GiB rollover and 10 min worn (`docs/measurements/device-2026-12-05.md`; desk component runs are in `docs/measurements/desk-2026-12-03.md`).
   - Before a major or milestone release, and after a change to disk I/O or sustained-budget behaviour, the default preset (`cv_mr`, the heaviest in v0.1) is run for 30 min, to thermal steady state and across a file rollover. The target is its full frame rate with no recorder drops; it is a target, not a gate: the release says what the run measured. Patch and minor releases, and the other presets, ship on shorter runs that cover the changed paths and state their length and conditions. Each preset file says what was measured, and for how long (decision 19).

## Background recording (direction agreed 2026-11-30, built, decision 20)

Each step's details are settled when it is built. The recorder runs behind the main app, so it aims for few wakeups, few copies and no runtime calls on the main thread, without lowering its own quality.

### Threads and timing

- **Sampler thread** for polled and queryable streams (gaze, head pose): wakes every 2 ms while the eye tracker is recorded, whatever else is, so that the recorded rate is the tracker's (revised 2026-12-01). Sleeping until the next sample is due was built, measured (table below) and removed: it saved 2 % of one core.
- **Sensor thread** for pushed sensors (headset IMU and the other Android sensors): writes batches.
- **Drain threads** for encoded video, and their own threads for blocking image sensors and audio.
- **Pose threads,** one per video stream (2026-12-02; on the desk on 2026-12-03 they gave the same poses as the lookup on the callback, each ready before the encoder took its frame: `docs/measurements/desk-2026-12-03.md`; worn for 10 min on 2026-12-04, every frame of both cameras had its poses: `docs/measurements/device-2026-12-05.md`): each looks up its frames' camera and head poses at their exposure times, which the runtime answers up to 400 ms back. A lookup on the callback thread could stall it past the drain's 200 ms wait for capture metadata, and the frame was lost.
  - Each camera has its own matcher. The callback queues the frame's times and the epoch of `world` for the pose thread (16 requests). If the matcher is busy, a separate queue holds up to 32 capture results. The drain can collect them without another callback. Overflow counts as a drop. The matcher queues 64 rejected timestamps separately so the corresponding encoder outputs can be discarded immediately and counted once. Past that history, the callback reports an overflow range. Advancing the matching cutoff can undercount missing results even before the range or double-count late results already timed out.
  - An encoded frame waits at most 200 ms for matching metadata. A later timestamp or closed input ends the wait early. While waiting for this frame the drain rechecks at 4 ms intervals in case a callback signalled just before it slept. This adds wakeups when metadata is missing. An empty encoder does not trigger this check.
  - The drain thread waits up to 10 ms for a lookup under way, and not at all after such a wait was in vain, until a result comes again (a stalled runtime). A frame whose poses are not looked up by then, or that found the queue full, has NaN poses. A pose in `world` is NaN too if `world` changed (a new OpenXR session, a recentre) after the frame arrived; replacing the app's space changes nothing.
  - At stop the log counts each outcome: queue full, not ready, `world` unknown, Magic Leap failed, space changed.
- **No collector thread:** streams batch at the source and write to VRS directly.
- **Time:** raw time is always kept; IMU times are MLTime and are converted as the batch arrives (decision 22).

### Headset measurements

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

Open: whether a Unity frame's recorded display time is one frame early; whether past head poses are real samples or interpolated (the head turns too little above 20 Hz to tell); rare stalls, and heat with presets other than `cv_mr`, whose 30-minute run across a 4 GiB rollover held the SoC at 61–62 °C (`docs/measurements/device-2026-12-05.md`). ML2 gives no warning before a sleep: the app hears a pause, as for the home menu, and only the jump of CLOCK_BOOTTIME against CLOCK_MONOTONIC at the resume tells the two apart. What a real suspend does to the cameras and the process is not measured yet. A camera taken away while the app is in front, by ML2's own screen recording, was measured (`docs/measurements/device-2026-12-05.md`; Device Stream was not): the other camera went on recording. A lost camera, in front or during a pause, stays Failed, which its stream's state tells the app, until the next resume reopens it.

## Storage I/O and flash wear

- **Buffering and sync cadence.** `CheckedDiskFile` buffers VRS writes through a 128 KiB stdio buffer flushed to the OS page cache at least once per second (merging small records into sequential 128 KiB writes without syncing the disk). `DiskSyncThread` calls `fsync` every 10 s (360 syncs/h instead of 3,600) plus on part rollover and close, followed by `posix_fadvise(POSIX_FADV_DONTNEED)` so clean append-only pages do not accumulate in page cache. VRS writes records sequentially, splits parts at 4096 MB, and updates headers/index only on close; `SessionFolder` writes `session.json` only at start, sleep rollover, stalled close (`closing`), and stop. No other recording path writes continuously to flash.
- **Write volume and endurance.** Sequential buffered appends with 10 s `fsync` avoid the frequent small syncs that drive SSD write amplification; for `cv_mr`, the 30-minute rollover run measured 2.67 MB/s median (~9.6 GB/h) with `ml2rec-sync` at 1.18 ms/s (`docs/measurements/device-2026-12-05.md`), while lighter presets remain to be measured in full (section 4.5, rule 7). Stretching `fsync` further widens the sudden power-loss window for little wear reduction; when lower write volume is needed, choose a lighter preset (`cv_only`, `gaze_only`) or lower the video bitrate.
- **Free space and external USB storage.** Keep generous free headroom (for example 20–30 GB on ML2's 256 GB NVMe SSD) so FTL garbage collection does not raise write amplification or tail latency; the core enforces a 256 MiB preflight at start, warns below 512 MiB and stops capture below 128 MiB. Recording directly to an external USB-C drive is not recommended: although ML2's USB-C port supports OTG host mode, Android 10 (API 29) blocks native POSIX writes to external volume roots (leaving at most the app-private `getExternalFilesDirs` path, [unverified] on ML2 OS 1.12.0), FAT32's 4 GiB − 1 B file limit conflicts with 4096 MB rollover (exFAT is required), and occupying the single USB-C port prevents charging and wired adb while risking mid-session `EIO` from cable movement. For long offline studies, record to internal NVMe and offload to an exFAT drive between sessions.
