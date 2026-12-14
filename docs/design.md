# ml2rec design

The ml2rec design and decision log have been the source of truth since 2026-11-29. Use the [reading guide](#reading-guide) for changes and [section 8](#8-decisions-in-dependency-order) for decision groups.

**Model: Project Aria.** Meta's Aria tools (the VRS format, recording profiles, projectaria_tools, the VRS health check, Rerun viewers) are the closest existing version of what ml2rec builds. We follow their concepts, with our own VRS layouts shaped to Magic Leap 2 (decision 4).

ml2rec refactors and expands earlier internal Magic Leap 2 capture code into a standalone project that is easier to maintain. The research behind these decisions is kept outside this repository. Facts marked [unverified] still need checking; what has been measured on the headset is in `docs/measurements/`.

## Reading guide

### Architecture and cross-module changes

```text
Shared registry and presets → Unity and Python resolvers
Unity control → C ABI → native capture → writer → VRS → Python reader → offline outputs
```

Trace the affected data from its producer to its consumers, including live access and offline outputs. Check ownership, time and units, failure reporting and tests at each affected boundary. For overall architecture, read [principles](design/principles.md), decisions 1–5 and 17, then follow configuration (§4.6), device (§4.2), storage (§4.3) and offline use (§4.4).

### Finding relevant sections

Search by behaviour, field or symbol, including downstream effects. To locate sections within a file, run `rg -n '^#{1,3} ' docs/design/encoding.md`. Read the relevant passages and [decisions](design/decisions/README.md) with their qualifiers. Follow cross-links only where the dependency applies.

Use the design for intent. Check current behaviour against directory rules, implementation and tests. Flag discrepancies. Stop when the constraints, producer, consumers and verification are accounted for. Revisit the guide if scope changes or evidence conflicts.

## 1. Scope

### What it is

- A Unity package for ML2 that captures sensor streams through the SDK.
- Every sample is stamped on one clock and written to a documented session folder.
- A matching Python package reads, syncs and checks those sessions.

### Who uses it

Any research app on ML2 that needs its sensor data.

### Not its job

- stimuli;
- trials, blocks, protocols and conditions;
- responses and ratings;
- analysis.

Apps do these themselves and pass anything they want recorded through the library's event API, on the same clock.

### Why it must be embedded in the app

Eye tracking cannot run from an Android service, and capture stops when the app pauses. So the library has to run inside the foreground app. A separate recorder app cannot log while another app is running.

## [2. What ML2 exposes (the stream catalogue)](design/streams.md)

## 3. Origin

ml2rec is a refactor and expansion of earlier internal ML2 capture code, moved into its own project so it is easier to maintain. v0.1 carries over that code's features (eye gaze and RGB/MR capture, with time sync), rewritten to this design and to the rules in `AGENTS.md`.

## 4. Library design

### [4.1 Principles](design/principles.md)

### [4.2 Device side (Unity package)](design/device.md)

### [4.3 Session: one VRS file plus derived folders](design/session.md)

### [4.4 Offline side (Python package)](design/offline.md)

### 4.5 Performance (a hard requirement)

[Threads and storage](design/performance.md) · [Encoding and frame matching](design/encoding.md)

### [4.6 Configuration and dependencies](design/dependencies.md)

## [5. Validity: what the library guarantees, and what studies add](design/validity.md)

## [6. Milestones](design/milestones.md)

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

[Look up a decision by topic](design/decisions/README.md)

[1–6 Foundations](design/decisions/foundations.md) · [7–14 Apps](design/decisions/apps.md) · [15–20 Recording](design/decisions/recording.md) · [21–23 Coordinates and timing](design/decisions/coordinates-and-time.md)
