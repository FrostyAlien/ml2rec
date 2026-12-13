"""Which streams a start skips for missing permissions, and what that leaves supported."""

import json
from pathlib import Path

import pytest

from ml2rec.availability import availability, missing_permissions, skips_for
from ml2rec.resolver import load_registry

CASES = json.loads(
    (Path(__file__).parents[2] / "registry" / "availability_cases.json").read_text()
)["cases"]


@pytest.mark.parametrize("case", CASES, ids=[c["name"] for c in CASES])
def test_the_shared_cases(case):
    skips = skips_for(case["streams"], set(case["declared"]), set(case["granted"]))
    assert availability(case["streams"], skips) == case["availability"]


def test_a_normal_permission_is_missing_only_when_it_is_not_declared():
    registry = json.loads(json.dumps(load_registry()))
    registry["streams"]["head_pose"]["permissions"] = ["x.NORMAL"]
    registry["permission_levels"]["x.NORMAL"] = "normal"
    assert missing_permissions(["head_pose"], {"x.NORMAL"}, set(), registry) == {}
    assert missing_permissions(["head_pose"], set(), set(), registry) == {"x.NORMAL": ["head_pose"]}


def test_nothing_is_skipped_with_every_permission():
    streams = ["rgb_cv", "eye_gaze", "head_pose"]
    perms = {p for s in streams for p in load_registry()["streams"][s].get("permissions", [])}
    assert skips_for(streams, perms, perms) == {}


def test_a_recording_says_what_it_skipped_and_supports(synthetic, monkeypatch):
    from ml2rec import sources as sources_module
    from ml2rec.availability import recording_availability
    from ml2rec.events import Mark, recorder_events
    from ml2rec.gaze import UnsupportedError, gaze_in_video
    from ml2rec.reader import Recording

    rec = Recording(synthetic)
    assert recording_availability(rec)["skipped"] == {}
    original = recorder_events

    def skip_rgb_cv(r):
        out = [
            e
            for e in original(r)
            if not (e.name == "source_state" and e.payload["stream"] == "rgb_cv")
        ]
        t0 = out[0].t_ns
        payload = {
            "stream": "rgb_cv",
            "state": "unavailable",
            "reason": "permission_missing",
            "detail": "android.permission.CAMERA",
            "seq": 1,
            "observed_ns": t0,
        }
        return [Mark(t0, "source_state", payload), *out]

    monkeypatch.setattr(sources_module, "recorder_events", skip_rgb_cv)
    out = recording_availability(rec)
    assert out["skipped"] == {
        "rgb_cv": {"reason": "permission_missing", "detail": "android.permission.CAMERA"}
    }
    assert out["outputs"]["unsupported"] == {"gaze_point_in_rgb_cv": "rgb_cv skipped"}
    with pytest.raises(UnsupportedError, match="rgb_cv, which was skipped .permission_missing"):
        gaze_in_video(rec, "rgb_cv")
