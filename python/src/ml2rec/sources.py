"""What each stream's source did while it recorded: opening, ready, unavailable or failed.

From the recorder's `source_state` events, folded by their `seq` into intervals, and the
`source_summary` written at the stop (docs/format.md). Streams the recorder writes itself (the
registry's `"source_state": false`) have none.
"""

from __future__ import annotations

from dataclasses import dataclass, field

from .events import recorder_events
from .reader import Recording
from .resolver import load_registry

STATES = ("opening", "ready", "unavailable", "failed")


@dataclass(frozen=True)
class SourceInterval:
    """A time the source spent in one state, on the recording's clock."""

    begin_ns: int
    end_ns: int
    state: str
    reason: str
    """An id of the registry's `source_state_reasons`, or the stream's own; empty when ready."""
    detail: str


@dataclass
class SourceHistory:
    """One stream's source, from its first state to the end of the file."""

    stream: str
    intervals: list[SourceInterval] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)
    """Why the record cannot be trusted: a bad payload, a gap in `seq`, a broken summary."""

    @property
    def skipped(self) -> bool:
        """Whether the recorder left the stream out from the start (unavailable, never opened)."""
        return bool(self.intervals) and self.intervals[0].state == "unavailable"

    @property
    def opened(self) -> bool:
        """Whether its open ever had an outcome."""
        return any(i.state != "opening" for i in self.intervals)

    def where(self, *states: str) -> list[SourceInterval]:
        """Its intervals in those states."""
        return [i for i in self.intervals if i.state in states]


def reports_state(label: str) -> bool:
    """Whether the core notes the stream's source: all registry streams but those it writes."""
    entry = load_registry()["streams"].get(label)
    return entry is not None and entry.get("source_state", True)


def _reasons(label: str) -> set[str]:
    registry = load_registry()
    own = registry["streams"].get(label, {}).get("source_state_reasons", {})
    return {""} | set(registry["source_state_reasons"]) | set(own)


def source_states(rec: Recording, end_ns: int | None = None) -> dict[str, SourceHistory]:
    """Every stream's source history, by label. `end_ns` closes the last interval of each; by
    default the end of the recording's span, or the last state seen if that is later."""
    events = recorder_events(rec)
    notes: dict[str, list[dict]] = {}
    out: dict[str, SourceHistory] = {}
    summary = None
    for e in events:
        if e.name == "source_summary":
            summary = e.payload
        elif e.name == "source_state":
            p = e.payload
            if not isinstance(p, dict) or not isinstance(p.get("stream"), str):
                out.setdefault("", SourceHistory("")).problems.append(
                    "a source_state without a stream"
                )
                continue
            notes.setdefault(p["stream"], []).append(p)
    span = rec.span_ns
    last = max((int(n.get("observed_ns", 0)) for ns in notes.values() for n in ns), default=0)
    end = end_ns if end_ns is not None else max(span[1] if span else 0, last)
    for stream, ns in notes.items():
        history = out.setdefault(stream, SourceHistory(stream))
        good = []
        for n in ns:
            problem = _problem(stream, n)
            if problem:
                history.problems.append(problem)
            else:
                good.append(n)
        good.sort(key=lambda n: n["seq"])
        seqs = [n["seq"] for n in good]
        if seqs != list(range(1, len(seqs) + 1)):
            history.problems.append(
                f"its source_state seq runs {_runs(seqs)}, not 1 to {len(seqs)}"
            )
        for i, n in enumerate(good):
            stop = good[i + 1]["observed_ns"] if i + 1 < len(good) else max(end, n["observed_ns"])
            history.intervals.append(
                SourceInterval(n["observed_ns"], stop, n["state"], n["reason"], n["detail"])
            )
    streams = summary.get("streams") if isinstance(summary, dict) else None
    for stream, history in out.items():
        if not stream:
            continue
        if streams is None:
            history.problems.append("the file has no source_summary")
            continue
        counts = streams.get(stream)
        if not isinstance(counts, dict):
            history.problems.append("the source_summary does not list it")
            continue
        noted, written, lost = (counts.get(k) for k in ("noted", "written", "lost"))
        if lost:
            history.problems.append(f"{lost} of its source states were lost")
        if noted != written or noted != len(notes.get(stream, [])):
            history.problems.append(
                f"the source_summary says {noted} states noted and {written} written; "
                f"the file holds {len(notes.get(stream, []))}"
            )
    for stream in (streams or {}).keys() - out.keys():
        out[stream] = SourceHistory(stream, problems=["the source_summary lists it, with no state"])
    return out


def _problem(stream: str, n: dict) -> str | None:
    if n.get("state") not in STATES:
        return f"a source_state of {n.get('state')!r}, which is no state"
    if not isinstance(n.get("seq"), int) or not isinstance(n.get("observed_ns"), int):
        return "a source_state without seq or observed_ns"
    if not isinstance(n.get("reason"), str) or not isinstance(n.get("detail"), str):
        return "a source_state without reason or detail"
    if n["reason"] not in _reasons(stream):
        return f"a source_state with the reason {n['reason']!r}, which the registry does not know"
    return None


def _runs(seqs: list[int]) -> str:
    return ", ".join(str(s) for s in seqs[:8]) + (", ..." if len(seqs) > 8 else "")
