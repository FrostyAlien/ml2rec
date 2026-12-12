"""Resampling a stream onto other times, such as another stream's.

Values are interpolated only between two valid samples that follow each other no further apart than
a maximum gap. Anything else gives no value: there is no extrapolation, and no interpolation across
invalid samples or gaps.
"""

from __future__ import annotations

import re
from collections.abc import Iterable
from typing import NamedTuple

import numpy as np

from .reader import Recording
from .world import crosses_world_change

# XrSpaceLocationFlags: orientation and position valid, then tracked.
HEAD_VALID_AND_TRACKED = 0xF
# Per-eye times closer than this are one sample read twice.
REPEAT_NS = 1_000_000
# The default gap of the per-eye pupil and openness columns, in median periods. The tracker gives
# about one sample in seven again in place of a new one, which leaves two periods between two; this
# bridges one such repeat and never two missing samples (three periods): 35 ms at 60 Hz.
PER_EYE_GAP_PERIODS = 2.1


class Resampled(NamedTuple):
    """Values at the asked times, and which of them there are.

    The others are NaN, or 0 and False in columns that cannot hold NaN.
    """

    values: np.ndarray
    valid: np.ndarray


def linear(t_ns, values, at_ns, max_gap_ns: int, valid=None) -> Resampled:
    """Interpolates linearly, component by component."""
    values = np.asarray(values, dtype=np.float64)
    i, j, f, ok = _bracket(t_ns, at_ns, max_gap_ns, valid)
    f = f.reshape(-1, *[1] * (values.ndim - 1))
    out = np.full((len(i), *values.shape[1:]), np.nan)
    out[ok] = (values[i] * (1 - f) + values[j] * f)[ok]
    return Resampled(out, ok)


def direction(t_ns, values, at_ns, max_gap_ns: int, valid=None) -> Resampled:
    """As `linear`, for unit vectors, which keep their length."""
    out = linear(t_ns, values, at_ns, max_gap_ns, valid)
    return Resampled(out.values / np.linalg.norm(out.values, axis=1, keepdims=True), out.valid)


def slerp(t_ns, qxyzw, at_ns, max_gap_ns: int, valid=None) -> Resampled:
    """Interpolates unit quaternions (n, 4) at constant turn rate, the short way round."""
    q = np.asarray(qxyzw, dtype=np.float64)
    i, j, f, ok = _bracket(t_ns, at_ns, max_gap_ns, valid)
    a, b = q[i], q[j]
    dot = np.sum(a * b, axis=1)
    b = np.where(dot[:, None] < 0, -b, b)
    angle = np.arccos(np.clip(np.abs(dot), -1, 1))
    with np.errstate(divide="ignore", invalid="ignore"):
        wa, wb = np.sin((1 - f) * angle) / np.sin(angle), np.sin(f * angle) / np.sin(angle)
    near = angle < 1e-6  # where the sines lose their digits, a straight line is the same
    wa, wb = np.where(near, 1 - f, wa), np.where(near, f, wb)
    mixed = a * wa[:, None] + b * wb[:, None]
    out = np.full((len(i), 4), np.nan)
    out[ok] = (mixed / np.linalg.norm(mixed, axis=1, keepdims=True))[ok]
    return Resampled(out, ok)


def as_of(t_ns, values, at_ns, max_gap_ns: int, valid=None) -> Resampled:
    """The last sample at or before each time, if it is valid and not older than the gap."""
    values = np.asarray(values)
    t, at = np.asarray(t_ns, dtype=np.int64), np.asarray(at_ns, dtype=np.int64)
    i, ok = _last_at_or_before(t, at)
    ok = ok & (at - t[i] <= max_gap_ns)
    if valid is not None:
        ok &= np.asarray(valid, bool)[i]
    out = np.full((len(i), *values.shape[1:]), np.nan if values.dtype.kind == "f" else 0)
    out = out.astype(values.dtype)
    out[ok] = values[i][ok]
    return Resampled(out, ok)


def default_gap_ns(t_ns: np.ndarray, periods: float = 1.5) -> int:
    """By default one and a half median periods: wider than jitter, narrower than one missing
    sample."""
    return round(periods * float(np.median(np.diff(t_ns)))) if len(t_ns) > 1 else 0


