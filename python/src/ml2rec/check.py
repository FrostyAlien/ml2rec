"""Health check for a recording, modelled on Aria's VrsHealthCheck.

A recording that was not stopped cleanly fails: its end is missing, whatever the rest looks like.
One that a sleep of the device ended warns, and is checked as a whole file.
So does a stream with fewer records than the core wrote, and one that is not in the file at all.
Each stream with a known rate is checked for gaps (a gap longer than gap_factor x the period
counts its missing samples as drops), rate error, time order and the core's own drop counters.
Video fails under 29.5 of 30 frames/s. Clips under a minute have looser limits.
A few single samples that the eye tracker skipped, or that the IMU repeated in place of a new one,
are listed and pass. Samples missing while the app was paused or out of focus are expected gaps,
counted apart from drops; so are the eye tracker's while the headset was off the head, and its
unusable gaze there is not judged.
Video is decoded in a sample of its keyframe groups, or all of it on request.
A clock that steps against the recording's own is a warning.
A stream that recorded nothing, misses the start or the end of the recording, or holds mostly blank
pictures or invalid samples fails, and so does one whose times are far from when the core got them.
Poses need the file to say which space `world` is; a LOCAL `world` and an app space never located
in it are warnings, and the changes of `world` (recentres) are listed.
Thresholds live in versioned JSON files; results are PASS, WARN or FAIL (exit codes 0, 1, 2).
"""

from __future__ import annotations

import csv
import json
from dataclasses import asdict, dataclass, field
from importlib import resources
from pathlib import Path

import numpy as np

from .events import recorder_events, states
from .lifecycle import Interval, app_gaps, covered_ns, inside, merged, not_worn
from .reader import Recording
from .resolver import load_registry
from .sources import SourceHistory, notes_lost, reports_state, source_states
from .sync import head_tracked
from .world import APP_SPACE, world_changes, world_type

LEVELS = ("PASS", "WARN", "FAIL")
# Android's PowerManager thermal statuses, as the device_status and events streams have them.
THERMAL_STATUSES = ("none", "light", "moderate", "severe", "critical", "emergency", "shutdown")


def load_thresholds(path: str | Path | None = None) -> dict:
    """A threshold set from a JSON file, by default the packaged one (version 2)."""
    if path is not None:
        return json.loads(Path(path).read_text())
    return json.loads(
        resources.files("ml2rec").joinpath("data/check_thresholds_v2.json").read_text()
    )


@dataclass
class Gap:
    """Samples missing between two samples of a stream."""

    last_sample_ns: int
    next_sample_ns: int
    missing_samples: int


@dataclass
class StreamResult:
    label: str
    stream_id: str
    status: str = "PASS"
    samples: int = 0
    duration_s: float = 0.0
    nominal_rate_hz: float | None = None
    measured_rate_hz: float | None = None
    unique_samples: int | None = None
    gap_drops: int = 0
    expected_gaps: int = 0
    expected_gap_s: float = 0.0
    out_of_order: int = 0
    native_dropped: int | None = None
    messages: list[str] = field(default_factory=list)
    gaps: list[Gap] = field(default_factory=list)

    def flag(self, level: str, message: str) -> None:
        """Adds a message; the stream's status becomes the level if that is worse."""
        self.messages.append(f"{level}: {message}")
        if LEVELS.index(level) > LEVELS.index(self.status):
            self.status = level


@dataclass
class CheckResult:
    path: str
    status: str
    thresholds_version: int
    streams: list[StreamResult]
    messages: list[str]

    def to_json(self) -> str:
        """Everything but the single gaps, which can be many."""
        out = asdict(self)
        for stream in out["streams"]:
            del stream["gaps"]
        return json.dumps(out, indent=2)

    def write(self, out_dir: str | Path) -> None:
        """Writes `summary.json` and `drops.csv`, which lists every gap."""
        out_dir = Path(out_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / "summary.json").write_text(self.to_json() + "\n")
        with open(out_dir / "drops.csv", "w", newline="") as f:
            rows = csv.writer(f)
            rows.writerow(["stream", *Gap.__dataclass_fields__])
            for s in self.streams:
                rows.writerows([s.label, *asdict(g).values()] for g in s.gaps)


# The streams whose records have the time their poses were asked for.
QUERIED = ("eye_gaze", "head_pose")
# The eye tracker's streams: with the headset off the head they need give nothing usable.
EYE_TRACKER = ("eye_gaze", "gaze_behavior")
# Streams whose poses are in `world`.
IN_WORLD = ("eye_gaze", "head_pose", "rendered_pose", "rgb_cv", "rgb_mr")
IMU_MEASUREMENTS = ("acceleration_m_per_s2", "angular_velocity_rad_per_s")


def _imu_problem(t: dict) -> str | None:
    """Why the records of an IMU stream cannot be read, if they cannot."""
    values = [k for k in IMU_MEASUREMENTS if k in t]
    if not values:
        return "no measurements"
    for key in ("capture_timestamp_ns", "capture_mltime_ns", values[0]):
        if key not in t:
            return f"no {key}"
    sizes = [len(v) for v in t["capture_mltime_ns"]]
    for key in ("capture_timestamp_ns", values[0]):
        if [len(v) for v in t[key]] != sizes:
            return f"{key} has not one element per sample"
    return None


