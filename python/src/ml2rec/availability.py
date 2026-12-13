"""Which streams a recording skips, and which outputs it can still support.

A stream whose permission is missing is skipped: it keeps its place in the file, empty, and the
recording goes on without it; nothing is ever switched on. Then each output's support is computed
again. No stream that another `needs_streams` needs a permission (the registry's tests hold it), so
a skip never takes a needed stream away. The Unity package does the same in
C# (`Availability`), against the same cases (`registry/availability_cases.json`).
"""

from __future__ import annotations

from .reader import Recording
from .resolver import load_registry
from .sources import source_states


def missing_permissions(
    streams, declared, granted, registry: dict | None = None
) -> dict[str, list[str]]:
    """Each permission that the streams need and the app lacks, with the streams that need it.

    A permission is missing when the manifest does not declare it, or when it is dangerous and not
    granted; a normal one is granted at install."""
    registry = registry or load_registry()
    levels = registry.get("permission_levels", {})
    out: dict[str, list[str]] = {}
    for stream in streams:
        for p in registry["streams"].get(stream, {}).get("permissions", []):
            lacking = p not in declared or (
                levels.get(p, "dangerous") == "dangerous" and p not in granted
            )
            if lacking:
                out.setdefault(p, []).append(stream)
    return out


def availability(streams, skips: dict[str, dict], registry: dict | None = None) -> dict:
    """What a recording of `streams` that skips `skips` (stream -> {"reason", "detail"}) leaves:
    every skipped stream and the outputs it supports."""
    registry = registry or load_registry()
    streams = list(streams)
    skipped = {s: dict(skips[s]) for s in streams if s in skips}
    supported, unsupported = [], {}
    for output, entry in registry["outputs"].items():
        why = [
            f"{n} skipped" if n in skipped else f"{n} not recorded"
            for n in entry["needs"]
            if n in skipped or n not in streams
        ]
        if why:
            unsupported[output] = ", ".join(why)
        else:
            supported.append(output)
    return {"skipped": skipped, "outputs": {"supported": supported, "unsupported": unsupported}}


def skips_for(streams, declared, granted, registry: dict | None = None) -> dict[str, dict]:
    """What a start skips for the permissions it lacks: each stream that needs a missing one, with
    the first it lacks."""
    out: dict[str, dict] = {}
    for permission, needers in missing_permissions(streams, declared, granted, registry).items():
        for s in needers:
            out.setdefault(s, {"reason": "permission_missing", "detail": permission})
    return out


def skipped_in(rec: Recording) -> dict[str, dict]:
    """The streams a recording skipped, from each one's first `source_state`."""
    return {
        label: {"reason": h.intervals[0].reason, "detail": h.intervals[0].detail}
        for label, h in source_states(rec).items()
        if h.skipped
    }


def recording_availability(rec: Recording) -> dict:
    """What a recording skipped and the outputs it supports: from what `config_json` asked for and
    the skips its `source_state` records say."""
    return availability(rec.config.get("streams", {}), skipped_in(rec))
