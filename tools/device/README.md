# Device tests

Scripts that run the device test app on a Magic Leap 2 and check what it recorded. Run them from
the repo root with the headset on USB, `adb devices` showing it, and the Python venv active
(`source python/.venv/bin/activate`).

`tools/device/run.sh NAME [key value ...] [--kill-after SECONDS]` force-stops the app, launches
one run with the key/value pairs as intent extras, waits for it to finish, and pulls the results
into `artifacts/device/<UTC>_<NAME>/` (git-ignored). It exits 0 only if the app reported DONE, or was
killed as asked, and the results were pulled:

- `device/`: what the app wrote: `log.txt` (permissions, start status, final per-stream counts)
  and `done.json`, plus the VRS files for recording runs. Read `log.txt` first.
- `logcat.txt`, and `metrics.csv` with CPU per core, app CPU, memory and temperatures at 1 Hz.

## Setup

    unity/build_native.sh                       # libml2rec.so into the Unity package
    Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.Configure
    Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.BuildApk
    adb install -r unity/Builds/ml2rec-device-test.apk
    for p in android.permission.CAMERA com.magicleap.permission.EYE_TRACKING com.magicleap.permission.PUPIL_SIZE; do
      adb shell pm grant org.synteraction.ml2rec.sample $p; done

Granting the permissions up front keeps a prompt from stalling the first runs. The last test
checks the prompt itself.

## Test plan (about 35 minutes)

Run the tests in order; each assumes the ones before it passed. `<run>` is the folder `run.sh`
prints at the end.

| # | Test | Command | Pass when |
|---|---|---|---|
| 1 | Smoke (30 s, desk) | `tools/device/run.sh smoke mode record rgb none duration 30` | `log.txt` shows `start: Ok`; gaze and head counts are above zero; `ml2rec check <run>/device/recording.vrs` opens the file |
| 2 | Managed allocation (1 min, desk) | `tools/device/run.sh heap mode heap` | `log.txt`: `WriteFrame` and `GetStats` allocate 0 B per call, and the control shows more than 100 B |
| 3 | Video (2 min, desk) | `tools/device/run.sh video mode record streams cv,mr duration 120` | `ml2rec check --every-frame` finds no gap and no frame that does not decode; intrinsics and frame poses filled |
| 4 | Eye data (45 s, on head) | `tools/device/run.sh eye mode record rgb none duration 45 cues 1` | follow the instructions on screen, eyes on the white dot; `python tools/device/eye_fields.py <run>/device/recording.vrs` shows the filled fields, the unique samples per second, and the gaze-to-dot angle for each part |
| 5 | Full recording (3 min, on head) | `tools/device/run.sh full mode record streams cv,mr duration 180` | `ml2rec check` gives PASS or WARN; temperatures in `metrics.csv` stay stable |
| 6 | Kill during video (1 min, on head) | `tools/device/run.sh fullkill mode record streams cv,mr duration 600 --kill-after 45` | the file opens; video decodes to within 3 s of the kill (about 35 s of data) |
| 7 | Live frames beside CV (2 min, desk) | `tools/device/run.sh live mode record streams cv live 1 duration 120` | `log.txt`: `live frames` published close to in, none skipped; `rgb_cv` drops as in test 3; `ml2rec check --every-frame` passes |
| 8 | Frame accuracy (30 s, desk) | open the page of `python tools/device/timecode_page.py artifacts/timecode.html` full screen on a 60 Hz display, point the camera at it, then `tools/device/run.sh accuracy mode record streams cv live 1 raw 10 duration 30` | `python tools/device/frame_accuracy_check.py <run>` prints PASS |
| 9 | Live frames, long (10 min, desk) | `tools/device/run.sh live10 mode record streams cv live 1 duration 600` | `rgb_cv` has no drops beyond those of a run without `live`; temperatures and CPU in `metrics.csv` against that run |
| 10 | Permission prompt (1 min) | `adb shell pm revoke org.synteraction.ml2rec.sample <permission>` for each permission in Setup, then test 1 again | the prompt appears; denying it ends the run cleanly instead of hanging |

`ml2rec check` fails the killed recording of test 6 (it was not stopped cleanly) and the eye gaze of
desk runs (an unworn headset gives only low confidence). Both are expected.