@dataclass
class ImuRecords:
    """What the check needs of an IMU stream's records, which are not kept: they would hold the
    samples a second time."""

    records: int
    problem: str | None
    mltime_ns: np.ndarray  # every sample's, in the order of the file, the repeated ones too


def imu_records(rec: Recording, label: str) -> ImuRecords:
    """Reads an IMU stream's records, keeps its samples (`rec.samples`) and lets go of the rest."""
    t = rec.table(label)
    records = len(t["record_timestamp_s"])
    problem = _imu_problem(t) if records else None
    mltime = np.zeros(0, np.int64)
    if records and not problem:
        mltime = np.concatenate(t["capture_mltime_ns"])
        rec.samples(label)
    rec.forget_table(label)
    return ImuRecords(records, problem, mltime)


def _times(rec: Recording, label: str, imu: ImuRecords | None = None) -> np.ndarray:
    if rec.stream(label).is_imu:
        imu = imu or imu_records(rec, label)
        if imu.records == 0 or imu.problem:
            return np.zeros(0, np.int64)
    return rec.times_ns(label)


def stream_kind(label: str) -> str:
    """`periodic`, a record every period while the source is ready, or `event`, a record per change
    or event, as the registry says."""
    return load_registry()["streams"].get(label, {}).get("kind", "periodic")


def _for_length(thresholds: dict, span_ns: tuple[int, int] | None) -> dict:
    """The thresholds for a recording of this length: in a short clip a short loss weighs more."""
    short = thresholds.get("short_clip")
    if short and span_ns and (span_ns[1] - span_ns[0]) * 1e-9 < short["below_s"]:
        return {**thresholds, **short["limits"]}
    return thresholds


def _nominal_rate(rec: Recording, label: str) -> float | None:
    """The rate that the recording says, or the registry."""
    config = rec.configuration(label)
    rate = config.get("nominal_rate_hz") or config.get("sample_rate_hz")
    entry = load_registry()["streams"].get(label, {})
    if not rate and "rate_option" in entry:
        rate = rec.config.get("streams", {}).get(label, {}).get(entry["rate_option"])
    rate = rate or entry.get("rate_hz")
    return float(rate) if rate else None


# capture_time_source values (docs/format.md).
TIME_FROM_CALLER, TIME_FROM_SENSOR = 0, 2


def _valid_masks(rec: Recording, label: str) -> dict[str, tuple[np.ndarray, str]]:
    """What makes each sample usable: threshold name -> (mask, what the samples lack)."""
    t = rec.table(label)
    if label == "eye_gaze":
        # An unworn headset reports valid gaze of low confidence.
        ok = t["gaze_valid"] & (t["poses_xr_result"] >= 0) & (t["gaze_confidence"] > 0)
        return {"gaze": (ok, "usable gaze (valid, above low confidence): was the headset worn?")}
    if label == "head_pose":
        return {"head_pose": (head_tracked(t), "a tracked head pose")}
    # Frames a caller brought with its own times have no camera metadata to judge.
    if rec.stream(label).is_video and np.any(t["capture_time_source"] != TIME_FROM_CALLER):
        linked = np.isfinite(t["T_world_head_qxyzw"]) & np.isfinite(t["T_mlworld_head_qxyzw"])
        # A frame without an MLTime cannot have it; that is told elsewhere.
        return {
            "intrinsics": (t["intrinsics_valid"], "intrinsics"),
            "camera_pose": (t["pose_valid"], "a camera pose"),
            "world_link": (
                linked.all(axis=1) | (t["capture_mltime_ns"] == 0),
                "the head's pose in both worlds",
            ),
        }
    return {}


def _check_validity(rec: Recording, label: str, r: StreamResult, thresholds: dict) -> None:
    off = merged(not_worn(rec) if label in EYE_TRACKER else [])
    judged = ~inside(_times(rec, label), off)
    for name, (ok, what) in _valid_masks(rec, label).items():
        if not np.any(judged):
            continue
        limits = thresholds["valid_fraction"][name]
        fraction = float(np.mean(ok[judged]))
        if fraction < limits["fail"] or fraction == 0:
            r.flag("FAIL", f"only {fraction:.1%} of the samples have {what}")
        elif fraction < limits["warn"]:
            r.flag("WARN", f"only {fraction:.1%} of the samples have {what}")


def _check_imu_values(rec: Recording, label: str, r: StreamResult, thresholds: dict) -> None:
    samples = rec.samples(label)
    key = next(k for k in IMU_MEASUREMENTS if k in samples)
    values = np.asarray(samples[key], dtype=np.float64)
    if not np.all(np.isfinite(values)):
        r.flag("FAIL", f"{np.sum(~np.isfinite(values).all(axis=1))} samples have no finite value")
        return
    for axis, name in enumerate("xyz"):
        if len(values) > 1 and np.all(values[:, axis] == values[0, axis]):
            r.flag("FAIL", f"the {name} axis never changes")
    if key == "acceleration_m_per_s2":
        low, high = thresholds["accelerometer_norm_m_per_s2"]
        norm = float(np.median(np.linalg.norm(values, axis=1)))
        if not low <= norm <= high:
            r.flag("WARN", f"the acceleration is {norm:.1f} m/s2 in the median, without gravity?")


