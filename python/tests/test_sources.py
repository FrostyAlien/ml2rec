"""The sources' states: folded into intervals, and judged by `ml2rec check`."""

import pytest

from ml2rec import sources as sources_module
from ml2rec.check import check
from ml2rec.events import Mark, recorder_events
from ml2rec.lifecycle import app_gaps
from ml2rec.reader import Recording
from ml2rec.sources import reports_state, source_states


def with_sources(monkeypatch, edit):
    """Replaces the recorder's events with what `edit` makes of them."""
    original = recorder_events
    monkeypatch.setattr(sources_module, "recorder_events", lambda rec: edit(original(rec)))


def state(stream, seq, t_ns, what, reason="", detail=""):
    payload = {
        "stream": stream,
        "state": what,
        "reason": reason,
        "detail": detail,
        "seq": seq,
        "observed_ns": t_ns,
    }
    return Mark(t_ns, "source_state", payload)


def replace(stream, *new, summary=None):
    """An edit that gives a stream these states, and the summary that goes with them."""

    def edit(events):
        kept = [
            e for e in events if not (e.name == "source_state" and e.payload["stream"] == stream)
        ]
        out = []
        for e in kept + list(new):
            if e.name == "source_summary":
                streams = dict(e.payload["streams"])
                n = len(new)
                streams[stream] = (
                    summary if summary is not None else {"noted": n, "written": n, "lost": 0}
                )
                e = Mark(e.t_ns, e.name, {"streams": streams})
            out.append(e)
        return sorted(out, key=lambda e: e.t_ns)

    return edit


def result(path, label):
    return {r.label: r for r in check(path).streams}[label]


def start_end(path):
    return Recording(path).span_ns


def test_each_source_of_the_synthetic_recording_opened_and_was_ready(synthetic):
    rec = Recording(synthetic)
    histories = source_states(rec)
    labels = {s.label for s in rec.streams}
    assert set(histories) == {label for label in labels if reports_state(label)}
    for label, h in histories.items():
        assert h.problems == [], label
        assert [i.state for i in h.intervals] == ["opening", "ready"], label
    assert not reports_state("events") and not reports_state("time_XR_TIME")
    assert check(synthetic).status == "PASS"


def test_a_source_that_failed_fails_with_its_time_and_reason(synthetic, monkeypatch):
    t0, t1 = start_end(synthetic)
    with_sources(
        monkeypatch,
        replace(
            "head_pose",
            state("head_pose", 1, t0, "opening"),
            state("head_pose", 2, t0 + 1, "ready"),
            state("head_pose", 3, t0 + 1_000_000_000, "failed", "error", "-2"),
            state("head_pose", 4, t0 + 1_500_000_000, "opening"),
            state("head_pose", 5, t0 + 1_600_000_000, "ready"),
        ),
    )
    r = result(synthetic, "head_pose")
    assert r.status == "FAIL"
    assert "FAIL: its source failed at 1.0 s (error: -2)" in r.messages  # even though it recovered


