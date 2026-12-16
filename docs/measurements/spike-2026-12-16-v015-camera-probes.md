# Spike measurements, 2026-12-16 (v0.1.5 camera probes)

Hardware feasibility spike on one Magic Leap 2 (OS 1.12.0, build `B3E.241219.01`, Android 10,
API 29), with Unity 6000.0.37f1, Magic Leap Unity SDK 2.6.0 and OpenXR plugin 1.14.3. Desk runs
used Release APKs (IL2CPP, x86-64). Baseline is `main` at `d590451` (v0.1.4). Spike code stays
on `spike/v0.1.5-camera-probes` (`c588ba6`) and is not merged into `main`.

## Goal and outcome

Determine how to scale live CV intrinsics, which sizes Main can deliver directly, and whether CV
can keep streaming while Main or MR opens, changes rate or closes. The probe opens the
logical cameras in one process to simulate a separate owner.

| Stage | Hypothesis tested | Result |
|---|---|---|
| **Stage 0A** (`main_lowres` replay) | Decoded CV (`id 1`) and raw Main (`id 0`) agree under pixel-center scaling | **PASS** — `15` timestamp-matched pairs, median `33.20 dB` |
| **Stage 0B** (`0b`) | Raw CV and Main have the same phase, and Main accepts `720x540` | **PASS** for phase (`8` pairs, `35.07 dB`), **FAIL** for size — `start=0` delivered `640x480` |
| **P1** (`p1`) | MR (`id 3`) can cycle beside continuous CV with p95 close ≤ `500 ms` | **FAIL/REVIEW** — `20/20` cycles, `0` CV sequence gaps, MR close p95 `684.8 ms` |
| **P2-A/B** (`p2`) | Main supplies capture metadata and records beside a CV reader | **PASS** — both tags on `87/87` solo results, `151` decoded HEVC frames, `3/3` saved CV images matched by PTS |
| **P2-C/D** (`p2`) | CV remains available through Main rate changes, cycling and eviction by MR | **REVIEW** — `663/663` queued frames encoded, two long PTS intervals, `79/79` CV results/images during eviction |

Stage 0A reuses [Stage 1B](spike-2026-12-11-cv-mr-live-fanout.md) from
`20261211T050206Z_stage1b_main_lowres`. The new runs are `20261215T225826Z_probe_0b`,
`20261215T230031Z_probe_p1` and `20261215T225904Z_probe_p2` (UTC directory names).
`DeviceTestApp.RunProbe` ran `runSpikeCameraProbe` in `camera_probes_spike.cpp`.
`device/log.txt` reports elapsed times of `6.0 s`, `122.2 s` and `55.6 s`, respectively.
Each `device/done.json` has `result="DONE"` and a `message` reporting code `0`.
That records probe completion. The individual tests have their own results. The build ID
comes from P1 `logcat.txt` and the Stage 1B `os_version` tag. The
[device feasibility run](device-feasibility.md) identifies the OS release for that build.
`spike_unity_build.log` records the Unity SDK package version.

## Pixel-center phase (Stages 0A and 0B)

1. **Stage 0A** — All `45` NV12 filenames in `device/raw_rgb_cv/` matched
   `rgb_cv.raw_capture_timestamp_ns` in `device/recording.vrs`. For a repeatable `15`-pair sample,
   take every third copy in timestamp order starting with the earliest. Decode the matching
   `1440x1080` CV frames with `VideoStream.frame`, convert RGB with `cv2.COLOR_RGB2GRAY` and
   compare with the `640x480` Main Y plane.
2. **Stage 0B** — Compare raw Y planes from `device/probe_0b/cam1_*.nv12` and `cam0_*.nv12`.
   `runProbe0b` sampled each reader independently. Pairing each Main copy with the nearest saved
   CV timestamp gives `8` distinct pairs. Main was `33,156,416–33,367,281 ns` later in every pair
   (`0/8` exact matches). This checks the geometry of a stationary scene only.

For the offline replay, normalize to float32 in `[0,1]`, resize CV with `cv2.INTER_AREA` and
exclude a `16 px` border on each side of both low-resolution images. The control uses the same
box width `1/s` on each axis, centered on source coordinate `x_live/s` with unit-pixel overlap
weights. Fit translation and affine warps separately with `cv2.findTransformECC` (OpenCV 5.1.0,
resized CV as template, Main as input, identity start, `100` iterations or epsilon `1e-6`).
Values are component-wise medians rounded as shown. PSNR is measured before registration.