FITS = ("unknown", "not worn", "good", "bad")
NOT_WORN = FITS.index("not worn")
CALIBRATIONS = ("unknown", "none", "coarse", "fine")
# A recording can start before the runtime has said the fit and the calibration.
FIRST_STATE_S = 1.0


def state_name(names: tuple[str, ...], value: int) -> str:
    """The name of an enum value, or the number if it has none."""
    return names[value] if 0 <= value < len(names) else str(value)


def _check_calibration(rec: Recording, r: StreamResult) -> None:
    """Nothing is required, but gaze from a bad fit or without a calibration is worth little."""
    if not rec.has("eye_gaze"):
        return
    t = rec.table("calibration")
    time = t["capture_timestamp_ns"]
    for key, names, good in (("headset_fit", FITS, 2), ("eye_calibration", CALIBRATIONS, 3)):
        values = np.asarray(t[key], np.int64)
        known = np.flatnonzero(values != 0)
        if len(known) and (time[known[0]] - time[0]) * 1e-9 <= FIRST_STATE_S:
            values = values[known[0] :]
        # Off the head is told as such, with the gaze.
        seen = sorted({int(v) for v in values} - {good, NOT_WORN if key == "headset_fit" else -1})
        if seen:
            what = key.replace("_", " ")
            states = ", ".join(state_name(names, v) for v in seen)
            r.flag("WARN", f"the {what} was {states} at some time")


def _check_world(rec: Recording, r: StreamResult) -> None:
    """Poses are of little use without knowing their space, and jump where it changed."""
    kind = world_type(rec)
    if kind is None:
        posed = [label for label in IN_WORLD if rec.has(label) and rec.count(label)]
        if posed:
            r.flag("FAIL", f"the file does not say which space `world` is, the space of {posed[0]}")
        return
    if kind != "UNBOUNDED":
        r.flag("WARN", f"`world` is {kind}: the runtime offered no UNBOUNDED space")
    changes = world_changes(rec).t_ns
    if len(changes):
        span = rec.span_ns
        start = span[0] if span else changes[0]
        at = ", ".join(f"{(t - start) * 1e-9:.1f}" for t in changes[:5])
        r.flag("PASS", f"`world` changed {len(changes)} times, at {at} s: poses jump there")
    if not np.any(np.asarray(rec.table("world_space")["kind"]) == APP_SPACE):
        r.flag("WARN", "the app's space was never located in `world`")


def _check_pupils(rec: Recording, r: StreamResult, thresholds: dict) -> None:
    t = rec.table("eye_gaze")
    low, high = thresholds["pupil_diameter"]
    for side in ("left", "right"):
        size = t[f"{side}/pupil_diameter"][t[f"{side}/pupil_valid"]]
        impossible = int(np.sum(~((size >= low) & (size <= high))))
        if impossible:
            r.flag(
                "WARN",
                f"{impossible} of {len(size)} valid {side} pupil diameters are impossible "
                f"(outside {low} to {high}): leave them out",
            )


def _report_off_the_head(rec: Recording, r: StreamResult) -> None:
    off = not_worn(rec)
    if off:
        total = sum(i.duration_s for i in off)
        times = f"{len(off)} times, " if len(off) > 1 else ""
        r.flag("PASS", f"off the head for {times}{total:.1f} s: the gaze there is not judged")


def _report_rates(rec: Recording, label: str, r: StreamResult, thresholds: dict) -> None:
    """Rates that depend on the wearer or the app are reported, never judged."""
    if not r.measured_rate_hz:
        return
    if label == "eye_gaze":
        ok, _ = _valid_masks(rec, label)["gaze"]
        r.flag("PASS", f"{np.mean(ok) * r.measured_rate_hz:.2f} usable gaze samples/s")
    if label == "unity_frame":
        limit = thresholds["slow_frame_ms"]
        slow = int(np.sum(np.diff(_times(rec, label)) > limit * 1e6))
        rate = f"{r.measured_rate_hz:.2f} app frames/s"
        r.flag("PASS", f"{rate}, {slow} longer than {limit:g} ms")


