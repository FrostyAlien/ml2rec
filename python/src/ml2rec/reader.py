"""Reading ml2rec recordings.

A recording is one VRS file. Streams are found by their `label` stream tag; every data record's
metadata becomes a column, so `rec.table("eye_gaze")["tracker_timestamp_ns"]` is a numpy array.
All times are int64 nanoseconds on the headset's CLOCK_MONOTONIC unless a column says otherwise.

    rec = Recording("recording.vrs")
    gaze = rec.get("eye_gaze", t_ns, TimeDomain.UNITY, TimeQuery.BEFORE)
    for sample in rec.iter_all(streams=["rgb_cv", "eye_gaze"], skip_begin_s=5):
        ...

Metadata is read at once and kept. Video is decoded only when a frame is asked for.
"""

from __future__ import annotations

import json
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import dataclass, field
from functools import cached_property
from pathlib import Path

import numpy as np
import pyvrs

from .resolver import app_field_type
from .timequery import TimeDomain, TimeQuery, index_at, interpolate_pairs
from .video import VideoDecoder


@dataclass(frozen=True)
class StreamInfo:
    """A stream of the file: its VRS id (`214-1`), flavor, label and stream tags."""

    stream_id: str
    flavor: str
    label: str
    tags: dict

    @property
    def is_video(self) -> bool:
        """Whether it is an RGB video stream."""
        return self.stream_id.startswith("214-")

    @property
    def is_imu(self) -> bool:
        """Whether it is an IMU stream, whose records hold several samples each."""
        return self.stream_id.startswith("1202-")

    @property
    def in_span(self) -> bool:
        """Whether the stream's first and last sample count for when the recording ran.

        Time pairs and statistics do not: while the cameras close they go on alone. Nor do the app's
        streams, which it writes when it likes.
        """
        return not (self.label == "stats" or self.label.startswith(("time_", "app_")))

    @property
    def is_app(self) -> bool:
        """Whether the app declared and wrote it (`app_streams`)."""
        return self.label.startswith("app_")


# Stats' end_reason (docs/format.md).
END_REASONS = {1: "stop", 2: "sleep", 3: "storage_low"}

# What a sample's time is, the first that a stream has.
TIME_COLUMNS = ("capture_timestamp_ns", "tracker_timestamp_ns", "monotonic_timestamp_ns")


def _column(values: list):
    first = values[0]
    if isinstance(first, tuple):
        return np.asarray(values, dtype=np.float64)
    if isinstance(first, list):
        rows = [np.asarray(v) for v in values]
        return np.stack(rows) if len({r.shape for r in rows}) == 1 else rows
    if isinstance(first, bool):
        return np.asarray(values, dtype=bool)
    if isinstance(first, (int, np.integer)):
        return np.asarray(values, dtype=np.int64)
    if isinstance(first, (float, np.floating)):
        return np.asarray(values, dtype=np.float64)
    return values


def _columns(times: list[float], rows: list[dict], types: dict | None = None) -> dict:
    """`types`: the numpy type of some columns, which then keep it (an app stream's fields)."""
    table: dict = {"record_timestamp_s": np.asarray(times)}
    for key in rows[0] if rows else ():
        values = [row.get(key) for row in rows]
        table[key] = np.asarray(values, types[key]) if types and key in types else _column(values)
    return table


def _rows(table: dict) -> int:
    return len(next(iter(table.values()))) if table else 0


def _joined(chunks: list[dict]) -> dict:
    """Tables one after the other, as one. An empty one, which has no columns but the record times,
    adds nothing."""
    filled = [chunk for chunk in chunks if _rows(chunk)]
    if not filled:
        return chunks[0] if chunks and chunks[0] else {"record_timestamp_s": np.zeros(0)}
    out = {}
    for key in filled[0]:
        parts = [chunk[key] for chunk in filled]
        if all(isinstance(p, np.ndarray) for p in parts) and len({p.shape[1:] for p in parts}) == 1:
            out[key] = np.concatenate(parts)
        else:
            out[key] = [value for part in parts for value in part]
    return out


def _per_sample(table: dict) -> dict:
    """An IMU table with a row per sample, in the order of the file, with repeated ones."""
    if len(table["record_timestamp_s"]) == 0:
        return {}
    counts = [len(v) for v in table["capture_timestamp_ns"]]
    out = {"arrival_timestamp_ns": np.repeat(table["arrival_timestamp_ns"], counts)}
    for key, values in table.items():
        if key not in ("record_timestamp_s", "arrival_timestamp_ns"):
            out[key] = np.concatenate(values)
    return out


