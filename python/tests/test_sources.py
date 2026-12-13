"""The sources' states: folded into intervals, and judged by `ml2rec check`."""

import pytest

from ml2rec import sources as sources_module
from ml2rec.check import check
from ml2rec.events import Mark, recorder_events
from ml2rec.gaze import UnsupportedError, gaze_in_video, gaze_in_world
from ml2rec.lifecycle import app_gaps
from ml2rec.reader import Recording
from ml2rec.sources import reports_state, skipped_in, source_states


def with_sources(monkeypatch, edit):
    """Replaces the recorder's events with what `edit` makes of them."""
    original = recorder_events
    monkeypatch.setattr(sources_module, "recorder_events", lambda rec: edit(original(rec)))


def state(stream, t_ns, what, reason="", detail=""):
    payload = {"stream": stream, "state": what, "reason": reason, "detail": detail}
    return Mark(t_ns, "source_state", {**payload, "observed_ns": t_ns})


def replace(stream, *new):
    """An edit that gives a stream these states."""

    def edit(events):
        kept = [
            e for e in events if not (e.name == "source_state" and e.payload["stream"] == stream)
        ]
        return sorted(kept + list(new), key=lambda e: e.t_ns)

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
        assert [i.state for i in h.intervals] == ["opening", "ready"], label
    assert not reports_state("events") and not reports_state("time_XR_TIME")
    assert check(synthetic).status == "PASS"


def test_states_are_ordered_by_when_the_source_saw_them(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    ready, opening = state("head_pose", t0 + 5, "ready"), state("head_pose", t0, "opening")
    ready = Mark(t0, ready.name, ready.payload)  # written first, seen later
    with_sources(monkeypatch, replace("head_pose", ready, opening))
    h = source_states(Recording(synthetic))["head_pose"]
    assert [i.state for i in h.intervals] == ["opening", "ready"]


def test_a_source_that_failed_fails_with_its_time_and_reason(synthetic, monkeypatch):
    t0, t1 = start_end(synthetic)
    with_sources(
        monkeypatch,
        replace(
            "head_pose",
            state("head_pose", t0, "opening"),
            state("head_pose", t0 + 1, "ready"),
            state("head_pose", t0 + 1_000_000_000, "failed", "error", "-2"),
            state("head_pose", t0 + 1_500_000_000, "opening"),
            state("head_pose", t0 + 1_600_000_000, "ready"),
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
            state("rgb_cv", t0, "opening"),
            state("rgb_cv", t0 + 1, "ready"),
            state("rgb_cv", pause.begin_ns + 1, "failed", "error", "camera error"),
            state("rgb_cv", pause.end_ns + 1, "opening"),
            state("rgb_cv", pause.end_ns + 2, "ready"),
        ),
    )
    r = result(synthetic, "rgb_cv")
    assert not any(m.startswith("FAIL") for m in r.messages), r.messages
    assert any("failed during a pause" in m for m in r.messages)


def test_a_skipped_stream_warns_by_name(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    skipped = state(
        "eye_gaze", t0, "unavailable", "permission_missing", "com.magicleap.permission.EYE_TRACKING"
    )
    with_sources(monkeypatch, replace("eye_gaze", skipped))
    r = result(synthetic, "eye_gaze")
    assert (
        "WARN: skipped, not recorded (permission_missing: com.magicleap.permission.EYE_TRACKING)"
    ) in r.messages


@pytest.mark.parametrize("states", [[], ["opening"]])
def test_a_source_that_never_opened_fails(synthetic, monkeypatch, states):
    t0, _ = start_end(synthetic)
    with_sources(monkeypatch, replace("head_pose", *[state("head_pose", t0, s) for s in states]))
    assert "FAIL: its source never opened" in result(synthetic, "head_pose").messages


def test_lost_notes_fail_the_file(synthetic, monkeypatch):
    def edit(events):
        return [*events, Mark(events[-1].t_ns, "source_notes_lost", {"count": 3})]

    monkeypatch.setattr(
        "ml2rec.sources.recorder_events", lambda rec, original=recorder_events: edit(original(rec))
    )
    result_ = check(synthetic)
    assert result_.status == "FAIL"
    assert "FAIL: 3 source states were lost: the sources' history is incomplete" in result_.messages


def test_a_malformed_state_is_left_out(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    broken = state("head_pose", t0 + 2, "failed", "error", "x")
    broken.payload["observed_ns"] = None
    with_sources(
        monkeypatch,
        replace(
            "head_pose",
            state("head_pose", t0, "opening"),
            state("head_pose", t0 + 1, "ready"),
            broken,
        ),
    )
    h = source_states(Recording(synthetic))["head_pose"]
    assert [i.state for i in h.intervals] == ["opening", "ready"]


def test_gaze_in_a_skipped_video_is_refused_by_name_and_the_ray_in_world_works(
    synthetic, monkeypatch
):
    t0, _ = start_end(synthetic)
    skipped = state("rgb_cv", t0, "unavailable", "permission_missing", "android.permission.CAMERA")
    with_sources(monkeypatch, replace("rgb_cv", skipped))
    rec = Recording(synthetic)
    assert set(skipped_in(rec)) == {"rgb_cv"}
    monkeypatch.setattr(Recording, "has", lambda self, label: label != "rgb_cv")
    with pytest.raises(UnsupportedError, match="rgb_cv, which was skipped .permission_missing"):
        gaze_in_video(rec, "rgb_cv")
    assert len(gaze_in_world(rec).t_ns) > 0


def test_every_gaze_output_is_refused_without_eye_gaze(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    skipped = state(
        "eye_gaze", t0, "unavailable", "permission_missing", "com.magicleap.permission.EYE_TRACKING"
    )
    with_sources(monkeypatch, replace("eye_gaze", skipped))
    rec = Recording(synthetic)
    monkeypatch.setattr(Recording, "has", lambda self, label: label != "eye_gaze")
    for output in (lambda: gaze_in_world(rec), lambda: gaze_in_video(rec, "rgb_cv")):
        with pytest.raises(UnsupportedError, match="eye_gaze, which was skipped"):
            output()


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
            "rgb_mr", state("rgb_mr", t0, "opening"), state("rgb_mr", late - 10_000_000, "ready")
        ),
    )
    r = result(synthetic, "rgb_mr")
    assert not any("after the recording" in m for m in r.messages), r.messages


def test_a_camera_failed_in_a_pause_that_never_reopens_fails(synthetic, monkeypatch):
    t0, _ = start_end(synthetic)
    pause = next(g for g in app_gaps(Recording(synthetic)) if g.what == "pause")
    with_sources(
        monkeypatch,
        replace(
            "rgb_cv",
            state("rgb_cv", t0, "opening"),
            state("rgb_cv", t0 + 1, "ready"),
            state("rgb_cv", pause.begin_ns + 1, "failed", "error", "camera error"),
            state("rgb_cv", pause.end_ns + 1, "opening"),  # and never ready again
        ),
    )
    r = result(synthetic, "rgb_cv")
    assert any(m.startswith("FAIL: its source failed at") for m in r.messages), r.messages


def test_the_recorders_own_events_do_not_extend_the_recording(synthetic):
    rec = Recording(synthetic)
    kinds = rec.samples("events")["kind"]
    times = rec.times_ns("events")
    assert len(times[kinds == 4]) > 0
    ends = [int(t) for t, k in zip(times, kinds, strict=True) if k != 4]
    for s in rec.streams:
        if s.in_span and s.label != "events":
            t = rec._end_times_ns(s.label)
            ends += [int(t.max())] if len(t) else []
    assert rec.span_ns[1] == max(ends)