def _check_lag(rec: Recording, label: str, r: StreamResult, thresholds: dict) -> None:
    s = rec.stream(label)
    if s.is_imu:
        samples = rec.samples(label)
        lag = samples["arrival_timestamp_ns"] - samples["capture_timestamp_ns"]
    elif label in QUERIED:
        lag = np.asarray(rec.table(label)["query_timestamp_ns"]) - _times(rec, label)
    elif s.is_video and np.any(
        np.asarray(rec.table(label)["capture_time_source"]) != TIME_FROM_CALLER
    ):
        t = rec.table(label)
        source = np.asarray(t["capture_time_source"])
        lag = np.asarray(t["arrival_timestamp_ns"]) - np.asarray(t["capture_timestamp_ns"])
        fallen_back = float(np.mean(np.asarray(source) == TIME_FROM_SENSOR))
        if fallen_back:
            r.flag("WARN", f"{fallen_back:.1%} of the frames have only the sensor's timestamp")
    else:
        return
    outside = np.mean((lag < 0) | (lag > thresholds["max_lag_s"] * 1e9))
    if outside > thresholds["drop_fraction_fail"]:
        r.flag(
            "FAIL",
            f"{outside:.1%} of the samples arrived before they were taken or more than "
            f"{thresholds['max_lag_s']} s later",
        )


def _check_clock(rec: Recording, label: str, r: StreamResult, thresholds: dict) -> None:
    """A clock that steps (UTC set by the network) makes conversions wrong around the step."""
    t = rec.table(label)
    mono = t["monotonic_timestamp_ns"]
    offset = t["domain_timestamp_ns"] - mono
    if label == "time_UNITY_REALTIME" and len(offset) >= 3:
        # Unity reads its clock on the main thread, then the core reads CLOCK_MONOTONIC: a thread
        # held up in between moves that one pair. A step moves every pair after it.
        alone = offset - _median_of_3(offset)
        offset = offset - alone
        late = np.abs(alone) * 1e-6 > thresholds["clock_residual_ms"]
        if np.any(late):
            r.flag(
                "PASS",
                f"{np.sum(late)} single pairs are off by up to {np.abs(alone).max() * 1e-6:.1f} ms "
                "and left out: Unity read its clock late",
            )
    steps = np.abs(np.diff(offset)) * 1e-6
    count = int(np.sum(steps > thresholds["clock_step_ms"]))
    if count:
        r.flag("WARN", f"the clock stepped {count} times, by up to {steps.max():.0f} ms")
        return
    if len(mono) < 3 or np.any(np.diff(mono) <= 0):
        return
    # How far each pair is from what its neighbours say, which is what a conversion goes by.
    offset = offset - offset[0]
    expected = [
        np.interp(mono[i], mono[[i - 1, i + 1]], offset[[i - 1, i + 1]])
        for i in range(1, len(mono) - 1)
    ]
    residual = np.abs(offset[1:-1] - expected) * 1e-6
    level = "WARN" if residual.max() > thresholds["clock_residual_ms"] else "PASS"
    r.flag(
        level,
        f"a pair differs from its neighbours by {np.median(residual):.4f} ms in the median, "
        f"{residual.max():.4f} ms at most",
    )


def _median_of_3(x: np.ndarray) -> np.ndarray:
    """Each value's median with its neighbours; at the ends, with the next two."""
    padded = np.r_[x[2], x, x[-3]]
    return np.median(np.stack([padded[:-2], padded[1:-1], padded[2:]]), axis=0).astype(x.dtype)


def _check_pictures(
    rec: Recording, label: str, r: StreamResult, thresholds: dict, every_frame: bool
) -> None:
    """Decodes whole groups, each a keyframe and the frames that depend on it."""
    video = rec.video(label)
    keys = np.flatnonzero(np.asarray(video.table["image_key_frame_index"]) == 0)
    if len(keys) == 0:
        return
    ends = np.append(keys[1:], len(video))
    n = len(keys) if every_frame else min(int(thresholds["decoded_groups"]), len(keys))
    groups = np.unique(np.linspace(0, len(keys) - 1, n).round().astype(int))
    contrast, broken, error = [], 0, None
    for g in groups:
        try:
            # Per channel: a flat colour is blank too, whatever its tint.
            contrast.append(float(video.frame(int(keys[g])).std(axis=(0, 1)).max()))
            video.frame(int(ends[g]) - 1)  # decodes every frame of the group
        except Exception as e:  # any decoder error means these frames cannot be used
            broken, error = broken + 1, e
    if broken:
        r.flag("FAIL", f"video does not decode in {broken} of {len(groups)} groups: {error}")
    if not contrast:
        return
    blank = sum(c < thresholds["blank_contrast"] for c in contrast)
    message = f"video is blank: {blank} of {len(contrast)} sampled pictures"
    if blank / len(contrast) > thresholds["blank_fraction_fail"]:
        r.flag("FAIL", message)
    elif blank > 1 and blank / len(contrast) > thresholds["blank_fraction_warn"]:
        r.flag("WARN", message)


# The clocks' pairs at a pause or a resume come this soon after it, besides those once a second.
GAP_PAIR_NS = 50_000_000


def _gap_pairs(rec: Recording, t: np.ndarray) -> np.ndarray:
    """Which of a time stream's pairs were written for a pause or a resume."""
    edges = np.asarray([s.t_ns for s in states(rec) if s.name in ("pause", "resume")], np.int64)
    if len(edges) == 0:
        return np.zeros(len(t), bool)
    after = t[:, None] - edges[None, :]
    return np.any((after >= 0) & (after < GAP_PAIR_NS), axis=1)


