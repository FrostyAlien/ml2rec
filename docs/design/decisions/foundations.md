# Decisions 1–6 · Foundations

[Design index](../../design.md) · [Decision directory](README.md)

[Scope](../../design.md#1-scope) · [VRS](../session.md) · [Threads](../performance.md) · [Encoding](../encoding.md) · [Implementation order (20)](recording.md)

## 1. Scope

**Settled 2026-11-29:** a reusable ML2 logging library for any study that needs ML2 sensor data, across every stream the SDK exposes, all time-synced. Stimuli and trials are not its job.

## 2. Delivery form

**Settled 2026-11-29:** a Unity package (UPM, added by path from a clone, where its native library is built) plus a sample recorder app, in one repo with the Python package. Rejected: a template project each study copies (fixes don't flow back to the copies) and a standalone recorder app (it cannot record while another app runs; section 1).

## 3. Stream coverage and order

**Settled 2026-11-29:**
- **v0.1 (the MVP)** is eye gaze and RGB video (CV and MR composite) plus the full core: clocks and time sync, presets, health, events, VRS. Calibration and fit, head pose, device status and app state count as core, because gaze in world coordinates and frame poses need them.
- **After v0.1**, the other streams come in tiers: v0.2 (face, controller, hands, both magnetometers, mesh, markers), then v0.3 (depth, world and eye cameras, audio, anchors). Revised 2026-12-09: each v0.2 stream is tested in the configurations it ships in, not as a preset of its own. Hands, the controller and the magnetometers join every preset; face, the mesh and markers are off by default (section 4.6). The headset IMU moved into v0.1 on 2026-11-30 (decision 20).
- **The stream contract** is designed from the documented APIs for every stream, and the v0.2 survey opens each one before tier B is built.

## 4. Storage format

**Settled 2026-11-29: VRS, written on the headset.**
- **Layout rule** (revised 2026-11-29): our own layouts, shaped to ML2's data and specified in `docs/format.md`, on VRS's standard class IDs and DataLayout conventions. projectaria_tools is not a target. Until then Aria's layouts were used as supersets so projectaria_tools could read the files; v0.0 showed it refuses a gaze stream without an Aria calibration, and it is not used to read ml2rec data anyway. The stream map is in section 4.3.
- **Gate:** a v0.0 build spike, passed on the headset (`docs/measurements/device-feasibility.md`). Had VRS not run on ML2, the fallback was per-stream CSV + a simple frame container (per-record time, length and CRC) + WAV.
- **Facts checked in the VRS and projectaria_tools source (main branches, 2026-11-29):**
  - `ManualDataLayout` supports defining layouts in code at runtime.
  - The fixed-size fields are one contiguous buffer (`getFixedData()`), so each record needs only one P/Invoke call.
  - The writer core needs lz4, zstd, xxHash, fmt, RapidJSON and Boost headers. The top-level CMake also requires libpng and libjpeg.
  - The build scripts accept an Android toolchain, but there is no Android CI, prebuilt library or vcpkg port.
  - pyvrs 1.2.2 has wheels for macOS arm64 (macOS 14+) and Linux x86-64, Python 3.9–3.12.
  - VRS RecordFormat: records are content blocks; fields match by type and label; there are no nested containers beyond `DataLayoutStruct`; optional field groups are fixed per file.
- **Rejected:** our own CSV + frame-container format as the main format (it stays as the fallback), and MCAP (no C# writer either, and no Aria tooling).

## 5. Native/managed boundary

**Settled 2026-11-29: a hybrid split.**
- Native C++ core: the VRS writer, encoders and queues, plus every high-bandwidth stream (RGB, world, depth and eye cameras, audio, IMU). Pixels and samples never enter managed memory.
- C#: configuration, lifecycle and control only, not data access (revised 2026-11-29). The core reads the low-rate OpenXR streams itself, through the runtime handles an OpenXR feature hands over, on a sampler thread (section 4.5). The eye tracker keeps only its latest sample, so reading once per frame repeats some samples and misses others. The SDK's managed eye-tracker wrapper allocates on every call.
- For each high-bandwidth stream, a device test decides between a fully native capture path and the SDK's zero-copy native-thread callback. RGB is captured through Camera2 NDK only (2026-11-29). The SDK's `MLCamera` was tested and dropped: it cannot record MR as YUV, gives no exposure time or gain, copies every frame, and what its timestamp marks is unknown.
- Rejected: reading the low-rate streams in C#, which costs managed copies for no gain.

## 6. Image encoding

**Settled 2026-11-29.**
- **v0.1:** RGB CV and MR composite are both encoded as AMD hardware H.265 (VRS `image/video`), using two of the 1080p sessions.
- **Later tiers:** H.265 for world cameras (tiled) and eye cameras (tiled), within the 4 × 1080p + 1 × 4K budget (section 4.5). Overflow or low-rate streams use libjpeg-turbo. Depth is always lossless, and audio is Opus.
- Software video encoding is never used on the device.
