# Decision directory

[Design index](../../design.md)

Read each decision from its numbered heading to the next decision or the end of the file. For example, to extract decision 7 from the repository root, run `awk '/^## / {show = ($2 == "7.")} show' docs/design/decisions/apps.md`.

- [Decisions 1–6](foundations.md) cover scope (1), delivery (2), stream coverage (3), storage format (4), native boundary (5), image encoding (6).
- [Decisions 7–14](apps.md) cover live data and camera ownership (7), events (8), external sync (9), control (10), optional modules (11), privacy (12), repository (13), license (14).
- [Decisions 15–20](recording.md) cover missing streams (15), background recording and sleep (16), registry and resolver (17), camera pose (18), preset runs (19), implementation order (20).
- [Decisions 21–23](coordinates-and-time.md) cover OpenXR world space (21), IMU time (22), projection accuracy targets (23).

When adding a decision, update this directory and [section 8 of the design index](../../design.md#8-decisions-in-dependency-order).