def _expected(rec: Recording, label: str, source: SourceHistory | None = None) -> np.ndarray:
    """The times (from `merged`) where the stream need give nothing, or nothing usable: the app's
    gaps, the eye tracker's while off the head, and while its source was not ready."""
    off = app_gaps(rec) + (not_worn(rec) if label in EYE_TRACKER else [])
    if source is not None:
        off += [
            Interval(i.begin_ns, i.end_ns, i.state)
            for i in source.where("opening", "unavailable", "failed")
        ]
    return merged(off)


# How long after a resume a source may still be failed from the pause: the camera reopens then.
SETTLE_NS = 1_000_000_000


def _judge_source(rec: Recording, r: StreamResult, source: SourceHistory | None) -> bool:
    """Judges what the stream's source did. False for a stream the recorder skipped, whose data
    rules do not run."""
    if source is not None and source.skipped:
        r.flag("WARN", f"skipped, not recorded ({source.intervals[0].why})")
        return False
    if source is None or not source.opened:
        r.flag("FAIL", "its source never opened")
        return True
    span = rec.span_ns
    start = span[0] if span else 0
    pauses = [g for g in app_gaps(rec) if g.what == "pause"]
    for i in source.where("failed"):
        # A failure in a pause that the resume settles: it ends soon after, and the source is ready
        # again later. One that the end of the file closes is not settled.
        later = source.intervals[source.intervals.index(i) + 1 :]
        excused = any(j.state == "ready" for j in later) and any(
            p.begin_ns <= i.begin_ns < p.end_ns and i.end_ns <= p.end_ns + SETTLE_NS for p in pauses
        )
        at = f"{(i.begin_ns - start) * 1e-9:.1f} s"
        if excused:
            r.flag("PASS", f"its source failed during a pause, at {at}, and opened again ({i.why})")
        else:
            r.flag("FAIL", f"its source failed at {at} ({i.why})")
    return True


def _check_app_stream(
    rec: Recording, r: StreamResult, counts: dict[str, dict[str, int]], thresholds: dict
) -> StreamResult:
    """An app stream (`app_streams`): periodic if it declares a rate, otherwise an event stream.
    The app owns its rate, so a rate or a gap off the declared one warns; a counted drop or a record
    out of time order fails."""
    label = r.label
    t = rec.times_ns(label)
    r.samples = len(t)
    c = counts.get(label, {})
    if c.get("frames_dropped"):
        r.native_dropped = c["frames_dropped"]
        r.flag("FAIL", f"core dropped {r.native_dropped} of {c['frames_in']} records")
    r.out_of_order = int(np.sum(np.diff(t) < 0))
    if r.out_of_order:
        r.flag("FAIL", f"{r.out_of_order} records out of time order")
    rate = float(rec.config.get("app_streams", {}).get(label, {}).get("rate_hz", 0))
    if not rate:
        return r
    r.nominal_rate_hz = rate
    if len(t) < 2:
        r.flag("WARN", f"{len(t)} records, at a declared {rate:g} Hz")
        return r
    r.duration_s = float(t[-1] - t[0]) * 1e-9
    period = 1e9 / rate
    gaps = np.diff(t)
    covered = covered_ns(t[:-1], t[1:], _expected(rec, label))  # paused, out of focus
    unexplained = gaps - covered
    long = unexplained > thresholds["gap_factor"] * period
    missing = np.rint(unexplained / period).astype(np.int64) - 1
    r.gap_drops = int(np.sum(missing[long & (missing > 0)]))
    r.measured_rate_hz = (len(t) - 1) / max(r.duration_s - float(np.sum(covered)) * 1e-9, 1e-9)
    if r.gap_drops:
        r.flag("WARN", f"{r.gap_drops} records missing at the declared {rate:g} Hz")
    if abs(r.measured_rate_hz - rate) / rate > thresholds["rate_tolerance"]:
        r.flag("WARN", f"{r.measured_rate_hz:.2f} records/s, declared {rate:g}")
    return r


