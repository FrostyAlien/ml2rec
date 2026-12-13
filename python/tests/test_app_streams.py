"""App streams, from the C# builder's declarations and bytes (registry/app_stream_cases.json)
through the native core into a file, and back out of it."""

import csv
import json
import subprocess

import numpy as np
import pytest
from conftest import REPO, WRITER

from ml2rec.check import check
from ml2rec.export import export_tables
from ml2rec.reader import Recording
from ml2rec.resolver import app_field_type, estimates, resolve
from ml2rec.session import Session

CASES = json.loads((REPO / "registry/app_stream_cases.json").read_text())


@pytest.fixture(scope="module")
def recorded(tmp_path_factory):
    """recording.vrs, which a sleep ended, and recording_2.vrs after it; each holds every record."""
    if not WRITER.exists():
        pytest.skip(f"build the native host target first ({WRITER} missing)")
    from synthetic_clips import write_packets

    d = tmp_path_factory.mktemp("apps")
    write_packets(d / "cv.bin", 90, gop=30)
    cases = REPO / "registry/app_stream_cases.json"
    first, second = d / "recording.vrs", d / "recording_2.vrs"
    common = [d / "cv.bin", "30", "--app", cases]
    subprocess.run([WRITER, first, *common, "--sleep"], check=True, capture_output=True)
    later = ["--after-s", "4", "--continues", "recording.vrs"]
    subprocess.run([WRITER, second, *common, *later], check=True, capture_output=True)
    return d


def expected(label: str, name: str) -> list:
    return [r["values"][name] for r in CASES["records"][label]]


@pytest.mark.parametrize("label", ["app_trial_state", "app_extremes"])
def test_every_field_reads_back_exactly_with_its_type(recorded, label):
    rec = Recording(recorded / "recording.vrs")
    s = rec.samples(label)
    for field in CASES["app_streams"][label]["fields"]:
        name, kind = field["name"], field["type"]
        values = s[name]
        if kind.startswith("f32["):
            assert values.dtype == np.float32 and values.shape == (2, int(kind[4:-1])), name
        else:
            assert values.dtype == np.dtype(app_field_type(kind)), name
        assert values.tolist() == expected(label, name), name


def test_the_64_bit_extremes_keep_their_types(recorded):
    s = Recording(recorded / "recording.vrs").samples("app_extremes")
    assert s["u64"].dtype == np.uint64 and int(s["u64"][1]) == 2**64 - 1
    assert s["i64"].dtype == np.int64 and int(s["i64"][0]) == -(2**63)
    assert s["f32"].dtype == np.float32 and s["f32"][1] == np.finfo(np.float32).max
    assert s["u8"].dtype == np.uint8 and s["i16"].dtype == np.int16


def test_records_are_in_time_order_and_stamped(recorded):
    rec = Recording(recorded / "recording.vrs")
    for label in CASES["app_streams"]:
        t = rec.times_ns(label)
        assert len(t) == 2 and np.all(np.diff(t) > 0)
        assert rec.stream(label).is_app and not rec.stream(label).in_span


def test_a_sleeps_files_join_with_the_same_declarations(recorded):
    session = Session(recorded)
    for label in CASES["app_streams"]:
        joined = session.samples(label)
        assert len(joined["capture_timestamp_ns"]) == 4
        for field in CASES["app_streams"][label]["fields"]:
            assert joined[field["name"]].tolist() == expected(label, field["name"]) * 2


def test_check_judges_an_app_stream_by_its_declared_rate(recorded):
    result = check(recorded / "recording_2.vrs")
    by = {r.label: r for r in result.streams}
    assert by["app_trial_state"].status == "PASS"  # an event stream
    extremes = by["app_extremes"]  # 30 Hz declared, 2 records: the app owns its rate
    assert extremes.status == "WARN", extremes.messages
    assert not any(m.startswith("FAIL") for m in extremes.messages)
    assert not any("app_" in m for m in result.messages), result.messages  # expected, and there


def test_a_counted_drop_or_a_record_out_of_order_fails(recorded, monkeypatch):
    rec_path = recorded / "recording_2.vrs"
    original = Recording.final_counts

    def dropped(self):
        counts = original(self)
        counts["app_trial_state"] = {**counts["app_trial_state"], "frames_dropped": 1}
        return counts

    monkeypatch.setattr(Recording, "final_counts", dropped)
    r = {x.label: x for x in check(rec_path).streams}["app_trial_state"]
    assert "FAIL: core dropped 1 of 2 records" in r.messages


