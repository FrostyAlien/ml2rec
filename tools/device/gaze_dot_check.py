"""Gaze on the MR video against the device test app's fixation dot.

Record two takes with the device test app's fixation dot and cues (test 11 in
tools/device/README.md): the wearer looks at the dot, holds still, then turns and nods. The dot is
found in the decoded MR pixels, not by projecting its known position, which would share any error
of the projection. The gaze is projected into the same frames.

- **Where:** the gaze point's distance from the dot while the head is still, in pixels and degrees.
  ML2's gaze is good to about a degree; an error far above that is a bug to find.
- **When:** the shift of the eye tracker's times against the head pose that keeps the gaze
  steadiest on the dot while the head turns. The fit take's shift is the recorder's lag before any
  correction. The residual is the held-out take's own shift minus the fit take's: the lag left
  after correcting by the fit take's shift. The target is 5 ms (docs/design.md, section 5); a
  target, not a limit (decision 23). Each take is also fitted in 2 s windows, since lags that
  differ between windows can cancel in a whole take; the held-out take's windows are judged
  against the fit take's shift. The same fit from the head pose alone, without the pixels, is
  printed beside it: a difference between the two may be the MR composite's timing rather than
  the gaze's.

usage: python tools/device/gaze_dot_check.py FIT.vrs HELDOUT.vrs
Exit 0 if the residual and every window are within 8 ms, 1 if not or if a window's shift lies
beyond the search (±100 ms), 2 if a take cannot resolve a shift (too few frames with the dot and
the gaze, too little head motion, no clear minimum, or fewer than two 2 s windows that resolve
one).
"""

from __future__ import annotations

import argparse
import sys
from dataclasses import dataclass, field
from functools import cached_property

import cv2
import numpy as np
from eye_fields import angle_deg, target_in_world
from ml2rec.gaze import DEFAULT_MIN_CONFIDENCE, camera_in_world, camera_model
from ml2rec.geometry import CameraModel, Pose
from ml2rec.reader import Recording
from ml2rec.sync import default_gap_ns, direction, linear

LABEL = "rgb_mr"  # the dot is virtual content: only the MR composite shows it
DOT_RADIUS_M = 0.01  # DeviceTestApp's FixationTarget: a sphere 2 cm across
WHITE = 220  # the dot is unlit white; every channel of its pixels is above this
STILL_DEG_S = 5.0  # slower head turns count as holding still
MOVING_DEG_S = 20.0  # faster ones carry the timing
SHIFTS_MS = np.arange(-100.0, 100.5, 1.0)  # shifts tried
MIN_FRAMES = 60  # frames with the dot and the gaze at every shift, a take
MIN_MOVING = 60  # of which with the head moving
WINDOW_S = 2.0
MIN_WINDOW_FRAMES, MIN_WINDOW_MOVING = 30, 20
MIN_WINDOWS = 2  # resolved windows a take needs
TARGET_MS, LIMIT_MS = 5.0, 8.0
GROSS_DEG = 3.0  # far above ML2's ~1 degree


def find_dot(rgb: np.ndarray, radius_px: float) -> np.ndarray:
    """The centre of the one round white blob of radius about `radius_px`, or NaN.

    Text and other white shapes are told apart by size and fill (a disc fills pi/4 of its box; a
    ring or a letter less, a square more). If several blobs pass, the frame is ambiguous: NaN.
    """
    mask = (rgb.min(axis=2) > WHITE).astype(np.uint8)
    n, _, stats, centres = cv2.connectedComponentsWithStats(mask, connectivity=8)
    disc = np.pi * radius_px**2
    found = []
    for k in range(1, n):
        _, _, w, h, area = stats[k]
        fill = area / (w * h)
        if (
            0.3 * disc <= area <= 3 * disc
            and 0.6 <= w / h <= 1 / 0.6
            and 0.65 <= fill <= 0.92
        ):
            found.append(centres[k])
    return np.asarray(found[0], np.float64) if len(found) == 1 else np.full(2, np.nan)


