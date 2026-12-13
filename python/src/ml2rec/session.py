"""A session folder, read as one timeline.

A sleep of the headset ends a recording's file. With `resume_after_sleep` the recording goes on in
the next file of its folder: `recording.vrs`, then `recording_2.vrs` and so on, each tagged with the
file it continues. Here they are one recording, with each sleep a gap. CLOCK_MONOTONIC does not
count the time asleep, so on it the gap is short: it lasts from the pause that the sleep began with
to the first sample of the next file. Nothing links one file's `world` to the next's: if the runtime
placed its spaces anew after the sleep, poses in `world` jump at the join. Not tested on the headset
yet.

    session = Session("20260102T030405Z_app_p01")
    gaze = session.table("eye_gaze")
    for gap in session.gaps():
        ...
"""

from __future__ import annotations

import json
import re
from collections.abc import Iterator, Sequence
from functools import cached_property
from pathlib import Path

import numpy as np

from .lifecycle import Interval, app_gaps
from .reader import Recording, Sample, _joined
from .timequery import TimeDomain, TimeQuery, index_at


def recording_files(folder: str | Path) -> list[Path]:
    """The folder's recordings in order: as session.json lists them, a missing one too (a copy that
    did not finish), else by their numbers."""
    folder = Path(folder)
    sidecar = folder / "session.json"
    if sidecar.exists():
        listed = json.loads(sidecar.read_text()).get("recordings")
        if listed:
            return [folder / r["file"] for r in listed]

    def number(path: Path) -> int:
        found = re.fullmatch(r"recording(?:_(\d+))?\.vrs", path.name)
        return int(found.group(1) or 1) if found else 0

    return sorted((p for p in folder.glob("recording*.vrs") if number(p)), key=number)


class Session:
    """The recordings of a session folder, one after the other."""

    def __init__(self, folder: str | Path):
        self.folder = Path(folder)
        files = recording_files(self.folder)
        missing = [p.name for p in files if not p.exists()]
        if missing:
            raise FileNotFoundError(
                f"{self.folder}: session.json lists {', '.join(missing)}, missing"
            )
        self.recordings = [Recording(path) for path in files]
        if not self.recordings:
            raise FileNotFoundError(f"no recording in {self.folder}")

    def __len__(self) -> int:
        return len(self.recordings)

    @cached_property
    def labels(self) -> list[str]:
        """Every stream label of any of the files, in the first file's order."""
        out: list[str] = []
        for rec in self.recordings:
            out += [s.label for s in rec.streams if s.label not in out]
        return out

    def _with(self, label: str) -> list[Recording]:
        found = [rec for rec in self.recordings if rec.has(label)]
        if not found:
            raise KeyError(f"no stream labelled {label!r}; have {self.labels}")
        return found

    def table(self, label: str) -> dict:
        """The stream's table over every file, one after the other."""
        return _joined([rec.table(label) for rec in self._with(label)])

    def samples(self, label: str) -> dict:
        """As `Recording.samples`, over every file."""
        return _joined([rec.samples(label) for rec in self._with(label)])

    def times_ns(self, label: str) -> np.ndarray:
        """As `Recording.times_ns`, over every file."""
        return np.concatenate([rec.times_ns(label) for rec in self._with(label)])

    def _end_times_ns(self, label: str) -> np.ndarray:
        """Times holding a stream's first and last samples across files."""
        parts = self._with(label)
        first = np.zeros(0, dtype=np.int64)
        first_i = -1
        for i, rec in enumerate(parts):
            t = rec._end_times_ns(label)
            if len(t):
                first, first_i = t, i
                break
        if first_i < 0:
            return first
        for j in range(len(parts) - 1, first_i, -1):
            t = parts[j]._end_times_ns(label)
            if len(t):
                return np.concatenate([first, t])
        return first

    def get(
        self,
        label: str,
        t_ns: int,
        domain: TimeDomain = TimeDomain.MONOTONIC,
        query: TimeQuery = TimeQuery.CLOSEST,
    ) -> Sample | None:
        """A stream's sample at a time, in whichever file has it, or None, as `Recording.get`.

        A time in another domain is converted with the pairs of the file whose span holds it, or of
        the last file that began before it.
        """
        parts = self._with(label)
        if domain is not TimeDomain.MONOTONIC:
            t_ns = int(self._part_for(parts, t_ns, domain).to_monotonic(domain, t_ns)[0])
        ends = [(rec, rec.times_ns(label)) for rec in parts]
        times = np.concatenate([t for _, t in ends])
        # An app record may be stamped up to 1 s ahead, and the file after a sleep begin before it.
        order = np.argsort(times, kind="stable") if np.any(np.diff(times) < 0) else None
        i = index_at(times if order is None else times[order], int(t_ns), query)
        if i < 0:
            return None
        if order is not None:
            i = int(order[i])
        for rec, t in ends:
            if i < len(t):
                return Sample(rec, label, i, int(t[i]))
            i -= len(t)
        return None

    @staticmethod
    def _part_for(parts: list[Recording], t_ns: int, domain: TimeDomain) -> Recording:
        chosen = parts[0]
        for rec in parts:
            begin = rec.span_ns
            if begin and int(rec.from_monotonic(domain, begin[0])[0]) <= t_ns:
                chosen = rec
        return chosen

    def iter_all(self, streams: Sequence[str] | None = None) -> Iterator[Sample]:
        """The samples of all streams, or of some, in time order: file by file."""
        for rec in self.recordings:
            have = {s.label for s in rec.streams}
            labels = [label for label in streams if label in have] if streams else None
            if labels == []:
                continue
            yield from rec.iter_all(labels)

    def gaps(self) -> list[Interval]:
        """The app's gaps in every file, and the sleeps between the files (`sleep`)."""
        out: list[Interval] = []
        for before, after in zip(self.recordings, self.recordings[1:], strict=False):
            pauses = [g for g in app_gaps(before) if g.what == "pause"]
            end = before.span_ns[1] if before.span_ns else 0
            begin = pauses[-1].begin_ns if pauses else end
            nxt = after.span_ns[0] if after.span_ns else begin
            out.append(Interval(begin, max(begin, nxt), "sleep"))
        for rec in self.recordings:
            gaps = app_gaps(rec)
            if rec is not self.recordings[-1] and rec.end_reason == "sleep" and gaps:
                gaps = gaps[:-1] if gaps[-1].what == "pause" else gaps  # the sleep, told above
            out += gaps
        return sorted(out, key=lambda i: i.begin_ns)

    def video(self, label: str) -> SessionVideo:
        """The stream's video over every file."""
        return SessionVideo([rec.video(label) for rec in self._with(label) if rec.count(label)])


class SessionVideo:
    """A video stream over every file: frame i of the whole is decoded from the file that has it.

    Each file begins with a keyframe, so its frames decode on their own.
    """

    def __init__(self, parts: list):
        self._parts = parts
        self.timestamps_ns = np.concatenate([p.timestamps_ns for p in parts])

    def __len__(self) -> int:
        return len(self.timestamps_ns)

    def frame(self, i: int) -> np.ndarray:
        """Frame i of the whole, as `VideoStream.frame`."""
        for part in self._parts:
            if i < len(part):
                return part.frame(i)
            i -= len(part)
        raise IndexError(i)

    def index_at(self, t_ns: int, query: TimeQuery = TimeQuery.CLOSEST) -> int:
        """As `VideoStream.index_at`, over every file."""
        return index_at(self.timestamps_ns, t_ns, query)
