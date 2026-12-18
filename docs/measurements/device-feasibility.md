# Device feasibility measurements

Measured on 2026-11-29 on one Magic Leap 2 (OS 1.12.0, build B3E.241219.01), with Unity 6000.0.37f1,
Magic Leap Unity SDK 2.6.0 and OpenXR plugin 1.14.3. Eye data come from one wearer. The commands are
in `tools/device/README.md`, except for the encoder probe and the write-throughput test, which stay on the
spike branch (the frame-accuracy test has since moved to `tools/device/frame_accuracy_check.py`); recordings
stay out of git.

Later runs: [desk-2026-12-03.md](desk-2026-12-03.md) and [device-2026-12-05.md](device-2026-12-05.md).

## Result

VRS writing on the headset, the AMD hardware H.265 encoder and a capture path without pixels in
managed memory all work. A 10-minute worn recording of gaze, head pose, RGB CV and RGB MR passes
`ml2rec check`.

| Condition | Result |
|---|---|
| 10 minutes of gaze, CV and MR | pass |
| Opens in pyvrs | pass: all 182,898 records |
| Survives a kill | pass: the file ends 2.3-2.8 s before it |
| Frame accuracy | pass, for CV; MR frames cannot be checked this way (see Limits) |

## The 10-minute recording

CV and MR through Camera2 at 1440x1080, 30 fps and 10 Mb/s each, with the gaze, head and time streams.

| Measure | Result |
|---|---|
| File | 1,530 MB, about 9.2 GB per hour; 2.5 MB/s written |
| RGB CV | 17,978 frames, 30.00 fps, no gaps, all decode, 1 frame lost at stop |
| RGB MR | 17,994 frames, 30.00 fps, no gaps, all decode, 1 frame lost at stop |
| Per-frame data | centre-of-exposure time, intrinsics and camera pose on every frame |
| Eye tracker | 60.00 unique samples/s, longest interval 16.8 ms |
| Head pose | 59.89 Hz, none missing |
| App frame rate | 59.9 fps; longest frame 21 ms |
| Recorder code on the main thread | 0.02 ms median, 0.11 ms p99, 1.58 ms worst (budget 0.5 ms) |
| CPU | app 0.30 cores; whole headset 24 % |
| CPU per thread 0-7 (mean) | 33, 17, 21, 18, 31, 25, 26, 21 % |
| Temperature | SoC 65 °C in the first minutes, then down to 62 °C; battery 32 °C |
| Writer queue | 1.4 MB at most |
| Memory | app 430 MB, 2 MB more in the last 8 minutes |
| Start, stop | 66 ms, 1.10 s (longest Unity frame while stopping 17 ms) |

Over 0.5 ms on the main thread happens in single frames; what causes it was not traced. Nearly all
of a Unity frame's main-thread time is waiting for the display, so that number is not a load.

## VRS on the headset

- 2 minutes of 60 Hz records and a synthetic 30 Hz, 120 kB stream: 3.6 MB/s, no drops, 59.9 fps.
- The recorder allocates 0 B of managed memory per call; about 1 KB per frame comes from Unity and
  its packages.
- The library is 3.1 MB, with the C++ runtime linked in and only `ml2rec_*` exported.

## AMD encoder

| Property | H.265 | H.264 |
|---|---|---|
| Codec | `OMX.mesa.video_encoder.hevc`, hardware | `OMX.mesa.video_encoder.avc`, hardware |
| Presentation times | exact, strictly increasing | exact, strictly increasing |
| First output | after 2 frames (36 ms) | after 3 frames (70 ms) |
| Parameter sets on keyframes | yes | yes |
| CPU, 1440x1080 at 30 fps | 0.23 cores, buffer input | 0.24 cores, buffer input |

- **Sessions:** 12 encoders started at once at 1920x1080 (and 1440x1080 for H.265), and 4 at 3840x2160.
  These are the most tried; no limit was found. They were started, not run at full rate, and not
  while the system was capturing.
- **Rate:** the codec list offers VBR and CBR, not CQ. Camera video at targets from 4.67 to 40 Mb/s per
  stream hits the target exactly; at 80 Mb/s rate control breaks (27-29 Mb/s).
- **Headers:** H.265 pads 1440 columns to 1472 without a crop window and marks full-range video as
  limited. The core rewrites the header, so players show the right picture.
- **Keyframes:** `request-sync` gives one on the next frame. After a lost frame the core drops until
  that keyframe, so one lost frame costs 67 ms and the rest stays decodable.

## Camera

- **Camera2 is the only path.** It records CV (id 1) and MR (id 3) into the encoder's input Surface, with
  no CPU copy.
- **Capture times.** Centre of exposure comes with every result; the sensor timestamp is 33.7 ms later
  (median, from about 28 to 35 ms with the exposure) and its source is UNKNOWN. Frame-accuracy test, a
  30-second run: 906 of 906 presentation times match, 89 of 89 raw copies match their decoded frame, 906 of 906
  timecodes are read, worst residual 8.3 ms against one display refresh (16.7 ms).
- **Axes and distortion order** (2026-12-02, from recordings of 2026-12-01). Feature matches between CV
  frames, undistorted with the recorded intrinsics, against the recorded poses: with x right, y up, z
  backwards the epipolar error is 0.51 px median, 1.29 px at the 90th percentile (102 pairs, 5.5 cm apart;
  0.34 px in a second recording, 34 pairs). Every other choice of axes gives 66 px or more. With k1, k2, k3,
  p1, p2 instead of k1, k2, p1, p2, k3 it is 24 px; swapping p1 and p2 changes nothing (they are about 1e-4);
  without distortion it is 0.72 px. MR frames with the same model: 0.70 px median. The test cannot see scale
  or an error along the epipolar line, and the baselines are short.