@dataclass
class Take:
    """One take: the dot found in each frame, the head and camera poses, and the eye samples."""

    frame_t_ns: np.ndarray  # exposure times
    T_world_head: Pose  # per frame
    T_world_camera: Pose  # per frame
    cameras: list[
        tuple[CameraModel, np.ndarray]
    ]  # each model and the frames it holds for
    eye_t_ns: np.ndarray
    eye_origin_m: np.ndarray  # in the head
    eye_direction: np.ndarray  # in the head
    eye_valid: np.ndarray
    target_m: np.ndarray  # the dot in `world`, for the distance along the gaze ray
    dot_px: np.ndarray = field(default=None)  # (n, 2), NaN where not found

    def __post_init__(self):
        self.frame_t_ns = np.asarray(self.frame_t_ns, np.int64)
        self.eye_t_ns = np.asarray(self.eye_t_ns, np.int64)
        self.eye_origin_m = np.asarray(self.eye_origin_m, np.float64)
        self.eye_direction = np.asarray(self.eye_direction, np.float64)
        self.eye_valid = np.asarray(self.eye_valid, bool)
        self.target_m = np.asarray(self.target_m, np.float64)

    @cached_property
    def focal_px(self) -> float:
        return (
            float(np.mean(self.cameras[0][0].focal_length_px))
            if self.cameras
            else np.nan
        )

    @cached_property
    def T_camera_head(self) -> Pose:
        return self.T_world_camera.inverse() @ self.T_world_head

    @cached_property
    def target_in_head(self) -> np.ndarray:
        return self.T_world_head.inverse().points(self.target_m)

    @cached_property
    def dot_radius_px(self) -> np.ndarray:
        """How large the dot should look in each frame."""
        distance = np.linalg.norm(self.T_world_head.txyz_m - self.target_m, axis=1)
        known = np.isfinite(distance)
        distance = np.where(
            known, distance, np.median(distance[known]) if known.any() else np.nan
        )
        return self.focal_px * DOT_RADIUS_M / distance

    @cached_property
    def head_rate_deg_s(self) -> np.ndarray:
        q = self.T_world_head.qxyzw
        cos = np.abs(np.sum(q[1:] * q[:-1], axis=1)).clip(0, 1)
        rate = np.degrees(2 * np.arccos(cos)) / (np.diff(self.frame_t_ns) * 1e-9)
        return np.concatenate([rate[:1], rate])

    def gaze_in_head(self, shift_ns: float) -> tuple[np.ndarray, np.ndarray]:
        """The gaze ray per frame, origin and direction in the head, with the eye tracker's times
        moved by `shift_ns`: the eye sample of time t + shift goes with the head pose of time t."""
        at = self.frame_t_ns + shift_ns
        gap = default_gap_ns(self.eye_t_ns)
        origin = linear(
            self.eye_t_ns, self.eye_origin_m, at, gap, self.eye_valid
        ).values
        toward = direction(
            self.eye_t_ns, self.eye_direction, at, gap, self.eye_valid
        ).values
        return origin, toward

    def gaze_px(self, shift_ns: float) -> np.ndarray:
        """The point on the gaze ray as far away as the dot, per frame, in pixels."""
        origin, toward = self.gaze_in_head(shift_ns)
        distance = np.linalg.norm(self.target_in_head - origin, axis=1)
        point = self.T_camera_head.points(origin + toward * distance[:, None])
        pixel = np.full((len(point), 2), np.nan)
        for model, frames in self.cameras:
            pixel[frames] = model.project(point[frames])[0]
        return pixel

    def gaze_off_target_deg(self, shift_ns: float) -> np.ndarray:
        """The gaze's direction minus the dot's known direction, per frame, as (yaw, pitch) in the
        head: the head pose only, no pixels. Signed, so errors to opposite sides do not cancel."""
        origin, toward = self.gaze_in_head(shift_ns)
        return _yaw_pitch_deg(toward) - _yaw_pitch_deg(self.target_in_head - origin)


