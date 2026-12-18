# Spike measurements, 2026-12-11 (CV + MR live fan-out and low-res reader)

Hardware feasibility spike on one Magic Leap 2 (OS 1.12.0), with Unity 6000.0.37f1, Magic Leap
Unity SDK 2.6.0, and OpenXR plugin 1.14.3. All runs used non-profileable Release APKs (verified free
of `profileable` in `AndroidManifest.xml`) with `security.perf_harden=1`. Baseline is `main` at
`8f7d820` (`LiveFrames` reusing `PoseThread` lookups); spike code stays on `spike/cv-mr-live-fanout`
and is not merged into `main`.

## Goal and outcome

Evaluate whether `ml2rec` can record high-resolution `rgb_cv` (`1440x1080`) and `rgb_mr`
(`1440x1080`) simultaneously while delivering pose-aligned live CV frames for on-device inference
(CPU OpenCV/ONNX or GPU Sentis), and whether a lower-resolution live reader works when `rgb_mr` is
off.

| Stage | Hypothesis tested | Result |
|---|---|---|
| **Stage 1A** (`dual_record`, `dual_preview`) | CV camera (`id 1`) dual targets in one `ACaptureSession`: `1440x1080` encoder Surface + `640x480` `AImageReader`, beside MR (`id 3`) | **FAIL** — `640x480` live and MR produce real imagery, but `rgb_cv`'s `1440x1080` Surface is 100% blank under both `TEMPLATE_RECORD` and `TEMPLATE_PREVIEW` |
| **Stage 1B** (`main_lowres`, no MR) | CV (`id 1`) `1440x1080` Surface + Main (`id 0`) `640x480` `AImageReader` | **PASS** — `17/17` streams PASS, `45/45` exact sensor-timestamp match, resized PSNR `32.97 dB`, `ImageReader-640` CPU `14.01 ms/s` (`-64%` vs `1440x1080`) |
| **Stage 2** (`camera2_fanout`, Path F) | CV (`id 1`) sole `AImageReader(1440x1080, maxImages=6)` feeding `OMX.mesa.video_encoder.hevc` buffer input + `LiveFrameRing` with one uncached gralloc read per frame, beside MR (`id 3`) Surface | **PASS** — `18/18` streams PASS in 60 s (`live 1`, `live 3`) and 5-minute soak (`live 3`, `791.8 MB`, `0` drops, `0` `dequeueInputBuffer` misses, SoC settled at `62.5 C`, `59.90 fps`) |
| **Stage 3** (backpressure & frame accuracy) | 10 s 4-lease hold backpressure test + 30 s timecode display accuracy test (`cv,mr + live 1 + raw 10`) | **PASS** — `300` live frames skipped with `0` CV/MR drops during lease hold; `889/889` PTS match, `89/89` raw-vs-decoded match (`PSNR` & ArUco), `0.058 ms` p99 linear residual on `546` dual-marker frames |

## Comparison against Stage 0 baseline

All runs recorded 4x 1024 Hz headset IMUs, 60 Hz eye gaze / gaze behavior / head pose, and all
always-on streams on a desk (`unworn`, except the 30 s timecode run where the headset faced the
display).

| Run | Duration | `--every-frame` | `rgb_cv` written / dropped | `live` published / skipped | `cpu_busy_pct` mean | `app_cpu_cores` mean | `ImageReader` / `ml2rec+reader` (ms/s) | App fps / `capture_ms` p99 | SoC mean (C) | Stop (ms) |
|---|---:|---|---|---|---|---:|---:|---|---:|---:|
| Stage 0 baseline (`8f7d820`, `cv,mr`, no live) | 60 s | 18/18 PASS | 1773 / 1 (stop) | — | 16.77% | 0.33 | — / 73.95 | 59.90 / 0.039 ms | 55.9 (cold) | 847 |
| Stage 1B (`cv`, `main_lowres` `640x480`, `live 1`) | 45 s | 17/17 PASS | 1356 / 1 (stop) | 1333 / 0 | 15.46% | 0.33 | 14.01 / 75.44 | 59.89 / 0.024 ms | 60.7 | 1,091 |
| Stage 2 (`cv,mr`, `fanout`, `live 1`, `raw 30`) | 60 s | 18/18 PASS | 1776 / 0 | 1776 / 0 | 18.05% | 0.38 | 45.52 / 119.70 | 59.90 / 0.039 ms | 62.3 | 2,211 (see note) |
| Stage 2 (`cv,mr`, `fanout`, `live 3`) | 60 s | 18/18 PASS | 1775 / 0 | 592 / 0 | 17.57% | 0.38 | 37.11 / 111.62 | 59.88 / 0.040 ms | 63.1 | 862 |
| Stage 3 backpressure (`cv,mr`, `fanout`, `live 1`, 10 s hold) | 45 s | 18/18 PASS | 1340 / 0 | 1040 / 300 | 17.12% | 0.38 | — | 59.87 / 0.044 ms | 63.3 | 862 |
| Stage 2 soak (`cv,mr`, `fanout`, `live 3`) | 300 s | 18/18 PASS | 8975 / 0 | 2992 / 0 | 17.68% | 0.40 | 37.07 / 111.05 | 59.90 / 0.038 ms | 63.2 (min 5: 62.5) | 1,330 |
| Stage 3 timecode (`cv,mr`, `fanout`, `live 1`, `raw 10`) | 30 s | 18/18 PASS | 889 / 0 | 889 / 0 | — | — | — | 59.69 | — | 792 |

## Hardware & format findings

