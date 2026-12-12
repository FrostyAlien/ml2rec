"""A session folder that went on after a sleep, read as one timeline."""

import json
import subprocess

import numpy as np
import pytest
from conftest import WRITER

from ml2rec import cli
from ml2rec.check import check
from ml2rec.reader import Recording
from ml2rec.session import Session, recording_files
from ml2rec.sync import overlap_window


@pytest.fixture(scope="session")
def slept(tmp_path_factory):
    """recording.vrs, which a sleep ended, and recording_2.vrs, which goes on from it 4 s later."""
    if not WRITER.exists():
        pytest.skip(f"build the native host target first ({WRITER} missing)")
    from synthetic_clips import write_packets

    d = tmp_path_factory.mktemp("slept")
    write_packets(d / "cv.bin", 90, gop=30)
    first, second = d / "recording.vrs", d / "recording_2.vrs"
    subprocess.run([WRITER, first, d / "cv.bin", "30", "--sleep"], check=True, capture_output=True)
    extra = ["--after-s", "4", "--continues", "recording.vrs"]
    subprocess.run([WRITER, second, d / "cv.bin", "30", *extra], check=True, capture_output=True)
    recordings = [
        {"file": "recording.vrs", "status": "ended_by_sleep", "asleep_s": 30.0},
        {"file": "recording_2.vrs", "continues": "recording.vrs", "status": "complete"},
    ]
    (d / "session.json").write_text(json.dumps({"version": 2, "recordings": recordings}))
    return d


def test_finds_the_files_in_order(slept, tmp_path):
    assert [p.name for p in recording_files(slept)] == ["recording.vrs", "recording_2.vrs"]
    for name in ("recording_10.vrs", "recording_2.vrs", "recording.vrs", "recording.vrs_1"):
        (tmp_path / name).touch()
    names = [p.name for p in recording_files(tmp_path)]
    assert names == ["recording.vrs", "recording_2.vrs", "recording_10.vrs"]


def test_the_next_file_says_what_it_continues(slept):
    assert Recording(slept / "recording_2.vrs").file_tags["continues_file"] == "recording.vrs"
    assert Recording(slept / "recording.vrs").end_reason == "sleep"


def test_reads_every_file_as_one_stream(slept):
    session = Session(slept)
    first, second = session.recordings
    gaze = session.table("eye_gaze")["tracker_timestamp_ns"]
    assert len(gaze) == len(first.times_ns("eye_gaze")) + len(second.times_ns("eye_gaze"))
    assert np.all(np.diff(gaze) > 0)
    assert len(session.samples("imu_left_gyroscope")["capture_timestamp_ns"]) > 2000
    t = second.times_ns("head_pose")[10]
    sample = session.get("head_pose", int(t))
    assert sample.recording is second and sample.t_ns == t
    times = [s.t_ns for s in session.iter_all(["head_pose", "eye_gaze"])]
    assert times == sorted(times)
    assert len(times) == len(session.times_ns("head_pose")) + len(gaze)


def test_the_sleep_is_a_gap(slept):
    session = Session(slept)
    first, second = session.recordings
    gaps = session.gaps()
    sleeps = [g for g in gaps if g.what == "sleep"]
    assert len(sleeps) == 1
    pauses = [g for g in gaps if g.what == "pause"]
    assert len(pauses) == 2  # each file pauses once on its own
    assert sleeps[0].end_ns == second.span_ns[0]
    assert first.span_ns[0] < sleeps[0].begin_ns < first.span_ns[1]
    assert sleeps[0].duration_s == pytest.approx(1.0, abs=0.1)  # CLOCK_MONOTONIC skips the 30 s


def test_decodes_video_across_the_files(slept):
    session = Session(slept)
    video = session.video("rgb_cv")
    first = len(session.recordings[0].video("rgb_cv"))
    assert len(video) == first + len(session.recordings[1].video("rgb_cv"))
    np.testing.assert_array_equal(
        video.frame(first), session.recordings[1].video("rgb_cv").frame(0)
    )
    assert video.index_at(int(video.timestamps_ns[first])) == first


def test_a_file_that_a_sleep_ended_is_whole(slept):
    found = check(slept / "recording.vrs")
    assert "WARN: ended by a sleep of the device after 30.0 s asleep; the file is whole" in (
        found.messages
    )
    assert not [m for r in found.streams for m in r.messages if m.startswith("FAIL")]
    assert found.status == "WARN"


def test_check_takes_a_folder_file_by_file(slept, capsys):
    assert cli.main(["check", str(slept)]) == 1
    out = capsys.readouterr().out
    assert "recording.vrs" in out and "recording_2.vrs" in out
    for stem in ("recording", "recording_2"):
        assert (slept / "derived" / "check" / stem / "summary.json").exists()


@pytest.fixture
def one_missing(slept, tmp_path):
    """The folder as an unfinished copy has it: session.json and the first file only."""
    for name in ("session.json", "recording.vrs"):
        (tmp_path / name).write_bytes((slept / name).read_bytes())
    return tmp_path


def test_a_file_listed_but_missing_is_named(one_missing):
    assert [p.name for p in recording_files(one_missing)] == ["recording.vrs", "recording_2.vrs"]
    with pytest.raises(FileNotFoundError, match="recording_2.vrs"):
        Session(one_missing)


def test_check_fails_a_file_listed_but_missing_and_checks_the_rest(one_missing, capsys):
    assert cli.main(["check", str(one_missing)]) == 2
    out = capsys.readouterr().out
    assert "listed in session.json but missing" in out
    assert (one_missing / "derived" / "check" / "recording" / "summary.json").exists()


@pytest.mark.parametrize("empty", [0, 1])
def test_a_stream_empty_in_one_file_is_the_other_files(slept, empty):
    session = Session(slept)
    full = session.recordings[1 - empty].table("events")
    session.recordings[empty]._tables["events"] = {"record_timestamp_s": np.zeros(0)}
    joined = session.table("events")
    assert set(joined) == set(full)
    assert list(joined["name"]) == list(full["name"])


def test_overlap_window_works_on_a_session(slept):
    session = Session(slept)
    imu = "imu_left_gyroscope"
    window = overlap_window(session, [imu, "rgb_cv"])
    for rec in session.recordings:
        assert imu not in rec._tables and imu not in rec._samples
    t_imu = Session(slept).times_ns(imu)
    t_cv = Session(slept).times_ns("rgb_cv")
    assert window == (
        int(max(t_imu.min(), t_cv.min())),
        int(min(t_imu.max(), t_cv.max())),
    )