def _yaw_pitch_deg(v: np.ndarray) -> np.ndarray:
    return np.degrees(
        np.stack([np.arctan2(v[:, 0], -v[:, 2]), np.arctan2(v[:, 1], -v[:, 2])], 1)
    )


def make_take(frames, **streams) -> Take:
    """A take from its frames (RGB pictures, in order) and Take's other fields, by name."""
    take = Take(**streams)
    take.dot_px = np.array(
        [find_dot(rgb, r) for rgb, r in zip(frames, take.dot_radius_px)]
    )
    return take


def _cameras(rec: Recording) -> list[tuple[CameraModel, np.ndarray]]:
    """Each camera model of the video and the frames it holds for. Frames without valid
    intrinsics have none, so no gaze point."""
    video = rec.table(LABEL)
    valid = np.flatnonzero(video["intrinsics_valid"])
    if len(valid) == 0:
        return []
    columns = ("focal_length_px", "principal_point_px", "distortion_k1_k2_p1_p2_k3")
    intrinsics = np.concatenate([video[c] for c in columns], axis=1)[valid]
    # They change a few times a minute, so most frames share a model.
    _, first, group = np.unique(
        intrinsics, axis=0, return_index=True, return_inverse=True
    )
    return [
        (camera_model(rec, LABEL, valid[i]), valid[group.ravel() == k])
        for k, i in enumerate(first)
    ]


def load(path: str, min_confidence: int = DEFAULT_MIN_CONFIDENCE) -> Take:
    """A take from a recording of the device test app with its fixation dot."""
    rec = Recording(path)
    target = target_in_world(rec)
    if target is None:
        raise SystemExit(
            f"{path}: no target_position_in_world_m tag: record with `target 1`"
        )
    stream, g = rec.video(LABEL), rec.table("eye_gaze")
    return make_take(
        (stream.frame(i) for i in range(len(stream))),
        frame_t_ns=rec.times_ns(LABEL),
        T_world_head=Pose.from_columns(rec.table(LABEL), "T_world_head"),
        T_world_camera=camera_in_world(rec, LABEL),
        cameras=_cameras(rec),
        eye_t_ns=rec.times_ns("eye_gaze"),
        eye_origin_m=g["gaze_origin_in_head_m"],
        eye_direction=g["gaze_direction_in_head"],
        eye_valid=g["gaze_valid"] & (g["gaze_confidence"] >= min_confidence),
        target_m=target,
    )


def errors_px(take: Take) -> np.ndarray:
    """The gaze point minus the dot found in the pixels, (shift, frame, 2)."""
    return np.stack([take.gaze_px(s * 1e6) - take.dot_px for s in SHIFTS_MS])


def errors_deg(take: Take) -> np.ndarray:
    """The gaze minus the dot's known direction, from the head pose alone, (shift, frame, 2)."""
    return np.stack([take.gaze_off_target_deg(s * 1e6) for s in SHIFTS_MS])


def _spread(error: np.ndarray) -> float:
    """RMS of per-frame errors (n, 2) about their median. The median is the gaze's spatial error,
    which a time shift does not explain."""
    norm = np.linalg.norm(error - np.median(error, axis=0), axis=1)
    norm = norm[norm <= np.percentile(norm, 95)]  # a misfound dot must not pull the fit
    return float(np.sqrt(np.mean(norm**2)))


@dataclass
class Fit:
    shift_ms: float = np.nan
    spread: float = np.nan  # at the shift, in the errors' unit
    frames: int = 0
    why: str = ""  # empty if resolved
    at_edge: bool = False  # steadiest at the end of the search: the shift is beyond it

    @property
    def resolved(self) -> bool:
        return not self.why