1. **AMD hardware encoder buffer input (`OMX.mesa.video_encoder.hevc`)**:
   - Negotiated `COLOR_FormatYUV420SemiPlanar` (`21`), `stride = 1440`, `slice-height = 1080`,
     `inputSize = 2,332,800` B (exact tight NV12, no row/slice padding).
   - ML2 Camera2 `AImageReader` (`YUV_420_888`) delivers interleaved NV12 (`pixel_stride = [1, 2, 2]`,
     `row_stride = [1536, 1536, 1536]` at `1440x1080` and `[768, 768, 768]` at `640x480`,
     `plane_data[2] == plane_data[1] + 1`), hitting `copyToNv12`'s fast `memcpy` path.
2. **Single-gralloc-read fan-out latency (`VideoPipeline::onFanoutImage`)**:
   - Reading slow uncached gralloc once into `LiveFrameRing` and copying cached RAM into
     `AMediaCodec` takes far less than the `33.3 ms` frame period:
     - `live 1` (60 s, 1,776 frames): total mean `1.44 ms` (p50 `1.25 ms`, p95 `2.30 ms`, p99 `2.80 ms`, max `5.12 ms`); gralloc read mean `823 us`, cached RAM copy mean `542 us`.
     - `live 3` (5-min soak, 8,975 frames): total mean `1.11 ms` (p50 `1.00 ms`, p95 `1.85 ms`, p99 `2.35 ms`, max `4.56 ms`); gralloc read mean `857 us`, cached RAM copy mean `528 us`.
   - Zero `AMediaCodec_dequeueInputBuffer(0)` misses (`0 / 14,755` frames across all 5 `fanout` runs).
3. **5-minute thermal and memory stability (`live 3`, `791.8 MB`)**:
   - Minute-by-minute SoC thermal: `63.3 -> 63.7 -> 63.5 -> 63.0 -> 62.5 C` (peak `64.0 C`).
   - App RSS stabilized after warm-up (`471.6 -> 476.2 -> 477.0 -> 477.9 MB`); `sensor_service_rss`
     stayed flat at `16.3 MB`.
   - Unity main-thread `last_native_write_frame_ms` p50 `1.97 us` / p99 `5.99 us`, `main_thread_capture_ms`
     p50 `0.010 ms` / p99 `0.038 ms`, `59.90 fps` (`1` startup frame > 25 ms).
4. **Intrinsics scaling verified against ML2 vendor tags**:
   - In Stage 1A, Camera2 `id 1` emitted vendor intrinsics for both configured streams:
     - `1440x1080`: `f=(1133.42, 1133.24)`, `c=(721.01, 545.59)`, `fov=74.42`, `k=(0.10879, -0.40051, -0.00014, 0.00018, 0.42805)`
     - `640x480`: `f=(503.74, 503.66)`, `c=(320.45, 242.48)`, `fov=74.42`, identical `k1..k3, p1..p2`.
   - Scaling `(fx, fy, cx, cy)` by `(live_w / cv_w, live_h / cv_h)` matches the driver's values to
     `0.00 px` with unchanged extrinsics and distortion when FOV is uncropped.
5. **Frame accuracy (`stage3_accuracy_fanout`, 30 s, 240 Hz display)**:
   - `pts matches capture time`: `889/889`; `counts balance`: `889 = 889 + 0`; `raw copies matching decoded frame`:
     `89/89` (and `60/60` in Stage 2 `live 1` at `42.40 dB` median PSNR, `3.92 dB` neighbor margin).
   - `882/889` frames had readable ArUco timecodes (`0` misreads). Across the `546` unbiased
     dual-marker frames (`0.03..29.60 s`), linear fit yielded `59.9985 Hz` (`-25.3 ppm` crystal
     offset), `p99 = 0.058 ms`, `std = 0.177 ms`, `max = 4.11 ms` (one 240 Hz refresh).
   - Note on `frame_accuracy_check.py`: its running-median step check printed `17.4 ms` because the
     camera's `16.656 ms` exposure (~1.000 of a 60 Hz count) on a 240 Hz screen drifted across the
     single-even -> dual -> single-odd marker visibility boundary, creating the expected `±8.33 ms`
     (`±0.5` count) single-marker quantization swing rather than a frame step.

## Edge case to harden in production

In 1 of 5 `camera2_fanout` runs (the first `live 1 + raw 30` 60 s run), `Camera2Source::stop` hit
the 2 s camera-close timeout after `CameraService` logged `Closed Camera 1` (`308 ms`), holding the
serialized close mutex until process exit; the other 4 `fanout` runs (`live 3` 60 s, backpressure
45 s, 5-min soak, and 30 s accuracy) closed cleanly in `792–1,330 ms`. Before shipping
`camera2_fanout`, clear `AImageReader`'s image listener and verify teardown ordering across repeated
start/stop cycles on device. *(Done in `v0.1.3`: 10 of 10 repeated runs closed both cameras cleanly,
[desk-2026-12-11-v013.md](desk-2026-12-11-v013.md), Gate 1.)*

## Decision

1. **Adopt Path F (`camera2_fanout`)** when `rgb_mr` and live CV frames are enabled together:
   zero-copy `camera2_surface` remains untouched when live frames are disabled, and `rgb_cv` keeps
   full `1440x1080` recording quality without GPU-tee color conversion or contention.
2. **Adopt Stage 1B low-resolution Main (`id 0`) reader** when `rgb_mr` is disabled and a smaller
   live resolution is configured, saving ~64% of live-frame CPU (`38.6 -> 14.0 ms/s`) with automatic
   intrinsics scaling.
