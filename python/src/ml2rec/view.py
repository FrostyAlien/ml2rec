"""The Rerun view of a recording, on one timeline: `t_ns`, the headset's CLOCK_MONOTONIC.

It shows the videos with the gaze point, a 3D view of the head's path, the gaze rays, the rendered
views and the cameras, plots of the gaze, pupils, eyelids, IMU, frame times and device, the
calibration and fit, and the app's events.

Data goes to Rerun a part at a time and is not kept here, so this process needs about as much
memory as the gaze and head pose tables. Video goes as it was recorded, still encoded: the viewer
decodes it.
"""

from __future__ import annotations

import json
import sys
from collections.abc import Iterable, Sequence
from pathlib import Path

import numpy as np

from . import events
from .check import CALIBRATIONS, FITS, state_name
from .gaze import (
    UnsupportedError,
    camera_in_world,
    gaze_in_video,
    gaze_in_world,
    without_mltime,
)
from .geometry import Pose
from .reader import Recording
from .sync import column_times_ns, column_valid

TIMELINE = "t_ns"
VIDEO_PART_FRAMES = 60
TABLE_PART_RECORDS = 4096
# The distance looked at is reliable, or not: see GazePoints.
GAZE_COLOURS = {True: (60, 220, 60), False: (255, 150, 0)}
# Sampled streams; the others are rare and are never thinned.
SUBSAMPLED = ("eye_gaze", "head_pose", "rendered_pose", "unity_frame", "imu_")


def view(
    rec: Recording,
    streams: Sequence[str] | None = None,
    subsample: int = 1,
    skip_begin_s: float = 0.0,
    skip_end_s: float = 0.0,
    save: str | Path | None = None,
) -> None:
    """Sends a recording, or some streams of it, to a new Rerun viewer, or to an .rrd file.

    `subsample` keeps every nth sample of the sampled streams (gaze, head and rendered pose, Unity
    frames, IMU); video is never thinned, since its frames need each other. The skipped seconds are
    cut off the recording. Video then starts at the keyframe before the cut.
    """
    try:
        import rerun as rr
    except ImportError as e:
        raise ImportError("the viewer needs Rerun: pip install 'ml2rec[view]'") from e
    out = rr.RecordingStream("ml2rec")
    if save is None:
        out.spawn()
    else:
        out.save(save)
    labels = [s.label for s in rec.streams] if streams is None else list(streams)
    _View(rr, out, rec, labels, subsample, skip_begin_s, skip_end_s).send()
    out.disconnect()  # which ends the file