| Run | Scale convention | Translation (x, y) in live px | Affine diagonal (x, y) | PSNR (dB) |
|---|---|---|---|---:|
| 0A decoded vs raw | Pixel center | (+0.0025, -0.0010) | (0.999985, 1.000016) | 33.20 |
| 0A decoded vs raw | Direct proportion | (-0.2828, -0.2849) | — | 28.30 |
| 0B raw vs raw | Pixel center | (-0.0055, -0.0053) | (1.000037, 0.999931) | 35.07 |
| 0B raw vs raw | Direct proportion | (-0.2896, -0.2874) | — | 31.16 |

At `s = 640/1440 = 4/9`, the predicted difference is `(s - 1)/2 = -5/18` live px per axis.
The residuals favor pixel-center scaling. The median per-pair PSNR gain was `4.91 dB` in 0A
and `3.89 dB` in 0B. The driver's own `640x480` Main metadata reports `(320.5429, 242.6050)`
— exact direct proportion `(721.2216, 545.8613) * 4/9`, which differs from pixel-center
`(320.2652, 242.3273)` by `5/18 px` — so the recorder ignores Main capture results and applies
pixel-center scaling to CV's calibration instead.

## Camera2 stream configurations and silent size change (Stage 0B)

`device/probe_0b.txt` lists the same `ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS` for
Main `"0"` and CV `"1"`. Both have `pixel_array=4096x3072`, `active_array=[0,0,4096,3072]`,
`timestamp_source=0` and `fps_ranges: [30,30] [60,60]` from
`ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES`.

| Format | Outputs | Sizes in driver order |
|---|---:|---|
| `YUV_420_888` | 9 | `640x480`, `1280x720`, `1920x1080`, `3840x2160`, `2048x1536`, `1280x960`, `1440x1080`, `2880x2160`, `4096x3072` |
| `PRIVATE` | 8 | `640x480`, `1280x720`, `1920x1080`, `3840x2160`, `2048x1536`, `1280x960`, `1440x1080`, `2880x2160` |

Both cameras reported `720x540=NO 960x540=NO 640x480=YES 1440x1080=YES`. Only `720x540` was
tried as an unlisted size. `ACameraDevice_createCaptureSession` and the repeating request
succeeded on Main. The delivered image and `intr[0]` both gave `640x480`.

| Camera | Requested | `start` / `err` | Open (ms) | Delivered | Row / pixel strides | Results / images | `mlTime` / `intrCount` | Gaps | Close (ms) |
|---|---|---|---:|---|---|---|---|---:|---:|
| CV `"1"` | 1440x1080 | `0` / `''` | 785.991 | 1440x1080 | `[1536,1536,1536]` / `[1,2,2]` | 114 / 114 | 114 / 114 | 0 | 243.141 |
| Main `"0"` | 720x540 | `0` / `''` | 5.93724 | 640x480 | `[768,768,768]` / `[1,2,2]` | 113 / 113 | 113 / 113 | 0 | 615.223 |

## MR cycling beside continuous CV (P1)

`runProbeP1` kept a `1440x1080`, `30 fps` CV `AImageReader` open (`maxImages=6`) while
cycling MR `"3"` with a fresh HEVC Surface at the same size and rate. `ProbeCamera::start`
times setup through the repeating request. `ProbeCamera::stop` times camera teardown, including
the wait for `onClosed`. Encoder setup and draining are separate.

1. **MR** (`device/probe_p1.txt`) — `20/20` cycles, `0` start failures, encoder failures or
   `onClosed` timeouts. Open `31.0–50.2 ms` (p50 `43.2 ms`), close `619.7–684.8 ms`
   (p50 `665.3 ms`, p95 `684.8 ms`). The `500 ms` p95 limit alone tripped `P1 GATE: FAIL/REVIEW`.
   `waitCls` took `212.3–235.9 ms` and `devCls` took `402.5–449.8 ms`. The probe sampled
   `35–36` results per cycle before stop and counted `42–43` encoded frames per cycle after
   drain (`844` total).
2. **CV** — `start=0` in `744.483 ms`, close `243.9 ms`. Across the cycles, `3,581` results
   and `3,581` images, `frameNumGaps=0`, `maxStep=1`, `sensorDt=[32.2,34.6] ms`, `0` jumps
   over `50 ms` and `capFail=0 disc=0 err=0`. Gaps count non-unit steps in
   `ACAMERA_SYNC_FRAME_NUMBER`. Sensor intervals use `ACAMERA_SENSOR_TIMESTAMP`.
