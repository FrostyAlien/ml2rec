# ml2rec

**Time-synced multimodal sensor recording and analysis tools for Magic Leap 2 — eye tracking, egocentric and MR video, spatial, IMU, audio, and interaction streams for HCI research.**

![Status](https://img.shields.io/badge/status-v0.2-blue) ![Platform](https://img.shields.io/badge/platform-Magic%20Leap%202-blue) ![Unity](https://img.shields.io/badge/Unity-6000.0-black) [![License](https://img.shields.io/badge/license-Apache--2.0-green)](LICENSE)

A research data recorder for Magic Leap 2. It captures ML2 sensor streams through the SDK, stamps every sample on one clock, and writes them to [VRS](https://github.com/facebookresearch/vrs) files.

ml2rec is inspired by Meta's [Project Aria](https://www.projectaria.com/). I wasn't lucky enough to get one of their research kits, so I decided to recreate the tooling on Magic Leap 2: recording profiles, VRS recordings, a time-query data provider, a health check and Rerun viewers.

ml2rec refactors and expands my earlier internal ML2 capture code, part of my project at [Synteraction Lab](https://synteraction.org/), into a standalone project that is easier to maintain. Maintained by Zirui Xiao (<ziruixiao2-c@my.cityu.edu.hk>) — feel free to reach out or open an issue if you have any questions.

**Status: v0.2, in development.** Tested on Magic Leap 2 through 10-minute worn and 30-minute 4 GiB rollover runs ([results](docs/measurements/device-2026-12-05.md)) plus targeted `v0.1.5` live CV downscaling and `main_camera_owner: "app"` desk runs ([results](docs/measurements/v0.1.5-live-cv-downscaling.md)).

## Features

Made for HCI research: eye-tracking studies, mixed reality interaction, usability tests and egocentric datasets. 🚧 marks what is still in development.

- **Time-synced at the sample level.** Every stream shares one nanosecond clock. Gaze is stamped when the eye tracker sampled it and video at the centre of each frame's exposure, and every frame stays paired with its own metadata. OpenXR's time is the monotonic clock exactly, and camera times convert to it within 2 µs for 99 % of frames (155 µs at worst). Gaze-to-video sync has a target of 5 ms or better (🚧 validation).
- **High performance.** A native C++ core does the work, and pixels never enter C#. Recording two videos with gaze and head pose takes a median of 0.01 ms per frame on Unity's main thread, and the whole test app uses 0.35–0.38 cores (0.074 cores in ml2rec's own threads across 30 minutes).
- **Hardware-encoded video.** H.265 on the AMD encoder, up to 40 Mb/s per stream; it hits its target bitrate exactly from 4.7 to 40 Mb/s.
- **The real world and the mixed reality view, together.** Record the clean camera image and what the wearer actually saw, with virtual content, at the same time.
- **Run live CV while recording.** Read live NV12 camera frames with matching timestamps, scaled intrinsics and camera poses directly from the recorder for OpenCV or ML inference — at full resolution or downscaled on ISP or single-pass AVX2 CPU while VRS records full resolution — even alongside `rgb_mr` or when your app owns the main camera, without camera conflicts or dropped video frames.
- **Gaze projection.** 3D gaze rays are recorded in the head and world frames, and every video frame carries its intrinsics, distortion and camera pose. Each frame also records the head's pose that links the camera to the gaze, and the Python tools project gaze onto the video (🚧 not yet verified on the headset).
- **Customizable.** Start from a preset, choose streams, resolution, frame rate, bitrate and mixed reality mode, in code, JSON or the Inspector. Add your own tags, mark events and spans on the same clock, and record typed streams of your own (`RecordingConfig.RegisterStream<T>`), each its own VRS stream.
- **A toolchain, not just a recorder.** Read recordings as NumPy arrays, query by time, decode exact frames, check data quality with `ml2rec check`, replay in [Rerun](https://rerun.io) with `ml2rec view`, and export each video as an MP4 with its frame times, without encoding it again, with `ml2rec export-mp4`.

## Sensors

| | Streams |
|---|---|
| ✅ **Supported** | Eye gaze (combined and per eye), fixation point, pupil diameter, eye openness · gaze behavior (fixation, saccade, pursuit, blink) · head pose and velocity · RGB camera · mixed reality view · headset IMU (accelerometer and gyroscope) · eye calibration and headset fit · device status · app state |
| 📋 **Planned** | Hands · controller · facial expression · scene mesh · markers · depth · world cameras · eye cameras · microphones · spatial anchors |

## Quick start

ml2rec is installed from a clone of this repository. Build the native library once with `unity/build_native.sh` (macOS or Linux; Magic Leap's C SDK is optional), then add `unity/Packages/io.github.frostyalien.ml2rec` to your project by path, with Magic Leap's scoped registry for its Unity SDK. Enable the *Magic Leap 2 Support* and *ml2rec recorder* OpenXR features. The [integration guide](docs/integration.md) has every step.

```bash
git clone https://github.com/FrostyAlien/ml2rec.git
```

```csharp
using System.Collections;
using System.Collections.Generic;
using Ml2Rec;
using UnityEngine;

IEnumerator Record() // a coroutine of your MonoBehaviour
{
    ResolvedConfig config = RecordingConfig.FromPreset("cv_mr").Resolve(); // gaze, head pose, IMU, both videos
    HashSet<string> granted = null;
    Permissions.Request(config.Permissions, g => granted = g); // may answer on Android's thread
    while (granted == null) yield return null;
    var recorder = new Recorder();
    recorder.SetConsent(Consent.NotRequired, "my_protocol");
    recorder.Configure(config);
    var start = recorder.StartSessionAsync(Application.persistentDataPath, "p01"); // a new folder
    yield return new WaitUntil(() => start.IsCompleted); // the file opens off the main thread
    start.GetAwaiter().GetResult(); // throws if it did not start
    gameObject.AddComponent<RecorderDriver>().Recorder = recorder;
    // ...
    var stop = recorder.StopAsync();
    yield return new WaitUntil(() => stop.IsCompleted);
    recorder.Dispose();
}
```

Copy the session folder off the headset, then open the recording in Python (3.10–3.12, macOS arm64 or Linux x86-64):

```bash
adb pull /sdcard/Android/data/<your.package.name>/files/<session> .
pip install -e "ml2rec/python[view]"
ml2rec check <session>/recording.vrs
ml2rec view <session>/recording.vrs
ml2rec export-mp4 <session>/recording.vrs videos/
```

```python
from ml2rec.reader import Recording

rec = Recording("recording.vrs")
gaze = rec.table("eye_gaze")
image, i = rec.video("rgb_cv").frame_at(gaze["tracker_timestamp_ns"][600])
```

## Roadmap

**v0.1**
- [ ] Gaze projected onto video (built; not yet verified on the headset)
- [x] Default preset (`cv_mr`) measured on the headset (30 min across 4 GiB rollover + 10 min worn; full preset runs of `cv_only` and `gaze_only` later)
- [ ] Going on in the next file after a sleep (`resume_after_sleep`; built, off by default, not yet verified on the headset)
- [x] Stream resampling and sync in Python
- [x] Presets
- [x] Inspector configuration
- [x] Event API and live data access for your app
- [x] Full Rerun viewer and MP4 export

**v0.2** (in development)
- [x] Typed app streams (`RegisterStream<T>`, `AppStream<T>.Write`)
- [x] Source states: each stream says when its source opens, is ready or fails, in the events stream
- [x] A stream whose permission is missing is left out of the recording (`Unavailable`), not a failed start
- [ ] Stream survey and tier B streams ([milestones](docs/design/milestones.md))

**Later**
- [ ] The planned sensors above
- [ ] External clock support to synchronize with other sensors and devices (e.g., Wi-Fi time sync or LSL)
- [ ] Remote console
- [ ] Gaze accuracy validation tasks
- [ ] Face blurring for data sharing

## Documentation

- [Integration guide](docs/integration.md): from a Unity app to a recording you read in Python
- [Configuration](docs/configuration.md): every stream, option and preset
- API: [C#](docs/api/csharp.md), [Python and the command line](docs/api/python.md), [C](docs/api/c.md)
- [Recording format](docs/format.md): every stream and field
- [Design](docs/design.md): architecture and decisions
- [Device measurements](docs/measurements/): what was measured on the headset, and what was not
- [Device tests](tools/device/README.md): building, installing and testing on the headset

Tested on Magic Leap 2 OS 1.12.0, Unity 6000.0.37f1, Magic Leap Unity SDK 2.6.0 and OpenXR plugin 1.14.3.

## License

[Apache License 2.0](LICENSE). The native core builds on [VRS](https://github.com/facebookresearch/vrs) (Apache-2.0). The recorder sample ships the [Barlow](https://github.com/jpt/barlow) fonts under the SIL Open Font License 1.1 (`Samples~/Recorder/Fonts/OFL.txt`). The Magic Leap SDK is not included; install it from Magic Leap.