class _View:
    def __init__(self, rr, out, rec: Recording, labels, subsample, skip_begin_s, skip_end_s):
        self.rr, self.out, self.rec, self.labels = rr, out, rec, labels
        self.subsample = subsample
        span = rec.span_ns or (0, 0)
        self.begin = span[0] + round(skip_begin_s * 1e9) if skip_begin_s else None
        self.end = span[1] - round(skip_end_s * 1e9) if skip_end_s else None
        self.views: dict[str, list] = {"video": [], "3d": [], "plots": []}

    def send(self) -> None:
        rr, rec = self.rr, self.rec
        self.out.log("world", rr.ViewCoordinates.RIGHT_HAND_Y_UP, static=True)
        self.out.log("mlworld", rr.ViewCoordinates.RIGHT_HAND_Y_UP, static=True)
        for label in self.labels:
            if rec.count(label) == 0:
                continue
            if label == "eye_gaze":
                self._eyes()
            elif label == "head_pose":
                self._head()
            elif label == "rendered_pose":
                self._rendered()
            elif label == "unity_frame":
                self._unity_frames()
            elif label == "device_status":
                self._device()
            elif label == "calibration":
                self._calibration()
            elif label == "events":
                self._events()
            elif rec.stream(label).is_app:
                self._app(label)
            elif rec.stream(label).is_imu:
                self._imu(label)
            elif rec.stream(label).is_video:
                self._video(label)
        self._blueprint()

    # ---- Sending ------------------------------------------------------------------------------

    def _kept(self, t: np.ndarray, label: str | None = None) -> np.ndarray:
        """Indices of the times within the cut, every nth for sampled streams."""
        keep = np.ones(len(t), bool)
        if self.begin is not None:
            keep &= t >= self.begin
        if self.end is not None:
            keep &= t <= self.end
        step = self.subsample if label and label.startswith(SUBSAMPLED) else 1
        return np.flatnonzero(keep)[::step]

    def _send(self, entity: str, t_ns: np.ndarray, columns: Iterable) -> None:
        if len(t_ns) == 0:
            return
        time = self.rr.TimeColumn(TIMELINE, duration=np.asarray(t_ns, "timedelta64[ns]"))
        self.out.send_columns(entity, [time], columns)

    def _plot(self, entity: str, t_ns, values, valid=None, names=None) -> None:
        """One series, or one per column of `values`; the invalid samples are gaps."""
        if len(t_ns) == 0:
            return
        values = np.asarray(values, dtype=np.float64).reshape(len(t_ns), -1).copy()
        if valid is not None:
            values[~np.asarray(valid, bool)] = np.nan
        series = self.rr.SeriesLines(names=names or entity.rsplit("/", 1)[1])
        self.out.log(entity, series, static=True)
        column = self.rr.Scalars.columns(scalars=values.ravel())
        self._send(entity, t_ns, column.partition([values.shape[1]] * len(values)))
        group = entity.split("/")[1]
        if group not in self.views["plots"]:
            self.views["plots"].append(group)

    def _states(self, entity: str, t_ns: np.ndarray, states: Sequence[str]) -> None:
        """A lane of states. The state at the start of the cut is shown from there."""
        t = np.asarray(t_ns)
        i = self._kept(t)
        if self.begin is not None:
            before = np.flatnonzero(t < self.begin)
            i = np.r_[before[-1:], i]
        shown = t[i] if self.begin is None else np.maximum(t[i], self.begin)
        self._send(entity, shown, self.rr.StateChange.columns(state=[states[k] for k in i]))

    # ---- Streams ------------------------------------------------------------------------------

    def _eyes(self) -> None:
        rec, label = self.rec, "eye_gaze"
        g = rec.table(label)
        for column, entity in [
            ("gaze_confidence", "plots/confidence/combined"),
            ("left/confidence", "plots/confidence/left"),
            ("right/confidence", "plots/confidence/right"),
            ("left/pupil_diameter", "plots/pupil_diameter/left"),
            ("right/pupil_diameter", "plots/pupil_diameter/right"),
            ("left/openness", "plots/openness/left"),
            ("right/openness", "plots/openness/right"),
        ]:
            if column not in g:
                continue
            t = column_times_ns(rec, label, column)
            i = self._kept(t, label)
            i = i[t[i] > 0]  # an invalid per-eye sample may have no time
            self._plot(entity, t[i], g[column][i], column_valid(rec, label, column)[i])
        try:
            rays = gaze_in_world(rec)
        except UnsupportedError as e:
            print(f"ml2rec view: the gaze rays are not shown: {e}", file=sys.stderr)
            return
        i = self._kept(rays.t_ns, label)
        ok = rays.valid[i]
        arrows = self.rr.Arrows3D.columns(
            origins=rays.origin_m[i][ok], vectors=rays.direction[i][ok]
        ).partition(ok.astype(int))
        self._send("world/gaze", rays.t_ns[i], arrows)
        self._use_3d("world")

    def _head(self) -> None:
        rec, label = self.rec, "head_pose"
        h = rec.table(label)
        t = rec.times_ns(label)
        i = self._kept(t, label)
        tracked = column_valid(rec, label, "T_world_head_qxyzw")[i]
        self._poses("world/head", t[i], Pose.from_columns(h, "T_world_head")[i], tracked, 0.1)
        # The path is drawn whole; it breaks where the head was not tracked.
        at = h["T_world_head_txyz_m"][i]
        parts = np.split(np.arange(len(i)), np.flatnonzero(np.diff(tracked.astype(int))) + 1)
        strips = [at[p] for p in parts if len(p) > 1 and tracked[p[0]]]
        self.out.log("world/head_path", self.rr.LineStrips3D(strips), static=True)
        self._use_3d("world")

    def _rendered(self) -> None:
        rec, label = self.rec, "rendered_pose"
        r = rec.table(label)
        t = rec.times_ns(label)
        i = self._kept(t, label)
        valid = np.asarray(r["in_world"], bool)[i]
        for side in ("left", "right"):
            pose = Pose.from_columns(r, f"T_world_{side}view")[i]
            self._poses(f"world/rendered_pose/{side}", t[i], pose, valid, 0.05)
        self._use_3d("world")

    def _poses(self, entity: str, t_ns, pose: Pose, valid: np.ndarray, axis_m: float) -> None:
        """Poses over time; where they are not valid, Rerun hides the entity and its children."""
        valid = valid & np.isfinite(pose.qxyzw).all(axis=1) & np.isfinite(pose.txyz_m).all(axis=1)
        q = np.where(valid[:, None], pose.qxyzw, 0.0)  # Rerun's mark of an invalid transform
        txyz = np.where(valid[:, None], pose.txyz_m, 0.0)
        self.out.log(entity, self.rr.TransformAxes3D(axis_length=axis_m), static=True)
        self._send(entity, t_ns, self.rr.Transform3D.columns(translation=txyz, quaternion=q))

    def _app(self, label: str) -> None:
        """Each numeric field of an app stream as a series, an `f32[N]` field as N."""
        t = self.rec.times_ns(label)
        i = self._kept(t)
        for name, values in self.rec.samples(label).items():
            if name in ("record_timestamp_s", "capture_timestamp_ns"):
                continue
            values = np.asarray(values)
            names = [f"{name}_{k}" for k in range(values.shape[1])] if values.ndim > 1 else None
            self._plot(f"plots/{label}/{name}", t[i], values[i], names=names)

    def _imu(self, label: str) -> None:
        kind = "acceleration_m_per_s2" if "accelerometer" in label else "angular_velocity_rad_per_s"
        entity = f"plots/{label.rsplit('_', 1)[1]}/{label}"
        names = [f"{label} {axis}" for axis in "xyz"]
        seen = 0
        for part in self.rec.sample_chunks(label, TABLE_PART_RECORDS):
            if not part:
                continue
            t = part["capture_timestamp_ns"]
            # The step counts from the stream's first sample, not each part's.
            i = self._kept(t)
            i = i[(seen + i) % self.subsample == 0]
            seen += len(t)
            self._plot(entity, t[i], part[kind][i], names=names)
            self.out.flush()

    def _unity_frames(self) -> None:
        rec, label = self.rec, "unity_frame"
        u = rec.table(label)
        t = rec.times_ns(label)
        i = self._kept(t, label)
        self._plot("plots/frame_time_ms/app", t[i], u["delta_time_s"][i] * 1e3)
        for column in ("cpu_main_thread_ms", "cpu_render_thread_ms", "gpu_frame_ms"):
            self._plot(f"plots/frame_time_ms/{column[:-3]}", t[i], u[column][i])
        self._plot("plots/frame_time_ms/recording", t[i], u["main_thread_capture_ms"][i])

    def _device(self) -> None:
        rec, label = self.rec, "device_status"
        d = rec.table(label)
        t = rec.times_ns(label)
        i = self._kept(t, label)
        for column in ("battery_percent", "battery_temperature_deg_c", "thermal_status"):
            values = np.asarray(d[column][i], dtype=np.float64)
            self._plot(f"plots/device/{column}", t[i], values, values >= 0)

    def _calibration(self) -> None:
        c = self.rec.table("calibration")
        t = self.rec.times_ns("calibration")
        for key, names in (("headset_fit", FITS), ("eye_calibration", CALIBRATIONS)):
            self._states(f"states/{key}", t, [state_name(names, int(k)) for k in c[key]])

    def _events(self) -> None:
        rec = self.rec
        rows = [(m.t_ns, "mark", m.name, m.payload) for m in events.marks(rec)]
        rows += [(m.t_ns, "app", m.name, m.payload) for m in events.states(rec)]
        lanes: dict[str, list[tuple[int, int]]] = {}
        for span in events.spans(rec):
            rows.append((span.begin_ns, "begin", span.name, span.payload))
            lanes.setdefault(span.name, []).append((span.begin_ns, 1))
            if span.end_ns is not None:
                rows.append((span.end_ns, "end", span.name, span.end_payload))
                lanes[span.name].append((span.end_ns, -1))
        rows.sort(key=lambda row: row[0])
        t = np.array([row[0] for row in rows], np.int64)
        text = [
            " ".join([kind, name, *([json.dumps(payload)] if payload is not None else [])])
            for _, kind, name, payload in rows
        ]
        i = self._kept(t)
        self._send("events", t[i], self.rr.TextLog.columns(text=[text[k] for k in i]))
        app = [row for row in rows if row[1] == "app"]
        self._states("states/app", np.array([r[0] for r in app], np.int64), [r[2] for r in app])
        for name, changes in lanes.items():
            changes.sort()
            still_open = np.cumsum([change for _, change in changes])
            states = [name if n > 0 else "" for n in still_open]
            span_t = np.array([time for time, _ in changes], np.int64)
            self._states(self.rr.new_entity_path(["states", "span", name]), span_t, states)

    def _video(self, label: str) -> None:
        rr, rec = self.rr, self.rec
        video = rec.video(label)
        t = video.timestamps_ns
        kept = self._kept(t)
        if len(kept) == 0:
            return
        key_index = video.table["image_key_frame_index"]
        frames = np.arange(kept[0] - key_index[kept[0]], kept[-1] + 1)
        root, unlinked = self._camera(label, frames)
        self.views["video"].append((root, label))
        entity = f"{root}/{label}/video"
        self.out.log(entity, rr.VideoStream(codec=rr.VideoCodec.H265), static=True)
        for part in np.array_split(frames, max(1, len(frames) // VIDEO_PART_FRAMES)):
            samples = [np.frombuffer(video.packet(int(k)), np.uint8) for k in part]
            keys = key_index[part] == 0
            self._send(entity, t[part], rr.VideoStream.columns(sample=samples, is_keyframe=keys))
            self.out.flush()  # so that no more than a part waits in memory
        self._plot(f"plots/frame_time_ms/{label}", t[kept[1:]], np.diff(t[kept]) * 1e-6)
        gaze = "eye_gaze" in self.labels
        if unlinked:
            what = (
                "the gaze in it and its camera in world are" if gaze else "its camera in world is"
            )
            print(f"ml2rec view: {label}: {what} not shown: {unlinked}", file=sys.stderr)
            return
        if gaze:
            self._gaze_points(label, f"{root}/{label}/gaze", frames)
        missing = int(np.sum(without_mltime(rec, label)[frames]))
        if missing:
            what = "the gaze in them and their camera are" if gaze else "their camera is"
            print(
                f"ml2rec view: {label}: {missing} of {len(frames)} frames have no MLTime, so "
                f"{what} not shown",
                file=sys.stderr,
            )

    def _camera(self, label: str, frames: np.ndarray) -> tuple[str, UnsupportedError | None]:
        """Sends the camera's pose and intrinsics; returns the space it is in, and if that is not
        `world`, why."""
        rr, rec = self.rr, self.rec
        v = rec.table(label)
        unlinked = None
        try:
            root, pose = "world", camera_in_world(rec, label)
        except UnsupportedError as e:
            if "T_mlworld_camera_qxyzw" not in v:
                return "mlworld", e
            root, pose, unlinked = "mlworld", Pose.from_columns(v, "T_mlworld_camera"), e
        self._use_3d(root)
        entity = f"{root}/{label}"
        t = v["capture_timestamp_ns"]
        valid = column_valid(rec, label, "T_mlworld_camera_qxyzw")
        self._poses(entity, t[frames], pose[frames], valid[frames], 0.05)
        self.out.log(entity, rr.Pinhole.from_fields(camera_xyz=rr.ViewCoordinates.RUB), static=True)
        if "focal_length_px" not in v:
            return root, unlinked
        config = rec.configuration(label)
        size = [config["image_width"], config["image_height"]]
        fx, fy = v["focal_length_px"][frames].T
        cx, cy = v["principal_point_px"][frames].T + 0.5  # Rerun's pixel corners are on integers
        zero, one = np.zeros(len(frames)), np.ones(len(frames))
        matrices = np.stack([fx, zero, cx, zero, fy, cy, zero, zero, one], axis=1)
        # Intrinsics change a few times a minute; they are sent when they do.
        known = column_valid(rec, label, "focal_length_px")[frames]
        k = np.flatnonzero(known & np.r_[True, np.any(np.diff(matrices, axis=0) != 0, axis=1)])
        pinholes = rr.Pinhole.columns(
            image_from_camera=matrices[k].reshape(-1, 3, 3), resolution=[size] * len(k)
        )
        self._send(entity, t[frames][k], pinholes)
        return root, unlinked

    def _gaze_points(self, label: str, entity: str, frames: np.ndarray) -> None:
        try:
            points = gaze_in_video(self.rec, label)
        except UnsupportedError as e:
            print(f"ml2rec view: {label}: the gaze in it is not shown: {e}", file=sys.stderr)
            return
        ok = np.isfinite(points.pixel[frames]).all(axis=1)
        pixel = points.pixel[frames][ok] + 0.5
        colours = [GAZE_COLOURS[bool(r)] for r in points.distance_reliable[frames][ok]]
        self.out.log(entity, self.rr.Points2D.from_fields(radii=-6.0), static=True)
        column = self.rr.Points2D.columns(positions=pixel, colors=colours)
        self._send(entity, points.t_ns[frames], column.partition(ok.astype(int)))

    # ---- Layout -------------------------------------------------------------------------------

    def _use_3d(self, root: str) -> None:
        if root not in self.views["3d"]:
            self.views["3d"].append(root)

    def _blueprint(self) -> None:
        import rerun.blueprint as rrb

        left = [
            rrb.Spatial2DView(origin=f"{root}/{label}", name=label)
            for root, label in self.views["video"]
        ]
        left += [rrb.Spatial3DView(origin=root, name=root) for root in self.views["3d"]]
        right = [rrb.TimeSeriesView(origin=f"plots/{g}", name=g) for g in self.views["plots"]]
        if right:
            right = [rrb.Tabs(*right)]
        if any(label in self.labels for label in ("calibration", "events")):
            right += [rrb.StateTimelineView(origin="states"), rrb.TextLogView(origin="events")]
        columns = [rrb.Vertical(*views) for views in (left, right) if views]
        if columns:
            self.out.send_blueprint(rrb.Blueprint(rrb.Horizontal(*columns)))
