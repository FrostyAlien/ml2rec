"""Marks and spans, as the synthetic recording has them."""

from ml2rec.events import marks, recorder_events, spans, states
from ml2rec.reader import Recording


def test_reads_marks_with_their_own_time(synthetic):
    rec = Recording(synthetic)
    found = marks(rec)
    assert [m.name for m in found] == ["second"] * 3
    assert all(m.payload == {"n": 1} for m in found)
    assert found[1].t_ns - found[0].t_ns == 1_000_000_000
    written = rec.table("events")["write_timestamp_ns"]
    assert found[0].t_ns - min(written) == 30_000_000
    assert marks(rec, "other") == []


def test_pairs_spans_and_keeps_open_ones(synthetic):
    rec = Recording(synthetic)
    trial, left_open = spans(rec)
    assert trial.name == "trial" and trial.payload == {"side": "left"} and trial.end_payload is None
    assert trial.end_ns - trial.begin_ns == 1_000_000_000
    assert left_open.name == "open" and left_open.end_ns is None and left_open.payload is None
    assert spans(rec, "open") == [left_open]


def test_reads_states(synthetic):
    names = [s.name for s in states(Recording(synthetic))]
    assert names == ["focus_lost", "focus_gained", "pause", "resume"]


def test_the_synthetic_recorder_did_nothing_of_note(synthetic):
    """But say what its sources did."""
    names = {e.name for e in recorder_events(Recording(synthetic))}
    assert names == {"source_state", "source_summary"}
