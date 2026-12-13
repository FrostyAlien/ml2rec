# Python API and command line

The `ml2rec` package in `python/` reads, checks, exports and views recordings. It needs Python 3.10
to 3.12 on macOS arm64 or Linux x86-64: pyvrs has wheels for those only, and none for Windows. It is
installed from a clone of the repository:

```bash
git clone https://github.com/Synteraction-Lab/ml2rec.git
pip install -e "ml2rec/python[view,parquet]"   # [view] for Rerun, [parquet] for Parquet export
```

Video goes through PyAV, which brings its own FFmpeg: there is nothing else to install.

Times are `int64` nanoseconds on the headset's CLOCK_MONOTONIC unless a name says otherwise. Poses and
directions are in OpenXR's axes. Every function below has a docstring with the details;
[the recording format](../format.md) says what each column means.

## Command line

| Command | What it does |
|---|---|
| `ml2rec info PATH` | The file tags, then every stream with its id, label, flavor and number of records. |
| `ml2rec check PATH [--thresholds FILE] [--out DIR] [--every-frame]` | The health check of a recording, or of every file of a session folder. Prints PASS, WARN or FAIL per stream and exits 0, 1 or 2. Writes `summary.json` and `drops.csv` to `--out`, by default `derived/check` in the session folder; for a file outside a session folder it writes nothing without `--out`. `--every-frame` decodes all video, not a sample of it. |
| `ml2rec export PATH [OUT_DIR] [--format csv\|npz\|parquet] [--streams ...]` | One table per stream, a row per sample. By default into `derived/tables` of the session folder, or next to the recording. Pictures are left out. |
| `ml2rec export-mp4 PATH OUT_DIR [--streams ...] [--gaze]` | Each video as `<label>.mp4`, copied without encoding again, with `<label>_frames.csv`, the time of each frame. `--gaze` draws the gaze point in and encodes again as H.264, into `<label>_gaze.mp4` and `<label>_gaze_frames.csv` (not yet verified on the headset). |
| `ml2rec view PATH [--streams ...] [--subsample N] [--skip-begin S] [--skip-end S] [--save FILE.rrd]` | Opens the recording in Rerun, or writes an `.rrd` file. |
| `ml2rec resolve CONFIG [--json]` | What a configuration file (or `-` for standard input) records: the streams, what was added and why, the outputs it supports, the Android permissions it needs, and bytes per second and encoder sessions, estimated from the registry as C#'s `ResolvedConfig` does. Exits 2 and lists every mistake if it cannot be recorded. |

```bash
ml2rec check <session>                  # each file of the folder
ml2rec export <session>/recording.vrs --format parquet --streams eye_gaze head_pose
ml2rec view <session>/recording.vrs --subsample 2 --save view.rrd
```

## Reading

```python
from ml2rec import Recording, Session, TimeDomain, TimeQuery

rec = Recording("recording.vrs")
gaze = rec.table("eye_gaze")                        # columns as numpy arrays
sample = rec.get("eye_gaze", t_utc_ns, TimeDomain.UTC, TimeQuery.BEFORE)
image, i = rec.video("rgb_cv").frame_at(gaze["tracker_timestamp_ns"][600])
for s in rec.iter_all(streams=["rgb_cv", "eye_gaze"], skip_begin_s=5):
    ...
```

| Module | What it has |
|---|---|
| `ml2rec.reader` | `Recording(path)`: `file_tags`, `config` (the resolved configuration), `streams` (a list of `StreamInfo`: `stream_id`, `label`, `flavor`, `tags`, `is_video`, `is_imu`, `is_app` (an app stream), `in_span` (counts for when the recording ran: not `stats`, the time pairs or app streams)), `has(label)`, `count(label)`, `configuration(label)`; `table(label)` (every record's fields as columns), `samples(label)` (a row per sample; the IMU's records hold several), `table_chunks` and `sample_chunks` for large streams, `times_ns(label)`; `get(label, t_ns, domain, query)` and `iter_all(streams, skip_begin_s, skip_end_s, subsample)`; `end_reason` (`stop`, `sleep`, `storage_low`, or None if cut off), `final_counts()`; `time_pairs`, `to_monotonic`, `from_monotonic`; `video(label)`, a `VideoStream` with `frame(i)`, `frame_at(t_ns, query=CLOSEST)` (the picture, RGB `uint8` of shape (height, width, 3), and its index; `(None, -1)` if there is none), `index_at(t_ns, query=CLOSEST)` and `packet(i)`. An app stream's fields keep their declared types (`u64` as uint64, `f32[N]` as float32 of shape (n, N)). `Sample` has `t_ns`, `t(domain)`, `sample["column"]` and `frame()`. |
| `ml2rec.session` | `Session(folder)`: the files of a session folder, which a sleep with `resume_after_sleep` splits, as one timeline: `recordings`, `labels`, `table`, `samples`, `times_ns`, `get`, `iter_all`, `video`, and `gaps()`, the app's gaps and the sleeps between the files. `recording_files(folder)` lists the files in order, a listed file that is missing too; `Session` then raises `FileNotFoundError` naming it, and `ml2rec check` fails it and checks the rest. |
| `ml2rec.timequery` | `TimeDomain` (`MONOTONIC`, `BOOTTIME`, `UTC`, `XR`, `UNITY`) and `TimeQuery` (`BEFORE`, `AFTER`, `CLOSEST`), with projectaria_tools' behaviour before the first sample and after the last; `index_at`, `interpolate_pairs`. |
| `ml2rec.events` | `marks(rec, name=None)`, `spans(rec, name=None)`, `states(rec)` (pause, resume, focus) and `recorder_events(rec)`, with the JSON payloads decoded. |
| `ml2rec.sources` | `source_states(rec)`: each stream's `SourceHistory` from its `source_state` events, a list of `SourceInterval`s (`begin_ns`, `end_ns`, `state`: `opening`, `ready`, `unavailable` or `failed`; `reason`: `permission_missing` or `error`, empty otherwise; `detail`: the permission or the runtime's result; `why`, the two together), with `skipped`, `opened` and `where(*states)`. `skipped_in(rec)`: the streams left out at the start, each with why. `notes_lost(rec)`: how many states the recorder could not write. |
| `ml2rec.lifecycle` | `app_gaps(rec)` (paused or out of focus) and `not_worn(rec)` (the headset off the head), as `Interval`s; `merged`, `covered_ns` and `inside` to work with them. |
| `ml2rec.world` | `world_type(rec)` (UNBOUNDED or LOCAL), `world_changes(rec)` (recentres), `app_space_in_world(rec, t_ns)` and `unity_to_world(rec, positions, t_ns)`, for positions an app logged in Unity's tracking space. `world_change_bands_ns(rec)`: around each change, when a pose may be in either `world`; `crosses_world_change(rec, sample_t_ns, at_ns)`: whether the samples around each time may be. |

