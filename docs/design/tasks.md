# Reading by task

Start at the [design index](../design.md). Search this table by behaviour or field. Read the named paragraph, list item or table row with its qualifiers. Numbers refer to [decisions](#decision-directory). Links are for lookup. For example, use `rg -i 'pose|projection' docs/design/tasks.md` to find the relevant rows. To locate sections within a file, run `rg -n '^#{1,3} ' docs/design/encoding.md`.

| Affected behaviour | Required passages and decisions | Follow if affected |
|---|---|---|
| New stream or derived output | [Stream contract](principles.md) items 4–5, [Three kinds of dependency](dependencies.md), 3, 17 | Sensor → [catalogue](streams.md) and permissions. Persisted data → VRS row. Offline output → 15 and [output needs](dependencies.md). |
| Registry, configuration, presets, conflicts, resolver | [The resolver](dependencies.md), 15, 17 and shared resolver cases | Check [options](../configuration.md) for affected names. Camera ownership → 7. Privacy → 12. Encoder budget → [session budget](encoding.md). Preset tests → 19. |
| Unity, native ownership, callbacks, ABI | [Device](device.md) component and 5 | ABI change → both [C](../api/c.md) and [C#](../api/csharp.md) declarations and size tests. Callback lifetime → threads and lifecycle rows. |
| Clocks, timestamp meaning, sync | [Clocks](streams.md) for the source, [principles](principles.md) items 2–3 | External sync → 9. Persisted time → [conventions](../format.md#conventions). Interpolation → [Sync](offline.md). Camera time → video and pose rows. |
| Eye tracking, gaze polling | [Sampler thread](performance.md), [Eye pose timing](validity.md), 5 | Head frame → 21. Calibration → [gaze validation](validity.md). World or image output → projection row. |
| IMU, batches, sample times | 22 and [IMU layouts](../format.md#imuaccelerometer-version-1) | Capture → [Clocks](streams.md) and [Sensor thread](performance.md). Session spans → [Reader](offline.md) and [session folder](../format.md#the-session-folder). |
| World space, head pose, recentring, camera pose | [Frames](session.md), 21 | Camera link → 18 and [Pose threads](performance.md). App positions → 8. Persisted transforms → [WorldSpace](../format.md#worldspace-version-1). |
| Gaze projection, geometry, accuracy | [Geometry](offline.md), [Projection and sync budget](validity.md), 18, 21, 23 | Inputs → [output needs](dependencies.md). Eye sample → eye tracking row. Validation tasks → 11. |
| Video capture, encoding, frame matching, decoding | [Match by presentation time](encoding.md), 6 | Capture → input mode in native rules, [Pose threads](performance.md) and 7. Metadata → [ImageData](../format.md#imagedata-version-2). Decoding → [Readers and frame-accuracy test](encoding.md). |
| Audio capture, encoding, sync | [Audio](encoding.md), 5, 6, 12 | Clock → timing rules. Storage → [stream map](session.md). |
| Live frames, camera ownership, eviction | 7 and [Live access](device.md) | Leases → [C# live data](../api/csharp.md#live-data). Capture → video row. Recovery → 16. Poses → 18, 21. |
| Lifecycle, start, pause, sleep, resume, shutdown, stop, recovery | [Survive the device](principles.md) item 10 and 16 | Camera → 7, native lifetime rules and [Stop and recover](encoding.md). File boundary → [session folder](../format.md#the-session-folder) and [expected gaps](offline.md). |
| Threads, queues, waits, drops, backpressure | [Background recording](performance.md) for the affected thread, 5, 16 | Native ownership → native lifetime rules. Timing → clock row. Historical order → 20. Counters → stats row. |
| Disk I/O, writer stall, rollover, durability | [Storage I/O](performance.md), [Survive the device](principles.md), 19 | File boundaries → [session folder](../format.md#the-session-folder) and [Reader](offline.md). Sleep → 16. |
| VRS layouts, tags, writer, reader | [Layout policy](session.md), 4 and affected [format](../format.md) fields | Check writer and [reader](offline.md) together. Public structs → ABI row. Coordinates → 21. Config tags → 17. |
| Stats, counters, health checks | [Fail loudly](principles.md) item 9, affected [Stats](../format.md#stats-version-4) fields and [Health check](offline.md) | Live stats → ABI row and [status types](../api/csharp.md#status-types). Recorded counter → VRS row. Video drop → video row. |
| App events, spans, control, monitoring | [Events API or recorder](device.md), 8, 10 | Location → 21. App usage → [integration](../integration.md). Storage → [Event](../format.md#event-version-1). |
| Consent, permissions, sensitive streams, discard | [Privacy](validity.md), 12, 15 | Sensor → [permissions](streams.md). App → [C# consent](../api/csharp.md#permissions-and-consent). Resolver → 17. |
| Python export, viewer, analysis | [Viewer or Reader](offline.md), matching [Python API](../api/python.md) entry | Sharing → 12. Dependencies → 17. Projection → geometry row. MP4 → frame matching row. |
| Release criteria, validation, performance claims | Applicable [milestone](milestones.md), 19 and [device test](../../tools/device/README.md) | Check [measurements](../measurements/) for run conditions. Projection validation → 11, 23. Major release → full [performance audit](../perf-checklist.md). |
| Packaging, licensing, repository structure | [Repository](../design.md#7-repository), 1, 2, 13, 14 | Scope or delivery changes → [milestones](milestones.md). |

## Decision directory

Read each decision from its numbered heading to the next decision or the end of the file. For example, to extract decision 7 from the repository root, run `awk '/^## / {show = ($2 == "7.")} show' docs/design/decisions/apps.md`.

- [Decisions 1–6](decisions/foundations.md) cover scope (1), delivery (2), stream coverage (3), storage format (4), native boundary (5), image encoding (6).
- [Decisions 7–14](decisions/apps.md) cover live data and camera ownership (7), events (8), external sync (9), control (10), optional modules (11), privacy (12), repository (13), license (14).
- [Decisions 15–20](decisions/recording.md) cover missing streams (15), background recording and sleep (16), registry and resolver (17), camera pose (18), preset runs (19), implementation order (20).
- [Decisions 21–23](decisions/coordinates-and-time.md) cover OpenXR world space (21), IMU time (22), projection accuracy targets (23).

When adding a section or decision, update the affected rows and related links.
