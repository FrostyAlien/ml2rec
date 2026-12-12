"""The gaze-on-video dot check, on synthetic frames: a world-fixed white dot drawn into each frame,
a head that turns and nods, and gaze samples whose times are off by a known amount."""

import sys
from pathlib import Path

import numpy as np
import pytest

cv2 = pytest.importorskip("cv2")  # the device tools need OpenCV; the package does not
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/device"))
import gaze_dot_check  # noqa: E402
from gaze_dot_check import (  # noqa: E402
    DOT_RADIUS_M,
    analyse,
    errors_deg,
    find_dot,
    load,
    make_take,
    report,
    spatial_error,
)

from ml2rec.geometry import CameraModel, Pose, multiply  # noqa: E402
from ml2rec.reader import Recording  # noqa: E402

WIDTH, HEIGHT, FOCAL = 960, 720, 800.0
CAMERA = CameraModel(WIDTH, HEIGHT, (FOCAL, FOCAL), (WIDTH / 2, HEIGHT / 2), (0.0,) * 5)
TARGET = np.array([0.0, 0.0, -1.5])
HEAD_TO_DOT_M = 1.6
RADIUS_PX = FOCAL * DOT_RADIUS_M / HEAD_TO_DOT_M
T_head_camera = Pose(np.array([0.05, 0.02, -0.03]), np.array([0.0, 0.0, 0.0, 1.0]))
EYE_IN_HEAD = np.array([0.0, -0.01, -0.02])


def axis_angle(axis: np.ndarray, rad: np.ndarray) -> np.ndarray:
    return np.concatenate([np.sin(rad / 2)[:, None] * axis, np.cos(rad / 2)[:, None]], axis=1)


def head(t_ns, size: float = 1.0, hz: float = 0.5) -> Pose:
    """Still for 3 s, then turning left and right for 4 s, then nodding."""
    s = np.asarray(t_ns) * 1e-9
    turn, nod = s - 3, s - 7
    yaw = np.where((turn > 0) & (nod < 0), 0.4 * size * np.sin(2 * np.pi * hz * turn), 0.0)
    pitch = np.where(nod >= 0, 0.2 * size * np.sin(2 * np.pi * hz * nod), 0.0)
    q = multiply(axis_angle(np.array([0, 1, 0]), yaw), axis_angle(np.array([1, 0, 0]), pitch))
    return Pose(np.zeros((len(s), 3)) + [0.0, 0.0, 0.1], q)


def draw(t_ns: int, rng, motion: dict, dot: bool = True) -> np.ndarray:
    """One MR frame: a noisy grey room, white text, and the dot where it is at t."""
    rgb = rng.integers(40, 160, (HEIGHT, WIDTH, 3), dtype=np.uint8)
    cv2.putText(rgb, "LOOK AT THE DOT", (200, 120), cv2.FONT_HERSHEY_SIMPLEX, 1.2, (255,) * 3, 3)
    T_world_camera = head(np.array([t_ns]), **motion) @ T_head_camera
    px, _ = CAMERA.project(T_world_camera.inverse().points(TARGET))
    if dot and np.isfinite(px).all():
        centre = tuple(int(round(v * 16)) for v in px[0])
        cv2.circle(rgb, centre, int(round(RADIUS_PX * 16)), (255,) * 3, -1, cv2.LINE_AA, shift=4)
    return rgb


def synthetic_take(
    eye_late_ms,
    seed: int,
    motion: dict | None = None,
    dot_late_ms: float = 0.0,
    blinks: bool = False,
    missing_dot: float = 0.0,
):
    """An 11 s take. Its eye samples are stamped `eye_late_ms` after they were taken (a number, or
    a function of the time in s); its dot is drawn where it was `dot_late_ms` before the frame;
    150 ms blinks every 2 s if asked; the dot left out of a share of the frames."""
    motion = motion or {}
    rng = np.random.default_rng(seed)
    frame_t = np.arange(0, 11_000_000_000, 33_333_333) + 1_000_000
    eye_t = np.arange(0, 11_000_000_000, 16_666_667) + rng.integers(0, 2_000_000)
    late = eye_late_ms(eye_t * 1e-9) if callable(eye_late_ms) else eye_late_ms
    seen = eye_t - (np.asarray(late) * 1e6).astype(np.int64)
    to = head(seen, **motion).inverse().points(TARGET) - EYE_IN_HEAD
    to /= np.linalg.norm(to, axis=1, keepdims=True)
    to[:, 0] += 0.008  # a fixed calibration error
    to += rng.normal(0, 0.002, to.shape)
    valid = np.ones(len(eye_t), bool)
    if blinks:
        valid = (eye_t * 1e-9 + rng.uniform(0, 2)) % 2.0 > 0.15
        to[~valid] = rng.normal(0, 1, (int((~valid).sum()), 3))  # junk, flagged invalid
    hidden = rng.random(len(frame_t)) < missing_dot
    frames = (
        draw(t - int(dot_late_ms * 1e6), rng, motion, dot=not hide)
        for t, hide in zip(frame_t, hidden, strict=True)
    )
    return make_take(
        frames,
        frame_t_ns=frame_t,
        T_world_head=head(frame_t, **motion),
        T_world_camera=head(frame_t, **motion) @ T_head_camera,
        cameras=[(CAMERA, np.arange(len(frame_t)))],
        eye_t_ns=eye_t,
        eye_origin_m=np.tile(EYE_IN_HEAD, (len(eye_t), 1)),
        eye_direction=to / np.linalg.norm(to, axis=1, keepdims=True),
        eye_valid=valid,
        target_m=TARGET,
    )