@dataclass(frozen=True)
class Sample:
    """One sample of a stream; `sample["column"]` is its value in that column."""

    recording: Recording = field(repr=False)
    label: str
    index: int
    t_ns: int

    def t(self, domain: TimeDomain) -> int:
        """The sample's time on another clock."""
        return int(self.recording.from_monotonic(domain, self.t_ns)[0])

    def __getitem__(self, column: str):
        return self.recording.samples(self.label)[column][self.index]

    def keys(self) -> list[str]:
        return list(self.recording.samples(self.label))

    def frame(self) -> np.ndarray:
        """The picture of a video stream's sample, decoded now."""
        return self.recording.video(self.label).frame(self.index)


class Recording:
    """A recording, opened for reading."""

    def __init__(self, path: str | Path):
        """Opens the file, the first part of a split one. Records are read when asked for."""
        self.path = Path(path)
        self._reader = pyvrs.SyncVRSReader(str(self.path))
        self._tables: dict[str, dict] = {}
        self._samples: dict[str, dict] = {}
        self._videos: dict[str, VideoStream] = {}
        self._pairs: dict[TimeDomain, tuple[np.ndarray, np.ndarray]] = {}

    @cached_property
    def file_tags(self) -> dict:
        """The file's tags (docs/format.md), as strings."""
        return dict(self._reader.file_tags)

    @cached_property
    def config(self) -> dict:
        """The resolved configuration the core recorded; empty if the file has none."""
        return json.loads(self.file_tags.get("config_json", "{}"))

    @cached_property
    def streams(self) -> list[StreamInfo]:
        """Every stream of the file, as a list of `StreamInfo`, in VRS id order."""
        out = []
        for sid in sorted(self._reader.stream_ids):
            tags = dict(self._reader.stream_tags[sid])
            info = self._reader.get_stream_info(sid)
            out.append(StreamInfo(sid, info.get("flavor", ""), tags.get("label", sid), tags))
        return out

    def stream(self, label: str) -> StreamInfo:
        """The stream with that label. Raises KeyError, naming the labels there are."""
        for s in self.streams:
            if s.label == label:
                return s
        raise KeyError(f"no stream labelled {label!r}; have {[s.label for s in self.streams]}")

    def has(self, label: str) -> bool:
        """Whether the file has a stream with that label."""
        return any(s.label == label for s in self.streams)

    def _records(self, label: str, record_type: str = "data"):
        sid = self.stream(label).stream_id
        return self._reader.filtered_by_fields(stream_ids={sid}, record_types={record_type})

    def configuration(self, label: str) -> dict:
        """The stream's latest configuration; values that arrive late come in a second record."""
        recs = self._records(label, "configuration")
        if len(recs) == 0:
            return {}
        last = recs[len(recs) - 1]
        return dict(last.metadata_blocks[0]) if len(last.metadata_blocks) > 0 else {}

    def count(self, label: str) -> int:
        """The number of data records, from the file's index."""
        return self._reader.get_records_count(self.stream(label).stream_id, pyvrs.RecordType.DATA)

    def table(self, label: str) -> dict:
        """Every data record's metadata as columns, plus `record_timestamp_s`."""
        if label not in self._tables:
            self._tables[label] = _joined(list(self.table_chunks(label)))
        return self._tables[label]

    def forget_table(self, label: str) -> None:
        """Lets go of a stream's table, which `table` keeps; `samples` keeps its own."""
        self._tables.pop(label, None)

    def table_chunks(self, label: str, records: int = 4096) -> Iterator[dict]:
        """`table` in parts of that many records, each read when asked for and not kept."""
        times, rows = [], []
        types = self._app_types(label)
        for r in self._records(label):  # every step reads the record from the file
            times.append(r.timestamp)
            if len(r.metadata_blocks) > 0:
                rows.append(dict(r.metadata_blocks[0]))
            if len(times) == records:
                yield _columns(times, rows, types)
                times, rows = [], []
        if times:
            yield _columns(times, rows, types)

    def _app_types(self, label: str) -> dict:
        """An app stream's fields with their declared types; empty for the recorder's streams."""
        declaration = self.config.get("app_streams", {}).get(label)
        if not declaration:
            return {}
        return {f["name"]: app_field_type(f["type"]) for f in declaration["fields"]}

    def samples(self, label: str) -> dict:
        """A stream's samples as columns, one row per sample, in time order.

        This is `table`, except for the IMU, whose records hold several samples each. There, a
        sample that the sensor gave a second time is there once; `table` has everything.
        """
        if not self.stream(label).is_imu:
            return self.table(label)
        if label not in self._samples:
            out = _per_sample(self.table(label))
            if out:
                _, keep = np.unique(out["capture_mltime_ns"], return_index=True)
                out = {key: values[keep] for key, values in out.items()}
            self._samples[label] = out
        return self._samples[label]

    def sample_chunks(self, label: str, records: int = 4096) -> Iterator[dict]:
        """`samples` in parts, each read when asked for and not kept."""
        newest = -1
        for table in self.table_chunks(label, records):
            if self.stream(label).is_imu:
                table = _per_sample(table)
                t = table["capture_mltime_ns"]
                newest_before = np.maximum.accumulate(np.concatenate([[newest], t]))
                keep = t > newest_before[:-1]
                newest = newest_before[-1]
                table = {key: values[keep] for key, values in table.items()}
            yield table

    def times_ns(self, label: str) -> np.ndarray:
        """The time of every sample of a stream."""
        s = self.samples(label)
        for key in TIME_COLUMNS:
            if key in s:
                return s[key]
        return np.rint(np.asarray(s.get("record_timestamp_s", [])) * 1e9).astype(np.int64)

    @cached_property
    def span_ns(self) -> tuple[int, int] | None:
        """The times of the first and the last sample of the streams that are `in_span`."""
        times = [self._end_times_ns(s.label) for s in self.streams if s.in_span]
        times = [t for t in times if len(t)]
        return (int(min(map(np.min, times))), int(max(map(np.max, times)))) if times else None

    def _end_times_ns(self, label: str) -> np.ndarray:
        """Times that hold a stream's first and last, without reading all of a large stream."""
        if label == "events":
            # Not the recorder's own (kind 4): they go on while the cameras close.
            s = self.samples(label)
            return self.times_ns(label)[np.asarray(s.get("kind", []), dtype=np.int64) != 4]
        if not self.stream(label).is_imu:
            return self.times_ns(label)
        records = self._records(label)
        ends = [records[i] for i in {0, len(records) - 1} if len(records)]
        return np.concatenate(
            [r.metadata_blocks[0]["capture_timestamp_ns"] for r in ends] or [np.zeros(0)]
        )

    def get(
        self,
        label: str,
        t_ns: int,
        domain: TimeDomain = TimeDomain.MONOTONIC,
        query: TimeQuery = TimeQuery.CLOSEST,
    ) -> Sample | None:
        """A stream's sample at a time, or None: before the first sample and after the last.

        CLOSEST gives the first or the last sample there, as projectaria_tools does.
        """
        times = self.times_ns(label)
        i = index_at(times, int(self.to_monotonic(domain, t_ns)[0]), query)
        return None if i < 0 else Sample(self, label, i, int(times[i]))

    def iter_all(
        self,
        streams: Sequence[str] | None = None,
        skip_begin_s: float = 0.0,
        skip_end_s: float = 0.0,
        subsample: int | Mapping[str, int] = 1,
    ) -> Iterator[Sample]:
        """The samples of all streams, or of some, in time order.

        The skipped times are cut off the recording, not off each stream. `subsample` keeps every
        nth sample of a stream; given per stream, the others are kept whole.
        """
        labels = [s.label for s in self.streams] if streams is None else list(streams)
        begin, end = self.span_ns or (0, 0)
        begin, end = begin + round(skip_begin_s * 1e9), end - round(skip_end_s * 1e9)
        times, which, index = [], [], []
        for k, label in enumerate(labels):
            t = self.times_ns(label)
            keep = np.ones(len(t), bool)
            if skip_begin_s:
                keep &= t >= begin
            if skip_end_s:
                keep &= t <= end
            step = subsample if isinstance(subsample, int) else subsample.get(label, 1)
            i = np.flatnonzero(keep)[::step]
            times.append(t[i])
            which.append(np.full(len(i), k))
            index.append(i)
        if not labels:
            return
        all_times, all_which, all_index = map(np.concatenate, (times, which, index))
        for i in np.argsort(all_times, kind="stable"):
            yield Sample(self, labels[all_which[i]], int(all_index[i]), int(all_times[i]))

    @cached_property
    def end_reason(self) -> str | None:
        """How the recording ended: `stop` if the app stopped it, `sleep` if a sleep of the
        device ended it, `storage_low` if free storage fell under 128 MiB, None if it was cut off
        (a crash, a kill, a full disk)."""
        if not self.has("stats") or self.count("stats") == 0:
            return None
        reasons = [int(r) for r in self.table("stats").get("end_reason", []) if r]
        return END_REASONS.get(reasons[-1]) if reasons else None

    def final_counts(self) -> dict[str, dict[str, int]]:
        """The core's counters at the last stats record: stream label -> counter -> value."""
        if not self.has("stats") or self.count("stats") == 0:
            return {}
        t = self.table("stats")
        keys = (
            "frames_in",
            "frames_written",
            "frames_dropped",
            "bytes_written",
            "frames_without_poses",
            "frames_input_busy",
        )
        labels = self.configuration("stats")["stream_labels"]
        return {label: {k: int(t[k][-1][i]) for k in keys} for i, label in enumerate(labels)}

    # ---- Time -------------------------------------------------------------------------------

    def time_pairs(self, domain: TimeDomain) -> tuple[np.ndarray, np.ndarray]:
        """The recorded (monotonic, domain) times of a clock."""
        t = self.table(f"time_{domain.value}")
        return t["monotonic_timestamp_ns"], t["domain_timestamp_ns"]

    def to_monotonic(self, domain: TimeDomain, t_ns) -> np.ndarray:
        """Times of another clock on the recording's own."""
        mono, other = self._conversion_pairs(domain)
        return interpolate_pairs(other, mono, np.atleast_1d(t_ns))

    def from_monotonic(self, domain: TimeDomain, t_ns) -> np.ndarray:
        """Times of the recording on another clock."""
        mono, other = self._conversion_pairs(domain)
        return interpolate_pairs(mono, other, np.atleast_1d(t_ns))

    def _conversion_pairs(self, domain: TimeDomain) -> tuple[np.ndarray, np.ndarray]:
        if domain not in self._pairs:
            self._pairs[domain] = self._find_conversion_pairs(domain)
        return self._pairs[domain]

    def _find_conversion_pairs(self, domain: TimeDomain) -> tuple[np.ndarray, np.ndarray]:
        if domain is TimeDomain.MONOTONIC:
            return np.zeros(1, np.int64), np.zeros(1, np.int64)
        if domain is not TimeDomain.UNITY or not self.has("unity_frame"):
            return self.time_pairs(domain)
        t = self.table("unity_frame")
        mono = t.get("capture_timestamp_ns")
        if mono is None or len(mono) < 2:
            return self.time_pairs(domain)
        # One offset per recording: single Unity frames, the first above all, read the clock late.
        unity = np.rint(t["unity_realtime_s"] * 1e9).astype(np.int64)
        ends = mono[[0, -1]]
        return ends, ends + int(np.median(unity - mono))

    # ---- Video ------------------------------------------------------------------------------

    def video(self, label: str) -> VideoStream:
        """The stream's video. It is the same object on every call, so its decoder goes on."""
        if label not in self._videos:
            self._videos[label] = VideoStream(self, label)
        return self._videos[label]