After a change that should not alter what is recorded, compare a run with one from before it:
`python tools/compare_recordings.py before.vrs after.vrs`.

Test 5 is too short to show heat build-up or slow memory growth; before long study sessions, repeat it
once with `duration 600` (the desk is fine). After test 10, grant the permissions again as in Setup.
Denying the camera on the headset also blocks it in app-ops, which
`adb shell appops set --uid org.synteraction.ml2rec.sample CAMERA allow` undoes.

## The recorder sample over adb

The recorder sample (the package's `Samples~/Recorder`) installs as its own app,
`org.synteraction.ml2rec.recorder`, next to the device test app:

    Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.BuildSampleApk
    adb install -r unity/Builds/ml2rec-recorder-sample.apk

`tools/device/sample.sh` starts and stops it without the panel:

    tools/device/sample.sh start cv_mr p01     # preset (or config asset) and label, both optional
    tools/device/sample.sh stop                # or discard
    tools/device/sample.sh pull                # every recording into artifacts/sample/
    tools/device/sample.sh log                 # what the sample says

Each command is a broadcast with string extras, which the sample's receiver
(`Plugins/Android/CommandReceiver.java`) keeps for it, for example
`adb shell am broadcast -a org.synteraction.ml2rec.COMMAND -p org.synteraction.ml2rec.recorder --es ml2rec_cmd start --es preset cv_mr --es label p01`.
A broadcast reaches the running app without pausing it; a second `am start` would pause it, and a pause is
a gap in the recording. The sample reads a command within half a second. `start` launches the app first if
it is not running and retries until the receiver acknowledges the broadcast. A start needs the
permissions: grant them as in Setup, with the sample's package, or answer the prompt in the headset.

## Options

Choose `mode heap` for managed allocation (`phase` seconds per step), `mode live_only` for
[CV standby](#persistent-livecamera) or `mode record` for gaze, head and RGB video.
Recording accepts these options.

- `preset` (default `cv_mr`; `registry/presets.json` has them all), which the next ones change
- `rgb none`, or `streams cv`, `mr` or `cv,mr`
- `main_owner library` or `main_owner app` overrides the preset's `main_camera_owner`.
  With `app`, omit MR. DeviceTest leaves Main free.
- `width`, `height`, `fps`, `bitrate` of the videos
- `rendered 1` (the rendered pose stream), `imu 0` (no headset IMU), `headrate` (head poses per second, default 60)
- `session 1` (a session folder, in place of one file), `discard 1` (discard the recording at its end)
- `persistent_live 1` keeps one CV camera across `repeat` recordings. Include `rgb_cv`.
  `live N` defaults to 1 and configures the camera along with `live_width` and `live_height`.
  The recording's `live_frame_interval_frames` stays zero.
- `stop_live_at S` deliberately stops the persistent camera after S seconds of recording.
  Use one recording without `hold_live` and allow time for other streams to continue.
- `live N` (live frames: every Nth CV frame, which the app takes and returns on every Unity frame; needs
  `streams cv` or `cv,mr`), `raw N` (with `live`: every Nth live frame also saved in `device/raw_rgb_cv/`,
  named by its sensor timestamp), `hold_live S` (with `live`: hold 4 distinct live leases for `S` seconds
  mid-run to verify backpressure skips without dropping video)
- `live_width`, `live_height` in pixels for `rgb_cv`. Two zeros keep recording size. Give either
  dimension to derive the other exactly, or give an even proportional pair within recording
  size, at least 16 per side. Keep both zero for the full-size frame accuracy comparison.
- `duration` in seconds (default 600), `repeat` (that many recordings in a row, default 1; set `LIMIT`
  for the script's time limit, which counts one), `target 0` hides the fixation dot, `text 0` hides the
  text while recording unless something fails, `quit 0` keeps the app open after the run

### Persistent LiveCamera

Use a Release player for the two 30-minute standby runs. Keep the headset awake under
the same conditions for both. Standby requests only camera permission and takes no
screen-on hold. It runs for `duration` seconds after the first lease, without a recorder,
encoder, VRS file or raw copies. Capture defaults to 1440×1080 at 30 fps. Override it
with `width`, `height`, `fps`. Choose the lease size with `live_width`, `live_height`
and the frame interval with `live` (default 1).

```sh
tools/device/run.sh standby mode live_only duration 1800
tools/device/run.sh standby640 mode live_only live_width 640 live_height 480 duration 1800
LIMIT=300 tools/device/run.sh cycles mode record persistent_live 1 streams cv,mr live_width 640 repeat 10 duration 12
tools/device/run.sh pressure mode record persistent_live 1 streams cv,mr hold_live 10 duration 30
tools/device/run.sh early mode record persistent_live 1 streams cv,mr stop_live_at 12 duration 30
tools/device/run.sh main mode record persistent_live 1 preset cv_only streams cv main_owner app duration 60
```

- **Standby.** Compare per-core CPU, RSS, thread count and SoC and battery temperatures
  where available in `metrics.csv`. Collect battery current separately with power telemetry.
  Check `log.txt` for fresh frames, timing distributions and cumulative `LiveFrameStats`.
  Compare [native callback skew](#native-callback-skew) in `logcat.txt` across both runs.
  Expect no unexpected skips, unmatched frames, invalid images or reader failure.
- **Cycles.** The app polls during async start and stop and waits for another frame after
  the last detach. Expect zero `live_frame_number_gaps` and `live_frame_number_resets` in
  `done.json`. Review `live_poll_gaps` separately and check for no CV reopen in logcat.
  Run `ml2rec check --every-frame` on each of `recording_00.vrs` through
  `recording_09.vrs`. Verify `rgb_cv` has `capture_source = camera2_hub`, zero drops
  and no missing capture metadata. Compare first-frame latency and MR close time with a
  run at the same capture settings without persistent capture.
- **Pressure.** Check that all four distinct leases were held for 10 seconds, skips rose,
  fresh reads resumed and CV recording had no drops.
- **Early stop.** Expect `rgb_cv` to fail with `camera_hub_stopped` and a warning from
  `ml2rec check`. Check that MR, gaze and IMU samples continue and the file closes cleanly.
- **App-owned Main.** DeviceTest leaves Main free. Open Main (id 0) with a separate client
  during this run. Keep its fps fixed for the continuity check.
- **Lifecycle.** In separate runs, go Home and resume in standby and during recording.
  Check the pause log, standby close and reopen, and fresh frames after resume. Test
  headset sleep separately. Expect the recording to end on sleep. Intentional interruptions
  can trip the uninterrupted-run gap check.

### Check live resolution

```sh
tools/device/run.sh isp mode record streams cv live 1 live_width 640 duration 30
tools/device/run.sh cpu mode record streams cv live 1 live_height 540 duration 30
tools/device/run.sh appmain mode record streams cv main_owner app live 1 live_width 720 duration 30
tools/device/run.sh fanout mode record streams cv,mr live 1 live_width 640 live_height 480 hold_live 4 duration 30
```

With 1440×1080 recording, check the Main camera log for 640×480 ISP output in `isp` or
1440×1080 CPU fallback for 720×540 in `cpu`. Both `appmain` and `fanout` must open CV
at 1440×1080 without opening Main (id 0). For `appmain`, verify 720×540 leases and the
`rgb_cv` VRS tag `capture_source = camera2_fanout`. Check `first live frame`
for the requested dimensions and `intrValid=1`. Compare `w h fx fy cx cy` with the CV
result at the same `rawTs` using [pixel-center scaling](../../docs/design/encoding.md#live-cv-frames).
Confirm full-size H.265 and source calibration in VRS. Holding leases should increase
live skips while recording continues. Check recording drops and run `ml2rec check --every-frame`.

## What the tests measure

- **Managed allocation:** what the recorder's own calls allocate.
- **Frame accuracy:** that each encoded frame is the one captured, at its recorded time, by four checks
  (`tools/device/frame_accuracy_check.py`). The raw copies come from full-size live CV leases.
- **Video:** CPU, drops, capture-to-metadata delay, intrinsics and frame pose filled or not, and the
  offset between the raw and converted capture times (`python tools/device/report.py <run>`).
- **IMU:** its delay against the head pose, its rotation to the head, and how far the head pose follows it
  in frequency (`python tools/device/gyro_match.py <run>/device/recording.vrs`). Wear the headset and turn
  your head fast about every axis; record with `headrate 500` for the frequencies.
- **Eye data:** which eye fields are filled (constants show as `constant`), unique samples per
  second, poll-minus-sample latency, and whether the runtime's gaze in the world is placed with the head
  pose at the sample time.

### Live frame timing

The device test app records the Unity subscriber's timing in `log.txt` for each recording
with live access, or once across the entire run with a persistent camera.
Without persistent capture, compare `streams cv` (independent reader) with `streams cv,mr` (fan-out). To estimate the
extra cost of fan-out plus preview, compare the latter with `streams cv,mr` without `live`
at the same rates, resolution and duration. Check CPU, video drops and capture-to-record
latency in `report.py`. This comparison includes the subscriber and the encoder input path.

- `live reads` separates new sensor timestamps from repeated reads and failed acquisitions.
  A 60 Hz app normally reads a 30 Hz camera frame twice. The raw saver is excluded.
- `live frame_number` expects a step of `N` between fresh reads with `live N`. DeviceTest
  reports unexpected transitions in `done.json` by category.
  - `live_frame_number_resets` counts non-increasing numbers. Any reset fails a persistent run.
  - `live_hold_gaps` counts jumps larger than one step on the first fresh read after a lease
    hold. These take precedence over polling gaps.
  - `live_poll_gaps` counts jumps of two or more whole steps that slow polling could explain.
    Measure from the last successful acquisition, including a repeated frame. Failed polls
    leave that interval running. The interval plus a quarter-period allowance for jitter must
    cover all missed steps at `N / fps` seconds each. At 30 fps with `live 1`, a two-step jump qualifies
    at 25 ms or longer. These jumps neither fail the run nor count toward `live_frame_number_gaps`.
  - `live_frame_number_gaps` counts hold gaps and all other unexpected forward steps outside
    the polling category. A persistent run fails if this count exceeds `live_hold_gaps`.
    Check `log.txt` for the frame number change (`advance`) and acquisition interval (`pollNs`)
    of the first eight unexplained gaps.
- `live capture to image arrival` measures `ArrivalTNs - TNs` on fresh frames.
  `live image arrival to first read` measures acquisition completion minus `ArrivalTNs`.
- `live acquire` measures each call to `TryAcquireLatestFrame`, including failures and clock
  sampling overhead. It excludes pixel access and release.
- `live first read age` measures capture to the first successful acquisition of each distinct
  frame on CLOCK_MONOTONIC. Missing or future capture times count as invalid ages.
- `live new frame interval` measures the time between new frames as observed by Unity.
  Check the maximum and `live time since last new frame` at the last poll for stalls. If no
  frame ever arrived, check the fresh count. A gap alone cannot identify the blocked thread.
  With `hold_live 10 duration 30`, expect a gap of about 10 s and resumed reads after release.
  Verify recording independently with `ml2rec check --every-frame`.

Each histogram uses 4096 fixed bins. Percentiles report upper edges (1 µs for the call,
0.1 ms for other timings) or a lower bound in the overflow bin. The log gives measured
minima and maxima plus p50, p95 and p99. These test-only measurements use two extra clock reads per poll.

### Native callback skew

For [probe P3](../../docs/measurements/spike-2026-12-16-v015-camera-probes.md)
(30-minute standby, `mode live_only`), search `logcat.txt` for the `ml2rec` info line
`live camera callback skew (result-image ms)`. LiveCamera logs it once at stop. It covers
the camera's lifetime across recordings and needs no extra instrumentation. The hub pairs
valid images and capture results by sensor timestamp in microseconds, even when `live N`
skips delivery to Unity.

Skew is capture-result arrival minus image arrival on CLOCK_MONOTONIC. Negative values mean
the result arrived first (`before`), positive values mean it arrived later (`after`), and
`same` counts ties. `count` is the number of pairs. Read `min` and `max` in milliseconds
only when `count` is nonzero. The ten `buckets` run from left to right in milliseconds.

```text
<-50  [-50,-20)  [-20,-10)  [-10,-5)  [-5,0)  [0,5)  [5,10)  [10,20)  [20,50)  >=50
```

`skipped` counts callback samples missed due to lock contention. `overwritten` counts
unpaired samples evicted from the full table. Both limit measurement coverage. Neither
counter establishes a dropped camera frame.

Use the signed bucket counts for pass/fail decisions. Each of `min` and `max` represents a
single sample, so one warm-up outlier can set either extreme for the whole run. At 30 fps,
the `[20,50)` ms bucket spans the 33.3 ms frame period and cannot give an exact count of
results arriving more than one period late.

## Profiling on the headset (simpleperf)

Magic Leap 2 OS 1.12.0 is an Android 10 `user` build where `simpleperf` cannot attach to a plain
Release APK even with `security.perf_harden=0`. To collect hardware PMU profiles and HTML
flamegraphs without Development-build overhead:

1. **Build a temporary profileable Release APK.** Add `<profileable android:shell="true"/>` inside
   `<application>` during Gradle manifest generation (`ManifestPermissions.cs`), rebuild a Release
   APK (`ProjectSetup.BuildApk`), and install it. `unity/build_native.sh` archives the unstripped
   library, with DWARF `.debug_*` and `.symtab`, at `artifacts/symbols/<build-id>/libml2rec.so`,
   keyed by the stripped library's `NT_GNU_BUILD_ID`. Revert the manifest change, delete the cached
   `unity/Library/Bee/Android/Prj/IL2CPP/Gradle/unityLibrary/src/main/AndroidManifest.xml` (Unity
   reuses that generated file across incremental builds), rebuild and reinstall a normal Release
   APK once profiling is done, and verify the packaged manifest has no `profileable` element.
2. **Prepare the headset once:**

       adb push "$NDK/simpleperf/bin/android/x86_64/simpleperf" /data/local/tmp/simpleperf
       adb shell chmod +x /data/local/tmp/simpleperf
       adb shell setprop security.perf_harden 0

3. **Record during steady state.** Start a normal `tools/device/run.sh` capture (for example
   `duration 90`), wait ~15 s, then capture hardware PMU `cpu-cycles` with DWARF call graphs (other
   supported events include `instructions`, `branch-misses`, `cache-references`,
   `stalled-cycles-frontend`, and `stalled-cycles-backend`):

       mkdir -p artifacts/flamegraph
       adb shell /data/local/tmp/simpleperf record --app org.synteraction.ml2rec.sample \
         -e cpu-cycles -f 2000 --call-graph dwarf --duration 45 -o /data/local/tmp/perf.data
       adb pull /data/local/tmp/perf.data artifacts/flamegraph/perf.data

4. **Symbolize and render an HTML flamegraph.** Run from `artifacts/flamegraph/` so `binary_cache/`
   stays inside `artifacts/`. On Apple Silicon, point `HOST_NDK` at a host-arch NDK (such as r29)
   because Unity's bundled NDK r23b only ships `darwin/x86_64/libsimpleperf_report.dylib`. Pass the
   archived symbols of the installed build as `-lib`:

       (cd artifacts/flamegraph && \
         python3 "$HOST_NDK/simpleperf/binary_cache_builder.py" -i perf.data \
           -lib ../symbols/<build-id> --disable_adb_root --ndk_path "$HOST_NDK" && \
         python3 "$HOST_NDK/simpleperf/report_html.py" -i perf.data -o flamegraph.html \
           --add_source_code --source_dirs ../../native/src --binary_filter libml2rec.so \
           --ndk_path "$HOST_NDK" --no_browser)

5. **Restore the headset** (and revert `<profileable/>` + delete the cached generated
   `unityLibrary/src/main/AndroidManifest.xml` before rebuilding the normal Release APK):

       adb shell rm -f /data/local/tmp/simpleperf /data/local/tmp/perf.data
       adb shell setprop security.perf_harden 1

For quick per-thread CPU comparisons without PMU sampling, diff `/proc/<pid>/task/*/stat` (`comm`,
`utime`, `stime`) across a steady-state window of a normal Release run.

## Known gaps

- Frame poses come from `MLCVCameraGetFramePose` in ML's perception world, which is not `world`,
  the OpenXR space the gaze and head pose use. Each frame records the head in both, which links them.
- `gc_allocated_bytes` is the managed heap size, read once a second, not an allocation counter. Unity and its packages
  allocate about 1 KB per frame by themselves, so it is never flat; `mode heap` tests the recorder's
  own calls.