3. **Teardown** — `logcat.txt` records `MLMRCamera3Hal: configureStreams Failed` on all
   `20` MR closes. `ACameraDevice` reported `Unconfigure stream failed` (`-10009`) on those
   closes and the CV close. CV teardown also logged a rejected `320x240` configuration
   (`amdCamera3Hal`, `-22`). The capture counters cover streaming only.
4. **Thermal and memory** (`metrics.csv`, whole run including startup) — `temp_Mero SoC Thermal`
   ranged from `57.0` to `59.0 C` (mean `58.6 C`, final `58.0 C`, `27` samples, rounded to
   tenths). `sensor_service_rss_kb` held at `16,644` for all `132` samples. `app_rss_kb` rose
   from `114,216` to `438,980` (peak `439,188`).

## Camera coexistence and eviction (P2)

### Main vendor tags (P2-A)

`device/probe_p2.txt` reports Main alone at `1440x1080`, `30 fps`, `start=0` in `778.423 ms`,
`87` results, `87` images, `0` gaps and close `236.032 ms`. All `87/87` results carried a positive
center-of-exposure MLTime (`0x8000000B`, element `[1]`, last `1020285894000 ns`) and all `87/87`
carried intrinsics (`0x8000001C`, at least `12` floats). The last `numIntrTag` (`0x8000001B`)
was `1`, exposure `16,656,000 ns`, ISO `634`.

| Run / camera | `intr[0]` size | `f` (px) | `c` (px) | FOV (deg) |
|---|---|---|---|---:|
| 0B CV `"1"` | 1440x1080 | (1134.9441, 1134.7230) | (721.2216, 545.8613) | 74.4240 |
| 0B Main `"0"` | 640x480 | (504.4196, 504.3214) | (320.5429, 242.6050) | 74.4240 |
| P2-A Main `"0"` | 1440x1080 | (1134.9441, 1134.7230) | (721.2216, 545.8613) | 74.4240 |
| P2-B Main `"0"` | 1440x1080 | (1135.1221, 1134.8882) | (721.2216, 545.8613) | 74.4240 |

All four snapshots printed `(k1,k2,p1,p2,k3)=(0.111352,-0.415173,-0.000085,0.000202,0.451184)`.
P2-A Main and 0B CV agree to the printed precision. P2-B Main differs from P2-A by
`(+0.1780,+0.1652) px` in focal length. These are last values from separate runs. The probe
did not save paired tag arrays for bitwise comparison or per-frame MLTime deltas.

### Main HEVC Surface beside a CV reader (P2-B)

Both starts returned `0` at `1440x1080`, `30 fps`. The CV reader had `150` results and `150`
images, `gaps=0 disc=0 err=0`, `lastTs=1017615348330 ns`, close `221.873 ms`. Main had `144`
results before stop (`mlTime=144 intr=144 gaps=0`), close `631.132 ms`. After drain,
`OMX.mesa.video_encoder.hevc` (`10,000,000 bit/s` configured) yielded `151` frames, `6`
keyframes, `6,371,112` payload bytes (`42,192 B/frame`, integer division), `encFail=0`.

All `151` frames in `device/probe_p2/p2b_cam0.h265` decoded with nonzero luma variance.
`p2b_cam0_pts.txt` has `151` distinct increasing PTS spanning `5.000055 s` with steps of
`33.067–33.578 ms`. Each of the three `p2b_cam1_*.nv12` sensor timestamps matched one Main
PTS after integer division by `1000`. PSNR compares full-range RGB over the active `1440x1080`
after cropping the decoded `1472x1080` frames and is rounded to hundredths. The three pairs
check image content. The pre-stop snapshot cannot account for every drained frame.

| CV raw time (ns) | Main PTS (us) | CV time − PTS × 1000 (ns) | PSNR (dB) |
|---:|---:|---:|---:|
| 1013981585708 | 1013981585 | 708 | 44.09 |
| 1014981734518 | 1014981734 | 518 | 44.08 |
| 1015982019222 | 1015982019 | 222 | 44.48 |

### CV fan-out beside a Main reader (P2-C)

`runProbeP2` exercised the `camera2_fanout` data path with a `1440x1080`, `30 fps` CV
`AImageReader` feeding HEVC buffer input and a separate `640x480` Main reader. Rates and
`maxDt` are the probe's sensor-time statistics for each window. `measureFps` divides
`resultsCount - 1` by elapsed sensor time from a retained pre-window timestamp, so the
reported rate counts one fewer interval than the span covers. A dash means unreported.