def test_finds_the_dot_and_not_the_text():
    rgb = draw(1_000_000_000, np.random.default_rng(1), {})
    expected = CAMERA.project(
        (head(np.array([1_000_000_000])) @ T_head_camera).inverse().points(TARGET)
    )[0][0]
    assert np.linalg.norm(find_dot(rgb, RADIUS_PX) - expected) < 0.5


def test_rings_letters_and_squares_are_no_dot():
    rgb = np.random.default_rng(2).integers(40, 160, (HEIGHT, WIDTH, 3), dtype=np.uint8)
    cv2.putText(rgb, "o O 0 LOOK", (100, 300), cv2.FONT_HERSHEY_SIMPLEX, 2, (255,) * 3, 4)
    side = int(RADIUS_PX * 1.8)
    cv2.rectangle(rgb, (600, 500), (600 + side, 500 + side), (255,) * 3, -1)
    assert np.isnan(find_dot(rgb, RADIUS_PX)).all()


def test_two_dots_are_ambiguous():
    rgb = np.full((HEIGHT, WIDTH, 3), 80, np.uint8)
    for x in (300, 600):
        cv2.circle(rgb, (x, 300), int(RADIUS_PX), (255,) * 3, -1, cv2.LINE_AA)
    assert np.isnan(find_dot(rgb, RADIUS_PX)).all()


@pytest.fixture(scope="module")
def late_12ms():
    return synthetic_take(12.0, seed=3)


def test_fits_a_known_offset(late_12ms):
    r = analyse(late_12ms, synthetic_take(15.0, seed=4, motion={"size": 0.7, "hz": 0.7}))
    assert r.fit.shift_ms == pytest.approx(12.0, abs=1.0)
    assert r.fit.spread < 2.0
    assert r.held_out.shift_ms == pytest.approx(15.0, abs=1.0)
    assert r.residual_ms == pytest.approx(3.0, abs=1.0)
    assert r.varies_ms < 3.0
    assert r.verdict == "target met" and r.code == 0


def test_the_head_pose_alone_finds_it_too(late_12ms):
    assert analyse(late_12ms, late_12ms, errors_deg).fit.shift_ms == pytest.approx(12.0, abs=1.0)


def test_the_fit_uses_the_dot_found_in_the_pixels():
    """A dot drawn 20 ms stale moves the pixel fit by -20 ms; the head-pose fit does not see it."""
    stale = synthetic_take(0.0, seed=6, dot_late_ms=20.0)
    assert analyse(stale, stale).fit.shift_ms == pytest.approx(-20.0, abs=1.5)
    assert analyse(stale, stale, errors_deg).fit.shift_ms == pytest.approx(0.0, abs=1.0)


def test_blinks_and_lost_dots_do_not_move_the_fit():
    take = synthetic_take(12.0, seed=7, blinks=True, missing_dot=0.1)
    assert np.isnan(take.dot_px).any(axis=1).mean() > 0.05
    assert analyse(take, take).fit.shift_ms == pytest.approx(12.0, abs=1.0)


def test_the_spatial_error_is_the_calibration_error(late_12ms):
    px, deg, pose_deg, frames = spatial_error(late_12ms, 12.0)
    assert frames > 60
    assert deg == pytest.approx(np.degrees(0.008), abs=0.15)
    assert pose_deg == pytest.approx(np.degrees(0.008), abs=0.15)


def test_a_residual_over_the_limit_fails(late_12ms, capsys):
    assert report(late_12ms, synthetic_take(25.0, seed=5)) == 1
    assert "over the hard limit" in capsys.readouterr().out


def test_a_still_take_resolves_nothing(capsys):
    still = synthetic_take(12.0, seed=8, motion={"size": 0.0})
    r = analyse(still, still)
    assert r.code == 2 and "head moving" in r.verdict
    assert report(still, still) == 2
    assert "not resolved" in capsys.readouterr().out


