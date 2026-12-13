"""What each stream's source did while it recorded: opening, ready, unavailable or failed.

From the recorder's `source_state` events, ordered by `observed_ns` and folded into intervals
(docs/format.md). Streams the recorder writes itself (the registry's `"source_state": false`) have
none. That each record is well formed is the writer's to guarantee (host tests); a malformed one is
left out.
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
    """`permission_missing` or `error`; empty for opening and ready."""
    detail: str

    @property
    def why(self) -> str:
        """The reason, with its detail."""
        return self.reason + (f": {self.detail}" if self.detail else "")


@dataclass
class SourceHistory:
    """One stream's source, from its first state to the end of the file."""

    stream: str
    intervals: list[SourceInterval] = field(default_factory=list)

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


def notes_lost(rec: Recording) -> int:
    """How many source states the recorder could not write (`source_notes_lost`); 0 for none."""
    lost = [e.payload for e in recorder_events(rec) if e.name == "source_notes_lost"]
    return sum(int(p.get("count", 1)) if isinstance(p, dict) else 1 for p in lost)


def source_states(rec: Recording) -> dict[str, SourceHistory]:
    """Every stream's source history, by label. The last interval of each ends at the end of the
    recording's span, or at the last state seen if that is later."""
    notes: dict[str, list[dict]] = {}
    for e in recorder_events(rec):
        p = e.payload
        if e.name == "source_state" and _well_formed(p):
            notes.setdefault(p["stream"], []).append(p)
    span = rec.span_ns
    last = max((n["observed_ns"] for ns in notes.values() for n in ns), default=0)
    end = max(span[1] if span else 0, last)
    out: dict[str, SourceHistory] = {}
    for stream, ns in notes.items():
        ns.sort(key=lambda n: n["observed_ns"])
        history = out[stream] = SourceHistory(stream)
        for i, n in enumerate(ns):
            stop = ns[i + 1]["observed_ns"] if i + 1 < len(ns) else end
            history.intervals.append(
                SourceInterval(n["observed_ns"], stop, n["state"], n["reason"], n["detail"])
            )
    return out


def skipped_in(rec: Recording) -> dict[str, SourceInterval]:
    """The streams a recording skipped, each with its first state, which says why."""
    return {label: h.intervals[0] for label, h in source_states(rec).items() if h.skipped}


def _well_formed(p) -> bool:
    return (
        isinstance(p, dict)
        and isinstance(p.get("stream"), str)
        and p.get("state") in STATES
        and isinstance(p.get("observed_ns"), int)
        and isinstance(p.get("reason"), str)
        and isinstance(p.get("detail"), str)
    )
