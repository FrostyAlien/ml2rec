# 5. Validity: what the library guarantees, and what studies add

[Design index](../design.md) · [Architecture](../design.md#architecture-and-cross-module-changes) · [Reading by task](../design.md#reading-by-task) · [All decisions](../design.md#8-decisions-in-dependency-order)

[Source clocks](streams.md) · [Eye polling and pose lookups](performance.md) · [Offline sync](offline.md) · [Camera pose (18)](decisions/recording.md) · [World space and accuracy (21, 23)](decisions/coordinates-and-time.md)

**Recorded automatically for every session:**
- the device id (Unity's `deviceUniqueIdentifier`), and the OS, Unity, app and library versions;
- per sample: raw source time, `t_ns`, and every field the API returns; arrival times for video and the IMU;
- per frame: exposure-centre time where available, camera pose at that time, full intrinsics and distortion, exposure and gain, SDK frame number, and a clean image with no overlay;
- the calibration and fit timeline;
- dimmer value, battery and temperature;
- health counters and clock anchors.

**Left to each study (the optional validation module helps):**
- the validation protocol and exclusion thresholds;
- trial structure;
- room lux and eyewear;
- consent and ethics.

**Gaze validation module** (not built). These are starting defaults; each study fixes its own thresholds before its first session.
- **Tasks:**
  - V1: 13-point head-locked grid over ±15° × ±10° at 1.5–2 m; 2 s per point, analysing 0.5–1.5 s.
  - V2: 9 points on a physical ArUco board at each depth used.
  - V3: five head oscillations while fixating one point. This measures accuracy under head motion and the residual sync lag.
- **Accuracy:** central median ≤1.0° is good, 1–2° is flagged, >2° means recalibrate.
- **Precision:** RMS sample-to-sample >1.0° with the head still is flagged.

**Sync budget.** Head turns reach ~90°/s, so pairing gaze to the nearest frame costs up to 1.5–3° in image space. The offline sync interpolates; the target is ≤5 ms residual, with a hard limit of 8 ms.

**Projection.** Assign gaze to regions in 3D, as the angle between the gaze ray and the region. This avoids camera parallax. Projection into an image uses a real depth: a mesh or depth hit first, then the vergence point within ~1 m, otherwise the sample is flagged. A fixed depth of 1.5 m errs by 3.8° at 0.5 m and 0.95° at 1 m.

**Rolling shutter** [unverified]. A frame's time is its centre of exposure. If the RGB sensor reads its rows one after another, rows away from the centre belong to a slightly different moment, and the error grows with head speed. No stream records it: the SDK calls the frame's other vendor times "not useful for applications". The moving-head projection test shows how much remains.

**Eye pose timing** (settled 2026-11-29, measured on the headset). Every gaze pose belongs to the tracker's sample time (`tracker_timestamp_ns`), whatever time it was asked for.
- The core asks for the poses at the moment of the poll, about 20 ms after the sample, and gets the newest sample in the head frame (VIEW space).
- Asking at the sample's own time returns the sample before it (one step, 16.7 ms, older), so the core does not do that.
- The runtime's gaze in the app space equals the head pose at the sample time times the head-frame gaze (median 0.04-0.11 deg; 0.48 deg with the head pose at the time of the poll). To place gaze in the world offline, interpolate the head pose to the sample time.
- A constant offset of a few milliseconds is not excluded.

**Privacy.** Eye data are biometric, and video and audio capture bystanders. ML2 policy requires notice, affirmative consent and a visible indicator whenever eye data leave the device.