## Computing

| Module | What it has |
|---|---|
| `ml2rec.sync` | `resample(rec, label, column, at_ns, max_gap_ns=None)`: a column at other times, such as a video's frames, as a `Resampled` with `values` (one row per time) and `valid` (bools; the others are NaN, or 0 in columns that cannot hold NaN). Rotations by slerp, unit vectors keep their length, other floats linear, the rest as-of. Never across a gap or an invalid sample, nor, for a column in `world`, across a change of it; never extrapolated. `overlap_window(rec, labels)`: the `[start_ns, end_ns]` time range where every named stream has samples, or `None` if empty or disjoint (preserving interior gaps). Also `linear`, `direction`, `slerp`, `as_of`, `column_times_ns`, `column_valid`, `head_tracked`. |
| `ml2rec.geometry` | `Pose` (`T_a_b`, composed with `@`; `from_columns`, `inverse`, `points`, `directions`), quaternion helpers, and `CameraModel` with `project` and `unproject`. `project` gives NaN and a `ProjectionFlag` for a point it cannot place, never a clamped pixel. |
| `ml2rec.gaze` | `gaze_in_world(rec)`: gaze rays in `world`, with the head pose interpolated to each gaze sample. `gaze_in_video(rec, label)`: the gaze point in each frame of `rgb_cv` or `rgb_mr`, at the eyes' vergence distance unless one is given; none in a frame whose gaze would be mixed from two `world`s. `camera_in_world`, `camera_model`, `without_mltime`. Raises `UnsupportedError`, naming what is missing, for a recording that cannot support the output; a stream that was skipped for a missing permission is named with its permission. |
| `ml2rec.check` | `check(path, thresholds=None, every_frame=False)`, the health check, as a `CheckResult` with one `StreamResult` per stream. It writes nothing; `CheckResult.write(dir)` writes `summary.json` and `drops.csv`; `load_thresholds`, `format_result`. It judges each stream over the time its source was ready: a skipped stream warns by name, a failed source or one that never opened fails. An app stream with a rate is judged against it (a rate or a gap off it warns), and a counted drop or a record out of order fails it. Thresholds are versioned JSON files (`ml2rec/data/check_thresholds_v2.json`). |
| `ml2rec.resolver` | `resolve(config)`, the same resolver the Unity package runs, and `parse(text)`, which refuses a key given twice. Raises `ConfigError` with every mistake. `estimates(resolved)`: its permissions, bytes per second and encoder sessions. `app_streams` pass through unchecked (the core checks them) and count rate × (fields + 8) bytes. `load_registry`, `load_presets`. |

## Writing out

| Module | What it has |
|---|---|
| `ml2rec.export` | `export_tables(rec, out_dir, fmt="csv", streams=None)`: one CSV, npz or Parquet file per stream. CSV and Parquet have one column per number (`gaze_direction_in_head` becomes `gaze_direction_in_head_0` to `_2`); npz, like `table`, keeps a vector as one (N, 3) column. |
| `ml2rec.mp4` | `export_mp4(rec, out_dir, streams=None, gaze=False)`: MP4 files and their frame-time tables, named as `ml2rec export-mp4` names them. |
| `ml2rec.view` | `view(rec, streams=None, subsample=1, skip_begin_s=0, skip_end_s=0, save=None)`: the Rerun view, on one timeline, `t_ns`. Needs `rerun-sdk`. |
| `ml2rec.frame_accuracy` | The checks of the frame-accuracy test: `presentation_time_mismatches`, `counts_balance`, `raw_copies`, `match_raw_copies`. `tools/device/frame_accuracy_check.py` runs them, with the timecode check. |

## Not verified

- The gaze point in the video (`gaze_in_video`, `export-mp4 --gaze`, the view's gaze in the
  videos) is built and tested on synthetic data, but not yet on the headset. It assumes that OpenXR's
  head frame and Magic Leap's are the same; if they are not, every point is off by a constant amount.