def overlap_window(rec: Recording, labels: Iterable[str]) -> tuple[int, int] | None:
    """The time range `[start_ns, end_ns]` where every named stream has samples.

    Returns `(max(first_t_ns), min(last_t_ns))` across `labels`, or `None` if `labels` is empty,
    any named stream has no samples, or their spans do not overlap. Interior gaps inside a stream
    are preserved; check them with `resample` or `lifecycle`. Of an IMU stream it reads only the
    first and last records without deduplicating or scanning interior batches, matching
    `Recording.span_ns`.
    """
    if isinstance(labels, str):
        raise TypeError("labels must be an iterable of stream labels, not a string")
    end_times = getattr(rec, "_end_times_ns", rec.times_ns)
    times = [end_times(label) for label in labels]
    if not times or any(len(t) == 0 for t in times):
        return None
    start = int(max(np.min(t) for t in times))
    end = int(min(np.max(t) for t in times))
    return (start, end) if start <= end else None


def resample(
    rec: Recording, label: str, column: str, at_ns, max_gap_ns: int | None = None
) -> Resampled:
    """A stream's column at other times: `resample(rec, "eye_gaze", ..., rec.times_ns("rgb_cv"))`.

    Quaternions are interpolated by `slerp`, unit vectors by `direction`, other floats by `linear`
    and the rest by `as_of`. Uses the column's own times, which for the pupils, for example, are
    not those of the gaze, and its own valid flags; NaN and values that mean "unknown" are invalid
    too. `max_gap_ns` defaults to 1.5 median periods, and to `PER_EYE_GAP_PERIODS` for the
    per-eye pupil, openness and eye-in-skull columns. A column in `world` is not interpolated
    across a change of it (`world.crosses_world_change`).
    """
    table = rec.samples(label)
    values = np.asarray(table[column])
    t, valid = _placed_times_ns(rec, label, column), column_valid(rec, label, column)
    order = _once_each(t, valid) if _find(label, column)[0] else np.argsort(t, kind="stable")
    t, values, valid = t[order], values[order], valid[order]
    if max_gap_ns is None:
        periods = PER_EYE_GAP_PERIODS if _repeats(label, column) else 1.5
        max_gap_ns = default_gap_ns(t[valid] if np.sum(valid) > 1 else t, periods)
    if values.dtype.kind != "f":
        return as_of(t, values, at_ns, max_gap_ns, valid)
    if "qxyzw" in column:
        out = slerp(t, values, at_ns, max_gap_ns, valid)
    else:
        method = direction if "direction_in_" in column else linear
        out = method(t, values, at_ns, max_gap_ns, valid)
    if _in_world(column):
        # Not across a change of `world`: the samples on either side are in different spaces.
        crossed = crosses_world_change(rec, t[valid], at_ns)
        if np.any(crossed):
            values, ok = out.values.copy(), out.valid & ~crossed
            values[~ok] = np.nan
            out = Resampled(values, ok)
    return out


def _in_world(column: str) -> bool:
    """A column in `world`, whose values jump at a change of it."""
    return column.startswith("T_world_") or "_in_world" in column


# Columns that have their own time or valid flag: stream, column, time column, flag.
_COLUMNS = [
    ("eye_gaze", r"(left/|right/)(openness|eye_in_skull_xy)", r"\1geometric_timestamp_ns",
     r"\1geometric_valid"),
    ("eye_gaze", r"(left/|right/)pupil_diameter", r"\1pupil_timestamp_ns", r"\1pupil_valid"),
    ("eye_gaze", r"(left/|right/)(confidence|.*_in_head.*)", r"\1pose_timestamp_ns",
     r"\1pose_valid"),
    ("eye_gaze", r"fixation_.*", None, "fixation_valid"),
    ("eye_gaze", r"gaze_.*_in_world.*", None, "gaze_in_world_valid"),
    ("eye_gaze", r"gaze_(confidence|.*_in_head.*)", None, "gaze_valid"),
    ("gaze_behavior", r"amplitude|direction|velocity", None, "meta_valid"),
    ("gaze_behavior", r"behavior_type|onset_timestamp_ns|duration_s", None, "valid"),
    ("rendered_pose", r"T_world_.*", None, "in_world"),
    ("rgb_.*", r"T_mlworld_camera_.*", None, "pose_valid"),
    ("rgb_.*", r"intrinsics_image_size_px|focal_length_px|principal_point_px|field_of_view_deg"
     r"|distortion_.*", None, "intrinsics_valid"),
]  # fmt: skip

# Whole-number columns with a value that means "not known" (docs/format.md): stream, column, value.
# Floats say so with NaN.
_UNKNOWN = [
    ("device_status", r"plugged|thermal_status|dimmer_level|free_storage_bytes", -1),
    ("calibration", r"headset_fit|eye_calibration", 0),
]


def _repeats(label: str, column: str) -> bool:
    """A per-eye column whose samples the tracker gives again: the pupil, openness, eye in skull."""
    time = _find(label, column)[0]
    return time is not None and time.endswith(("pupil_timestamp_ns", "geometric_timestamp_ns"))


