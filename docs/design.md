# ml2rec design

The ml2rec design and decision log have been the source of truth since 2026-11-29. Use the [reading guide](#reading-guide) for changes and [section 8](#8-decisions-in-dependency-order) to look up decisions by number.

**Model: Project Aria.** Meta's Aria tools (the VRS format, recording profiles, projectaria_tools, the VRS health check, Rerun viewers) are the closest existing version of what ml2rec builds. We follow their concepts, with our own VRS layouts shaped to Magic Leap 2 (decision 4).

ml2rec refactors and expands earlier internal Magic Leap 2 capture code into a standalone project that is easier to maintain. The research behind these decisions is kept outside this repository. Facts marked [unverified] still need checking; what has been measured on the headset is in `docs/measurements/`.

## Reading guide

For design work, read this index in full, then the [principles](design/principles.md). Choose **every applicable row** by what could change for the app, recorder or reader. Read the relevant parts of the listed pages together with the numbered decisions. Each decision link opens the group containing that number.

### Architecture and cross-module changes

Trace the change end to end, including when the affected code lives in one package. Read [decisions 1–5](design/decisions/foundations.md) and [decision 17](design/decisions/recording.md) alongside these sections.

1. [Configuration and dependencies](design/dependencies.md) — Which streams and outputs do the Unity and Python resolvers select? What reaches the native core?
2. [Device](design/device.md) — Which side of the [C#](api/csharp.md) and [C ABI](api/c.md) boundary owns the data, its clock and its lifetime?
3. [Session](design/session.md) — What does the writer persist? Check the affected [layouts and conventions](format.md).
4. [Offline](design/offline.md) — How do the [Python tools](api/python.md) interpret the result, including missing streams, gaps and recovery?

Read the tests on both sides of each affected interface. For example, a video timestamp change can affect frame matching, pose lookup and offline projection. Follow the clock, video, pose and projection rows together.

### Reading by task

| Affected behaviour | Read together | Decisions |
|---|---|---|
| New stream or derived output | [streams], [dependencies], [device], [session], [offline], [format] | [3–5][foundations], [12][apps], [15, 17][recording] |
| Registry, presets, conflicts or either resolver | [dependencies], [configuration], [device], [offline] | [7, 12][apps], [15, 17, 19][recording] |
| Unity and native ownership, callbacks or ABI | [device], [performance], [C#], [C ABI] | [5][foundations], [7][apps], [16, 17][recording] |
| Source clocks, timestamp meaning or sync | [streams], [session], [offline], [validity], [format] | [9][apps], [18][recording], [22][coordinates-and-time] |
| Eye tracking, polling or gaze sample time | [streams], [performance], [validity], [offline] | [5][foundations], [16][recording], [21][coordinates-and-time] |
| IMU samples and batches | [streams], [performance], [session], [format] | [16][recording], [22][coordinates-and-time] |
| World space, head pose, recentring or camera pose | [device], [session], [performance], [validity] | [8][apps], [18][recording], [21][coordinates-and-time] |
| Gaze projection, geometry or accuracy | [offline], [validity], [session], [dependencies], [format] | [11][apps], [18][recording], [21, 23][coordinates-and-time] |
| Video capture, encoding, frame matching or decoding | [device], [performance], [encoding], [session], [offline] | [5, 6][foundations], [7][apps], [18][recording] |
| Audio capture, encoding or sync | [streams], [performance], [encoding], [session], [offline] | [5, 6][foundations], [12][apps] |
| Live frames, camera ownership or eviction | [device], [dependencies], [performance], [encoding], [C#] | [5, 6][foundations], [7][apps], [16, 18][recording], [21][coordinates-and-time] |
| Start, pause, sleep, resume, stop or recovery | [device], [performance], [encoding], [session], [offline] | [7][apps], [16][recording] |
| Threads, queues, drops or backpressure | [device], [performance], [offline], [checklist] | [5][foundations], [16, 20][recording] |
| Disk I/O, rollover or durability | [performance], [session], [offline], [format], [checklist] | [4][foundations], [16, 19][recording] |
| VRS layouts, tags, writer or reader | [session], [format], [device], [offline] | [4, 5][foundations], [17][recording], [21][coordinates-and-time] |
| App events, spans, control or monitoring | [device], [session], [C#], [integration] | [8, 10][apps], [21][coordinates-and-time] |
| Consent, permissions, sensitive streams or discard | [streams], [dependencies], [device], [validity], [integration] | [12][apps], [15, 17][recording] |
| Health checks, exports or viewer | [offline], [dependencies], [session], [Python] | [10, 11, 12][apps], [17][recording] |
| Release criteria, performance claims or validation | [milestones], [performance], [validity], [checklist], [device tests] | [11][apps], [19][recording], [23][coordinates-and-time] |
| Packaging, licensing or repository structure | [Repository], [milestones] | [1, 2][foundations], [13, 14][apps] |

[Repository]: #7-repository
[device tests]: ../tools/device/README.md
[C ABI]: api/c.md
[C#]: api/csharp.md
[Python]: api/python.md
[configuration]: configuration.md
[apps]: design/decisions/apps.md
[coordinates-and-time]: design/decisions/coordinates-and-time.md
[foundations]: design/decisions/foundations.md
[recording]: design/decisions/recording.md
[dependencies]: design/dependencies.md
[device]: design/device.md
[encoding]: design/encoding.md
[milestones]: design/milestones.md
[offline]: design/offline.md
[performance]: design/performance.md
[session]: design/session.md
[streams]: design/streams.md
[validity]: design/validity.md
[format]: format.md
[integration]: integration.md
[checklist]: perf-checklist.md

If a task falls between rows, follow the architecture path and search the [design pages](design/) and [decision log](#8-decisions-in-dependency-order) for the affected stream, field or API. Follow relevant references across pages. For performance-critical changes, also use the [performance checklist](perf-checklist.md). Check [device measurements](measurements/) for the conditions and limits of reported results.

When adding a design section or decision, update the affected rows and related page links so readers can find it from either side of the interface.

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
