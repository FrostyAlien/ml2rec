# ml2rec design

The ml2rec design and decision log have been the source of truth since 2026-11-29. Follow the section for your task or look up a decision by number in [section 8](#8-decisions-in-dependency-order).

**Model: Project Aria.** Meta's Aria tools (the VRS format, recording profiles, projectaria_tools, the VRS health check, Rerun viewers) are the closest existing version of what ml2rec builds. We follow their concepts, with our own VRS layouts shaped to Magic Leap 2 (decision 4).

ml2rec refactors and expands earlier internal Magic Leap 2 capture code into a standalone project that is easier to maintain. The research behind these decisions is kept outside this repository. Facts marked [unverified] still need checking; what has been measured on the headset is in `docs/measurements/`.

## 1. Scope

**What it is.**
- A Unity package for ML2 that captures sensor streams through the SDK.
- Every sample is stamped on one clock and written to a documented session folder.
- A matching Python package reads, syncs and checks those sessions.

**Who uses it.** Any research app on ML2 that needs its sensor data.

**Not its job:**
- stimuli;
- trials, blocks, protocols and conditions;
- responses and ratings;
- analysis.

Apps do these themselves and pass anything they want recorded through the library's event API, on the same clock.

**Why it must be embedded in the app.** Eye tracking cannot run from an Android service, and capture stops when the app pauses. So the library has to run inside the foreground app. A separate recorder app cannot log while another app is running.

## [2. What ML2 exposes (the stream catalogue)](design/streams.md)

Sensor APIs, rates, permissions, conflicts, bandwidth and source clocks.

## 3. Origin

ml2rec is a refactor and expansion of earlier internal ML2 capture code, moved into its own project so it is easier to maintain. v0.1 carries over that code's features (eye gaze and RGB/MR capture, with time sync), rewritten to this design and to the rules in `AGENTS.md`.

## 4. Library design

### [4.1 Principles](design/principles.md)

Timestamps and clock anchors, stream contracts, health, pause, sleep and recovery.

### [4.2 Device side (Unity package)](design/device.md)

Unity components, the native boundary, events and live access. See also the [C# API](api/csharp.md) and [C ABI](api/c.md).

### [4.3 Session: one VRS file plus derived folders](design/session.md)

Session folders, tags, VRS records, stream map and coordinate conventions. See the [recording format](format.md) for field definitions.

### [4.4 Offline side (Python package)](design/offline.md)

Reader, sync, geometry, health check, viewer and export. See also the [Python API](api/python.md).

### 4.5 Performance (a hard requirement)

- See [performance and threads](design/performance.md) for the budget, SDK copies, polling, pose lookups, queues, storage and device measurements.
- See [encoding](design/encoding.md) for hardware sessions, frame matching, decoding, the frame-accuracy test, tiling and audio.

### [4.6 Configuration and dependencies](design/dependencies.md)

Registry, presets, capture requirements, output dependencies and resolver behaviour. See [configuration](configuration.md) for the generated option tables.

## [5. Validity: what the library guarantees, and what studies add](design/validity.md)

Gaze validation, sync budget, projection, rolling shutter, eye pose timing and privacy.

## [6. Milestones](design/milestones.md)

Deliverables, acceptance criteria and outstanding device checks.

## 7. Repository

Settled 2026-11-29: an independent GitHub project, **`ml2rec`** (GitHub `Synteraction-Lab/ml2rec`, public as of v0.1.0). It is independent of any one study; studies depend on its Unity and Python packages.

```
ml2rec/
  AGENTS.md, CLAUDE.md      agent and contributor rules (Firefox-style), including the hard requirements
  README.md
  docs/design.md            design index
  docs/design/              design sections and decision log
  registry/                 every stream and output, the presets, and the cases the resolvers share
  unity/                    Unity package (Packages/), its recorder sample and the device test app; apps add the package by path
  native/                   libml2rec.so: VRS writer, encoders, queues, native capture, the C shim
  python/                   the ml2rec package: reader, sync, geometry, check, viewer
```

A schema change and its reader change land in one commit.

## 8. Decisions (in dependency order)

Decisions 1–15 were settled on 2026-11-29. Add new decisions in number order and update this index. Open decisions show the current recommendation in brackets.

- [Decisions 1–6](design/decisions/foundations.md) cover scope (1), delivery (2), stream coverage (3), storage format (4), native boundary (5), image encoding (6).
- [Decisions 7–14](design/decisions/apps.md) cover live data and camera ownership (7), events (8), external sync (9), control (10), optional modules (11), privacy (12), repository (13), license (14).
- [Decisions 15–20](design/decisions/recording.md) cover missing streams (15), background recording and sleep (16), registry and resolver (17), camera pose (18), preset runs (19), implementation order (20).
- [Decisions 21–23](design/decisions/coordinates-and-time.md) cover OpenXR world space (21), IMU time (22), projection accuracy targets (23).