def _find(label: str, column: str) -> tuple[str | None, str | None]:
    for stream, pattern, time, flag in _COLUMNS:
        m = re.fullmatch(pattern, column)
        if m and re.fullmatch(stream, label):
            return m.expand(time) if time else None, m.expand(flag)
    return None, None


def column_times_ns(rec: Recording, label: str, column: str) -> np.ndarray:
    """The times a column's values belong to."""
    time, _ = _find(label, column)
    return rec.samples(label)[time] if time else rec.times_ns(label)


def _placed_times_ns(rec: Recording, label: str, column: str) -> np.ndarray:
    """As `column_times_ns`, but a per-eye value the tracker gave no time for (0) is placed after
    the one before it as its gaze sample is: sorted first, it would leave the samples around it to
    be bridged."""
    own = np.asarray(column_times_ns(rec, label, column), np.int64)
    missing = own == 0
    if not missing.any() or missing.all():
        return own
    gaze = np.asarray(rec.times_ns(label), np.int64)
    rows = np.arange(len(own))
    # The row before it that has a time, or the first that has one after it.
    before = np.maximum.accumulate(np.where(missing, -1, rows))
    after = np.flip(np.minimum.accumulate(np.flip(np.where(missing, len(own), rows))))
    known = np.where(before >= 0, before, after)
    return np.where(missing, own[known] + gaze - gaze[known], own)


def column_valid(rec: Recording, label: str, column: str) -> np.ndarray:
    """Which of a column's values are known: marked valid by the headset, not NaN, and not a value
    that stands for "unknown"."""
    return _flagged(rec, label, column) & _known(label, column, rec.samples(label)[column])


def _flagged(rec: Recording, label: str, column: str) -> np.ndarray:
    table = rec.samples(label)
    if label == "head_pose":
        if column.startswith("T_world_head"):
            return head_tracked(table)
        if "velocity_in_world" in column:
            # XrSpaceVelocityFlags: linear, angular.
            flag = 1 if "linear" in column else 2
            return (table["xr_result"] >= 0) & ((table["xr_velocity_flags"] & flag) != 0)
    _, flag = _find(label, column)
    return np.asarray(table[flag], bool) if flag else np.ones(len(rec.times_ns(label)), bool)


def _known(label: str, column: str, values) -> np.ndarray:
    if not isinstance(values, np.ndarray) or values.dtype.kind not in "fiub":
        return np.ones(len(values), bool)
    rows = values.reshape(len(values), -1)
    if values.dtype.kind == "f":
        return np.isfinite(rows).all(axis=1)
    for stream, pattern, unknown in _UNKNOWN:
        if stream == label and re.fullmatch(pattern, column):
            return (rows != unknown).all(axis=1)
    return np.ones(len(values), bool)


def head_tracked(table: dict) -> np.ndarray:
    """Which head poses are valid and tracked."""
    tracked = (table["xr_location_flags"] & HEAD_VALID_AND_TRACKED) == HEAD_VALID_AND_TRACKED
    return tracked & (table["xr_result"] >= 0)


def _once_each(t: np.ndarray, valid: np.ndarray) -> np.ndarray:
    """Rows in time order, with one of each per-eye sample: the tracker gives one again with the
    next gaze sample, its time the same to a microsecond or two. A valid row is kept over an
    invalid one, then the first read."""
    order = np.argsort(t, kind="stable")
    if len(t) < 2:
        return order
    sample = np.empty(len(t), np.int64)
    sample[order] = np.cumsum(np.r_[True, np.diff(t[order]) > REPEAT_NS])
    rows = np.lexsort((np.arange(len(t)), ~valid, sample))
    return rows[np.r_[True, np.diff(sample[rows]) != 0]]


def _last_at_or_before(t: np.ndarray, at: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    if len(t) == 0:
        raise ValueError("no samples")
    if np.any(np.diff(t) < 0):
        raise ValueError("the samples are not in time order")
    i = np.searchsorted(t, at, side="right") - 1
    return np.maximum(i, 0), i >= 0


def _bracket(t_ns, at_ns, max_gap_ns: int, valid):
    """The samples around each time, how far between them it lies, and whether both can be used."""
    t, at = np.asarray(t_ns, dtype=np.int64), np.asarray(at_ns, dtype=np.int64)
    ok = np.ones(len(t), bool) if valid is None else np.asarray(valid, bool)
    i, inside = _last_at_or_before(t, at)
    j = np.minimum(i + 1, len(t) - 1)
    exact = t[i] == at
    gap = t[j] - t[i]
    between = (j > i) & ok[j] & (gap <= max_gap_ns)
    f = np.where(exact, 0.0, (at - t[i]) / np.maximum(gap, 1))
    j = np.where(exact, i, j)
    return i, j, f, inside & ok[i] & (exact | between)
