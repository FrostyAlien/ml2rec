"""Resampling has known answers, and none across invalid samples and gaps."""

import numpy as np
import pytest
from conftest import without_world_changes

from ml2rec import Recording
from ml2rec.geometry import multiply
from ml2rec.sync import (
    _placed_times_ns,
    as_of,
    column_times_ns,
    linear,
    overlap_window,
    resample,
    slerp,
)
from ml2rec.world import world_change_bands_ns, world_changes

MS = 1_000_000
START = 10**18  # where a float no longer holds a nanosecond
T = START + np.array([0, 10, 20, 50, 60]) * MS
V = np.array([0.0, 1, 3, 4, 10])


def at(*ms):
    return START + np.round(np.array(ms) * MS).astype(np.int64)


def about_y(deg):
    half = np.radians(np.asarray(deg, float)) / 2
    return np.stack([0 * half, np.sin(half), 0 * half, np.cos(half)], axis=-1)


def test_linear():
    out = linear(T, V, at(0, 2.5, 10, 15, 60), max_gap_ns=10 * MS)
    assert out.valid.all()
    np.testing.assert_allclose(out.values, [0, 0.25, 1, 2, 10], atol=1e-12)


def test_linear_keeps_the_shape_of_the_values():
    v = np.stack([V, -V, 2 * V], axis=1)
    out = linear(T, v, at(5, 55), max_gap_ns=10 * MS)
    np.testing.assert_allclose(out.values, [[0.5, -0.5, 1], [7, -7, 14]])


@pytest.mark.parametrize("method", [linear, as_of])
def test_there_is_no_extrapolation_before_the_first_sample(method):
    out = method(T, V, at(-0.000001, 0), max_gap_ns=10 * MS)
    assert list(out.valid) == [False, True]
    assert np.isnan(out.values[0])


def test_linear_ends_with_the_last_sample():
    out = linear(T, V, at(60, 60.000001), max_gap_ns=10**12)
    assert list(out.valid) == [True, False]


@pytest.mark.parametrize(("max_gap_ms", "ok"), [(30, True), (29.999999, False)])
def test_nothing_is_interpolated_across_a_gap(max_gap_ms, ok):
    out = linear(T, V, at(20, 35, 50), max_gap_ns=round(max_gap_ms * MS))
    assert list(out.valid) == [True, ok, True]
    assert np.isnan(out.values[1]) != ok


def test_nothing_is_interpolated_to_or_across_an_invalid_sample():
    valid = np.array([1, 0, 1, 1, 1], bool)
    out = linear(T, V, at(0, 5, 10, 15, 20, 35), max_gap_ns=10**12, valid=valid)
    assert list(out.valid) == [True, False, False, False, True, True]
    assert np.isnan(out.values[[1, 2, 3]]).all()
    q = slerp(T, about_y(V), at(0, 5, 10, 15, 20, 35), max_gap_ns=10**12, valid=valid)
    assert list(q.valid) == list(out.valid)


def test_an_invalid_sample_may_be_nan():
    out = linear(T, [0, np.nan, 3, 4, 10], at(0, 5, 20), 10**12, valid=[1, 0, 1, 1, 1])
    np.testing.assert_array_equal(out.values, [0, np.nan, 3])


def test_slerp_turns_evenly():
    out = slerp(T[:2], about_y([0, 120]), at(0, 2.5, 5, 10), max_gap_ns=10 * MS)
    np.testing.assert_allclose(out.values, about_y([0, 30, 60, 120]), atol=1e-12)


def test_slerp_takes_the_short_way_round():
    q = np.stack([about_y(10), -about_y(30)])
    out = slerp(T[:2], q, at(5), max_gap_ns=10 * MS).values[0]
    assert abs(out @ about_y(20)) == pytest.approx(1, abs=1e-12)


def test_slerp_between_almost_equal_rotations():
    q = np.stack([about_y(10), about_y(10 + 1e-7), about_y(10 + 1e-7)])
    out = slerp(T[:3], q, at(5, 15), max_gap_ns=10 * MS).values
    np.testing.assert_allclose(out, [about_y(10), about_y(10)], atol=1e-8)
    np.testing.assert_allclose(np.linalg.norm(out, axis=1), 1, atol=1e-12)


def test_slerp_of_turns_about_different_axes():
    """Constant turn rate: the steps between equally spaced times are equal."""
    q = np.stack([about_y(20), multiply(about_y(50), np.array([0.3, 0, 0, np.sqrt(0.91)]))])
    out = slerp(T[:2], q, at(0, 2, 4, 6, 8, 10), max_gap_ns=10 * MS).values
    steps = np.abs(np.sum(out[1:] * out[:-1], axis=1))
    np.testing.assert_allclose(steps, steps[0], atol=1e-12)