- **Against the head pose.** In one worn 2-minute recording with fast turns, `T_mlworld_camera` is
  `T_world_head` times one fixed pose, up to one fixed turn about the vertical and one fixed shift between
  `mlworld` and `world`: 0.004 deg and 0.02 mm are left. Both come from the headset's tracking, so this says
  nothing about an error that they share.
- **Ids 0, 1 and 3 share one camera.** Opening 3 shuts 0 down. An `AImageReader` next to the encoder on
  id 1 leaves one of the two outputs black. A reader on id 0 beside id 1 works, with CV only.
- **`MLCamera`** was tried and dropped: no MR as YUV, no exposure time or gain, one copy per frame.

## Clocks

Offline, from the recordings. One headset, one day.

- **XrTime** equalled CLOCK_MONOTONIC exactly in every recording checked.
- **Camera MLTime** (Camera2 vendor tag) was 7.95-8.00 s ahead of CLOCK_MONOTONIC. It drifted by 5.7, 6.1
  and 12.9 ppm in three recordings (10 min, 30 s, 30 s), and in the 10-minute one it wandered 0.3 ms about a
  straight line. `MLTimeConvertMLTimeToSystemTime` repeats to 2 us for 99 % of frames; the worst of 17,977
  was 155 us.
- **Unity time.** The offset to CLOCK_MONOTONIC did not drift (under 0.01 ppm). The first frame of every
  recording (191) read 0.5-1.35 ms late; later frames 0.24 ms at worst. The cause is not proven.
- **Head pose** is a prediction, 34 ms ahead. Against the camera poses of two worn recordings it lags by
  about 0 ms below 1 Hz head motion, 5 ms near 3 Hz and 9 ms near 4 Hz, with a gain of 1.3 and 1.5 there.
  Simulated constant-velocity prediction over 34 to 42 ms behaves much the same; the headset's own method is
  unknown. Camera and head poses share the headset's tracking, so this says nothing about a wrong exposure
  time.

## Eye tracker

- **Rate.** The tracker keeps only its latest 60 Hz sample, with delivery jitter. Polled every 2 ms, every
  sample is recorded once, about 20 ms after its time.
- **Pose rule.** Every gaze pose belongs to the tracker's sample time. Asking for the gaze at that time
  returns the sample before it. The runtime's gaze in the world equals the head pose at the sample time
  times the gaze in the head frame (median difference 0.11 deg above 20 deg/s, 0.48 deg with the head
  pose at the poll).
- **Gaze in the world, rebuilt offline** (2026-12-01, head poses located at past times, interpolated to the
  sample time). Against the runtime's own, in a 10-minute worn recording (28,714 samples): 0.001 deg median,
  0.019 deg at the 99th percentile, 0.073 deg worst; origins 0.005 mm median, 0.11 mm at the 99th percentile.
  Above 20 deg/s (3,953 samples): 0.004 deg median, 0.073 deg worst. Six shorter worn recordings, some with
  head turns above 160 deg/s: 0.049 deg worst.
- **Accuracy, fixating one dot.** Median error 1.0 deg while holding still, turning and nodding, right
  after the headset's own Custom Fit calibration; about 3 deg before it. Central dot only; not a full
  accuracy test.
- **Unworn headset.** Every sample is reported valid, at low confidence. Use confidence, not validity.

Fields, from the 10-minute recording:

| Field | Source | Notes |
|---|---|---|
| times | measured | tracker, query and write times; pose time equals tracker time |
| left and right eye pose, confidence | measured | confidence is only 0 or 2 |
| combined gaze origin | derived | exactly the midpoint of the two eyes |
| combined gaze direction, confidence | measured or fused | whether the runtime fuses the eyes is unknown; confidence 0, 1 or 2 |
| fixation point | measured or fused | its confidence always equals the gaze's; distance 0.6-7.5 m (1st-99th percentile) |
| openness, eye in skull | measured | valid in 90 % of samples; the unit of eye in skull is unconfirmed (probably eye-camera pixels) |
| pupil diameter | measured | valid in 95 % (left) and 89 % (right) of samples; values look like metres; a few valid right-eye values are impossible (up to 0.25 m), so filter offline |
| `*_xr_result` | constant 0 | no failed call |

Openness, eye in skull and pupil are 83 ms older than the gaze (median; 100 ms at the 95th percentile).
Use their own timestamps.

## Limits

- **Not measured:** absolute offset between capture time and reality; intrinsics and camera poses against
  a real target; how `mlworld` and the OpenXR app space relate; gaze accuracy away from one dot; taking
  the headset off while recording; a full disk; more than 10 minutes; other headsets and OS versions.
- **MR frames** have no raw copy to compare with, and MR reuses the CV camera's pose call.
- **Runs without wearing the headset** give low-confidence gaze. `ml2rec check` fails those on purpose.
- **Compute pack sensors** were left off. The headset once ran out of memory and rebooted during a sensor
  probe; the cause is unknown, and the 10-minute run shows no growth in the sensor service.
- **Stopping** takes 0.7-1.2 s. One short run took 2.5 s because the MR camera closed slowly; the 1 Hz time
  pairs pause while it does.