def fit_shift(
    errors: np.ndarray,
    moving: np.ndarray,
    frames: np.ndarray | None = None,
    min_frames: int = MIN_FRAMES,
    min_moving: int = MIN_MOVING,
) -> Fit:
    """The shift of the eye tracker's times that keeps the gaze steadiest on the dot, over
    `frames` (default all). Every shift is judged on the same frames: those with the dot and the
    gaze at all of them, so a shift cannot win by losing hard frames to a blink."""
    used = np.isfinite(errors).all(axis=(0, 2))
    if frames is not None:
        used &= frames
    n = int(used.sum())
    if n < min_frames:
        return Fit(
            frames=n, why=f"{n} frames with the dot and the gaze, {min_frames} needed"
        )
    if (moving & used).sum() < min_moving:
        return Fit(
            frames=n,
            why=f"{int((moving & used).sum())} with the head moving, {min_moving} needed",
        )
    cost = np.array([_spread(e[used]) for e in errors])
    k = int(np.argmin(cost))
    # An edge counts only if the cost still falls into it; a flat curve tells nothing.
    inner = 1 if k == 0 else len(cost) - 2
    if k in (0, len(cost) - 1) and cost[k] < cost[inner]:
        return Fit(
            frames=n,
            why=f"steadiest at the edge of the search, {SHIFTS_MS[k]:+.0f} ms",
            at_edge=True,
        )
    if k in (0, len(cost) - 1):
        return Fit(frames=n, why="no clear minimum")
    a, b, c = cost[k - 1 : k + 2]
    curve = a - 2 * b + c
    if not curve > 0:
        return Fit(frames=n, why="no clear minimum")
    step = SHIFTS_MS[1] - SHIFTS_MS[0]
    return Fit(SHIFTS_MS[k] + step * 0.5 * (a - c) / curve, float(b), n)


def window_shifts(take: Take, errors: np.ndarray) -> tuple[list[float], list[float]]:
    """The shift fitted in each 2 s window with enough head motion, and the start (s) of each
    window whose shift lies beyond the search."""
    s = (take.frame_t_ns - take.frame_t_ns[0]) * 1e-9
    moving = take.head_rate_deg_s >= MOVING_DEG_S
    shifts, beyond = [], []
    for start in np.arange(0, s[-1], WINDOW_S):
        window = (s >= start) & (s < start + WINDOW_S)
        f = fit_shift(errors, moving, window, MIN_WINDOW_FRAMES, MIN_WINDOW_MOVING)
        if f.resolved:
            shifts.append(f.shift_ms)
        elif f.at_edge:
            beyond.append(float(start))
    return shifts, beyond


@dataclass
class Result:
    fit: Fit
    held_out: Fit
    residual_ms: float = np.nan  # the held-out take's shift minus the fit take's
    varies_ms: float = np.nan  # the fit take's windows: the farthest from its shift
    worst_window_ms: float = (
        np.nan
    )  # the held-out take's windows: the farthest from the fit
    verdict: str = ""
    code: int = 2


def analyse(fit_take: Take, held_take: Take, errors=errors_px) -> Result:
    """Each take's shift and its 2 s windows' shifts. The held-out take's windows are judged
    against the fit take's shift, the correction a user would apply. The verdict is the worst of
    the residual and the windows."""
    fits, windows, beyond = [], [], []
    for take in (fit_take, held_take):
        e = errors(take)
        fits.append(fit_shift(e, take.head_rate_deg_s >= MOVING_DEG_S))
        w, b = window_shifts(take, e) if fits[-1].resolved else ([], [])
        windows.append(w)
        beyond.append(b)
    r = Result(*fits)
    # A window beyond the search fails the run whatever else is missing.
    edges = [
        f"the {name} take's window at {start:g} s is beyond the search"
        for name, b in (("fit", beyond[0]), ("held-out", beyond[1]))
        for start in b
    ]
    if edges:
        r.verdict = "over the hard limit; " + "; ".join(edges)
        r.code = 1
        return r
    for name, f, w in (
        ("fit", r.fit, windows[0]),
        ("held-out", r.held_out, windows[1]),
    ):
        if not f.resolved:
            r.verdict = f"the {name} take resolves no shift: {f.why}"
            return r
        if len(w) < MIN_WINDOWS:
            r.verdict = (
                f"the {name} take resolves {len(w)} 2 s windows, {MIN_WINDOWS} needed"
            )
            return r
    r.residual_ms = r.held_out.shift_ms - r.fit.shift_ms
    r.varies_ms = float(np.max(np.abs(np.array(windows[0]) - r.fit.shift_ms)))
    r.worst_window_ms = float(np.max(np.abs(np.array(windows[1]) - r.fit.shift_ms)))
    worst = max(abs(r.residual_ms), r.varies_ms, r.worst_window_ms)
    r.verdict = (
        "target met"
        if worst <= TARGET_MS
        else "target missed"
        if worst <= LIMIT_MS
        else "over the hard limit"
    )
    if r.varies_ms > TARGET_MS:
        r.verdict += f"; the fit take's windows vary by up to {r.varies_ms:.1f} ms"
    if r.worst_window_ms > TARGET_MS:
        r.verdict += (
            f"; a held-out window is {r.worst_window_ms:.1f} ms off the fitted shift"
        )
    r.code = 0 if worst <= LIMIT_MS else 1
    return r


