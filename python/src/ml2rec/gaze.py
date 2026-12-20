"""Outputs computed from the gaze: rays in the world, and the point looked at in the video."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .geometry import CameraModel, Pose, ProjectionFlag
from .reader import Recording
from .resolver import load_registry
from .sync import column_valid, default_gap_ns, direction, linear, resample
from .world import crosses_world_change

# eye_gaze confidence: 0 low, 1 medium, 2 high. An unworn headset reports valid gaze, always low.
DEFAULT_MIN_CONFIDENCE = 1
# Farther than this the eyes are almost parallel, so where the gaze rays meet says little.
RELIABLE_VERGENCE_M = 1.0
# capture_time_source of a frame with only Camera2's sensor timestamp (docs/format.md).
TIME_FROM_SENSOR = 2


class UnsupportedError(ValueError):
    """The recording lacks what an output needs. The message names it."""


def _require_output(rec: Recording, key: str, output: str) -> None:
    """The streams the registry says the output `key` needs; the requirement lives there only."""
    entry = load_registry()["outputs"].get(key)
    if entry is None:
        raise UnsupportedError(f"{output}: the registry has no output {key}")
    for label in entry["needs"]:
        _require(rec, output, label)


def _require(rec: Recording, output: str, label: str, *columns: str) -> None:
    if not rec.has(label):
        raise UnsupportedError(f"{output} needs the stream {label}, which was not recorded")
    if len(rec.times_ns(label)) == 0:
        raise UnsupportedError(f"{output} needs the stream {label}, which has no samples")
    missing = [c for c in columns if c not in rec.samples(label)]
    if missing:
        raise UnsupportedError(f"{output} needs {', '.join(missing)} in the stream {label}")


@dataclass(frozen=True)
class GazeRays:
    """Gaze rays in `world`, one per gaze sample. Those that are not valid are NaN."""

    t_ns: np.ndarray
    origin_m: np.ndarray
    direction: np.ndarray
    valid: np.ndarray


def gaze_in_world(
    rec: Recording,
    min_confidence: int = DEFAULT_MIN_CONFIDENCE,
    max_gap_ns: int | None = None,
) -> GazeRays:
    """The combined gaze placed in `world` with the head pose at each gaze sample's time.

    The head pose is interpolated, never across a gap (`max_gap_ns`, by default 1.5 periods).
    """
    output = "gaze in world"
    _require_output(rec, "gaze_ray_in_world", output)
    _require(rec, output, "eye_gaze", "gaze_origin_in_head_m", "gaze_direction_in_head")
    _require(rec, output, "head_pose", "T_world_head_txyz_m", "T_world_head_qxyzw")
    g = rec.table("eye_gaze")
    t = rec.times_ns("eye_gaze")
    at = resample(rec, "head_pose", "T_world_head_txyz_m", t, max_gap_ns)
    turn = resample(rec, "head_pose", "T_world_head_qxyzw", t, max_gap_ns)
    T_world_head = Pose(at.values, turn.values)
    valid = at.valid & turn.valid & g["gaze_valid"] & (g["gaze_confidence"] >= min_confidence)
    origin = T_world_head.points(g["gaze_origin_in_head_m"])
    toward = T_world_head.directions(g["gaze_direction_in_head"])
    origin[~valid], toward[~valid] = np.nan, np.nan
    return GazeRays(t, origin, toward, valid)


@dataclass(frozen=True)
class GazePoints:
    """The point looked at in each frame of a video stream.

    Pixels are NaN where `flag`, a ProjectionFlag, is not OK; NO_INPUT means that the gaze, its
    distance, the link between the frames or the camera's pose or intrinsics is missing there.
    """

    t_ns: np.ndarray
    pixel: np.ndarray
    flag: np.ndarray
    distance_m: np.ndarray
    distance_reliable: np.ndarray


def gaze_in_video(
    rec: Recording,
    label: str,
    T_world_head: Pose | None = None,
    T_mlworld_head: Pose | None = None,
    distance_m: float | np.ndarray | None = None,
    min_confidence: int = DEFAULT_MIN_CONFIDENCE,
    max_gap_ns: int | None = None,
) -> GazePoints:
    """The gaze point in the frames of `rgb_cv` or `rgb_mr`, at each frame's exposure time.

    The gaze is in `world` and the camera's pose in `mlworld`. What links them is the head's pose in
    both at the exposure, one per frame (NaN where there is none); by default they are read from the
    recording.

    The point lies on the gaze ray at `distance_m` (one, or one per frame), by default where the
    eyes' rays meet. That distance is reliable only within about a metre; see `distance_reliable`.

    The camera pose of MR frames is the physical RGB camera's, which matches real-world targets
    in `rgb_mr` (1.65 px static RMS on ML2 OS 1.12.0). When OpenXR Secondary View is disabled,
    virtual graphics composited into `rgb_mr` render from near the left-eye viewpoint rather than
    the RGB camera centre, adding a depth-dependent virtual-to-real parallax (~25 px at 1.5 m).

    The per-frame link assumes OpenXR's VIEW space and Magic Leap's head frame are the same rigid
    frame; on ML2 OS 1.12.0, `T_world_head @ T_mlworld_head.inverse()` held constant within
    0.19 um and 0.044 mdeg (p95) across head motion. On a runtime where those frames differ by a
    fixed offset, projected points shift in a view-dependent way that `ml2rec check` cannot detect.
    """
    output = f"gaze in {label}"
    _require_output(rec, f"gaze_point_in_{label}", output)
    _require(
        rec,
        output,
        label,
        "T_mlworld_camera_txyz_m",
        "T_mlworld_camera_qxyzw",
        "focal_length_px",
        "principal_point_px",
        "distortion_k1_k2_p1_p2_k3",
    )
    T_world_camera = _camera_in_world(rec, label, output, T_world_head, T_mlworld_head)
    t = rec.times_ns(label)
    rays = gaze_in_world(rec, min_confidence, max_gap_ns)
    gap = default_gap_ns(rays.t_ns) if max_gap_ns is None else max_gap_ns
    origin = linear(rays.t_ns, rays.origin_m, t, gap, rays.valid).values
    toward = direction(rays.t_ns, rays.direction, t, gap, rays.valid).values
    # Not across a change of `world`: the rays on either side are in different spaces.
    crossed = crosses_world_change(rec, rays.t_ns[rays.valid], t)
    origin[crossed], toward[crossed] = np.nan, np.nan
    if distance_m is None:
        distance = _vergence_distance_m(rec, t, gap)
        reliable = distance <= RELIABLE_VERGENCE_M
    else:
        distance = np.broadcast_to(np.asarray(distance_m, dtype=np.float64), len(t)).copy()
        reliable = np.isfinite(distance)
    point_in_world = origin + toward * distance[:, None]

    point = T_world_camera.inverse().points(point_in_world)
    point[~column_valid(rec, label, "focal_length_px")] = np.nan
    pixel, flag = _project_by_frame(rec, label, point)
    return GazePoints(t, pixel, flag, distance, reliable)


def camera_in_world(
    rec: Recording,
    label: str,
    T_world_head: Pose | None = None,
    T_mlworld_head: Pose | None = None,
) -> Pose:
    """The camera's pose in `world` at each frame of `rgb_cv` or `rgb_mr`; NaN where it is unknown.

    It is recorded in `mlworld`. What links that to `world` is the head's pose in both at the
    exposure, one per frame; by default they are read from the recording.

    Verified on ML2 OS 1.12.0: `T_world_head @ T_mlworld_head.inverse()` held constant within
    0.19 um and 0.044 mdeg (p95) across head motion, matching physical targets to 1.58 px static
    RMS (`rgb_cv`) and 1.65 px (`rgb_mr`).
    """
    output = f"the camera of {label} in world"
    _require(rec, output, label, "T_mlworld_camera_txyz_m", "T_mlworld_camera_qxyzw")
    return _camera_in_world(rec, label, output, T_world_head, T_mlworld_head)


def _camera_in_world(
    rec: Recording,
    label: str,
    output: str,
    T_world_head: Pose | None,
    T_mlworld_head: Pose | None,
) -> Pose:
    video = rec.table(label)
    links = []
    for name, given in (("T_world_head", T_world_head), ("T_mlworld_head", T_mlworld_head)):
        # A column full of NaN is as good as none: nothing in the recording links the two.
        if given is None and not np.isfinite(video.get(f"{name}_qxyzw", np.nan)).any():
            raise UnsupportedError(
                f"{output} needs the head's pose in `world` and in `mlworld` at each frame's "
                f"exposure, which links the gaze to the camera. {label} has no {name}, and none "
                "was given"
            )
        links.append(given if given is not None else Pose.from_columns(video, name))
        if len(links[-1].qxyzw) != len(video["capture_timestamp_ns"]):
            raise ValueError(f"{name} must have one pose per frame of {label}")
    T_world_head, T_mlworld_head = links
    T_mlworld_camera = Pose.from_columns(video, "T_mlworld_camera")
    known = column_valid(rec, label, "T_mlworld_camera_qxyzw")
    T_mlworld_camera.txyz_m[~known], T_mlworld_camera.qxyzw[~known] = np.nan, np.nan
    return T_world_head @ T_mlworld_head.inverse() @ T_mlworld_camera


def without_mltime(rec: Recording, label: str) -> np.ndarray:
    """Which frames of a video stream have only the sensor's timestamp. Without an MLTime they have
    no head pose, so no camera pose in `world` and no gaze point."""
    source = rec.table(label).get("capture_time_source")
    if source is None:
        return np.zeros(len(rec.times_ns(label)), bool)
    return np.asarray(source) == TIME_FROM_SENSOR


def camera_model(rec: Recording, label: str, frame: int) -> CameraModel:
    """The camera of one frame of a video stream; its intrinsics change over time."""
    video, config = rec.table(label), rec.configuration(label)
    size = (config["image_width"], config["image_height"])
    if tuple(video["intrinsics_image_size_px"][frame]) != size:
        raise UnsupportedError(
            f"{label}: the intrinsics of frame {frame} are for a picture of "
            f"{video['intrinsics_image_size_px'][frame]}, the video is {size}"
        )
    return CameraModel(
        *size,
        tuple(video["focal_length_px"][frame]),
        tuple(video["principal_point_px"][frame]),
        tuple(video["distortion_k1_k2_p1_p2_k3"][frame]),
    )


def _project_by_frame(rec: Recording, label: str, points: np.ndarray):
    """Projects one point per frame, with the frame's own intrinsics."""
    video = rec.table(label)
    columns = ("focal_length_px", "principal_point_px", "distortion_k1_k2_p1_p2_k3")
    intrinsics = np.concatenate([video[c] for c in columns], axis=1)
    pixel = np.full((len(points), 2), np.nan)
    flag = np.full(len(points), ProjectionFlag.NO_INPUT, np.uint8)
    used = np.flatnonzero(np.isfinite(points).all(axis=1))
    # They change a few times a minute, so most frames share a model.
    _, first, group = np.unique(intrinsics[used], axis=0, return_index=True, return_inverse=True)
    for k, i in enumerate(first):
        frames = used[group.ravel() == k]
        pixel[frames], flag[frames] = camera_model(rec, label, used[i]).project(points[frames])
    return pixel, flag


def _vergence_distance_m(rec: Recording, at_ns: np.ndarray, max_gap_ns: int) -> np.ndarray:
    """How far along the gaze ray the fixation point lies."""
    _require(rec, "the distance looked at", "eye_gaze", "fixation_point_in_head_m")
    g = rec.table("eye_gaze")
    to_point = g["fixation_point_in_head_m"] - g["gaze_origin_in_head_m"]
    distance = np.sum(to_point * g["gaze_direction_in_head"], axis=1)
    valid = g["fixation_valid"] & (distance > 0)
    # The eyes turn in proportion to the inverse.
    inverse = np.divide(1, distance, out=np.full(len(distance), np.nan), where=valid)
    return 1 / linear(rec.times_ns("eye_gaze"), inverse, at_ns, max_gap_ns, valid).values
