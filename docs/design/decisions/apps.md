# Decisions 7–14 · Apps

[Design index](../../design.md) · [Decision directory](README.md)

[Device](../device.md) · [Camera paths](../encoding.md) · [Dependencies](../dependencies.md) · [World space (21)](coordinates-and-time.md) · [Repository](../../design.md#7-repository)

## 7. Live data access and camera ownership

**Settled 2026-11-29.**
- **Ownership follows the recording configuration and explicit live access.** A running `LiveCamera` owns CV even between recordings and while a preset records no video.
- **The RGB camera is one physical camera with two logical streams:** Main (Camera2 id 0, or id 3 for MR composite, which evicts Main) and CV (id 1). They can be open together, but they share frame rate and exposure.
- **The app developer chooses who owns Main**, through a session option (`main_camera_owner = library` or `app`):
  - **Library** (default for `cv_mr`). The library records RGB CV and MR composite. It can deliver live CV frames during recording or share a persistent CV camera. The app must leave Main and CV to the library during capture. Android 10 (API 29) allows one client per logical camera ID. An external client opening CV mid-session evicts the recorder (`camera_evicted`). Reopening on resume evicts that client in turn.
  - **App** (preset `cv_only`). The app can open Main for preview, capture or MR. The recorder never opens Main (id 0) and refuses `rgb_mr`. It can record CV and deliver live CV frames together. Keep Main at a steady rate. Reconfiguring it can interrupt CV cadence even when the frame numbers stay consecutive. See the [device measurements](../device.md#persistent-cv-and-main).
  - Either way, holding CV disables the SDK's marker tracking on the RGB camera; world-camera marker tracking is unaffected.
- **A camera already held** (by the app, the system recorder or Device Stream) fails its own stream, which its state names; the other streams record, and the next resume reopens it. It never records a black or stolen feed. On the headset, ML2's screen recording held the MR camera and only `rgb_mr` failed (`docs/measurements/device-2026-12-05.md`).
- **Runtime ownership checks.** A `LiveCamera` start reports an active CV recording or another live camera by name. A recorder cannot attach while the live owner is starting or stopping without an available hub. These checks cover owners in this process. Camera2 can still report an open failure or eviction by another client without identifying it.
- **Persistent CV.** Start one [LiveCamera](../../integration.md#keep-cv-open-between-recordings) first. A compatible `rgb_cv` recording attaches to its reader and pose worker. Even `cv_only` stays on `camera2_hub` through stop and drain. The next recording can attach without reopening CV. Set the recording's `live_frame_interval_frames = 0` and choose live size and interval on the camera. Capture width and height must match exactly. CV and Camera2 MR rates must match the camera after rounding to integer fps. A mismatch fails before writing a VRS file.
- **Low-rate live samples:** `TryGetLatestGaze(out GazeSample)`, the per-frame event `RecorderDriver.GazeArrived`, and `TryGetGazeAt(t_ns)`. The last one interpolates a short gaze ring buffer to any time, such as a frame's capture time.
- **CPU frame leases for RGB CV** (revised 2026-12-16 after the [camera probes](../../measurements/spike-2026-12-16-v015-camera-probes.md)):
  - **Recording without a persistent camera.** With `live_frame_interval_frames = 0`, CV keeps its zero-copy encoder surface and allocates no ring. A positive interval enables live delivery with either owner.
  - **Two resolutions.** The H.265 encoder and VRS keep the configured `width`, `height` and CV calibration. The four NV12 slots use `live_width` and `live_height`, defaulting to recording size. Downscaling preserves aspect ratio and pixel centers. The live calibration uses the same transform on both reader paths.
  - **Recording-only leases, library owns Main without Camera2 MR.** CV stays on its encoder surface. Main (id 0) shares the physical sensor and exact sensor timestamps. An unlisted request can silently yield another size. Use the ISP only for an exact advertised YUV output. If the size is absent or the query fails, open the reader at recording size and downsample selected images on the CPU.
  - **Recording-only leases, app owns Main or Camera2 records MR.** Both cases rule out a Main reader. MR (id 3) shuts down Main, and a two-target CV session [leaves the encoder surface black](../../measurements/spike-2026-12-11-cv-mr-live-fanout.md). In `camera2_fanout`, CV (id 1) feeds one full-size reader. A single gralloc read fills the encoder and a selected smaller live slot using the CPU area filter with AVX2 on ML2. Full-size leases retain the cached copy path. See [encoding](../encoding.md#live-cv-frames).
  - `TryAcquireLatestFrame(out LiveFrame)` returns read-only `NativeArray<byte>` views of the NV12 planes in a ring of four frames. The metadata (`t_ns`, intrinsics, distortion, the poses the recorded frame has, and `T_world_camera` derived from them) comes from the CV camera's capture result of the same sensor timestamp, reusing CV's `PoseThread` lookup so each frame's poses are queried once. A lookup that finishes after the drain thread's 10 ms wait still reaches the live frame, so a live frame can carry poses that its recorded frame has as NaN. `frame.Dispose()` returns the slot.
  - **Never blocks recording.** Both readers take a free slot without waiting. If the ring lock is busy after copying, the next metadata, app or reader visit collects the completed slots before serving the latest matched frame. If no slot is available and none can be reclaimed immediately, the reader skips the live frame and counts `frames_skipped`. A lease protects its pixels until release. A stalled consumer can exhaust the four slots, but recording continues.
  - Apps never get managed `byte[]` frames.
- **Three responsibilities.** The native core supplies model-independent NV12, calibration and exposure poses. CPU consumers can read luma directly. An optional [app bridge](../../integration.md#upload-live-nv12-to-a-rendertexture) uploads the planes and converts color on the GPU. The inference code owns cropping, padding, normalization and tensor layout.
- **GPU ownership.** Importing an `AHardwareBuffer` into Vulkan would require external YCbCr sampling and render synchronization. Holding camera images until GPU fences signal risks exhausting the camera pool when rendering stalls. Fanout still needs full-size encoder input, and routing it through RGB would add a color round trip. Keep leases independent of camera buffers. Revisit direct GPU import if profiling shows upload cost warrants it.

## 8. Event API

**Settled 2026-11-29: generic, with no trial concept.**
- **Marks:** `Mark(name, payload, t_ns?)`, a single instant with an optional JSON payload.
- **Spans:** `BeginSpan(name, payload, t_ns?) → id` and `EndSpan(id, payload, t_ns?)`, for anything with a duration. Studies decide what spans mean (trials, blocks, rests); the library doesn't.
- **Typed app streams:** `RegisterStream(schema)` declares fields (name, type, unit) at runtime and becomes its own VRS stream through `ManualDataLayout`, with the same no-allocation write path as the built-in low-rate streams.
- **Timing:** `t_ns` defaults to now (MONOTONIC). Events tied to what the wearer sees, such as stimulus onsets, should pass `Clock.PredictedDisplayTimeNs`, the time the frame actually appears.
- **Storage:** marks and spans go to an `EventRecordableClass` stream. A payload is serialised only when the app passes one.
- **Positions:** an app converts a position from Unity's coordinates to OpenXR `world` with `WorldSpace.TryFromUnity` before it puts it in a mark, a span or an app stream (decision 21).
- A trial helper (`BeginTrial`, `Response`, ...) is left to study packages built on spans.

## 9. External sync with other devices (EEG, a laptop, a second headset)

**Settled 2026-11-29: required, but not in v0.1.**
- **v0.1** defines the time-pair stream: Aria's `TimeSyncMetadata` layout, `TimeRecordableClass`, one instance per clock domain, with the domain in a stream tag. Only the local 1 Hz anchors write to it (MONOTONIC ↔ BOOTTIME, XrTime, Unity time, UTC). The reader already converts between domains by interpolating between bracketing pairs, so external sources add writers, not format changes.
- **A later milestone (M4)** adds external sync as a planned feature, not an optional extra: a two-way Wi-Fi ping (Aria Gen 1's TICSync-style exchange reached <1 ms after ~45 s) and/or an LSL link (whether it runs on ML2 is [unverified]).
  - Each source must provide N time pairs within 10 s of start, or the start check fails, as in Aria's multi-device rule.
  - A session file lists the devices and their roles.

## 10. Control and monitoring

**Settled 2026-11-29: the host app and adb in v0.1.**
- **The host app** drives the API: start, stop, discard, preset choice.
- **The sample app** puts the same controls on the headset, with a green, orange or red health light per stream.
- **adb:** the recorder sample takes broadcasts (`adb shell am broadcast -a org.synteraction.ml2rec.COMMAND --es ml2rec_cmd start ...`), which do not pause the app as a second `am start` would; the device test app takes intent extras. Both serve scripted bench and measurement runs (`tools/device/README.md`).
- **A remote console** (a laptop dashboard over Wi-Fi with live health and multi-device control) comes in M4, alongside external sync.

## 11. Optional modules

**Settled 2026-11-29:**
- **The health check (`ml2rec check`) is core**, and ships in v0.1.
- **The gaze validation tasks come in M4**, as an optional module in their own assembly: V1 (head-locked 13-point grid), V3 (head oscillation), then V2 (ArUco board). Until then, v0.1 recordings carry the SDK's calibration grade and fit, but no measured accuracy figure.
- **The remote console and external sync** also come in M4 (decisions 9 and 10).

## 12. Privacy defaults

**Settled 2026-11-29, for v0.1:**
- **In-memory live access.** `LiveCamera` requires Android camera permission. Its four-slot ring writes nothing to disk and needs no `SetConsent()` call. The app is responsible for any copies it saves or shares.
- **Recording requires `Recorder.SetConsent()`**, including when attaching to an active camera. The app sets `consent` (`obtained` or `not_required`) and a `protocol_id` before start, or the start check fails. Each study makes the call explicitly; the library never assumes it.
- **`DiscardAsync()`** deletes the recording, in progress or stopped (Aria's privacy-switch behaviour).
- **Separate wearer indicators.** With persistent capture enabled, the sample lights `LIVE CAM` for `Starting` and `Running`, dims it for `Idle`, `Paused` and `Stopped`, and shows `LIVE CAM FAILED` on failure. Red `REC` indicates recording independently, including recordings without CV. Whether ML2 has a bystander-facing recording light is [unverified], so bystander notice is part of each study's protocol.
- **Sensitive later-tier streams are off by default:** eye images and audio must be enabled explicitly in a preset.
- **EgoBlur comes later (M2):** an `ml2rec blur` command (EgoBlur Gen 2, Apache-2.0) blurs faces and licence plates in RGB and world-camera frames before data is shared. Its accuracy on ML2 imagery is [unverified] and gets checked then.
- Raw recordings stay access-controlled.

## 13. Repository name and location

**Settled 2026-11-29:** `ml2rec`, an independent GitHub project, private until v0.1 (section 7).

## 14. License

**Settled 2026-11-29: Apache-2.0**, the same as VRS and projectaria_tools, with a patent grant. libopus (BSD-3-Clause) is compatible with it. FFmpeg (LGPL) is used only on the host and is not shipped. The Magic Leap SDK is never redistributed; users get it from Magic Leap.
