"""The health check fails recordings that lost a stream, not only ones with gaps."""

import json

import numpy as np
import pytest

from ml2rec import check as check_module
from ml2rec.check import check
from ml2rec.lifecycle import app_gaps
from ml2rec.reader import Recording, VideoStream


def with_table(monkeypatch, label, edit):
    original = Recording.table
    monkeypatch.setattr(
        Recording,
        "table",
        lambda self, lab: edit(original(self, lab)) if lab == label else original(self, lab),
    )


def keep_rows(table, rows):
    return {k: [v[i] for i in rows] if isinstance(v, list) else v[rows] for k, v in table.items()}


def keep(table, mask):
    return keep_rows(table, np.flatnonzero(mask))


def with_events(monkeypatch, events):
    """Adds events, each (t_ns, kind, name, payload_json), to the recording's own."""

    def edit(t):
        added = {
            "capture_timestamp_ns": np.array([e[0] for e in events], np.int64),
            "kind": np.array([e[1] for e in events], np.int64),
            "name": [e[2] for e in events],
            "payload_json": [e[3] for e in events],
        }
        added["record_timestamp_s"] = added["capture_timestamp_ns"] * 1e-9
        added["write_timestamp_ns"] = added["capture_timestamp_ns"]
        added["span_id"] = np.zeros(len(events), np.int64)
        joined = {
            k: v + added[k] if isinstance(v, list) else np.concatenate([v, added[k]])
            for k, v in t.items()
        }
        return keep_rows(joined, np.argsort(joined["capture_timestamp_ns"], kind="stable"))

    with_table(monkeypatch, "events", edit)


TIME_OF = {
    "head_pose": "capture_timestamp_ns",
    "eye_gaze": "tracker_timestamp_ns",
    "gaze_behavior": "capture_timestamp_ns",
}


GYROSCOPE = "imu_left_gyroscope"


def result(path, label):
    return {r.label: r for r in check(path).streams}[label]


@pytest.mark.parametrize("part", [0.15, 0.5, 0.9])
def test_a_recording_that_was_cut_off_fails(synthetic, tmp_path, part):
    data = synthetic.read_bytes()
    cut = tmp_path / "cut.vrs"
    cut.write_bytes(data[: int(len(data) * part)])
    result = check(cut)
    assert result.status == "FAIL"
    assert any("not stopped cleanly" in m for m in result.messages)


@pytest.mark.parametrize("label", ["head_pose", "eye_gaze", "rgb_mr", "time_XR_TIME"])
def test_a_stream_with_records_missing_from_the_file_fails(synthetic, monkeypatch, label):
    with_table(monkeypatch, label, lambda t: keep(t, np.arange(len(t["record_timestamp_s"])) > 0))
    r = result(synthetic, label)
    assert r.status == "FAIL"
    assert any("samples written" in m for m in r.messages)


@pytest.mark.parametrize("label", ["eye_gaze", "rgb_mr", GYROSCOPE])
def test_a_stream_that_the_counters_list_and_the_file_lacks_fails(synthetic, monkeypatch, label):
    streams = Recording(synthetic).streams
    monkeypatch.setattr(Recording, "streams", [s for s in streams if s.label != label])
    found = check(synthetic)
    r = {s.label: s for s in found.streams}[label]
    assert found.status == r.status == "FAIL"
    assert any("not in the file" in m for m in r.messages)
    assert label in check_module.format_result(found)


def test_the_statistics_are_not_a_missing_stream(synthetic):
    assert "stats" not in {s.label for s in check(synthetic).streams}


@pytest.mark.parametrize(("step_ms", "warns"), [(-60000, True), (11, True), (2, False)])
def test_a_clock_that_steps_warns(synthetic, monkeypatch, step_ms, warns):
    def edit(t):
        late = np.arange(len(t["record_timestamp_s"])) >= 2
        return {**t, "domain_timestamp_ns": t["domain_timestamp_ns"] + late * step_ms * 1_000_000}

    with_table(monkeypatch, "time_REALTIME", edit)
    r = result(synthetic, "time_REALTIME")
    assert any("clock stepped" in m for m in r.messages) == warns
    assert any("neighbours" in m for m in r.messages) != warns


def unity_pairs(monkeypatch, wrong_ms):
    """Twenty pairs of Unity's clock, a second apart; `wrong_ms` is added to their offsets."""

    def edit(t):
        n = 20
        t = keep_rows(t, np.zeros(n, int))
        mono = t["monotonic_timestamp_ns"] + np.arange(n) * 1_000_000_000
        other = mono + 5 * 10**9 + np.rint(np.asarray(wrong_ms) * 1e6).astype(np.int64)
        return {**t, "monotonic_timestamp_ns": mono, "domain_timestamp_ns": other}

    with_table(monkeypatch, "time_UNITY_REALTIME", edit)


@pytest.mark.parametrize("late", [0, 7, 19])
def test_one_late_unity_pair_is_no_step(synthetic, monkeypatch, late):
    unity_pairs(monkeypatch, (np.arange(20) == late) * -40.0)
    r = result(synthetic, "time_UNITY_REALTIME")
    assert not any(m.startswith("WARN") for m in r.messages), r.messages
    assert any("1 single pairs are off by up to 40.0 ms" in m for m in r.messages)


@pytest.mark.parametrize("at", [2, 10, 18])
def test_a_step_of_unitys_clock_warns(synthetic, monkeypatch, at):
    unity_pairs(monkeypatch, (np.arange(20) >= at) * 40.0)
    r = result(synthetic, "time_UNITY_REALTIME")
    assert any("clock stepped 1 times, by up to 40 ms" in m for m in r.messages)


def drifting_clock(monkeypatch, error_ns):
    """Twenty pairs of a clock that gains 50 us a second; one pair is wrong."""

    def edit(t):
        n = 20
        t = keep_rows(t, np.zeros(n, int))
        mono = t["monotonic_timestamp_ns"] + np.arange(n) * 1_000_000_000
        wrong = (np.arange(n) == 7) * error_ns
        other = mono + 10**18 + np.arange(n) * 50_000 + wrong
        return {**t, "monotonic_timestamp_ns": mono, "domain_timestamp_ns": other}

    with_table(monkeypatch, "time_REALTIME", edit)