def test_a_lag_that_differs_between_windows_is_caught():
    """20 ms late while turning, on time while nodding: the whole take fits one shift both times,
    a residual near 0, but the windows disagree."""
    take = synthetic_take(lambda s: np.where(s < 7, 20.0, 0.0), seed=9)
    r = analyse(take, take)
    assert abs(r.residual_ms) < 1.0
    assert r.varies_ms > 8.0 and r.code == 1


def test_a_held_out_window_off_the_fitted_shift_fails():
    """The held-out take is 14 ms late while turning and 2 ms early while nodding. The turns weigh
    more, so its whole shift is near the fit take's 10 ms and the residual meets the target; but
    its nodding windows are about 12 ms off that correction."""
    fit = synthetic_take(10.0, seed=10)
    held = synthetic_take(lambda s: np.where(s < 7, 14.0, -2.0), seed=11)
    r = analyse(fit, held)
    assert abs(r.residual_ms) <= 5.0 and r.varies_ms < 3.0
    assert r.worst_window_ms > 8.0 and r.code == 1
    assert r.verdict.startswith("over the hard limit") and "held-out window" in r.verdict


def test_a_window_beyond_the_search_fails():
    """150 ms late for 2 s while nodding: that window's shift lies beyond the search."""
    take = synthetic_take(lambda s: np.where((s >= 8) & (s < 10), 150.0, 10.0), seed=12)
    r = analyse(take, take)
    assert r.fit.resolved and r.code == 1
    assert "window at 8 s is beyond the search" in r.verdict


def test_an_edge_window_fails_even_with_too_few_windows(monkeypatch):
    """With 4 s windows two resolve, short of the three asked for here, and one lies beyond the
    search: that one is still named and fails the run."""
    monkeypatch.setattr(gaze_dot_check, "WINDOW_S", 4.0)
    monkeypatch.setattr(gaze_dot_check, "MIN_WINDOWS", 3)
    take = synthetic_take(lambda s: np.where(s >= 8, 150.0, 10.0), seed=13)
    r = analyse(take, take)
    assert r.code == 1 and "window at 8 s is beyond the search" in r.verdict


def test_a_flat_cost_is_no_edge():
    """No error anywhere: the cost is the same at every shift."""
    errors = np.zeros((len(gaze_dot_check.SHIFTS_MS), 100, 2))
    f = gaze_dot_check.fit_shift(errors, np.ones(100, bool))
    assert not f.resolved and not f.at_edge and f.why == "no clear minimum"


def test_a_take_needs_two_resolved_windows(late_12ms, monkeypatch):
    monkeypatch.setattr(gaze_dot_check, "WINDOW_S", 20.0)  # one window a take
    r = analyse(late_12ms, late_12ms)
    assert r.code == 2 and "windows" in r.verdict


def test_cameras_skip_frames_without_valid_intrinsics():
    """Two models over five frames, two frames without intrinsics: each model holds its frames."""

    class Stub:
        valid = np.array([False, True, True, False, True])
        focal = np.array([[0.0, 0.0], [800.0, 800.0], [800.0, 800.0], [0.0, 0.0], [810.0, 810.0]])

        def table(self, label):
            n = len(self.valid)
            return {
                "intrinsics_valid": self.valid,
                "intrinsics_image_size_px": np.where(self.valid[:, None], [[960, 720]], [[0, 0]]),
                "focal_length_px": self.focal,
                "principal_point_px": np.tile([480.0, 360.0], (n, 1)),
                "distortion_k1_k2_p1_p2_k3": np.zeros((n, 5)),
            }

        def configuration(self, label):
            return {"image_width": 960, "image_height": 720}

    cameras = gaze_dot_check._cameras(Stub())
    frames = {tuple(m.focal_length_px): list(f) for m, f in cameras}
    assert frames == {(800.0, 800.0): [1, 2], (810.0, 810.0): [4]}


def test_a_recording_without_the_dot_is_refused(synthetic):
    with pytest.raises(SystemExit, match="target_position_in_world_m"):
        load(str(synthetic))


def test_frames_without_intrinsics_are_skipped(synthetic, monkeypatch):
    """The synthetic recording's MR frames have no valid intrinsics: no camera, no gaze points,
    and no error. (It has no head pose either, which the package refuses; that is stubbed.)"""

    class Tagged(Recording):
        @property
        def file_tags(self):
            return {**Recording.file_tags.func(self), "target_position_in_world_m": "0,0,-1.5"}

    monkeypatch.setattr(gaze_dot_check, "Recording", Tagged)
    identity = Pose(np.zeros((90, 3)), np.tile([0.0, 0.0, 0.0, 1.0], (90, 1)))
    monkeypatch.setattr(gaze_dot_check, "camera_in_world", lambda rec, label: identity)
    take = load(str(synthetic))
    assert take.cameras == [] and len(take.dot_px) == len(take.frame_t_ns) == 90
    assert np.isnan(take.gaze_px(0)).all()
    assert analyse(take, take).code == 2