def check_stream(
    rec: Recording,
    label: str,
    thresholds: dict,
    counts: dict[str, dict[str, int]],
    span_ns: tuple[int, int] | None = None,
    every_frame: bool = False,
    imu: ImuRecords | None = None,
    source: SourceHistory | None = None,
) -> StreamResult:
    """`imu` is what `imu_records` gives for an IMU stream; without it, it is read again. `source`
    is the stream's from `source_states`; edges, gaps and rate are judged over its ready time.

    Samples missing where the stream need give none are expected gaps, counted apart from drops.
    """
    s = rec.stream(label)
    r = StreamResult(label=label, stream_id=s.stream_id)
    if s.is_app:
        return _check_app_stream(rec, r, counts, thresholds)
    if s.is_imu:
        imu = imu or imu_records(rec, label)
    t = _times(rec, label, imu)
    r.samples = len(t)
    sourced = reports_state(label)
    if sourced and not _judge_source(rec, r, source):
        return r
    ever_ready = not sourced or (source is not None and bool(source.where("ready")))
    if label == "calibration" and len(t):
        _check_calibration(rec, r)
    if label == "world_space":
        _check_world(rec, r)
    if stream_kind(label) == "event":
        # Each record is one of its own, which nothing else tells again: an app's mark, a change of
        # calibration or of `world`. None for long is normal.
        dropped = counts.get(label, {}).get("frames_dropped", 0)
        if dropped:
            r.native_dropped = dropped
            r.flag("FAIL", f"core dropped {dropped} records, each one of its own")
        r.out_of_order = int(np.sum(np.diff(t) < 0))
        if r.out_of_order:
            r.flag("FAIL", f"{r.out_of_order} records out of time order")
        return r
    rate = _nominal_rate(rec, label)
    # What gaps and order are judged on; `mono`, the same samples on the recording's clock, which
    # the intervals that excuse a gap are on.
    steady, repeats = t, 0
    if s.is_imu and imu.records:
        if imu.problem:
            r.flag("FAIL", f"the records cannot be read: {imu.problem}")
            return r
        # The conversion of every batch is a little off. MLTime is even.
        steady = rec.samples(label)["capture_mltime_ns"]
        raw = imu.mltime_ns
        r.samples, repeats = len(raw), len(raw) - len(steady)
        _check_imu_values(rec, label, r, thresholds)
    if r.samples == 0:
        if ever_ready:
            r.flag("FAIL", "no data records")
        return r
    cover = _expected(rec, label, source if sourced else None)
    r.duration_s = float(t[-1] - t[0]) * 1e-9
    if span_ns is not None:
        first, last = int(t.min()), int(t.max())
        late = (first - span_ns[0] - int(covered_ns(span_ns[0], first, cover)[0])) * 1e-9
        early = (span_ns[1] - last - int(covered_ns(last, span_ns[1], cover)[0])) * 1e-9
        # A slow stream's first and last samples lie well inside the recording.
        edge_s = max(thresholds["edge_missing_s"], 1.5 / rate if rate else 0)
        if late > edge_s:
            r.flag("FAIL", f"starts {late:.1f} s after the recording")
        if early > edge_s:
            r.flag("FAIL", f"ends {early:.1f} s before the recording")
    if s.is_imu:
        # Where a sample the sensor gave twice stands says nothing.
        _, index, count = np.unique(raw, return_inverse=True, return_counts=True)
        r.out_of_order = int(np.sum(np.diff(raw[count[index] == 1]) < 0))
    else:
        r.out_of_order = int(np.sum(np.diff(t) < 0))
    if r.out_of_order:
        r.flag("FAIL", f"{r.out_of_order} samples out of time order")
    mono = t
    if label.startswith("time_"):
        kept = ~_gap_pairs(rec, steady)
        steady, mono = steady[kept], mono[kept]
    unique, first = np.unique(steady, return_index=True)
    r.unique_samples = len(unique)
    if len(unique) < len(steady):
        r.flag("WARN", f"{len(steady) - len(unique)} repeated timestamps (same sample read twice)")
    r.nominal_rate_hz = rate
    if r.duration_s > 0:
        r.measured_rate_hz = (len(unique) - 1) / r.duration_s
    if rate and len(unique) > 1:
        period = 1e9 / rate
        gaps = np.diff(unique)
        factor = thresholds.get("gap_factor_by_stream", {}).get(label, thresholds["gap_factor"])
        at = mono[first]
        covered = covered_ns(at[:-1], at[1:], cover)
        explained = (gaps > factor * period) & (covered > 0)
        r.expected_gaps = int(np.sum(explained))
        r.expected_gap_s = float(np.sum(covered[explained])) * 1e-9
        if r.duration_s > r.expected_gap_s:  # the rate while it was expected to give samples
            r.measured_rate_hz = (len(unique) - 1) / (r.duration_s - r.expected_gap_s)
        unexplained = gaps - covered
        long = unexplained > factor * period
        missing = np.rint(unexplained / period).astype(np.int64) - 1
        r.gap_drops = int(np.sum(missing[long]))
        r.gaps = [
            Gap(int(at[i]), int(at[i + 1]), int(missing[i]))
            for i in np.flatnonzero(long & (missing > 0))
        ]
        expected = len(unique) + r.gap_drops
        fraction = r.gap_drops / max(expected, 1)
        # The eye tracker skips a sample now and then, never two in a row. The IMU gives an old
        # sample again, in place of one that is then missing.
        skips_ok = thresholds.get("skips_ok", {}).get(label, 0)
        few = skips_ok > 0 and max(1, skips_ok * expected) >= max(r.gap_drops, repeats)
        few_skips = few and r.gap_drops == np.sum(long) and (not s.is_imu or r.gap_drops <= repeats)
        if repeats:
            what = f"the sensor gave {repeats} old sample{'s' if repeats > 1 else ''} again"
            r.flag("PASS" if few_skips else "WARN", what)
        if fraction > thresholds["drop_fraction_fail"]:
            r.flag("FAIL", f"{r.gap_drops} samples missing ({fraction:.1%})")
        elif fraction > thresholds["drop_fraction_warn"] and not few_skips:
            r.flag("WARN", f"{r.gap_drops} samples missing ({fraction:.1%})")
        lowest = thresholds["video_min_rate_fraction"] * rate
        long_enough = r.duration_s >= thresholds["video_rate_min_s"]
        if s.is_video and long_enough and r.measured_rate_hz < lowest:
            r.flag("FAIL", f"{r.measured_rate_hz:.2f} frames/s, the limit is {lowest:.2f}")
        median = float(np.median(gaps[~explained] if np.any(~explained) else gaps))
        error = abs(median - period) / period
        if error > thresholds["rate_tolerance"]:
            r.flag(
                "WARN", f"median period {median * 1e-6:.2f} ms vs nominal {period * 1e-6:.2f} ms"
            )
    if label in counts:
        dropped, offered = counts[label]["frames_dropped"], counts[label]["frames_in"]
        r.native_dropped = dropped
        # Without a gap, the frames were lost at an end of the recording: a stop can cost a video
        # stream its last frame.
        at_an_end = s.is_video and rate and r.gap_drops == 0
        if dropped > (thresholds["video_edge_drops"] if at_an_end else 0):
            r.flag("WARN", f"core dropped {dropped} of {offered} offered samples")
        late = counts[label]["frames_without_poses"]
        if late:
            # The camera_pose and world_link fractions judge them; this says why they lack poses.
            r.flag("PASS", f"{late} frames were written before their poses were looked up")
        busy = counts[label]["frames_input_busy"]
        if busy:
            # frames_dropped already judges the drop count; this says how many were input-busy.
            r.flag("PASS", f"{busy} frames were dropped with no free encoder input buffer")
    if not s.is_imu:
        _check_validity(rec, label, r, thresholds)
    if label == "eye_gaze":
        _report_off_the_head(rec, r)
    _report_rates(rec, label, r, thresholds)
    if label == "eye_gaze":
        _check_pupils(rec, r, thresholds)
    _check_lag(rec, label, r, thresholds)
    if label.startswith("time_"):
        _check_clock(rec, label, r, thresholds)
    if s.is_video:
        key = rec.table(label).get("image_key_frame_index")
        if key is not None and len(key) and int(key[0]) != 0:
            r.flag("FAIL", "first video record is not a keyframe")
        if key is not None:
            key = np.asarray(key)
            broken = int(np.sum((key[1:] != 0) & (key[1:] != key[:-1] + 1)))
            if broken:
                r.flag("FAIL", f"{broken} video records do not follow the one before")
        _check_pictures(rec, label, r, thresholds, every_frame)
    return r