| Window | Main request | Main fps / results | CV fps | CV results / images | CV gaps | CV maxDt (ms) |
|---|---|---|---:|---|---:|---:|
| P2-C1 | Off | — | 29.49 | 60 / — | 0 | 33.52 |
| P2-C2 | 60 fps | 59.60 / 150 | 29.60 | — | 0 | 33.49 |
| P2-C3 | 15 fps | 14.60 / 37 | 29.60 | — | 0 | 33.58 |
| P2-C5 | 5 open/close cycles at 30 fps | — | 29.91 | 320 / 320 | 0 | 33.91 |
| P2-C4 (reader only) | 15 fps | 14.60 / 37 | 29.60 | — | 0 | — |
| P2-C4 (reader only) | 60 fps | 59.60 / 150 | 29.60 | — | 0 | — |

1. Main returned `start=0` at both rates, including `15 fps` despite its absence from
   `fps_ranges`. During cycling, Main close peaked at `628.29 ms` and CV had `disc=0 err=0`.
   The probe only reports the maximum Main close time for the five cycles.
2. Across C1/C2/C3/C5, `encQueued=663 encBusy=0 encErr=0 encFrames=663` (`41,820 B/frame`).
   All `663` frames in `p2c_cam1.h265` decoded. `p2c_cam1_pts.txt` has `23` keyframes and
   `27,726,832` payload bytes. Its `662` PTS intervals span `22.466648 s` (`29.47 fps`,
   rounded). Two intervals exceeded `50 ms` — `240.659 ms` and `229.481 ms`. The rest ranged
   from `30.574` to `33.906 ms`. `resetCountersKeepFrameAnchor` resets interval and gap
   statistics after each rate change settles. The window counts cannot establish uninterrupted
   cadence or a count of lost exposures across transitions.
3. C4 reopened CV without the encoder. Setting `kTagCvForceApply` (`0x80000001`) to `1`
   failed with `-10001` in `logcat.txt`. Both windows printed `faRes=-1`, as did C1.
   The run provides no evidence that `FORCEAPPLY` protects the CV rate.

### MR eviction of Main (P2-D)

With CV `"1"` at `1440x1080` and Main `"0"` at `640x480`, opening MR `"3"` at `1440x1080`
gave `start1=0 start0=0 start3=0`, `err3=''`. MR start took `617.1 ms`.

1. **Main** — `CameraService` evicted `"0"`. Its `onDisconnected` fired once `1.5 ms` from the
   MR open attempt. No `onError` fired (`err=0`, default `code=0`, absent time `-1.0 ms`).
   `logcat.txt` separately logged device code `0` and six request errors (code `3`, frame
   numbers `37–42`). Main returned `37` results and took `1,502.3 ms` to close.
   `ACameraCaptureSession_stopRepeating` reported an already closed session. The session
   logged `Device is closed but session 0 is not notified`. P2-D records no timeout flag.
2. **CV** — `79` results, `79` images, `gaps=0 disc=0 err=0`, maximum sensor interval
   `33.7 ms`, close `245.4 ms` in the eviction test.
3. **MR** — `52` results, `52` images, close `654.3 ms`.

## Decision

1. **Use pixel-center intrinsics for both live paths.** For uncropped, strictly proportional
   resizing, set `s = w_live / w_src = h_live / h_src`. The live tuple is
   `w_live, h_live, fx*s, fy*s, (cx+0.5)*s - 0.5, (cy+0.5)*s - 0.5`. Keep `fov_deg`,
   radial `k1..k3` and tangential `p1, p2` unchanged. Keep the recorded CV pixels and
   per-frame calibration at source resolution.
2. **Check Main sizes before opening.** Use the ISP for exact listed YUV sizes and check the
   delivered dimensions. For an unlisted size, log the fallback and use a full-resolution
   reader with NV12 area resampling. A successful start alone cannot validate the size.
3. **Use CV fan-out when MR or the app owns Main.** Keep the library off Main in those cases.
   Count and surface timing gaps across rate changes, including the transitions.
4. **Keep the persistent Camera Hub pending.** Review the MR close budget separately from
   capture continuity. Probe P3, the 30-minute Hub standby thermal and battery test with CV
   streaming and no encoding or disk writes, remains deferred to Release C.