def test_as_of_is_the_last_sample_that_is_not_too_old():
    out = as_of(T, np.array([5, 6, 7, 8, 9]), at(0, 9.9, 10, 30, 30.000001, 60), 10 * MS)
    assert list(out.valid) == [True, True, True, True, False, True]
    assert list(out.values) == [5, 5, 6, 7, 0, 9]
    assert out.values.dtype.kind == "i"


def test_as_of_does_not_go_past_an_invalid_sample():
    out = as_of(T, V, at(5, 15), 10**12, valid=[1, 0, 1, 1, 1])
    assert list(out.valid) == [True, False]
    assert np.isnan(out.values[1])


@pytest.mark.parametrize("method", [linear, as_of])
def test_samples_must_be_there_and_in_order(method):
    with pytest.raises(ValueError, match="order"):
        method(T[::-1], V, at(5), 10 * MS)
    with pytest.raises(ValueError, match="no samples"):
        method(T[:0], V[:0], at(5), 10 * MS)


def test_two_samples_of_one_time_count_as_the_later():
    t = START + np.array([0, 0, 10]) * MS
    out = linear(t, [1.0, 2, 4], at(0, 5), max_gap_ns=10 * MS)
    np.testing.assert_allclose(out.values, [2, 3])


@pytest.fixture
def rec(synthetic):
    return without_world_changes(Recording(synthetic))


def test_a_stream_at_its_own_times_is_itself(rec):
    for label, column in [
        ("head_pose", "T_world_head_txyz_m"),
        ("head_pose", "T_world_head_qxyzw"),
        ("eye_gaze", "gaze_direction_in_head"),
        ("imu_left_gyroscope", "angular_velocity_rad_per_s"),
        ("eye_gaze", "gaze_confidence"),
    ]:
        out = resample(rec, label, column, rec.times_ns(label))
        assert out.valid.all()
        np.testing.assert_allclose(out.values, rec.samples(label)[column], atol=1e-7)


def test_a_stream_at_anothers_times(rec):
    t, at = rec.times_ns("head_pose"), rec.times_ns("rgb_cv")
    out = resample(rec, "head_pose", "T_world_head_txyz_m", at)
    inside = (at >= t[0]) & (at <= t[-1])
    assert list(out.valid) == list(inside) and inside.sum() > 80
    x = rec.table("head_pose")["T_world_head_txyz_m"][:, 0]
    np.testing.assert_allclose(out.values[inside, 0], np.interp(at[inside], t, x), atol=1e-6)