@pytest.mark.parametrize(
    ("error_ms", "level", "worst"), [(0, "PASS", 0), (1.9, "PASS", 1.9), (-2.1, "WARN", 2.1)]
)
def test_a_pair_that_does_not_fit_its_neighbours_warns(
    synthetic, monkeypatch, error_ms, level, worst
):
    drifting_clock(monkeypatch, round(error_ms * 1e6))
    messages = [m for m in result(synthetic, "time_REALTIME").messages if "neighbours" in m]
    median = "0.0000 ms in the median"
    assert messages == [
        f"{level}: a pair differs from its neighbours by {median}, {worst:.4f} ms at most"
    ]


def test_two_pairs_have_no_residual(synthetic, monkeypatch):
    with_table(monkeypatch, "time_REALTIME", lambda t: keep_rows(t, np.arange(2)))
    assert not any("neighbours" in m for m in result(synthetic, "time_REALTIME").messages)


def test_a_stream_with_only_its_first_and_last_sample_fails(synthetic, monkeypatch):
    with_table(
        monkeypatch,
        "head_pose",
        lambda t: keep(t, np.isin(np.arange(n := len(t["record_timestamp_s"])), [0, n - 1])),
    )
    r = result(synthetic, "head_pose")
    assert any("samples missing" in m for m in r.messages)


def with_imu_samples(monkeypatch, edit, label=GYROSCOPE):
    """`edit` changes the stream's columns, one row per sample; the records keep their sizes."""

    def edit_table(t):
        ends = np.cumsum([len(v) for v in t["capture_timestamp_ns"]])[:-1]
        keys = [k for k in t if k not in ("record_timestamp_s", "arrival_timestamp_ns")]
        flat = {k: np.concatenate(t[k]) for k in keys}
        return {**t, **{k: np.split(v, ends) for k, v in edit(flat).items()}}

    with_table(monkeypatch, label, edit_table)


def set_times(edit):
    """An edit of both times by `edit(array)`."""
    times = ("capture_timestamp_ns", "capture_mltime_ns")
    return lambda t: {**t, **{k: edit(t[k].copy()) for k in times}}


def repeat(i, of):
    def edit(t):
        out = {k: v.copy() for k, v in t.items()}
        for v in out.values():
            v[i] = v[of]
        return out

    return edit


@pytest.mark.parametrize("index", [500, 3047])  # the last is the newest of the recording
def test_an_imu_sample_given_again_is_there_once_and_passes(synthetic, monkeypatch, index):
    with_imu_samples(monkeypatch, repeat(index, 260))
    r = result(synthetic, GYROSCOPE)
    assert (r.status, r.out_of_order) == ("PASS", 0)
    assert any("gave 1 old sample again" in m for m in r.messages)
    assert not any("samples written" in m for m in r.messages)
    samples = Recording(synthetic).samples(GYROSCOPE)
    assert len(samples["capture_mltime_ns"]) == r.samples - 1
    assert np.all(np.diff(samples["capture_mltime_ns"]) > 0)


def test_several_imu_samples_given_again_warn(synthetic, monkeypatch):
    def edit(t):
        return repeat(900, 260)(repeat(700, 200)(t))

    with_imu_samples(monkeypatch, edit)
    r = result(synthetic, GYROSCOPE)
    assert r.status == "WARN"
    assert any("gave 2 old samples again" in m for m in r.messages)


def test_the_samples_of_a_record_that_is_only_a_repeat_hide_none(synthetic, monkeypatch):
    """Its time is old, so it is read ahead of the batch that it repeats."""
    original = Recording(synthetic).samples(GYROSCOPE)
    n = len(original["capture_mltime_ns"])

    def edit_table(t):
        # One more record, with sample 260 alone, after the first 8 records.
        cut = sum(len(v) for v in t["capture_timestamp_ns"][:8])
        assert cut < 260
        out = {k: list(v) if isinstance(v, list) else v for k, v in t.items()}
        for k in ("capture_timestamp_ns", "capture_mltime_ns", "angular_velocity_rad_per_s"):
            out[k] = list(t[k])
            out[k].insert(8, np.concatenate(t[k])[260:261])
        out["arrival_timestamp_ns"] = np.insert(t["arrival_timestamp_ns"], 8, 0)
        out["record_timestamp_s"] = np.insert(t["record_timestamp_s"], 8, 0.0)
        return out

    with_table(monkeypatch, GYROSCOPE, edit_table)
    assert len(Recording(synthetic).samples(GYROSCOPE)["capture_mltime_ns"]) == n
    r = result(synthetic, GYROSCOPE)
    assert (r.out_of_order, r.gap_drops) == (0, 0)


def test_one_imu_time_in_the_future_hides_no_sample_and_fails(synthetic, monkeypatch):
    def jump(v):
        v[1000] += 10_000_000_000
        return v

    with_imu_samples(monkeypatch, set_times(jump))
    samples = Recording(synthetic).samples(GYROSCOPE)
    assert len(samples["capture_mltime_ns"]) == result(synthetic, GYROSCOPE).samples
    assert result(synthetic, GYROSCOPE).out_of_order == 1
    assert result(synthetic, GYROSCOPE).status == "FAIL"


def test_imu_batches_out_of_order_fail(synthetic, monkeypatch):
    def swap(v):
        v[[24, 25, 26, 27, 28, 29, 30, 31]] = v[[0, 1, 2, 3, 4, 5, 6, 7]]
        v[:8] = v[24:32].copy() + 24 * 976562
        return v

    with_imu_samples(monkeypatch, set_times(swap))
    assert result(synthetic, GYROSCOPE).status == "FAIL"


def test_imu_samples_missing_inside_a_batch_count(synthetic, monkeypatch):
    period = round(1e9 / 1024)
    with_imu_samples(monkeypatch, set_times(lambda v: v + 3 * period * (np.arange(len(v)) >= 100)))
    r = result(synthetic, GYROSCOPE)
    assert (r.status, r.gap_drops, r.nominal_rate_hz) == ("WARN", 3, 1024)
    (gap,) = r.gaps
    t = Recording(synthetic).samples(GYROSCOPE)["capture_timestamp_ns"]
    assert (gap.last_sample_ns, gap.next_sample_ns, gap.missing_samples) == (t[99], t[100], 3)


def test_one_imu_sample_missing_without_a_repeat_warns(synthetic, monkeypatch):
    period = round(1e9 / 1024)
    with_imu_samples(monkeypatch, set_times(lambda v: v + period * (np.arange(len(v)) >= 100)))
    r = result(synthetic, GYROSCOPE)
    assert (r.status, r.gap_drops) == ("WARN", 1)