def test_a_camera_lost_during_a_pause_and_reopened_passes(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    pause = next(g for g in app_gaps(Recording(synthetic)) if g.what == "pause")
    with_sources(
        monkeypatch,
        replace(
            "rgb_cv",
            state("rgb_cv", 1, t0, "opening"),
            state("rgb_cv", 2, t0 + 1, "ready"),
            state("rgb_cv", 3, pause.begin_ns + 1, "failed", "error", "camera error"),
            state("rgb_cv", 4, pause.end_ns + 1, "opening"),
            state("rgb_cv", 5, pause.end_ns + 2, "ready"),
        ),
    )
    r = result(synthetic, "rgb_cv")
    assert not any(m.startswith("FAIL") for m in r.messages), r.messages
    assert any("failed during a pause" in m for m in r.messages)


def test_an_unavailable_source_warns_with_its_reason(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    with_sources(
        monkeypatch,
        replace(
            "imu_left_gyroscope",
            state("imu_left_gyroscope", 1, t0, "opening"),
            state("imu_left_gyroscope", 2, t0 + 1, "ready"),
            state("imu_left_gyroscope", 3, t0 + 2_000_000_000, "unavailable", "error", "x"),
            state("imu_left_gyroscope", 4, t0 + 2_500_000_000, "ready"),
        ),
    )
    r = result(synthetic, "imu_left_gyroscope")
    assert "WARN: unavailable from 2.0 s for 0.5 s (error: x)" in r.messages


def test_a_skipped_stream_warns_and_fails_if_it_has_data(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    skipped = state(
        "eye_gaze",
        1,
        t0,
        "unavailable",
        "permission_missing",
        "com.magicleap.permission.EYE_TRACKING",
    )
    with_sources(monkeypatch, replace("eye_gaze", skipped))
    r = result(synthetic, "eye_gaze")
    assert (
        "WARN: skipped, not recorded (permission_missing: com.magicleap.permission.EYE_TRACKING)"
    ) in r.messages
    assert any(m.startswith("FAIL: skipped, yet it has") for m in r.messages)


def test_a_source_that_never_opened_fails(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    with_sources(monkeypatch, replace("head_pose", state("head_pose", 1, t0, "opening")))
    assert "FAIL: its source never opened" in result(synthetic, "head_pose").messages


@pytest.mark.parametrize(
    "summary, message",
    [
        ({"noted": 3, "written": 2, "lost": 1}, "1 of its source states were lost"),
        ({"noted": 2, "written": 2, "lost": 0}, None),
    ],
)
def test_a_broken_summary_fails(synthetic, monkeypatch, summary, message):
    t0, _ = start_end(synthetic)
    states_ = (state("head_pose", 1, t0, "opening"), state("head_pose", 2, t0 + 1, "ready"))
    with_sources(monkeypatch, replace("head_pose", *states_, summary=summary))
    r = result(synthetic, "head_pose")
    if message:
        assert f"FAIL: {message}" in r.messages
    else:
        assert r.status == "PASS"


def test_a_gap_in_seq_fails(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    with_sources(
        monkeypatch,
        replace(
            "head_pose",
            state("head_pose", 1, t0, "opening"),
            state("head_pose", 3, t0 + 1, "ready"),
            summary={"noted": 3, "written": 3, "lost": 0},
        ),
    )
    r = result(synthetic, "head_pose")
    assert any("seq runs 1, 3, not 1 to 2" in m for m in r.messages)


def test_a_missing_summary_or_a_bad_payload_fails(synthetic, monkeypatch):
    def edit(events):
        out = [e for e in events if e.name != "source_summary"]
        return out + [
            Mark(out[-1].t_ns, "source_state", {"stream": "head_pose", "state": "asleep"})
        ]

    with_sources(monkeypatch, edit)
    r = result(synthetic, "head_pose")
    assert "FAIL: the file has no source_summary" in r.messages
    assert "FAIL: a source_state of 'asleep', which is no state" in r.messages


def test_a_stream_without_source_states_fails(synthetic, monkeypatch):
    def edit(events):
        summary = next(e for e in events if e.name == "source_summary")
        streams = {k: v for k, v in summary.payload["streams"].items() if k != "head_pose"}
        kept = [
            e
            for e in events
            if e.name != "source_summary"
            and not (e.name == "source_state" and e.payload["stream"] == "head_pose")
        ]
        return [*kept, Mark(summary.t_ns, "source_summary", {"streams": streams})]

    with_sources(monkeypatch, edit)
    messages = result(synthetic, "head_pose").messages
    assert "FAIL: no source_state: the file does not say whether its source opened" in messages


def test_edges_are_judged_from_when_the_source_was_ready(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    first = int(Recording(synthetic).times_ns("rgb_mr")[0])
    late = first + 1_200_000_000
    original = Recording.times_ns
    monkeypatch.setattr(
        Recording,
        "times_ns",
        lambda self, lab: (
            (lambda t: t[t >= late])(original(self, lab))
            if lab == "rgb_mr"
            else original(self, lab)
        ),
    )
    with_sources(
        monkeypatch,
        replace(
            "rgb_mr",
            state("rgb_mr", 1, t0, "opening"),
            state("rgb_mr", 2, late - 10_000_000, "ready"),
        ),
    )
    r = result(synthetic, "rgb_mr")
    assert not any("after the recording" in m for m in r.messages), r.messages
