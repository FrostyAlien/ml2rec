"""tools/compare_recordings.py finds what changed between two recordings."""

import subprocess
import sys

import pytest
from conftest import REPO, WRITER
from synthetic_clips import write_packets

from ml2rec.reader import Recording

sys.path.insert(0, str(REPO / "tools"))
from compare_recordings import compare, describe, main, stored_layouts  # noqa: E402


@pytest.fixture(scope="module")
def one_video(tmp_path_factory, synthetic):
    """Like `synthetic`, but without the MR stream and with the CV stream at half its rate."""
    d = tmp_path_factory.mktemp("one_video")
    write_packets(d / "cv.bin", 45, gop=30)
    out = d / "one.vrs"
    subprocess.run([WRITER, out, d / "cv.bin", "15"], check=True, capture_output=True)
    return out


def test_a_recording_equals_itself(synthetic):
    assert compare(describe(synthetic), describe(synthetic)) == []


def test_a_missing_stream_and_another_rate_are_found(synthetic, one_video):
    differences = compare(describe(synthetic), describe(one_video))
    assert "rgb_mr: id: 214-2 -> absent" in differences
    assert "rgb_cv: 30.00 records/s -> 15.00 records/s" in differences
    assert "rgb_cv: configuration nominal_rate_hz: 30.0 -> 15.0" in differences


def test_stream_summary_uses_records_per_second(monkeypatch, capsys):
    monkeypatch.setattr(sys, "argv", ["compare_recordings", "before", "after"])
    monkeypatch.setattr("compare_recordings.describe", lambda path: ({}, {"imu": (20, 10.0)}))
    assert main() == 0
    cell = "20 records, 10.00 records/s"
    assert f"imu: {cell} -> {cell}" in capsys.readouterr().out


def test_another_field_type_is_found(synthetic, tmp_path):
    data = synthetic.read_bytes()
    before = b'"frame_number","type":"DataPieceValue<uint64_t>"'
    assert data.count(before) == 2  # CV and MR
    changed = tmp_path / "changed.vrs"
    changed.write_bytes(data.replace(before, before.replace(b"uint64_t", b"uint32_t"), 1))
    a, b = stored_layouts(synthetic), stored_layouts(changed)
    different = [k for k in a if a[k] != b[k]]
    assert different == ["rgb_cv: Data:2:0 frame_number"]


def test_every_stream_has_its_layouts(synthetic):
    labels = {k.split(":")[0] for k in stored_layouts(synthetic)}
    assert labels == {s.label for s in Recording(synthetic).streams}


def test_ignored_names_are_skipped(synthetic, one_video):
    ignore = ["rgb_", "stats", "config_json"]
    differences = compare(describe(synthetic), describe(one_video), 1, ignore)
    assert differences == []