def test_each_app_stream_is_exported_with_its_arrays_flattened(recorded, tmp_path):
    rec = Recording(recorded / "recording.vrs")
    export_tables(rec, tmp_path, streams=list(CASES["app_streams"]))
    with open(tmp_path / "app_trial_state.csv") as f:
        rows = list(csv.DictReader(f))
    assert [rows[0][f"target_in_world_m_{k}"] for k in range(3)] == ["1.5", "-2.0", "3.25"]
    with open(tmp_path / "app_extremes.csv") as f:
        rows = list(csv.DictReader(f))
    assert rows[1]["u64"] == str(2**64 - 1)
    assert rows[0]["samples_1"] == "0.125"


def test_the_resolver_passes_them_through_and_estimates_their_bytes():
    plain = resolve({"version": 1, "streams": {}})
    with_apps = resolve({"version": 1, "streams": {}, "app_streams": CASES["app_streams"]})
    assert with_apps["app_streams"] == CASES["app_streams"]
    extra = estimates(with_apps)["bytes_per_second"] - estimates(plain)["bytes_per_second"]
    assert extra == pytest.approx(30 * (66 + 8))  # the event stream counts 0


def test_the_viewer_plots_each_field(recorded, tmp_path):
    pytest.importorskip("rerun")
    from test_view import logged, scalars

    from ml2rec import view as view_module

    rec = Recording(recorded / "recording.vrs")
    view_module.view(rec, save=tmp_path / "out.rrd", streams=["app_extremes"])
    out = logged(tmp_path / "out.rrd")
    assert scalars(out["/plots/app_extremes/i32"]).tolist() == expected("app_extremes", "i32")
    assert len(out["/plots/app_extremes/samples"]["static"]["SeriesLines:names"][0]) == 2


def test_a_missing_record_of_a_periodic_stream_is_listed_with_the_drops(
    recorded, monkeypatch, tmp_path
):
    original = Recording.times_ns

    def spaced(self, label):
        if label != "app_extremes":
            return original(self, label)
        return np.array([0, 1, 2, 4, 5], np.int64) * (10**9 // 30) + 10**12  # one missing at 30 Hz

    monkeypatch.setattr(Recording, "times_ns", spaced)
    result = check(recorded / "recording.vrs")
    r = {x.label: x for x in result.streams}["app_extremes"]
    assert r.gap_drops == 1 and len(r.gaps) == 1 and r.gaps[0].missing_samples == 1
    result.write(tmp_path)
    assert "app_extremes" in (tmp_path / "drops.csv").read_text()


def test_a_field_named_file_exports_to_npz(tmp_path):
    from ml2rec.export import _write_npz

    _write_npz(tmp_path / "x.npz", {"file": np.arange(3, dtype=np.uint16), "t": np.zeros(3)})
    with np.load(tmp_path / "x.npz") as z:
        assert z["file"].tolist() == [0, 1, 2] and z["file"].dtype == np.uint16


def test_a_time_ahead_before_a_sleep_is_still_found_in_the_session(recorded, monkeypatch):
    """A record stamped ahead of now, then a sleep: the next file begins before that time."""
    session = Session(recorded)
    first, second = session.recordings[0], session.recordings[1]
    ahead = int(first.times_ns("app_trial_state")[-1])
    original = Recording.times_ns
    monkeypatch.setattr(
        Recording,
        "times_ns",
        lambda self, label: original(self, label) - (4 * 10**9 if self is second else 0),
    )
    assert int(second.times_ns("app_trial_state")[0]) < ahead
    found = session.get("app_trial_state", ahead)
    assert found.recording is first and found.t_ns == ahead


def test_estimates_leave_out_a_field_the_core_will_refuse():
    bad = {
        "app_x": {
            "rate_hz": 10,
            "fields": [{"name": "a", "type": "bad"}, {"name": "b", "type": "u8"}],
        }
    }
    resolved = resolve({"version": 1, "streams": {}, "app_streams": bad})
    plain = estimates(resolve({"version": 1, "streams": {}}))["bytes_per_second"]
    assert estimates(resolved)["bytes_per_second"] - plain == pytest.approx(10 * (1 + 8))