def spatial_error(take: Take, shift_ms: float) -> tuple[float, float, float, int]:
    """Median distance of the gaze from the dot while the head is still: in pixels, in degrees
    from them, in degrees from the head pose alone; and the frames."""
    still = take.head_rate_deg_s < STILL_DEG_S
    error = take.gaze_px(shift_ms * 1e6) - take.dot_px
    used = np.isfinite(error).all(axis=1) & still
    if not used.any():
        return np.nan, np.nan, np.nan, 0
    px = float(np.median(np.linalg.norm(error[used], axis=1)))
    origin, toward = take.gaze_in_head(shift_ms * 1e6)
    pose_deg = float(
        np.median(angle_deg(toward[used], take.target_in_head[used] - origin[used]))
    )
    return (
        px,
        float(np.degrees(np.arctan(px / take.focal_px))),
        pose_deg,
        int(used.sum()),
    )


def report(fit_take: Take, held_take: Take) -> int:
    r = analyse(fit_take, held_take)
    shift = r.fit.shift_ms if r.fit.resolved else 0.0
    for name, take in (("fit", fit_take), ("held out", held_take)):
        found = np.isfinite(take.dot_px).all(axis=1).mean()
        px, deg, pose_deg, n = spatial_error(take, shift)
        if n == 0:
            still = "no still frames with the dot and the gaze"
        else:
            gross = (
                "  GROSS: far above ~1 degree, look for a bug"
                if deg > GROSS_DEG
                else ""
            )
            still = (
                f"still: {px:.1f} px ({deg:.2f} deg) median from the dot over {n} frames, "
                f"{pose_deg:.2f} deg from the head pose alone{gross}"
            )
        print(f"{name}: dot found in {found:.0%} of frames; {still}")
    if r.code == 2:
        print(f"not resolved: {r.verdict}")
        return 2
    print(
        f"shift of the eye tracker's times: {r.fit.shift_ms:+.1f} ms on the fit take "
        f"(spread {r.fit.spread:.1f} px), {r.held_out.shift_ms:+.1f} ms on the held-out take "
        f"(spread {r.held_out.spread:.1f} px); fit take's 2 s windows within {r.varies_ms:.1f} ms of "
        f"its shift, held-out windows within {r.worst_window_ms:.1f} ms of it"
    )
    head = analyse(fit_take, held_take, errors_deg)
    print(
        f"from the head pose alone: {head.fit.shift_ms:+.1f} ms fit, "
        f"{head.held_out.shift_ms:+.1f} ms held out"
    )
    print(
        f"residual {r.residual_ms:+.1f} ms against {TARGET_MS:g} ms (limit {LIMIT_MS:g} ms): "
        f"{r.verdict}"
    )
    return r.code


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("fit")
    parser.add_argument("held_out")
    args = parser.parse_args(argv)
    return report(load(args.fit), load(args.held_out))


if __name__ == "__main__":
    sys.exit(main())
