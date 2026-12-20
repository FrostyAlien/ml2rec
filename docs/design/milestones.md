# 6. Milestones

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Device tests](../../tools/device/README.md) · [Measurements](../measurements/) · [Preset runs (19)](decisions/recording.md) · [Accuracy targets (23)](decisions/coordinates-and-time.md)

## Deliverables

Settled 2026-11-29. M0 is a feasibility stage that lands as many small commits before the first public release; it is never one init commit. Each milestone ships the Python side of what it adds.

| # | Deliverable | Done when |
|---|---|---|
| M0 | **Feasibility: measured** (`docs/measurements/device-feasibility.md`). VRS runs on ML2; the AMD encoder and Camera2 record CV and MR; the eye-pose rule and the eye-field table are settled. The production code is on `main`; the probes and test streams stay on the spike branch | Met 2026-11-29, by a 10-min recording of gaze + RGB CV (H.265) + MR (H.265) that opens in pyvrs, a mid-recording kill test, the frame-accuracy test (CV) and the measured table |
| M1 | **v0.1, the first public release (MVP).**<br>Core: clock and time pairs, session lifecycle, VRS writer, presets, live health, events API, `DiscardAsync()`.<br>Streams: eye gaze (every field ML2 gives), calibration and fit, head pose, RGB CV and MR composite (H.265, per-frame intrinsics and pose), the headset IMU (1024 Hz), device status, app state and Unity frame timing.<br>Python: reader with time queries, sync, projection, `ml2rec check`, a rewritten Rerun viewer, MP4 export with a frame-time table.<br>Code: the features of the earlier internal capture code, rewritten to the AGENTS.md rules. Docs and AGENTS.md complete | The v0.1 preset runs 30 min at 60 fps with no drops. ≥54 unique valid gaze/s; RGB ≥29.5 fps with every drop counted; interpolated sync residual ≤5 ms; the reprojection error of tag corners is measured and reported against its targets (decision 23). A pause is recorded as a gap, and the headset taken off as a journal entry. `ml2rec check` passes a good file and fails a deliberately broken one. A new app can integrate by following the docs alone. Then tag v0.1.0 and, with approval, make the repo public |
| M2 | **Stream survey and tier B.** Open every remaining stream once (to confirm the stream contract) and measure which combinations run together, including whether the world cameras expose simultaneously. Then face, controller, hands, magnetometer, mesh, markers, each as a tested preset. Also `ml2rec blur` (EgoBlur) for sharing | Each passes its start check and a preset run on the headset (30 min only for the default preset, decision 19); EgoBlur checked on a labelled set of ML2 frames |
| M3 | **Tier C:** depth, world cameras (tiled H.265), eye cameras, audio (Opus), MR extras, localization and anchors | Same as M2, within the encoder session budget |
| M4 | **External sync** (required): a two-way Wi-Fi ping and/or LSL writing to the time-pair stream, plus a multi-device session file. **Remote console**: a laptop dashboard for live health, start/stop and multi-device control. **Optional modules:** gaze validation tasks | Sync: a residual against a shared reference event (for example a flash seen by both devices) within a budget set when the milestone starts; optional modules per module |

## Release status

Where v0.1 stands: its streams, core, Python tools, 10-minute worn run, 30-minute 4 GiB rollover run, lifecycle/contention/permission checks (`docs/measurements/device-2026-12-05.md`), persistent `LiveCamera` acceptance, targeted `cv_only` and `gaze_only` desk preset runs, frozen held-out tag-corner reprojection (`1.58 px` CV / `1.65 px` MR static RMS; `6.44 px` / `6.73 px` moving), and effective gaze-to-video time alignment (`|s| <= 2.6 ms`, repeatability `<= 2.3 ms`) are done (`docs/measurements/v0.1.6-live-camera-and-projection.md`). Still unmeasured on hardware: unplugged deep kernel suspend (`ended_by_sleep` / `resume_after_sleep`) and external optical-reference eye clock calibration.