class VideoStream:
    """The frames of a video stream, decoded one at a time when asked for."""

    def __init__(self, rec: Recording, label: str):
        self._rec = rec
        self.label = label
        self.config = rec.configuration(label)
        self._records = rec._records(label)
        self.table = rec.table(label)
        self.timestamps_ns = self.table["capture_timestamp_ns"]
        self._decoder = VideoDecoder(
            self.config.get("image_codec_name", "H.265"),
            self.packet,
            self.table["image_key_frame_index"],
            self.config["image_width"],
            self.config["image_height"],
        )

    def __len__(self) -> int:
        return len(self._records)

    def packet(self, i: int) -> bytes:
        """Frame i as recorded: H.265 in Annex-B."""
        return np.asarray(self._records[i].image_blocks[0]).tobytes()

    def frame(self, i: int) -> np.ndarray:
        """Frame i, decoded from its keyframe, as RGB uint8 (height, width, 3)."""
        return self._decoder.frame(i)

    def index_at(self, t_ns: int, query: TimeQuery = TimeQuery.CLOSEST) -> int:
        """The index of the frame captured at a time, or -1, as `Recording.get` finds samples.

        By default the frame whose capture time is closest to `t_ns`; BEFORE and AFTER as in
        `TimeQuery`.
        """
        return index_at(self.timestamps_ns, t_ns, query)

    def frame_at(self, t_ns: int, query: TimeQuery = TimeQuery.CLOSEST):
        """(picture, index) of the frame captured at a time, or (None, -1) if there is none.

        The frame is found as `index_at` finds it: by default the closest. The picture is RGB
        uint8, (height, width, 3).
        """
        i = self.index_at(t_ns, query)
        return (None, -1) if i < 0 else (self.frame(i), i)
