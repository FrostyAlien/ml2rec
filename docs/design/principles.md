# 4.1 Principles

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Stream requirements](dependencies.md) · [Device lifecycle](device.md) · [Health checks](offline.md) · [Pause and sleep (16)](decisions/recording.md)

## 1. Record raw, compute later

The headset only captures and timestamps. Sync, projection, event detection and quality reports run offline in Python.

## 2. One clock

Every sample carries `t_ns` (CLOCK_MONOTONIC), converted at capture, plus its raw source time and the name of the source clock. `t_ns` is also the order in which records are read back. Other clocks are linked through **time-pair streams** (Aria): rows of (`monotonic_timestamp_ns`, `domain_timestamp_ns`), one stream per domain. A peer and a round-trip time come with external sync, which is not built.
- Today that stream only holds the 1 Hz anchors between MONOTONIC, BOOTTIME, XrTime, Unity realtime and UTC.
- A later LSL link, UDP ping or host PC writes the same rows, so the reader converts any domain by interpolating between the two bracketing pairs.
- UTC is an anchor only, never used for durations.

## 3. Timestamps say what they mean (Aria)

- Streams say what their timestamp marks in a `timestamp_meaning` tag, and each video frame says it in `capture_time_source` (centre of exposure, or the sensor timestamp). A time offset per stream, filled in by validation, is not built.
- Image frames carry capture, arrival and write times.

## 4. Every stream follows one contract

A stream module declares:
- a fixed stream name;
- a schema with its own ID and version, and with each field's name, type and unit;
- the permissions and OpenXR features it needs;
- known conflicts;
- nominal rate and estimated bytes per second;
- its configuration options.

It implements start, stop, sampling and health counters. Adding a sensor means adding one class and its registry entry (section 4.6), with no change to the core or to the C interface. Schemas only grow: readers match fields by name, tolerate added fields, and fail loudly on a type change (Aria's DataLayout rule).

## 5. Every stream is optional; presets are tested starting points (Aria's recording profiles)

A recording records only the streams its config enables (section 4.6).
- The library ships named JSON presets (`registry/presets.json`); each records which streams run, with which options, and what was measured of it. Only the default, `cv_mr`, is measured as a preset (`docs/measurements/device-2026-12-05.md`).
- Any other combination is allowed. It goes through the dependency resolver, the budget check and the conflict check, and is marked as untested until a device run measures it.
- The file stores the preset name and the fully resolved config (`config_json`). Not built: a health check that compares the recorded streams with the preset.
- A change mid-session (for example, exposure) is to be journalled as a new config event with its `t_ns`. Nothing changes mid-session yet.

## 6. The library owns the cameras; it reads the other sensors beside the app

Apps read live samples from it instead of opening the eye tracker or the camera themselves. A camera has one client at a time, so cameras stay exclusive, and conflicts are checked in one place. Tier B sensors (hands, controller, facial expression, markers, scene mesh, magnetometers) are not owned: the native core makes its own read-only clients next to the app's, so the app keeps using them as it would without ml2rec. There is no live access to tier B samples through the library. Whether the runtime allows a second client is checked per stream in the v0.2 survey.

## 7. Apps log through the same pipe

Marks and spans go through the same clock and writers, and so do the app's own typed streams (`RegisterStream<T>`, decision 8).

## 8. Valid flags per field, and where each value came from (Aria)

- Every eye field gets its own valid flag, and ML2's raw confidence is kept as is.
- Which fields are measured, derived, constant or not produced is in the measured table for SDK 2.6.0 (`docs/measurements/device-feasibility.md`), not in the file; a `units_unverified` stream tag lists the fields whose units the SDK does not document.
- Thresholds are applied offline, never at capture.

## 9. Fail loudly

- Each stream reports its state: waiting while its source opens and for its first sample, late (no sample 10 s after its source began to open for a camera, 5 s for a caller's video, the larger of 2 s and 3 periods for the rest, with a `first_sample_late` event; event streams, app streams, `device_status` and those the recorder writes itself are exempt), running (only while its source is ready), lost (no sample for the larger of 2 s and 3 periods; never for event streams or `device_status`), unavailable (skipped at the start for a missing permission) or failed, with a reason. Each change of a source is in the file as a `source_state` event (`docs/format.md`). Start refuses missing consent, under 256 MiB of free storage, or a configuration over the encoder budget. A stream whose permission the app does not hold is skipped: it stays in the file, empty, `unavailable` with the reason from the start, and the recording goes on; ml2rec adds nothing to the app's manifest. `ml2rec check` warns on a skipped stream and fails one that should have recorded and did not.
- Live counters (rate, gaps, drops, the writer's backlog) are exposed to the app and written to the `stats` stream; duplicates are counted offline by `ml2rec check`. The sample app shows them as a green, orange or red light per stream (Aria Studio does the same).
- A stream that goes silent raises a warning; it is never quietly empty.
- The offline health check is part of the core (section 4.4).

## 10. Survive the device

- VRS's background writer flushes records older than a cutoff about 2 s behind now, so late camera frames still land in order. Writes use a 128 KiB stdio buffer flushed at least once a second so a process kill (`SIGKILL`) loses at most about 3 s (the 2 s cutoff plus up to 1 s buffered), while `fsync` runs every 10 s (followed by `POSIX_FADV_DONTNEED` to keep page cache bounded) and on part rollover and stop, leaving at most about a 12 s sudden power-loss window.
- File tags are written at start, and a JSON sidecar is finalised at stop.
- A pause or a loss of focus is a gap in the same file, not the end of the session: the time pairs are written at both ends, every video starts again with a keyframe, and a camera lost meanwhile is reopened. Taking the headset off while it stays awake is no gap: every stream goes on, and the calibration stream records the fit. A sleep of the headset ends the file, at once and without waiting for the cameras, and the file and `session.json` say so; with the session option `resume_after_sleep` the recording goes on in the next file of the folder (decision 16).
- A stop waits at most 2 s for the cameras to close: after a sleep the mixed reality camera took 7.9 s. They close one after the other, CV first: closed side by side, the mixed reality camera took 2 s or more, against 0.25 s after CV. One still closing is noted in the events stream, and the next camera to open waits for it. File close waits at most 10 s on a stalled disk (`ML2REC_ERR_CLOSING`, `session.json` set to `closing` if writable), while the close finishes in the background.
- After a crash, VRS rebuilds the missing index by scanning and reports a truncated last record. VRS's auto-chunking splits a file every 4096 MiB (`recording.vrs_1`, `recording.vrs_2`, ...).
- `DiscardAsync()` deletes the recording, in progress or stopped. It is the counterpart of Aria's privacy switch.
