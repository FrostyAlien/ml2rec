# Decisions 15–20 · Recording

[Design index](../../design.md) · [Decision directory](README.md)

[Resolver](../dependencies.md) · [Lifecycle](../principles.md) · [Performance](../performance.md) · [Encoding](../encoding.md) · [World space (21)](coordinates-and-time.md)

## 15. Resolving a wanted output that needs a stream that isn't enabled

**Settled 2026-11-29:**
- Non-sensitive requirements (settings, metadata, head pose, clock anchors) are added automatically, each with a visible reason.
- Sensitive streams (RGB/MR video, eye images, audio; from v0.2, facial expression and hands) are never auto-enabled. The config fails with a fix hint that says what to enable.
- Rejected: always auto-adding (it could switch on a camera or microphone silently), and never auto-adding (configs get long and fragile).

## 16. Background recording

**Direction settled 2026-11-30;** details are settled step by step (section 4.5, decision 20).
- Performance and low resource use come first; quality is never lowered. No numeric CPU budget yet.
- Every sensor is in the architecture and is built and tested class by class; compute pack sensors stay off.
- Current choices: head pose off the main thread at 60 Hz by default, IMU at 1024 Hz, rendered pose optional and off by default, headset sleep ends the recording, no collector thread.
- **Settled 2026-12-03:** a sleep ends the file; the session option `resume_after_sleep` (off by default, and not tested on the headset until a real suspend is recorded) goes on in the next file of the folder. A pause or a loss of focus without a sleep is a gap in the same file. The headset taken off while awake is no gap. The package keeps the headset awake while it records.

## 17. Registry, config and resolver

**Settled 2026-11-30** (section 4.6).
- **Registry:** one hand-written JSON file, `registry/registry.json`, is the source of every stream's description and every output's needs. Each package ships a copy, and tests check the copies and the native stream classes against it. Rejected: generating it from the native classes, which adds a build step and still leaves outputs and conflicts in a hand-written file.
- **Config:** the resolved config reaches the native core as one JSON document in a single call (`ml2rec_session_configure`), and each stream class reads its own part. Rejected: one C struct and function per stream kind, which grows the C interface, the C# mirrors and the size tests with every sensor.
- **Resolver:** written twice, in C# and in Python, and held together by one shared file of cases. The dependency data stays single; only the small function over it exists twice. Rejected: one C++ resolver, which would need a macOS build for the Editor and a native Python wheel.

## 18. The camera pose in the frame gaze uses

**Settled 2026-11-30.** Built 2026-12-02: on the headset, unworn, both calls answered for every camera frame, up to 400 ms back; the call for Magic Leap's world takes MLTime. Checked worn on 2026-12-04: in 10 min, every frame of both cameras had both poses (`docs/measurements/device-2026-12-05.md`).
- Gaze and head pose are in `world`; frame poses are in `mlworld`. The two differ by a turn and a shift that change per session.
- Every video frame also records the head pose in both frames at its exposure time, so the link is known per frame and survives a recentre or a tracking jump.
- Fallback, if Magic Leap's pose call does not answer for past times: one link per second as its own small stream.
- Rejected: solving the link offline from head motion, which fails when the wearer sits still.

## 19. Which presets get the long run

**Settled 2026-11-30; revised 2026-12-18:** only the default preset gets the 30-minute run, before a major or milestone release and after a change to disk I/O or sustained-budget behaviour (section 4.5, rule 7). Patch and minor releases ship on shorter runs that cover the changed paths. Since 2026-12-03 what that run must reach is a target, not a gate: the release reports it. v0.1 ships four presets: `cv_mr` (default), `cv_only`, `cv_only_live` (if live frames ship) and `gaze_only`. The headset IMU is on in all four. Built: three; live frames are the `rgb_cv` option `live_frame_interval_frames`, with no preset of their own.

## 20. Order of work for v0.1

**Settled 2026-11-30.** The background-recording restructure (decision 16, section 4.5) is built first, in four steps, each measured on the headset before the next:
- lifecycle and a bounded writer backlog;
- the sampler thread, with head pose off the main thread;
- the sensor thread, with the headset IMU, which brings the IMU into v0.1;
- the longer encoder wait.

The registry, presets, events and the other v0.1 work follow. Image sensors, audio and the remaining streams keep their later releases.
