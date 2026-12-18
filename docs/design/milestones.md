# 6. Releases

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Device tests](../../tools/device/README.md) · [Measurements](../measurements/) · [Preset runs (19)](decisions/recording.md) · [Accuracy targets (23)](decisions/coordinates-and-time.md)

## Deliverables

Settled 2026-11-29. v0.0 is a feasibility stage, not a release, that lands as many small commits before the first public release; it is never one init commit. Each release ships the Python side of what it adds.

| Release | Deliverable | Done when |
|---|---|---|
| v0.0 | **Feasibility: measured** (`docs/measurements/device-feasibility.md`). VRS runs on ML2; the AMD encoder and Camera2 record CV and MR; the eye-pose rule and the eye-field table are settled. The production code is on `main`; the probes and test streams stay on the spike branch | Met 2026-11-29, by a 10-min recording of gaze + RGB CV (H.265) + MR (H.265) that opens in pyvrs, a mid-recording kill test, the frame-accuracy test (CV) and the measured table |
| v0.1 | **The first public release (MVP).**<br>Core: clock and time pairs, session lifecycle, VRS writer, presets, live health, events API, `DiscardAsync()`.<br>Streams: eye gaze (every field ML2 gives), calibration and fit, head pose, RGB CV and MR composite (H.265, per-frame intrinsics and pose), the headset IMU (1024 Hz), device status, app state and Unity frame timing.<br>Python: reader with time queries, sync, projection, `ml2rec check`, a rewritten Rerun viewer, MP4 export with a frame-time table.<br>Code: the features of the earlier internal capture code, rewritten to the AGENTS.md rules. Docs and AGENTS.md complete | The v0.1 preset runs 30 min at 60 fps with no drops. ≥54 unique valid gaze/s; RGB ≥29.5 fps with every drop counted; interpolated sync residual ≤5 ms; the reprojection error of tag corners is measured and reported against its targets (decision 23). A pause is recorded as a gap, and the headset taken off as a journal entry. `ml2rec check` passes a good file and fails a deliberately broken one. A new app can integrate by following the docs alone. Then tag v0.1.0 and, with approval, make the repo public |
| v0.2 | **Stream survey and tier B.** Open every remaining stream once, alone and beside `cv_mr` (to confirm the stream contract), and measure which combinations run together, including whether the world cameras expose simultaneously. Then markers, controller, hands, facial expression, scene mesh and both magnetometers, read beside the app (principle 6). Hands, the controller and the magnetometers join every preset; markers, face and the mesh are off by default; no new preset (section 4.6) | Each passes its start check and its scenario run beside `cv_mr` on the headset; the presets are measured again with the new streams (30 min only for the default preset, decision 19) |
| v0.3 | **Tier C:** depth, world cameras (tiled H.265), eye cameras, audio (Opus), MR extras, localization and anchors. Also `ml2rec blur` (EgoBlur) for sharing, with the world cameras (moved from v0.2, 2026-12-09) | Same as v0.2, within the encoder session budget; EgoBlur checked on a labelled set of ML2 frames |
| v0.4 | **External sync** (required): a two-way Wi-Fi ping and/or LSL writing to the time-pair stream, plus a multi-device session file. **Remote console**: a laptop dashboard for live health, start/stop and multi-device control. **Optional modules:** gaze validation tasks | Sync: a residual against a shared reference event (for example a flash seen by both devices) within a budget set when work on it starts; optional modules per module |

## Release status

Where v0.1 stands: its streams, core, Python tools, 10-minute worn run, 30-minute 4 GiB rollover run, and lifecycle/contention/permission checks are done (`docs/measurements/device-2026-12-05.md`). Still open on the headset: the gaze-to-video sync residual, the reprojection error of tag corners, and full preset runs of `cv_only` and `gaze_only`.

Where v0.2 stands: built ahead of its survey are typed app streams, source states for every stream with a source, and leaving out a stream whose permission is missing (`docs/api/csharp.md`). The stream survey and tier B streams are not on `v0.2` yet.