def test_an_uneven_conversion_of_imu_times_is_no_gap(synthetic, monkeypatch):
    """A step between batches shows in the converted times only."""

    def step(t):
        late = (np.arange(len(t["capture_timestamp_ns"])) // 24) % 7 == 3
        return {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + late * 600_000}

    with_imu_samples(monkeypatch, step)
    assert result(synthetic, GYROSCOPE).status == "PASS"


@pytest.mark.parametrize("shift_ms", [5, -600])
def test_imu_times_that_do_not_fit_their_arrival_fail(synthetic, monkeypatch, shift_ms):
    with_imu_samples(
        monkeypatch,
        lambda t: {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + shift_ms * 1_000_000},
    )
    r = result(synthetic, GYROSCOPE)
    assert r.status == "FAIL"
    assert any("arrived" in m for m in r.messages)


def set_values(label, edit):
    key = "acceleration_m_per_s2" if "accel" in label else "angular_velocity_rad_per_s"
    return lambda t: {**t, key: edit(t[key].copy())}


def make_nan(v):
    v[7, 2] = np.nan
    return v


def freeze(v):
    v[:, 1] = v[0, 1]
    return v


@pytest.mark.parametrize("label", ["imu_left_gyroscope", "imu_right_accelerometer"])
@pytest.mark.parametrize(
    ("edit", "message"),
    [(make_nan, "no finite value"), (freeze, "y axis never changes"), (lambda v: v * 0, "axis")],
)
def test_imu_values_that_cannot_be_right_fail(synthetic, monkeypatch, label, edit, message):
    with_imu_samples(monkeypatch, set_values(label, edit), label)
    r = result(synthetic, label)
    assert r.status == "FAIL"
    assert any(message in m for m in r.messages)


def test_an_accelerometer_without_gravity_warns(synthetic, monkeypatch):
    label = "imu_right_accelerometer"
    with_imu_samples(monkeypatch, set_values(label, lambda v: v * 0.1), label)
    r = result(synthetic, label)
    assert r.status == "WARN"
    assert any("without gravity" in m for m in r.messages)


def test_imu_values_of_real_recordings_pass(synthetic):
    assert result(synthetic, "imu_right_accelerometer").status == "PASS"
    assert result(synthetic, GYROSCOPE).status == "PASS"


@pytest.mark.parametrize("key", ["angular_velocity_rad_per_s", "capture_mltime_ns"])
def test_an_imu_stream_without_a_column_fails(synthetic, monkeypatch, key):
    with_table(monkeypatch, GYROSCOPE, lambda t: {k: v for k, v in t.items() if k != key})
    r = result(synthetic, GYROSCOPE)
    assert r.status == "FAIL"
    assert any("cannot be read" in m for m in r.messages)


def test_imu_columns_of_different_lengths_fail(synthetic, monkeypatch):
    def cut(t):
        return {
            **t,
            "angular_velocity_rad_per_s": [v[:-1] for v in t["angular_velocity_rad_per_s"]],
        }

    with_table(monkeypatch, GYROSCOPE, cut)
    assert any("cannot be read" in m for m in result(synthetic, GYROSCOPE).messages)


def test_the_imu_samples_are_kept_once(synthetic):
    """An IMU record holds many samples: its table would hold them all a second time."""
    rec = Recording(synthetic)
    thresholds = check_module.load_thresholds()
    source = check_module.source_states(rec)[GYROSCOPE]
    r = check_module.check_stream(rec, GYROSCOPE, thresholds, rec.final_counts(), source=source)
    assert r.status == "PASS" and r.samples == len(rec.samples(GYROSCOPE)["capture_mltime_ns"])
    assert GYROSCOPE not in rec._tables


def test_an_imu_stream_without_records_fails(synthetic, monkeypatch):
    with_table(monkeypatch, GYROSCOPE, lambda t: {"record_timestamp_s": np.zeros(0)})
    assert "FAIL: no data records" in result(synthetic, GYROSCOPE).messages


def test_only_the_last_stats_record_says_clean_stop(synthetic):
    marks = Recording(synthetic).table("stats")["clean_stop"]
    assert list(marks) == [False] * (len(marks) - 1) + [True]


def test_a_recording_without_streams_fails(synthetic, monkeypatch):
    monkeypatch.setattr(Recording, "streams", [])
    assert check(synthetic).status == "FAIL"


def test_rates_come_from_the_recording(synthetic):
    rates = {r.label: r.nominal_rate_hz for r in check(synthetic).streams}
    assert rates["eye_gaze"] == rates["head_pose"] == 60
    assert rates["rgb_cv"] == 30
    assert all(rate == 1 for label, rate in rates.items() if label.startswith("time_"))


def test_a_stream_without_records_fails(synthetic, monkeypatch):
    with_table(monkeypatch, "eye_gaze", lambda t: {"record_timestamp_s": np.zeros(0)})
    r = result(synthetic, "eye_gaze")
    assert r.status == "FAIL"
    assert any("no data records" in m for m in r.messages)
    assert check(synthetic).status == "FAIL"


@pytest.mark.parametrize("label", ["rgb_cv", "eye_gaze", "head_pose"])
@pytest.mark.parametrize("part", ["start", "end"])
def test_a_stream_that_misses_the_start_or_the_end_fails(synthetic, monkeypatch, label, part):
    limit = 0.5  # the synthetic recording is only 3 s long
    thresholds = {**check_module.load_thresholds(), "edge_missing_s": limit}

    def edit(t):
        s = t["record_timestamp_s"]
        half = (s[0] + s[-1]) / 2
        return keep(t, s >= half if part == "start" else s <= half)

    with_table(monkeypatch, label, edit)
    r = {x.label: x for x in check(synthetic, thresholds).streams}[label]
    assert r.status == "FAIL"
    assert any(("starts" if part == "start" else "ends") in m for m in r.messages)


@pytest.mark.parametrize(("seconds", "warns"), [(2, False), (5, True), (-5, True)])
def test_time_pairs_alone_warn_and_make_no_missing_end(synthetic, monkeypatch, seconds, warns):
    """While the cameras close slowly, for example. The other streams lost nothing."""

    def edit(t):
        more = np.arange(1, abs(seconds) + 1) * 10**9
        keys = ("monotonic_timestamp_ns", "domain_timestamp_ns")
        if seconds > 0:
            longer = {k: np.append(t[k], t[k][-1] + more) for k in keys}
        else:
            longer = {k: np.append(t[k][0] - more[::-1], t[k]) for k in keys}
        s = np.zeros(len(longer[keys[0]]))
        return {**t, **longer, "record_timestamp_s": s}

    with_table(monkeypatch, "time_XR_TIME", edit)
    found = check(synthetic)
    assert not any("ends" in m or "starts" in m for r in found.streams for m in r.messages)
    assert any("only the time pairs" in m for m in found.messages) == warns
    assert found.status == "FAIL"  # the counters say that the file had fewer pairs


@pytest.mark.parametrize("every_frame", [False, True])
def test_video_that_breaks_between_keyframes_fails(synthetic, monkeypatch, every_frame):
    original = VideoStream.packet
    monkeypatch.setattr(
        VideoStream,
        "packet",
        lambda self, i: original(self, i) if i % 30 == 0 or self.label != "rgb_cv" else b"broken",
    )
    r = {s.label: s for s in check(synthetic, every_frame=every_frame).streams}
    assert r["rgb_cv"].status == "FAIL"
    assert any("does not decode in 3 of 3 groups" in m for m in r["rgb_cv"].messages)
    assert r["rgb_mr"].status == "PASS"


def test_every_frame_finds_damage_the_sample_misses(synthetic, monkeypatch):
    thresholds = {**check_module.load_thresholds(), "decoded_groups": 1}
    original = VideoStream.packet
    monkeypatch.setattr(
        VideoStream,
        "packet",
        lambda self, i: original(self, i) if (self.label, i) != ("rgb_cv", 70) else b"broken",
    )
    sample = {s.label: s for s in check(synthetic, thresholds).streams}["rgb_cv"]
    full = {s.label: s for s in check(synthetic, thresholds, every_frame=True).streams}["rgb_cv"]
    assert (sample.status, full.status) == ("PASS", "FAIL")


def without(monkeypatch, label, missing, n=2000):
    """The recording's stream, made n samples long, without some of them."""

    def edit(t):
        rows = np.arange(n) % len(t["record_timestamp_s"])
        times = int(t[TIME_OF[label]][0]) + np.rint(np.arange(n) * 1e9 / 60).astype(np.int64)
        t = {k: [v[i] for i in rows] if isinstance(v, list) else v[rows] for k, v in t.items()}
        return keep({**t, TIME_OF[label]: times}, ~np.isin(np.arange(n), missing))

    with_table(monkeypatch, label, edit)


def gap_messages(r):
    return [m for m in r.messages if "samples missing" in m]


def test_one_missing_head_pose_is_a_warning(synthetic, monkeypatch):
    """Even in a recording so long that it is a tiny part."""
    without(monkeypatch, "head_pose", [50])
    r = result(synthetic, "head_pose")
    assert r.gap_drops == 1
    assert gap_messages(r) == ["WARN: 1 samples missing (0.1%)"]


@pytest.mark.parametrize("label", ["eye_gaze", "gaze_behavior"])
@pytest.mark.parametrize(
    ("missing", "n", "warns"),
    [
        ([50], 180, False),  # one in three seconds
        ([50, 90], 2000, True),
        ([50, 51], 36000, True),  # in a row: not the tracker
        (list(range(100, 30000, 4500)), 36000, False),  # 7 in ten minutes
        (list(range(100, 30000, 3500)), 36000, True),  # 9
    ],
)
def test_a_few_skips_of_the_eye_tracker_pass(synthetic, monkeypatch, label, missing, n, warns):
    without(monkeypatch, label, missing, n)
    r = result(synthetic, label)
    assert r.gap_drops == len(missing)
    assert bool(gap_messages(r)) == warns


def test_a_late_sample_is_no_drop(synthetic, monkeypatch):
    def edit(t):
        late = np.arange(len(t["record_timestamp_s"])) == 50
        return {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + late * 6_000_000}

    with_table(monkeypatch, "head_pose", edit)
    r = result(synthetic, "head_pose")
    assert (r.gap_drops, r.gaps) == (0, [])


def test_settings_without_gap_factors_by_stream_work(synthetic):
    thresholds = check_module.load_thresholds()
    del thresholds["gap_factor_by_stream"]
    assert check(synthetic, thresholds).status == check(synthetic).status


def test_gaze_behavior_may_be_a_little_late(synthetic, monkeypatch):
    def edit(t):
        late = np.arange(len(t["record_timestamp_s"])) == 50
        return {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + late * 7_000_000}

    with_table(monkeypatch, "gaze_behavior", edit)
    assert result(synthetic, "gaze_behavior").gap_drops == 0


def test_the_recordings_own_rate_comes_first(synthetic):
    thresholds = check_module.load_thresholds()
    thresholds["nominal_rate_hz"] = {"head_pose": 30, "gaze_behavior": 60}
    rates = {r.label: r.nominal_rate_hz for r in check(synthetic, thresholds).streams}
    assert rates["head_pose"] == 60
    assert rates["gaze_behavior"] == 60


@pytest.mark.parametrize(
    ("label", "dropped", "gap", "warns"),
    [
        ("rgb_cv", 1, False, False),
        ("rgb_cv", 2, False, True),
        ("rgb_cv", 1, True, True),
        ("eye_gaze", 1, False, True),
    ],
)
def test_a_video_may_lose_one_frame_at_an_end(synthetic, monkeypatch, label, dropped, gap, warns):
    counts = Recording(synthetic).final_counts()
    counts[label]["frames_dropped"] = dropped
    monkeypatch.setattr(Recording, "final_counts", lambda self: counts)
    if gap:
        with_table(
            monkeypatch, label, lambda t: keep(t, np.arange(len(t["record_timestamp_s"])) != 40)
        )
    r = result(synthetic, label)
    assert r.native_dropped == dropped
    assert any("core dropped" in m for m in r.messages) == warns


def test_the_frames_written_before_their_poses_are_counted(synthetic):
    counts = Recording(synthetic).final_counts()
    assert counts["rgb_cv"]["frames_without_poses"] == 0
    assert counts[GYROSCOPE]["frames_without_poses"] == 0
    assert counts["rgb_cv"]["frames_input_busy"] == 0
    assert counts[GYROSCOPE]["frames_input_busy"] == 0


def test_check_says_how_many_frames_were_written_before_their_poses(synthetic, monkeypatch):
    counts = Recording(synthetic).final_counts()
    counts["rgb_cv"]["frames_without_poses"] = 7
    counts["rgb_cv"]["frames_input_busy"] = 3
    monkeypatch.setattr(Recording, "final_counts", lambda self: counts)
    r = result(synthetic, "rgb_cv")
    assert "PASS: 7 frames were written before their poses were looked up" in r.messages
    assert "PASS: 3 frames were dropped with no free encoder input buffer" in r.messages


def test_thresholds_are_version_2(synthetic):
    assert check(synthetic).thresholds_version == 2


@pytest.mark.parametrize(
    ("rate_hz", "fails"), [(29.51, False), (29.49, True), (30.0, False), (28.0, True)]
)
def test_video_below_29_5_frames_per_second_fails(synthetic, monkeypatch, rate_hz, fails):
    def edit(t):
        n = 1 + int(80 * rate_hz)
        t = keep_rows(t, np.arange(n) % 90)
        return {
            **t,
            "capture_timestamp_ns": t["capture_timestamp_ns"][0]
            + np.rint(np.arange(n) * 1e9 / rate_hz).astype(np.int64),
        }

    with_table(monkeypatch, "rgb_cv", edit)
    r = result(synthetic, "rgb_cv")
    assert any("frames/s" in m and m.startswith("FAIL") for m in r.messages) == fails


@pytest.mark.parametrize(("seconds", "short"), [(59, True), (61, False)])
def test_a_clip_under_a_minute_has_looser_limits(synthetic, monkeypatch, seconds, short):
    n = 60 * seconds
    missing = np.arange(100, 100 + int(0.07 * n))
    without(monkeypatch, "head_pose", missing, n)
    assert (gap_messages(result(synthetic, "head_pose"))[0][:4] == "WARN") == short


def test_a_few_frames_have_no_rate(synthetic, monkeypatch):
    """The jitter of two intervals says nothing."""

    def edit(t):
        t = keep(t, np.arange(90) < 3)
        return {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + np.arange(3) * 2_200_000}

    with_table(monkeypatch, "rgb_cv", edit)
    assert not any("frames/s" in m for m in result(synthetic, "rgb_cv").messages)


def test_every_short_limit_is_looser():
    t = check_module.load_thresholds()
    short = t["short_clip"]["limits"]
    assert short["drop_fraction_fail"] > t["drop_fraction_fail"]
    assert short["video_min_rate_fraction"] < t["video_min_rate_fraction"]
    assert short["valid_fraction"].keys() == t["valid_fraction"].keys()
    for name, limits in t["valid_fraction"].items():
        assert short["valid_fraction"][name]["warn"] < limits["warn"]
        assert short["valid_fraction"][name]["fail"] == limits["fail"]


def test_the_app_frame_rate_is_reported_and_never_judged(synthetic, monkeypatch):
    def edit(t):
        late = np.cumsum(np.isin(np.arange(len(t["record_timestamp_s"])), [20, 50, 51]))
        return {**t, "capture_timestamp_ns": t["capture_timestamp_ns"] + late * 8_400_000}

    with_table(monkeypatch, "unity_frame", edit)  # three frames of 25.07 ms
    r = result(synthetic, "unity_frame")
    assert r.status == "PASS"
    t = Recording(synthetic).table("unity_frame")["capture_timestamp_ns"]
    rate = (len(t) - 1) / (t[-1] - t[0]) * 1e9
    assert r.messages == [f"PASS: {rate:.2f} app frames/s, 3 longer than 25 ms"]


def test_the_usable_gaze_rate_is_reported(synthetic, monkeypatch):
    with_table(monkeypatch, "eye_gaze", lambda t: changed(t, gaze_confidence=[2, 1, 1, 1, 0]))
    r = result(synthetic, "eye_gaze")
    assert any("PASS: 48." in m and "usable gaze samples/s" in m for m in r.messages)


@pytest.mark.parametrize("side", ["left", "right"])
@pytest.mark.parametrize(
    ("size", "valid", "warns"),
    [
        (0.25, True, True),
        (0.0005, True, True),
        (np.nan, True, True),
        (0.25, False, False),
        (0.0015, True, False),
        (0.009, True, False),
    ],
)
def test_impossible_pupils_marked_valid_warn(synthetic, monkeypatch, side, size, valid, warns):
    def edit(t):
        d, v = t[f"{side}/pupil_diameter"].copy(), t[f"{side}/pupil_valid"].copy()
        d[30], v[30] = size, valid
        return {**t, f"{side}/pupil_diameter": d, f"{side}/pupil_valid": v}

    with_table(monkeypatch, "eye_gaze", edit)
    r = result(synthetic, "eye_gaze")
    assert r.status == ("WARN" if warns else "PASS")
    assert any(f"1 of {r.samples} valid {side} pupil" in m for m in r.messages) == warns


def test_settings_without_short_clips_work(synthetic):
    thresholds = check_module.load_thresholds()
    del thresholds["short_clip"]
    assert check(synthetic, thresholds).status == check(synthetic).status


def test_a_complete_stream_has_no_edge_message(synthetic):
    assert not any(
        "starts" in m or "ends" in m for r in check(synthetic).streams for m in r.messages
    )


@pytest.mark.parametrize("colour", [(3, 3, 3), (0, 135, 0)])  # black, and black with no chroma
def test_blank_video_fails(synthetic, monkeypatch, colour):
    blank = np.full((480, 640, 3), colour, np.uint8)
    monkeypatch.setattr(VideoStream, "frame", lambda self, i: blank)
    r = result(synthetic, "rgb_cv")
    assert r.status == "FAIL"
    assert any("blank" in m for m in r.messages)


def test_video_that_is_blank_after_the_start_fails(synthetic, monkeypatch):
    original = VideoStream.frame
    black = np.zeros((480, 640, 3), np.uint8)
    monkeypatch.setattr(
        VideoStream, "frame", lambda self, i: black if i >= 15 else original(self, i)
    )
    assert result(synthetic, "rgb_cv").status == "FAIL"


def changed(table, **columns):
    n = len(table["record_timestamp_s"])
    return {**table, **{k: np.resize(v, n) for k, v in columns.items()}}


@pytest.mark.parametrize(
    "label,columns",
    [
        ("eye_gaze", {"gaze_valid": False}),
        ("eye_gaze", {"gaze_confidence": 0}),
        ("eye_gaze", {"poses_xr_result": -1}),
        ("head_pose", {"xr_location_flags": 0}),
        ("head_pose", {"xr_location_flags": 3}),
        ("head_pose", {"xr_result": -1}),
        ("rgb_cv", {"capture_time_source": 1, "intrinsics_valid": False, "pose_valid": True}),
        ("rgb_cv", {"capture_time_source": 1, "intrinsics_valid": True, "pose_valid": False}),
    ],
)
def test_a_stream_without_valid_samples_fails(synthetic, monkeypatch, label, columns):
    with_table(monkeypatch, label, lambda t: changed(t, **columns))
    r = result(synthetic, label)
    assert r.status == "FAIL"
    assert any("0.0% of the samples have" in m for m in r.messages)


def test_some_invalid_samples_are_a_warning(synthetic, monkeypatch):
    with_table(monkeypatch, "eye_gaze", lambda t: changed(t, gaze_valid=[True, False]))
    r = result(synthetic, "eye_gaze")
    assert r.status == "WARN"


@pytest.mark.parametrize("label,column", [("rgb_cv", "arrival"), ("eye_gaze", "query")])
@pytest.mark.parametrize("seconds", [-1.5, 1.5])
def test_times_far_from_the_arrival_fail(synthetic, monkeypatch, label, column, seconds):
    key = f"{column}_timestamp_ns"
    with_table(
        monkeypatch,
        label,
        lambda t: {
            **changed(t, capture_time_source=1, intrinsics_valid=True, pose_valid=True),
            key: np.asarray(t["record_timestamp_s"] * 1e9 + seconds * 1e9, np.int64),
        },
    )
    r = result(synthetic, label)
    assert r.status == "FAIL"
    assert any("arrived before" in m for m in r.messages)


def test_frames_with_only_the_sensor_timestamp_are_a_warning(synthetic, monkeypatch):
    with_table(
        monkeypatch,
        "rgb_cv",
        lambda t: {
            **changed(t, capture_time_source=[1, 2], intrinsics_valid=True, pose_valid=True),
            "arrival_timestamp_ns": t["capture_timestamp_ns"] + 30_000_000,
        },
    )
    r = result(synthetic, "rgb_cv")
    assert r.status == "WARN"
    assert any("sensor's timestamp" in m for m in r.messages)


def test_a_video_record_that_does_not_follow_the_one_before_fails(synthetic, monkeypatch):
    mask = np.arange(90) != 40
    with_table(monkeypatch, "rgb_cv", lambda t: keep(t, mask))
    assert any("do not follow" in m for m in result(synthetic, "rgb_cv").messages)


def test_one_dark_picture_is_not_blank_video(synthetic, monkeypatch):
    original = VideoStream.frame
    monkeypatch.setattr(
        VideoStream,
        "frame",
        lambda self, i: np.zeros((480, 640, 3), np.uint8) if i == 0 else original(self, i),
    )
    assert not any("blank" in m for m in result(synthetic, "rgb_cv").messages)


def test_video_that_cannot_be_decoded_fails(synthetic, monkeypatch):
    def broken(self, i):
        raise RuntimeError("decoder produced no picture")

    monkeypatch.setattr(VideoStream, "frame", broken)
    r = result(synthetic, "rgb_cv")
    assert r.status == "FAIL"
    assert any("decode" in m for m in r.messages)


def with_tags(monkeypatch, rec_tags):
    original = Recording.file_tags.func
    tags = property(lambda self: {**original(self), **rec_tags})
    monkeypatch.setattr(Recording, "file_tags", tags)


def config_of(path):
    return dict(Recording(path).config)


def test_a_stream_that_was_to_be_recorded_and_is_not_there_fails(synthetic, monkeypatch):
    config = config_of(synthetic)
    config["streams"] = {**config["streams"], "rendered_pose_2": {}}
    with_tags(monkeypatch, {"config_json": json.dumps(config)})
    r = check(synthetic)
    assert r.status == "FAIL"
    assert "FAIL: rendered_pose_2 was to be recorded and is not in the file" in r.messages


def test_a_stream_that_was_not_to_be_recorded_warns(synthetic, monkeypatch):
    config = config_of(synthetic)
    config["streams"] = {k: v for k, v in config["streams"].items() if k != "head_pose"}
    with_tags(monkeypatch, {"config_json": json.dumps(config)})
    r = check(synthetic)
    assert r.status == "WARN"
    assert "WARN: head_pose is in the file and was not to be recorded" in r.messages


@pytest.mark.parametrize("tag", ["consent", "protocol_id"])
def test_a_recording_without_consent_warns(synthetic, monkeypatch, tag):
    with_tags(monkeypatch, {tag: ""})
    r = check(synthetic)
    assert r.status == "WARN"
    assert f"WARN: no {tag} in the file's tags" in r.messages


@pytest.mark.parametrize(
    "key,value,message",
    [
        ("headset_fit", 3, "the headset fit was bad at some time"),
        ("eye_calibration", 2, "the eye calibration was coarse at some time"),
        ("eye_calibration", 0, "the eye calibration was unknown at some time"),
    ],
)
def test_a_bad_fit_or_calibration_warns(synthetic, monkeypatch, key, value, message):
    with_table(monkeypatch, "calibration", lambda t: {**t, key: np.full_like(t[key], value)})
    r = result(synthetic, "calibration")
    assert r.status == "WARN"
    assert any(message in m for m in r.messages)


def calibration_states(monkeypatch, seconds, values):
    def edit(t):
        n = len(values)
        t = keep_rows(t, np.zeros(n, int))
        time = t["capture_timestamp_ns"] + np.rint(np.asarray(seconds) * 1e9).astype(np.int64)
        return {**t, "capture_timestamp_ns": time, "eye_calibration": np.asarray(values)}

    with_table(monkeypatch, "calibration", edit)


@pytest.mark.parametrize(
    ("seconds", "values", "warns"),
    [
        ([0, 0.4, 5], [0, 3, 3], False),
        ([0, 0.2, 0.9], [0, 0, 3], False),
        ([0, 1.5], [0, 3], True),
        ([0, 5], [0, 0], True),
        ([0, 0.4, 5], [0, 3, 0], True),
    ],
)
def test_unknown_before_the_first_state_is_no_warning(
    synthetic, monkeypatch, seconds, values, warns
):
    calibration_states(monkeypatch, seconds, values)
    r = result(synthetic, "calibration")
    assert any("calibration was unknown" in m for m in r.messages) == warns


def test_a_state_with_no_name_warns_with_its_number(synthetic, monkeypatch):
    calibration_states(monkeypatch, [0, 1], [3, 7])
    messages = result(synthetic, "calibration").messages
    assert "WARN: the eye calibration was 7 at some time" in messages


def test_rates_come_from_the_recording_then_from_the_registry(synthetic):
    rates = {r.label: r.nominal_rate_hz for r in check(synthetic).streams}
    assert rates["head_pose"] == 60 and rates["rgb_cv"] == 30  # their configuration records
    assert rates["gaze_behavior"] == 60 and rates["device_status"] == 0.2  # the registry
    assert rates["unity_frame"] is None


def test_frames_without_the_link_between_the_worlds_warn(synthetic, monkeypatch):
    def edit(t):
        n = len(t["capture_timestamp_ns"])
        pose = np.zeros((n, 4))
        pose[:27] = np.nan
        return {
            **t,
            "capture_time_source": np.ones(n, np.int64),
            "capture_mltime_ns": np.ones(n, np.int64),
            "intrinsics_valid": np.ones(n, bool),
            "pose_valid": np.ones(n, bool),
            "T_world_head_qxyzw": pose,
            "T_mlworld_head_qxyzw": np.zeros((n, 4)),
        }

    with_table(monkeypatch, "rgb_cv", edit)
    r = result(synthetic, "rgb_cv")
    assert any(
        "only 70.0% of the samples have the head's pose in both worlds" in m for m in r.messages
    )


def test_tells_a_camera_that_the_file_did_not_wait_for(synthetic, monkeypatch):
    end = Recording(synthetic).span_ns[1]
    payload = '{"stream": "rgb_mr", "waited_s": 2.000}'
    with_events(monkeypatch, [(end, 4, "camera_still_closing", payload)])
    found = check(synthetic)
    assert "PASS: the file did not wait for rgb_mr's camera to close (2 s)" in found.messages


def test_a_stream_late_for_its_first_sample_warns(synthetic, monkeypatch):
    begin = Recording(synthetic).span_ns[0]
    payload = '{"stream": "rgb_cv", "waited_s": 5.000}'
    with_events(monkeypatch, [(begin + 5_000_000_000, 4, "first_sample_late", payload)])
    found = check(synthetic)  # the added event alone makes the counts disagree, so no status here
    assert "WARN: rgb_cv gave no sample in its first 5 s" in found.messages


@pytest.mark.parametrize(
    ("statuses", "said"),
    [
        ((2, 3), "PASS: the headset reached thermal status 3 (severe) while recording"),
        (
            (2, 5),
            "WARN: the headset reached thermal status 5 (emergency) while recording; "
            "capture went on",
        ),
    ],
)
def test_a_hot_headset_is_told(synthetic, monkeypatch, statuses, said):
    begin, end = Recording(synthetic).span_ns
    events = [
        (
            begin + (end - begin) * (i + 1) // 3,
            4,
            "thermal_alert" if s < 5 else "thermal_emergency",
            f'{{"thermal_status": {s}}}',
        )
        for i, s in enumerate(statuses)
    ]
    with_events(monkeypatch, events)
    found = check(synthetic)  # the added events alone make the counts disagree, so no status here
    assert said in found.messages
    assert sum("thermal status" in m for m in found.messages) == 1


def test_a_video_that_did_not_reach_its_end_warns(synthetic, monkeypatch):
    end = Recording(synthetic).span_ns[1]
    with_events(monkeypatch, [(end, 4, "video_not_drained", '{"stream": "rgb_mr"}')])
    found = check(synthetic)  # the added event alone makes the counts disagree, so no status here
    assert (
        "WARN: rgb_mr's encoder did not end its stream at the stop, so its last frames may be "
        "missing" in found.messages
    )


OFF_S = (0.4, 1.6)  # the headset off the head, before the app's gaps in the synthetic file


def off_the_head(monkeypatch, synthetic):
    """The headset off the head for OFF_S; returns those times in ns."""
    t0 = int(Recording(synthetic).table("calibration")["capture_timestamp_ns"][0])
    off = [t0 + round(s * 1e9) for s in OFF_S]

    def edit(t):
        t = keep_rows(t, np.zeros(3, int))
        return {
            **t,
            "capture_timestamp_ns": np.asarray([t0, *off], np.int64),
            "headset_fit": np.asarray([2, 1, 2]),
        }

    with_table(monkeypatch, "calibration", edit)
    with_written(monkeypatch, "calibration", lambda n: 3)
    return off


def with_written(monkeypatch, label, written):
    """The core's count of the samples it wrote of a stream, changed by `written(count)`."""
    counts = Recording.final_counts

    def changed(self):
        self.table(label)  # what the test's own table edits learn
        out = counts(self)
        out[label] = {**out[label], "frames_written": written(out[label]["frames_written"])}
        return out

    monkeypatch.setattr(Recording, "final_counts", changed)


def gaze_off(t, off):
    time = t["tracker_timestamp_ns"]
    return (time >= off[0]) & (time < off[1])


def test_invalid_gaze_off_the_head_is_expected(synthetic, monkeypatch):
    off = off_the_head(monkeypatch, synthetic)
    with_table(
        monkeypatch, "eye_gaze", lambda t: {**t, "gaze_valid": t["gaze_valid"] & ~gaze_off(t, off)}
    )
    found = check(synthetic)
    gaze = {r.label: r for r in found.streams}["eye_gaze"]
    assert gaze.status == "PASS", gaze.messages
    assert "PASS: off the head for 1.2 s: the gaze there is not judged" in gaze.messages
    calibration = {r.label: r for r in found.streams}["calibration"]
    assert calibration.status == "PASS", calibration.messages


def without_samples(monkeypatch, label, drop):
    """Takes samples out of a stream and out of the counters the core wrote, as if never written."""
    dropped = []

    def edit(t):
        mask = drop(t)
        dropped.append(int(np.sum(mask)))
        return keep(t, ~mask)

    with_table(monkeypatch, label, edit)
    with_written(monkeypatch, label, lambda n: n - dropped[-1])


@pytest.mark.parametrize("off", [True, False])
def test_a_gaze_gap_off_the_head_is_expected(synthetic, monkeypatch, off):
    times = off_the_head(monkeypatch, synthetic) if off else None
    if not off:
        t0 = int(Recording(synthetic).table("calibration")["capture_timestamp_ns"][0])
        times = [t0 + round(s * 1e9) for s in OFF_S]
    without_samples(monkeypatch, "eye_gaze", lambda t: gaze_off(t, times))
    r = result(synthetic, "eye_gaze")
    if off:
        assert (r.status, r.gap_drops, r.expected_gaps) == ("PASS", 0, 1), r.messages
        assert r.expected_gap_s == pytest.approx(1.2, abs=0.05)
        assert r.measured_rate_hz == pytest.approx(60, rel=0.05)
    else:
        assert r.gap_drops > 60 and r.expected_gaps == 0
        assert r.status == "FAIL"


def pause_of(synthetic):
    rec = Recording(synthetic)
    return next(g for g in app_gaps(rec) if g.what == "pause")


@pytest.mark.parametrize("in_the_pause", [True, False])
def test_samples_missing_while_the_app_was_paused_are_an_expected_gap(
    synthetic, monkeypatch, in_the_pause
):
    pause = pause_of(synthetic)
    shift = 0 if in_the_pause else -1_300_000_000  # as long, earlier, outside every gap

    def drop(t):
        time = t["capture_timestamp_ns"]
        return (time > pause.begin_ns + shift) & (time < pause.end_ns + shift)

    without_samples(monkeypatch, "head_pose", drop)
    found = check(synthetic)
    r = {s.label: s for s in found.streams}["head_pose"]
    if in_the_pause:
        assert (r.status, r.gap_drops, r.expected_gaps) == ("PASS", 0, 1), r.messages
        assert "PASS: the app was paused for 0.2 s: an expected gap" in found.messages
    else:
        assert r.gap_drops >= 5 and r.expected_gaps == 0


def test_a_stream_that_ends_at_a_pause_that_lasts_to_the_end_passes(synthetic, monkeypatch):
    with_table(monkeypatch, "events", lambda t: keep(t, np.asarray(t["name"]) != "resume"))
    pause = pause_of(synthetic)
    without_samples(monkeypatch, "head_pose", lambda t: t["capture_timestamp_ns"] > pause.begin_ns)
    r = result(synthetic, "head_pose")
    assert not any("before the recording" in m for m in r.messages), r.messages


def test_a_recording_that_a_sleep_ended_warns_and_is_whole(synthetic, monkeypatch):
    def slept(t):
        reasons = np.asarray(t["end_reason"]).copy()
        reasons[-1] = 2
        return {**t, "end_reason": reasons}

    with_table(monkeypatch, "stats", slept)
    with_table(
        monkeypatch,
        "events",
        lambda t: {
            **t,
            "payload_json": [
                '{"asleep_s": 61.250}' if n == "resume" else p
                for n, p in zip(t["name"], t["payload_json"], strict=True)
            ],
        },
    )
    found = check(synthetic)
    assert Recording(synthetic).end_reason == "sleep"
    assert "WARN: ended by a sleep of the device after 61.2 s asleep; the file is whole" in (
        found.messages
    )
    assert found.status == "WARN"
    assert not any(m.startswith("FAIL") for m in found.messages)


def test_a_recording_that_storage_ended_warns_and_is_whole(synthetic, monkeypatch):
    def ran_out(t):
        reasons = np.asarray(t["end_reason"]).copy()
        reasons[-1] = 3
        return {**t, "end_reason": reasons}

    with_table(monkeypatch, "stats", ran_out)
    end = Recording(synthetic).span_ns[1]
    with_events(monkeypatch, [(end, 4, "storage_low", '{"free_bytes": 67108864}')])
    found = check(synthetic)  # the added event alone makes the counts disagree, so no status here
    assert Recording(synthetic).end_reason == "storage_low"
    assert "WARN: ended because free storage ran out (64 MiB left); the file is whole" in (
        found.messages
    )


@pytest.mark.parametrize("in_the_pause", [True, False])
def test_imu_samples_missing_in_a_pause_are_an_expected_gap(synthetic, monkeypatch, in_the_pause):
    """The IMU's gaps are measured in MLTime, here 8 s ahead of the recording's clock, which the
    pause is on."""
    pause = pause_of(synthetic)
    shift = 0 if in_the_pause else -1_300_000_000  # as long, earlier, outside every gap
    dropped = []

    def edit(t):
        first = np.array([v[0] for v in t["capture_timestamp_ns"]])
        last = np.array([v[-1] for v in t["capture_timestamp_ns"]])
        gone = (first > pause.begin_ns + shift) & (last < pause.end_ns + shift)
        sizes = np.array([len(v) for v in t["capture_timestamp_ns"]])
        dropped.append(int(sizes[gone].sum()))
        ahead = np.array([v + 8_000_000_000 for v in t["capture_mltime_ns"]], dtype=object)
        return keep({**t, "capture_mltime_ns": ahead}, ~gone)

    with_table(monkeypatch, GYROSCOPE, edit)
    with_written(monkeypatch, GYROSCOPE, lambda n: n - dropped[-1])
    r = result(synthetic, GYROSCOPE)
    assert dropped[-1] > 100
    if in_the_pause:
        assert (r.gap_drops, r.expected_gaps) == (0, 1), r.messages
    else:
        assert r.gap_drops > 100 and r.expected_gaps == 0


@pytest.mark.parametrize("label", ["events", "calibration", "world_space"])
def test_a_record_of_its_own_that_was_dropped_fails(synthetic, monkeypatch, label):
    counts = Recording(synthetic).final_counts()
    counts[label]["frames_dropped"] = 1
    monkeypatch.setattr(Recording, "final_counts", lambda self: counts)
    r = result(synthetic, label)
    assert (r.status, r.native_dropped) == ("FAIL", 1)
    assert "FAIL: core dropped 1 records, each one of its own" in r.messages


def test_stream_kinds_come_from_the_registry():
    from ml2rec.resolver import load_registry

    kinds = {name: check_module.stream_kind(name) for name in load_registry()["streams"]}
    assert {n for n, k in kinds.items() if k == "event"} == {"calibration", "events", "world_space"}
    assert set(kinds.values()) == {"event", "periodic"}


def test_an_event_stream_out_of_time_order_fails(synthetic, monkeypatch):
    def edit(t):
        time = np.asarray(t["capture_timestamp_ns"]).copy()
        time[[0, -1]] = time[[-1, 0]]
        return {**t, "capture_timestamp_ns": time}

    with_table(monkeypatch, "events", edit)
    assert any("records out of time order" in m for m in result(synthetic, "events").messages)


def test_the_video_rules_follow_the_stream_not_its_columns(synthetic, monkeypatch):
    def edit(t):
        n = len(t["capture_timestamp_ns"])
        return {
            **t,
            "intrinsics_valid": np.zeros(n, bool),
            "capture_time_source": np.ones(n, np.uint8),
        }

    with_table(monkeypatch, "head_pose", edit)
    assert not any("intrinsics" in m for m in result(synthetic, "head_pose").messages)


def test_the_recorders_own_events_after_the_end_make_no_missing_end(synthetic, monkeypatch):
    """A camera that closes slowly: the recorder says so after every stream ended."""
    end = Recording(synthetic).span_ns[1]
    payload = '{"stream": "rgb_mr", "waited_s": 5.000}'
    with_events(monkeypatch, [(end + 5_000_000_000, 4, "camera_still_closing", payload)])
    found = check(synthetic)
    assert not any("ends" in m for r in found.streams for m in r.messages)