def _time_pairs_alone_s(rec: Recording, span_ns: tuple[int, int] | None) -> float:
    """How long the time pairs run before the first or after the last sample of the rest.

    A slow camera does that at a stop, and so does losing every other stream.
    """
    pairs = [_times(rec, s.label) for s in rec.streams if s.label.startswith("time_")]
    pairs = [t for t in pairs if len(t)]
    if not pairs or span_ns is None:
        return 0.0
    before = span_ns[0] - min(t.min() for t in pairs)
    after = max(t.max() for t in pairs) - span_ns[1]
    return float(max(before, after)) * 1e-9


def check(
    path: str | Path, thresholds: dict | None = None, every_frame: bool = False
) -> CheckResult:
    """The health check of one file. Writes nothing: `CheckResult.write` does.

    `every_frame` decodes the whole video, not a sample of it.
    """
    thresholds = thresholds or load_thresholds()
    rec = Recording(path)
    messages = []
    status = "PASS"
    if rec.file_tags.get("device_type") != "MagicLeap2":
        messages.append("WARN: file tag device_type is not MagicLeap2")
        status = "WARN"
    counts = rec.final_counts()
    labels = [s.label for s in rec.streams if s.label != "stats"]
    if not labels:
        messages.append("FAIL: no streams")
        status = "FAIL"
    stats = rec.table("stats") if rec.has("stats") else {}
    clean = bool(np.any(stats.get("clean_stop", False)))
    if not clean:
        messages.append("FAIL: the recording was not stopped cleanly, so its end is missing")
        status = "FAIL"
    if rec.end_reason == "sleep":
        slept = [s.payload["asleep_s"] for s in states(rec) if s.name == "resume" and s.payload]
        after = f" after {slept[-1]:.1f} s asleep" if slept else ""
        messages.append(f"WARN: ended by a sleep of the device{after}; the file is whole")
        status = max(status, "WARN", key=LEVELS.index)
    elif rec.end_reason == "storage_low":
        low = [e.payload["free_bytes"] for e in recorder_events(rec) if e.name == "storage_low"]
        left = f" ({low[-1] / 2**20:.0f} MiB left)" if low else ""
        messages.append(f"WARN: ended because free storage ran out{left}; the file is whole")
        status = max(status, "WARN", key=LEVELS.index)
    for what, said in (("pause", "paused"), ("focus_lost", "out of focus")):
        gaps = [g for g in app_gaps(rec) if g.what == what]
        if gaps:
            times = f" ({len(gaps)} times)" if len(gaps) > 1 else ""
            total = sum(g.duration_s for g in gaps)
            messages.append(f"PASS: the app was {said} for {total:.1f} s{times}: an expected gap")
    hottest = -1
    for event in recorder_events(rec):
        if event.name == "camera_still_closing":
            stream, waited = event.payload["stream"], event.payload["waited_s"]
            messages.append(
                f"PASS: the file did not wait for {stream}'s camera to close ({waited:g} s)"
            )
        elif event.name == "first_sample_late":
            stream, waited = event.payload["stream"], event.payload["waited_s"]
            messages.append(f"WARN: {stream} gave no sample in its first {waited:g} s")
            status = max(status, "WARN", key=LEVELS.index)
        elif event.name in ("thermal_alert", "thermal_emergency"):
            hottest = max(hottest, int((event.payload or {}).get("thermal_status", -1)))
        elif event.name == "video_not_drained":
            stream = event.payload["stream"]
            messages.append(
                f"WARN: {stream}'s encoder did not end its stream at the stop, so its last frames "
                "may be missing"
            )
            status = max(status, "WARN", key=LEVELS.index)
    if hottest >= 2:
        hot = f"the headset reached thermal status {hottest} ({THERMAL_STATUSES[min(hottest, 6)]})"
        if hottest >= 5:
            messages.append(f"WARN: {hot} while recording; capture went on")
            status = max(status, "WARN", key=LEVELS.index)
        else:
            messages.append(f"PASS: {hot} while recording")
    if not counts:
        messages.append("WARN: no drop counters")
        status = max(status, "WARN", key=LEVELS.index)
    for tag in ("consent", "protocol_id"):
        if not rec.file_tags.get(tag):
            messages.append(f"WARN: no {tag} in the file's tags")
            status = max(status, "WARN", key=LEVELS.index)
    configured = rec.config.get("streams")
    if configured is None:
        messages.append("WARN: the file does not say what was to be recorded")
        status = max(status, "WARN", key=LEVELS.index)
    else:
        configured = configured.keys() | rec.config.get("app_streams", {}).keys()
        for label in configured - {s.label for s in rec.streams}:
            messages.append(f"FAIL: {label} was to be recorded and is not in the file")
            status = "FAIL"
        for label in {s.label for s in rec.streams} - configured:
            messages.append(f"WARN: {label} is in the file and was not to be recorded")
            status = max(status, "WARN", key=LEVELS.index)
    # One IMU stream at a time, so that only one has its records read at once.
    imu = {s.label: imu_records(rec, s.label) for s in rec.streams if s.is_imu}
    times = [_times(rec, s.label, imu.get(s.label)) for s in rec.streams if s.in_span]
    times = [t for t in times if len(t)]
    span = (int(min(t.min() for t in times)), int(max(t.max() for t in times))) if times else None
    alone = _time_pairs_alone_s(rec, span)
    if alone > thresholds["edge_missing_s"]:
        messages.append(f"WARN: for {alone:.1f} s only the time pairs were recorded")
        status = max(status, "WARN", key=LEVELS.index)
    thresholds = _for_length(thresholds, span)
    sources = source_states(rec)
    if lost := notes_lost(rec):
        messages.append(f"FAIL: {lost} source states were lost: the sources' history is incomplete")
        status = "FAIL"
    results = []
    for label in labels:
        res = check_stream(
            rec, label, thresholds, counts, span, every_frame, imu.get(label), sources.get(label)
        )
        # Up to the clean stop every record is counted, so a file with another number lost some.
        written = counts.get(label, {}).get("frames_written")
        if clean and written is not None and written != res.samples:
            res.flag("FAIL", f"the file holds {res.samples} of the {written} samples written")
        results.append(res)
        if LEVELS.index(res.status) > LEVELS.index(status):
            status = res.status
    for label in counts.keys() - {s.label for s in rec.streams}:
        missing = StreamResult(label=label, stream_id="")
        written = counts[label]["frames_written"]
        missing.flag("FAIL", f"not in the file, which counts {written} samples written")
        results.append(missing)
        status = "FAIL"
    return CheckResult(str(path), status, thresholds["version"], results, messages)


def output_dir(path: str | Path) -> Path | None:
    """Where the results of a recording in a session folder go. None if it is not in one."""
    folder = Path(path).resolve().parent
    return folder / "derived" / "check" if (folder / "session.json").exists() else None


def format_result(result: CheckResult) -> str:
    """The result as `ml2rec check` prints it: the status, the messages, then a line per stream."""
    lines = [f"{result.status}  {result.path}"]
    lines += [f"  {m}" for m in result.messages]
    for r in result.streams:
        rate = f"{r.measured_rate_hz:.2f} Hz" if r.measured_rate_hz else "-"
        nominal = f"/{r.nominal_rate_hz:g}" if r.nominal_rate_hz else ""
        lines.append(
            f"  {r.status:4}  {r.label:16} {r.stream_id:7} n={r.samples:<7} "
            f"{rate}{nominal}  gaps={r.gap_drops}"
            + (f" expected={r.expected_gaps}" if r.expected_gaps else "")
        )
        lines += [f"        {m}" for m in r.messages]
    return "\n".join(lines)
