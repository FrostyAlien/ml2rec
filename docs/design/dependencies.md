# 4.6 Configuration and dependencies

[Design index](../design.md) · [Architecture](../design.md#architecture-and-cross-module-changes) · [Reading by task](../design.md#reading-by-task) · [All decisions](../design.md#8-decisions-in-dependency-order)

[Options](../configuration.md) · [Device](device.md) · [Offline outputs](offline.md) · [Camera ownership and privacy (7, 12)](decisions/apps.md) · [Resolver and camera pose (15, 17, 18)](decisions/recording.md)

Every stream is optional, and a recording contains only what its config enables. But some data needs several sensors working together. The gaze point in RGB video, for example, needs gaze, head pose, RGB frames, per-frame intrinsics and the camera pose at each exposure, all on one clock. So dependencies are declared, checked before recording, and written into the file.

**Configuring a recording should be easy.** There are three equivalent ways:
- **A `RecordingConfig` asset** (ScriptableObject) in the Unity Inspector, with one section per stream: enabled, rate, resolution, encoder and so on.
- **A code builder:** `RecordingConfig.FromPreset("cv_mr").Disable(Streams.RgbMr).Set(Streams.HeadPose, "rate_hz", 120)`.
- **A JSON file** with the same schema, for adb-driven runs and presets.

The document (version 1):

```json
{"version": 1, "preset": "cv_mr", "main_camera_owner": "library", "outputs": ["gaze_ray_in_world"],
 "streams": {"rgb_mr": {"enabled": false}, "head_pose": {"rate_hz": 120}}}
```

A stream is recorded if it has an entry that does not say `"enabled": false`; options it leaves out have the registry's defaults. With a preset, the entries change the preset's. The resolver turns this into the **resolved** document: every stream with every option, what was added and why (`added`), the outputs (`outputs`: wanted, supported, unsupported with what they lack) and `warnings`. The core reads `version` and `streams` of it, strictly, and stores it whole.

**One config document reaches the core.** All three ways produce the same JSON document. After the resolver has run, C# hands the resolved config to the native core in a single call, and each stream class reads its own part. Adding a stream therefore adds no function to the C interface. The resolved document is stored in the file tag `config_json`, the requested one in `requested_config_json`. The core names the key when a value is wrong (decision 17).

The Inspector shows, live:
- the resolved stream list;
- the outputs this config supports;
- missing requirements and conflicts;
- the budget: encoder sessions, MB/s and GB/h, estimated from the registry. A measured CPU cost is not shown: no combination is measured yet.

**The registry** is one hand-written JSON file, `registry/registry.json` (decision 17). It describes every stream and every output. Each package ships a copy of it and of `registry/presets.json`; tests fail if a copy differs from the source, or if a native stream class disagrees with its entry.

| Key of a stream | Means |
|---|---|
| `description` | what it records; options, session options and outputs have one too |
| `vrs_class`, `flavor`, `source_clock` | what the native class says too (tested) |
| `options` | each with its type (`number`, `integer`, `choice` or `boolean`, which the Inspector shows as a checkbox), default and limits or choices (tested against the class) |
| `always` | in every recording, and cannot be switched off |
| `sensitive` | never switched on unasked |
| `needs_streams` | added with it |
| `needs_session` | a session option that must have this value, such as `main_camera_owner` |
| `same_options` | options that must equal another stream's, if that is recorded |
| `option_needs` | what an option needs when it is not at its default: session values (`session`), and streams it cannot be recorded beside, with the reason (`not_with`) |
| `permissions`, `openxr_extensions` | what it needs of the system |
| `rate_hz`, or `rate_option`: the option that is its rate | its nominal rate; a stream without one has none |
| `bytes_per_sample`, or `default_bits_per_pixel` for a video without a bitrate | for the budget |
| `encoder_sessions` | for the budget |

An output has `needs` and `improved_by`. The registry lists what can be recorded today. Live frames are the `rgb_cv` option `live_frame_interval_frames`. `tools/registry_doc.py` writes the configuration reference (`docs/configuration.md`) from the registry and the presets, and a test fails when the page differs from what it writes.

**Three kinds of dependency**, declared in that registry, which both the Unity package and the Python package read, so the two sides can't disagree:
1. **Stream requirements** (capture time): a stream can't be recorded correctly without something else. RGB frame pose needs Perception Snapshots and the Unbounded tracking origin. Gaze in world coordinates needs head pose. MR composite needs Main owned by the library (decision 7).
2. **Output needs** (offline): a derived product needs certain streams and fields.
3. **Enhancers:** optional streams that improve an output (`improved_by`). Mesh or depth would give a true projection depth for gaze in RGB; neither is built, so the vergence point is used, and samples beyond ~1 m are flagged. No output has an enhancer in the registry yet.

**Capture-time data can't be recovered offline.** Examples: the camera pose per frame (`GetFramePose` only reaches about 500 ms back), per-frame intrinsics, and exposure-centre timestamps. When a wanted output needs one of them, it is recorded.

**The v0.1 outputs:**

| Output | Needs | Improves with | Capture-time items |
|---|---|---|---|
| Gaze ray in world | eye poses, head pose | — | head pose at the eye sample time; Unbounded origin |
| Gaze point in RGB CV video | gaze ray in world; RGB CV frames; per-frame intrinsics and distortion; `T_world_camera` per frame | mesh or depth (later tiers); otherwise the vergence point | frame pose looked up at the exposure time while the frame is captured (Perception Snapshots, Unbounded); intrinsics per frame; the head pose in `world` and in `mlworld` at the exposure time, which links the camera pose to the frame gaze uses (decision 18) |
| Gaze point in MR video | gaze ray in world; MR frames; MR intrinsics and pose | same | MR reuses the CV pose call, which returns a valid pose for MR frames; it is not checked against a real target |
| Live frame leases | RGB CV recorded by the library with `main_camera_owner` = `library` (decision 7) | — | — |
| Health check | whatever was recorded | — | — |

The registry lists the first three; live frames are an option of `rgb_cv`, and the health check needs nothing.

**The resolver** runs in the Inspector, at session start and in Python. It is one small function over the registry, written once in C# and once in Python. One shared file of cases (a config in; the resolved config or an error out) runs in both test suites, so the two cannot drift apart (decision 17).
- **Adds non-sensitive requirements automatically** and says why, for example "head pose added: needed by gaze ray in world". This covers settings and metadata such as frame pose, intrinsics and clock anchors.
- **Never auto-enables a sensitive stream** (RGB or MR video, the eye tracker, eye images, audio). The config fails with a fix hint instead, so turning on a camera or microphone is always explicit (decision 15).
- **Fails on conflicts,** such as MR requested while the app owns Main, or RGB marker tracking requested while CV is held. A stream switched off (`"enabled": false`) that another stream or a wanted output needs is a conflict too: it is never switched back on.
- **Warns** when an enhancer is missing.
- **Writes into the file** (file tags): the requested config, the resolved config with the reason for each addition, the outputs the recording supports, and the outputs it can't support, each with the piece that's missing.
- **The Python tools read that list.** `ml2rec` refuses to compute an output the recording can't support, and names the missing stream or field.
