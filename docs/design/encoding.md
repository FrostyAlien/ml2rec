# 4.5 Encoding

[Design index](../design.md) · [Decision directory](decisions/README.md)

[Performance and threads](performance.md) · [VRS records](session.md) · [Reader](offline.md) · [Native boundary and codecs (5, 6)](decisions/foundations.md) · [Camera ownership (7)](decisions/apps.md)

## Video encoding

### Encoding, and whether to use VRS `image/video`

- **Video codecs save a lot of space.** H.264/H.265 code each frame against its neighbours, which typically makes them several times smaller than JPEG at similar quality [to measure on ML2 frames]. Only video brings all seven image streams within the disk budget. Raw world cameras alone are 93 MB/s.
- **But only a hardware encoder makes them cheap, and ML2 has one.** The ML2 media-codecs guide (https://developer-docs.magicleap.cloud/docs/guides/features/media-codecs/, version 11 Nov 2025) lists:
  - **AMD hardware encoders:** H.265 and H.264, each for 1×4K60, 2×4K30 or 8×1080p30 streams.
  - **A shared session limit:** "(4x) encode/decode sessions of 1080p@30fps + (1x) encode/decode session of 4K@30fps". Decoders count against it. On the headset 12 encoders started at once at 1080p and 4 at 4K, the most tried, so no limit was found. They were started, not run at full rate, so a preset must still be measured.
  - **Software codecs:** H.264 encoding up to 2048p, VP8 and VP9. There is **no software H.265 encoder**, so H.265 means the AMD hardware or nothing. Software encoding on the rendering CPU is never an option for us.
  - **Audio:** the platform has FLAC and AAC encoders but no Opus encoder. That doesn't matter: audio is encoded in software inside our native core (see "Audio" below).
  - The guide doesn't say how to use the encoders; it is standard Android `MediaCodec`, as described next.

### How the native core drives the AMD encoder (NDK `libmediandk`, all available at API 29)

1. **Create** an encoder with `AMediaCodec_createEncoderByType("video/hevc")` (or `"video/avc"`). Check `AMediaCodec_getName` (API 28+) to confirm it is the AMD hardware codec and not a software one. Record the name in the stream's configuration record (`encoder_name`).
2. **Configure** an `AMediaFormat`:
   - width, height, frame rate;
   - NV12 buffer input (`COLOR_FormatYUV420SemiPlanar`) or surface input (`COLOR_FormatSurface`),
   - `i-frame-interval` = 1 s;
   - bitrate mode: VBR with a bitrate set per preset (the codec advertises VBR and CBR only; API 29 has no QP keys);
   - `prepend-sps-pps-to-idr-frames` (API 29), so every keyframe can be decoded on its own. If the AMD codec ignores this key, prepend the stored codec-config buffer ourselves.
3. **Feed it, one of two ways:**
   - **Buffer input:** copy each native camera frame into `AMediaCodec_getInputBuffer`. That is the one allowed copy. Grey world and eye frames become the Y plane, with the UV plane filled with 128 once.
   - **Surface input:** `AMediaCodec_createInputSurface` gives an `ANativeWindow` that a Camera2 NDK capture session can render into directly, with zero CPU copies. This works only for the RGB camera and only on the Camera2 path. Magic Leap's Camera2 vendor tags (`ml_camera_vendor_tags.h`) list per-frame intrinsics and the CentreOfExposure time in each capture result; both arrive on the headset with every frame. RGB uses this path unless CV shares a reader with live delivery through `camera2_fanout` or `camera2_hub` (decision 7).
4. **Drain** on a drain thread with `AMediaCodec_dequeueOutputBuffer`. Each output is Annex-B NAL units, a presentation time, and flags (key frame or codec config). Write each one as a VRS `data_layout + image/video` record:
   - the codec goes in the content block (`image/video/codec=H.265`);
   - the frame's own `t_ns`, keyframe timestamp and keyframe index go in the data layout, following VRS's conventions;
   - frames are matched back to their capture metadata through the presentation time, using the source clock for each input path.
5. **Never block the camera callback.** If the codec has no free input buffer, drop the frame and count it. The frame's poses are looked up on the stream's pose thread, not in the callback.
6. **Stop and recover:** at stop, signal end-of-stream and drain the codec. After a crash, everything up to the last keyframe and the frames after it are still decodable. Draining must never block Unity's main thread.

### Live CV frames

`rgb_cv` always encodes the recording dimensions and stores the original CV capture result.
For live delivery, the ring allocates four tight NV12 slots of `live_width * live_height * 3 / 2`
bytes each at the resolved size. A smaller size also reserves a reusable resampling plan and
scratch storage for the lifetime of the ring. At 640×480 each slot holds 460,800 bytes.

- **Persistent CV.** A running `LiveCamera` keeps its full-size CV reader across recording
  boundaries. Even `cv_only` attaches an encoder with buffer input (`camera2_hub`) to that
  reader. Switching to an encoder surface would require reconfiguring CV. The hub shares
  the fanout copy and resize path. It stops feeding the encoder at detach while trailing
  results and poses can still reach the drain thread. Standby needs no encoder.
- **Recording alone.** Without `LiveCamera` and with `live_frame_interval_frames = 0`,
  `cv_only` uses zero-copy `camera2_surface`. A positive interval selects a Main reader
  or CV fanout according to Main ownership and MR capture.
- **Main reader.** When the library owns Main and Camera2 is not recording MR, CV keeps its
  encoder surface. Main (id 0) can supply a smaller frame through its ISP.
  Require an exact `YUV_420_888` output in `ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS`.
  Otherwise use recording size and downscale on the image thread. Reject unexpected input sizes.
- **CV fanout.** When the app owns Main or Camera2 records MR, `camera2_fanout` uses one CV
  reader (id 1) at recording size and never opens Main (id 0). Reserve a slot without waiting.
  With no reservation, send the image straight to the encoder. A full-size reservation supplies
  cached NV12 to the encoder. For a smaller reservation, dequeue once with zero timeout, validate
  capacity and write both destinations in one source pass. If input is busy, closed or failed,
  resize just the live frame. Busy inputs count as recording misses. A failed encoder leaves
  live delivery active while the reader and CV results continue.
- **Resampling.** Area filtering uses AVX2 box averages at 2× and 4× on ML2 and precomputed
  overlap weights for other ratios. Chroma channels stay separate. Both paths publish only
  after matching the CV result by sensor timestamp. For scale `s = live_width / width`,
  focal lengths scale by `s` and principal coordinates map to `(c + 0.5) * s - 0.5`.
  Clear live calibration validity for nonfinite geometry or a source size mismatch.

### Frame matching

**Encoding does not move frames in time, but it can break the frame ↔ metadata link.**
- A frame's time is its capture timestamp from the camera hardware (CentreOfExposure). It is taken before encoding.
- Gaze-to-frame sync uses only that time. When the encoder finishes, or when the record is written, plays no part.
- So hardware encoding adds no sync error by itself. What can go wrong is pairing an encoded frame with the wrong capture metadata, which shifts every later frame by one or more. Four rules prevent it:

1. **Match by presentation time, never by order.**
   - Camera2 surface and fanout use the sensor timestamp `raw_capture_time_ns / 1000` in microseconds. Caller-submitted raw frames use `t_ns / 1000`. Full metadata waits in a small table keyed by that value.
   - Each output buffer looks up its own entry. A frame the encoder skipped shows up as a missing key, so it is counted as a drop and nothing shifts.
   - The VRS record time is the capture time, not the output time. The encoder's delay (a few frames) sits well inside the writer's 2 s cutoff.
2. **No B-frames.**
   - B-frames make output order differ from capture order.
   - Set `max-bframes` = 0 (an Android API 29 key). No profile or latency key is set: the encoder's defaults hold.
   - Checked on the headset: output presentation times are exact and strictly increase.
3. **A keyframe at every start.**
   - Request a sync frame (`request-sync`) at session start, after resume, and after any reconfiguration, so no frame depends on one from before a gap.
   - Each record carries its keyframe timestamp and index, so readers decode from the right keyframe.
4. **Tile only simultaneous frames** (no stream is tiled yet).
   - Cameras are packed into one encoded image only when their capture times agree within a set tolerance (for example 1 ms).
   - Each tile keeps its own capture time in the data layout.
   - Otherwise the streams get separate sessions or another encoder.

### Readers must decode properly

- A P-frame is a difference against earlier frames; it still shows its own capture instant, with compression error but no content from other times.
- A reader that seeks has to decode forward from the keyframe. Returning the nearest keyframe image instead would look like desync.
- The Python reader decodes sequentially and caches; its tests compare random-access decoding against sequential decoding frame by frame.
- MP4 exports are variable-frame-rate and always come with the frame-to-`t_ns` table, so playback at a nominal rate can't drift unnoticed.

### The frame-accuracy test (M0, and again in M3 for the tiled streams)

Point the RGB camera at a screen showing a frame counter and an ArUco timecode at 60 Hz. Record H.265 while also saving every 10th source frame as a raw copy. Pass if all of these hold:
- the presentation time of every output frame exactly matches its input;
- outputs = inputs − counted drops;
- every raw copy matches its own decoded frame by image similarity, and not a neighbour;
- the decoded timecode agrees with the capture `t_ns` within one display frame.

It passed for CV on the headset on 2026-11-29 and again on 2026-12-03 (`tools/device/frame_accuracy_check.py`; `docs/measurements/`). MR frames have no raw copy to compare with.

### The session budget

Sessions, not pixels, are the scarce resource, and ML2's own MR capture or Device Stream may take one. The resolved configuration counts its sessions (`ResolvedConfig.EncoderSessions`), and both resolvers refuse configurations over the 5-session budget. Only sessions 1 and 4 below are built. A 30 fps layout that fits 4 × 1080p + 1 × 4K:

| Session | Content | Pixels |
|---|---|---|
| 1 | RGB CV, 1440×1080 H.265 | 1.6 MP |
| 2 (the 4K one) | world cameras ×3 tiled side by side, 3048×1016 | 3.1 MP |
| 3 | eye cameras ×4 tiled 2×2, 800×800 (when enabled) | 0.6 MP |
| 4 | MR composite (when enabled) | ≤1.6 MP |
| free | one 1080p session spare, for the system or a decoder | — |

Tiling is allowed only for frames captured at the same instant. Each tile keeps its own capture time in the data layout. Whether the three world cameras expose simultaneously is [unverified] (the M2 stream survey checks the capture times). If they don't, each world camera needs its own session, which breaks the budget at 30 fps.

### What `image/video` costs

- Random access needs keyframes: VRS stores keyframe time and index with each frame, and we plan a group of pictures of about 1 s.
- Compression is lossy across frames. Aria accepts QP 22 for its tracking cameras.
- Grey cameras must be fed to the encoder as YUV420 with constant chroma.
- Per-frame timestamps live in our own data layout, never inferred from the codec.
- pyvrs 1.2.2 returns `image/video` blocks as encoded bytes (checked in M0), so the Python reader decodes them with PyAV.

### Encoder selection

**The encoder is chosen per stream from device measurements** (M0 for the v0.1 streams, M2 and M3 for the rest). The options, in order:
1. AMD hardware H.265 (`image/video`), within the session budget. H.264 is not recorded for now (2026-11-29): it is larger at the same quality, and its encoder leaves the colours unspecified;
2. libjpeg-turbo on a worker thread, for low-rate or overflow streams (not built);
3. raw + zstd (not built).

Depth always stays lossless (16-bit PNG, or raw + zstd).

## Audio

**Audio: Opus, encoded in software in the native core** (settled 2026-11-29: no PCM; a fast software encoder is acceptable). Not built.

### Why Opus

VRS has `AudioFormat::OPUS` (`vrs/RecordFormat.h`) and ships an Opus compression handler: `vrs/utils/AudioBlockOpus.cpp`, a libopus multistream encoder, VBR, 96 kb/s by default. Aria Gen 2 stores its microphones as Opus in the same layout. So it is the one compressed format that VRS, vrsplayer, pyvrs and projectaria_tools all decode. AAC or FLAC would need a custom content block that none of them can play.

### How

- libopus (BSD, plain C, built for real-time voice on phones) is cross-compiled into `libml2rec.so`.
- Microphone buffers arrive natively (AAudio, or the ML audio C API); the C# `MLAudioBuffer` path allocates per buffer.
- Samples are cut into 20 ms frames (960 samples at 48 kHz, as in Aria's template), copied without blocking into a bounded ring in the real-time audio callback, and encoded on a dedicated worker thread.
- Opus accepts 8, 12, 16, 24 or 48 kHz, which matches ML2's 16 kHz voice and 48 kHz capture modes.
- Default 128 kb/s stereo (~58 MB/h, about 12× smaller than PCM), or 32–64 kb/s for mono voice. Set per preset; the encoder complexity is tunable.

### Timing

- Each record keeps Aria's per-block hardware capture time and sample index.
- Opus has a fixed algorithmic delay (pre-skip). The reader removes it, so a decoded sample lines up with its capture time.
- **M3 audio check:** clap or tap in view of the RGB camera. Audio onset and video frame must agree within one frame. Also measure the encoder's CPU per preset.

### Limit

Opus is lossy. If a later study ever needs bit-exact samples, PCM is the only other format these tools read.