def test_directions_keep_unit_length(rec, monkeypatch):
    g = dict(rec.table("eye_gaze"))
    g["gaze_direction_in_head"] = np.resize([[1.0, 0, 0], [0, 1, 0]], (len(g["gaze_valid"]), 3))
    monkeypatch.setitem(rec._tables, "eye_gaze", g)
    t = rec.times_ns("eye_gaze")
    out = resample(rec, "eye_gaze", "gaze_direction_in_head", (t[:-1] + t[1:]) // 2).values
    np.testing.assert_allclose(np.linalg.norm(out, axis=1), 1)


def test_quaternion_columns_turn_evenly(rec, monkeypatch):
    h = rec.table("head_pose")
    q = np.resize(about_y([0, 120]), (len(h["xr_result"]), 4))
    monkeypatch.setitem(rec._tables, "head_pose", {**h, "T_world_head_qxyzw": q})
    t = rec.times_ns("head_pose")
    quarter = t[:1] + (t[1] - t[0]) // 4
    out = resample(rec, "head_pose", "T_world_head_qxyzw", quarter).values
    np.testing.assert_allclose(out, about_y([30]), atol=1e-6)


def test_the_default_gap_is_one_and_a_half_periods(rec, monkeypatch):
    h = {k: np.delete(v, 50, axis=0) for k, v in rec.table("head_pose").items()}
    monkeypatch.setitem(rec._tables, "head_pose", h)
    t = rec.times_ns("head_pose")
    out = resample(rec, "head_pose", "T_world_head_qxyzw", t[:-1] + 5 * MS)
    assert list(np.flatnonzero(~out.valid)) == [49]
    out = resample(rec, "head_pose", "T_world_head_qxyzw", t[:-1] + 5 * MS, max_gap_ns=34 * MS)
    assert out.valid.all()


@pytest.mark.parametrize(
    ("label", "column", "flag"),
    [
        ("eye_gaze", "gaze_direction_in_head", "gaze_valid"),
        ("eye_gaze", "gaze_confidence", "gaze_valid"),
        ("eye_gaze", "gaze_direction_in_world", "gaze_in_world_valid"),
        ("eye_gaze", "fixation_point_in_head_m", "fixation_valid"),
        ("eye_gaze", "left/qxyzw_in_head", "left/pose_valid"),
        ("eye_gaze", "right/confidence", "right/pose_valid"),
        ("eye_gaze", "right/pupil_diameter", "right/pupil_valid"),
        ("eye_gaze", "left/openness", "left/geometric_valid"),
        ("eye_gaze", "left/eye_in_skull_xy", "left/geometric_valid"),
        ("gaze_behavior", "behavior_type", "valid"),
        ("gaze_behavior", "amplitude", "meta_valid"),
        ("rendered_pose", "T_world_leftview_qxyzw", "in_world"),
        ("rgb_cv", "T_mlworld_camera_txyz_m", "pose_valid"),
        ("rgb_mr", "focal_length_px", "intrinsics_valid"),
        ("rgb_cv", "distortion_k1_k2_p1_p2_k3", "intrinsics_valid"),
    ],
)
def test_each_column_has_its_flag(rec, monkeypatch, label, column, flag):
    t = rec.table(label)
    set_flag = np.ones(len(t[flag]), bool)
    bad = set_flag.copy()
    bad[40] = False
    at = np.sort(column_times_ns(rec, label, column))
    monkeypatch.setitem(rec._tables, label, {**t, flag: set_flag})
    assert resample(rec, label, column, at).valid.all()
    monkeypatch.setitem(rec._tables, label, {**t, flag: bad})
    assert list(np.flatnonzero(~resample(rec, label, column, at).valid)) == [40]


@pytest.mark.parametrize(
    ("column", "field", "value"),
    [
        ("T_world_head_txyz_m", "xr_location_flags", 3),  # valid, but not tracked
        ("T_world_head_qxyzw", "xr_location_flags", 0),
        ("T_world_head_qxyzw", "xr_result", -1),
        ("linear_velocity_in_world_m_per_s", "xr_velocity_flags", 2),
        ("angular_velocity_in_world_rad_per_s", "xr_velocity_flags", 1),
        ("angular_velocity_in_world_rad_per_s", "xr_result", -1),
    ],
)
def test_head_poses_need_their_flags(rec, monkeypatch, column, field, value):
    t = rec.table("head_pose")
    flags = {"xr_location_flags": 15, "xr_velocity_flags": 3, "xr_result": 0}
    good = {k: np.full(len(t[k]), v) for k, v in flags.items()}
    bad = {**good, field: good[field].copy()}
    bad[field][30] = value
    monkeypatch.setitem(rec._tables, "head_pose", {**t, **good})
    assert resample(rec, "head_pose", column, rec.times_ns("head_pose")).valid.all()
    monkeypatch.setitem(rec._tables, "head_pose", {**t, **bad})
    out = resample(rec, "head_pose", column, rec.times_ns("head_pose"))
    assert list(np.flatnonzero(~out.valid)) == [30]


@pytest.mark.parametrize(
    ("column", "time"),
    [
        ("left/pupil_diameter", "left/pupil_timestamp_ns"),
        ("right/openness", "right/geometric_timestamp_ns"),
        ("left/origin_in_head_m", "left/pose_timestamp_ns"),
    ],
)
def test_values_belong_to_their_own_time(rec, monkeypatch, column, time):
    """83 ms older than the gaze, read twice now and then, with a microsecond less."""
    t = rec.table("eye_gaze")
    n = len(t[time])
    times = t["tracker_timestamp_ns"] - 83 * MS
    times[1::2] = times[::2][: len(times[1::2])] - 1000
    values = np.arange(n, dtype=float) // 2
    monkeypatch.setitem(rec._tables, "eye_gaze", {**t, time: times, column: values})
    out = resample(rec, "eye_gaze", column, times[::2], max_gap_ns=50 * MS)
    np.testing.assert_array_equal(out.values, values[::2])


def test_nan_is_never_valid_or_blended(rec, monkeypatch):
    """A frame without a tracked head has NaN for it, and no flag says so."""
    v = rec.table("rgb_cv")
    head = np.repeat(np.arange(len(v["frame_number"]), dtype=float)[:, None], 3, axis=1)
    head[40] = np.nan
    monkeypatch.setitem(rec._tables, "rgb_cv", {**v, "T_world_head_txyz_m": head})
    t = rec.times_ns("rgb_cv")
    out = resample(rec, "rgb_cv", "T_world_head_txyz_m", np.r_[t[38:43], (t[39] + t[40]) // 2])
    assert list(out.valid) == [True, True, False, True, True, False]
    assert np.isfinite(out.values[out.valid]).all()


@pytest.mark.parametrize(
    ("label", "column", "unknown"),
    [
        ("device_status", "thermal_status", -1),
        ("device_status", "dimmer_level", -1),
        ("device_status", "battery_percent", np.nan),
        ("calibration", "eye_calibration", 0),
    ],
)
def test_unknown_values_are_not_valid(rec, monkeypatch, label, column, unknown):
    s = rec.table(label)
    t = s["capture_timestamp_ns"][0] + np.array([0, 1, 2]) * 1000 * MS
    values = np.array([2, unknown, 3], dtype=s[column].dtype)
    table = {k: np.repeat(v, 3, axis=0) for k, v in s.items()}
    monkeypatch.setitem(rec._tables, label, {**table, "capture_timestamp_ns": t, column: values})
    out = resample(rec, label, column, np.r_[t, t[1] + 500 * MS])
    assert list(out.valid) == [True, False, True, False]


def test_a_sample_read_again_counts_once(rec, monkeypatch):
    """Each pupil sample comes three times, a microsecond apart, once marked invalid."""
    t = rec.table("eye_gaze")
    n = len(t["left/pupil_timestamp_ns"])
    k = np.arange(n) // 3
    first = t["tracker_timestamp_ns"][::3] - 83 * MS
    times = first[k] + np.resize([0, 1000, -1000], n)
    valid = np.resize([True, False, True], n)
    values = k.astype(float)
    columns = {"left/pupil_timestamp_ns": times, "left/pupil_valid": valid}
    monkeypatch.setitem(rec._tables, "eye_gaze", {**t, **columns, "left/pupil_diameter": values})
    half_way = (first[:-1] + first[1:]) // 2
    out = resample(rec, "eye_gaze", "left/pupil_diameter", np.r_[first[:-1] + 1000, half_way])
    assert out.valid.all()
    np.testing.assert_allclose(out.values, np.r_[k[::3][:-1], k[::3][:-1] + 0.5], atol=1e-3)


@pytest.mark.parametrize("column", ["left/pupil_diameter", "right/openness"])
def test_a_per_eye_column_bridges_one_repeat_and_not_two(rec, monkeypatch, column):
    """Samples every 16.7 ms, with one missing (33.3 ms) and then two missing (50 ms)."""
    time = (
        "left/pupil_timestamp_ns"
        if column.startswith("left/pupil")
        else "right/geometric_timestamp_ns"
    )
    t = rec.table("eye_gaze")
    n = len(t[time])
    start = int(t["tracker_timestamp_ns"][0])
    step = 1e9 / 60
    k = np.arange(n, dtype=float)
    k[20:] += 1  # one sample missing after the 20th
    k[40:] += 2  # two after the 40th
    times = (start + k * step).astype(np.int64)
    columns = {time: times, column: k.copy()}
    monkeypatch.setitem(rec._tables, "eye_gaze", {**t, **columns})
    one = (times[19] + times[20]) // 2
    two = (times[39] + times[40]) // 2
    out = resample(rec, "eye_gaze", column, np.array([one, two]))
    assert list(out.valid) == [True, False]
    assert resample(rec, "eye_gaze", "gaze_confidence", np.array([one])).valid.all()


def test_an_eye_value_without_a_time_keeps_its_place(rec, monkeypatch):
    """An invalid pupil sample with time 0 is not sorted first: the samples around it are not
    bridged."""
    t = rec.table("eye_gaze")
    times = np.asarray(t["left/pupil_timestamp_ns"]).copy()
    valid = np.asarray(t["left/pupil_valid"]).copy()
    valid[:] = True
    times[30], valid[30] = 0, False
    columns = {"left/pupil_timestamp_ns": times, "left/pupil_valid": valid}
    monkeypatch.setitem(rec._tables, "eye_gaze", {**t, **columns})
    gaze = rec.times_ns("eye_gaze")
    placed = _placed_times_ns(rec, "eye_gaze", "left/pupil_diameter")[30]
    assert placed == times[29] + gaze[30] - gaze[29]
    out = resample(rec, "eye_gaze", "left/pupil_diameter", np.array([(times[29] + times[31]) // 2]))
    assert not out.valid.any()


def test_a_pose_in_world_is_not_interpolated_across_a_change_of_it(synthetic):
    rec = Recording(synthetic)
    ((start, end),) = world_change_bands_ns(rec)
    t = rec.times_ns("head_pose")
    at = (t[:-1] + t[1:]) // 2
    crossing = (t[:-1] <= end) & (t[1:] >= start)
    assert crossing.sum() >= 2
    for column in ("T_world_head_txyz_m", "T_world_head_qxyzw"):
        out = resample(rec, "head_pose", column, at)
        assert list(np.flatnonzero(~out.valid)) == list(np.flatnonzero(crossing)), column
        assert np.isnan(out.values[crossing]).all()
    assert (
        not resample(rec, "head_pose", "angular_velocity_in_world_rad_per_s", at)
        .valid[crossing]
        .any()
    )
    # What is not in `world` is.
    g = rec.times_ns("eye_gaze")
    mid = (g[:-1] + g[1:]) // 2
    near = (mid >= start) & (mid <= end)
    assert near.any() and resample(rec, "eye_gaze", "gaze_direction_in_head", mid).valid[near].all()


def test_the_band_of_a_change_starts_a_head_pose_query_before_it(synthetic):
    rec = Recording(synthetic)
    changes = world_changes(rec)
    delay = round(rec.configuration("head_pose")["query_delay_s"] * 1e9)
    ((start, end),) = world_change_bands_ns(rec)
    assert start == min(changes.change_t_ns[0], changes.t_ns[0]) - delay
    assert end == max(changes.change_t_ns[0], changes.t_ns[0])


def test_overlap_window_intersects_stream_spans(rec, monkeypatch):
    cv = rec.table("rgb_cv")
    mr = rec.table("rgb_mr")
    t_cv = START + np.array([100, 200, 900]) * MS  # includes a 700 ms interior gap
    t_mr = START + np.array([300, 500, 700]) * MS
    monkeypatch.setitem(rec._tables, "rgb_cv", {**cv, "capture_timestamp_ns": t_cv})
    monkeypatch.setitem(rec._tables, "rgb_mr", {**mr, "capture_timestamp_ns": t_mr})
    # Accepts generators as well as sequences, and preserves interior gaps.
    window = overlap_window(rec, (label for label in ("rgb_cv", "rgb_mr")))
    assert window == (int(t_mr[0]), int(t_mr[-1]))
    assert type(window[0]) is int and type(window[1]) is int
    assert overlap_window(rec, ["rgb_cv"]) == (int(t_cv[0]), int(t_cv[-1]))


def test_overlap_window_handles_touching_disjoint_empty_and_invalid_labels(rec, monkeypatch):
    cv = rec.table("rgb_cv")
    mr = rec.table("rgb_mr")
    # Single-timestamp touch is a valid zero-width overlap.
    t_cv = START + np.array([100, 300]) * MS
    t_mr = START + np.array([300, 500]) * MS
    monkeypatch.setitem(rec._tables, "rgb_cv", {**cv, "capture_timestamp_ns": t_cv})
    monkeypatch.setitem(rec._tables, "rgb_mr", {**mr, "capture_timestamp_ns": t_mr})
    assert overlap_window(rec, ["rgb_cv", "rgb_mr"]) == (int(t_cv[-1]), int(t_mr[0]))

    monkeypatch.setitem(
        rec._tables, "rgb_mr", {**mr, "capture_timestamp_ns": START + np.array([301, 500]) * MS}
    )
    assert overlap_window(rec, ["rgb_cv", "rgb_mr"]) is None

    monkeypatch.setitem(
        rec._tables, "rgb_mr", {**mr, "capture_timestamp_ns": np.zeros(0, dtype=np.int64)}
    )
    assert overlap_window(rec, ["rgb_cv", "rgb_mr"]) is None
    assert overlap_window(rec, []) is None

    # Unknown label still fails loudly even after an empty stream, and bare str is rejected.
    with pytest.raises(KeyError):
        overlap_window(rec, ["rgb_mr", "no_such_stream"])
    with pytest.raises(TypeError):
        overlap_window(rec, "rgb_cv")


def test_overlap_window_reads_only_the_ends_of_an_imu_stream(synthetic):
    rec = Recording(synthetic)
    imu = "imu_left_gyroscope"
    window = overlap_window(rec, [imu])
    assert imu not in rec._tables and imu not in rec._samples
    t = Recording(synthetic).times_ns(imu)
    assert window == (int(t.min()), int(t.max()))
    g = rec.times_ns("eye_gaze")
    start, end = int(max(t.min(), g.min())), int(min(t.max(), g.max()))
    assert start < end
    assert overlap_window(rec, [imu, "eye_gaze"]) == (start, end)
