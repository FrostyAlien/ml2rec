"""What a recording configuration records: the streams asked for and what they need.

The same function exists in C#. Both run the cases of `registry/resolver_cases.json`; a change here
is a change there.
"""

from __future__ import annotations

import json
import re
from functools import cache
from importlib import resources

import numpy as np

VERSION = 1


class ConfigError(ValueError):
    """Why a configuration cannot be recorded, one line per mistake."""

    def __init__(self, errors: list[str]):
        super().__init__("\n".join(errors))
        self.errors = errors


@cache
def load_registry() -> dict:
    """The package's copy of `registry/registry.json`."""
    return _data("registry.json")


def load_presets() -> dict:
    """The presets of the package's copy of `registry/presets.json`, by name."""
    return _data("presets.json")["presets"]


def _data(name: str) -> dict:
    return parse(resources.files("ml2rec").joinpath("data", name).read_text())


class _Pairs(list):
    pass


def parse(text: str) -> dict:
    """A configuration read from JSON. Raises ConfigError for a key given twice, as C# does."""
    config = _unique(json.loads(text, object_pairs_hook=_Pairs), "")
    if not isinstance(config, dict):
        raise ConfigError(["must be a JSON object"])
    return config


# In document order, so that the first key given twice is the one C#'s reader meets first.
def _unique(value, path: str):
    if isinstance(value, _Pairs):
        out = {}
        for key, item in value:
            at = f"{path}.{key}" if path else key
            if key in out:
                raise ConfigError([f"{at}: given twice"])
            out[key] = _unique(item, at)
        return out
    if isinstance(value, list):
        return [_unique(item, path) for item in value]
    return value


def resolve(config: dict, registry: dict | None = None, presets: dict | None = None) -> dict:
    """The resolved configuration, as the recorder gets it. Raises ConfigError."""
    registry = registry or load_registry()
    presets = load_presets() if presets is None else presets
    errors: list[str] = []
    config = _with_preset(config, presets, errors)
    streams, off, session, wanted = _checked(config, registry, errors)
    if errors:
        raise ConfigError(errors)

    reasons: dict[str, str] = {}

    def add(name: str, reason: str) -> bool:
        if name in streams:
            return False
        if name in off:
            errors.append(f"{reason}: needs {name}, which is switched off")
            return False
        if registry["streams"][name].get("sensitive"):
            errors.append(f"{reason}: needs {name}, which is never switched on by itself: add it")
            return False
        streams[name] = {}
        reasons[name] = reason
        return True

    for output in wanted:
        for name in registry["outputs"][output]["needs"]:
            add(name, f"outputs.{output}")
    for name, entry in registry["streams"].items():
        if entry.get("always"):
            add(name, "in every recording")
    pending = [name for name in registry["streams"] if name in streams]
    while pending:
        name = pending.pop(0)
        for needed in registry["streams"][name].get("needs_streams", []):
            if add(needed, f"streams.{name}"):
                pending.append(needed)
    streams = {
        name: {k: streams[name].get(k, o["default"]) for k, o in entry.get("options", {}).items()}
        for name, entry in registry["streams"].items()
        if name in streams
    }
    added = [{"stream": n, "reason": reasons[n]} for n in streams if n in reasons]
    _check_conflicts(streams, session, registry, errors)
    if errors:
        raise ConfigError(errors)

    supported, unsupported, warnings = [], {}, []
    for output, entry in registry["outputs"].items():
        missing = [n for n in entry["needs"] if n not in streams]
        if missing:
            unsupported[output] = missing
            continue
        supported.append(output)
        better = [n for n in entry.get("improved_by", []) if n not in streams]
        if output in wanted and better:
            warnings.append(f"outputs.{output}: better with {', '.join(better)}")
    out = {"version": VERSION}
    if "preset" in config:
        out["preset"] = config["preset"]
    out |= session
    out["streams"] = streams
    out["added"] = added
    out["outputs"] = {"wanted": wanted, "supported": supported, "unsupported": unsupported}
    out["warnings"] = warnings
    if config.get("app_streams"):
        out["app_streams"] = config[
            "app_streams"
        ]  # checked by the core, which is the one authority
    return out


# An app stream field's type (docs/format.md, App streams): its numpy type and its size in bytes.
APP_TYPES = {
    "i8": np.int8,
    "u8": np.uint8,
    "i16": np.int16,
    "u16": np.uint16,
    "i32": np.int32,
    "u32": np.uint32,
    "i64": np.int64,
    "u64": np.uint64,
    "f32": np.float32,
    "f64": np.float64,
}


def app_field_type(kind: str):
    """The numpy type of an app stream field's values: `f32[N]` is float32, N to a row."""
    return np.float32 if kind.startswith("f32[") else APP_TYPES[kind]


def app_field_bytes(kind: str) -> int:
    """The bytes of an app stream field: `f32[N]` takes 4 N."""
    if kind.startswith("f32["):
        return 4 * int(kind[4:-1])
    return np.dtype(APP_TYPES[kind]).itemsize


def estimates(resolved: dict, registry: dict | None = None) -> dict:
    """What a resolved configuration asks of the headset, as C#'s ResolvedConfig gives it: the
    Android permissions its streams need, and bytes per second and encoder sessions, estimated from
    the registry, not measured."""
    registry = registry or load_registry()
    permissions: list[str] = []
    rate_bytes, sessions = 0.0, 0
    for name, options in resolved["streams"].items():
        entry = registry["streams"][name]
        permissions += [p for p in entry.get("permissions", []) if p not in permissions]
        sessions += entry.get("encoder_sessions", 0)
        option = entry.get("rate_option")
        rate = float(options[option]) if option else float(entry.get("rate_hz", 0))
        if "default_bits_per_pixel" not in entry:
            rate_bytes += rate * entry.get("bytes_per_sample", 0)
            continue
        bits = float(options["bitrate_bps"])
        if bits == 0:
            bits = options["width"] * options["height"] * rate * entry["default_bits_per_pixel"]
        rate_bytes += bits / 8
    for declaration in resolved.get("app_streams", {}).values():
        # Each record is its time, then its fields; an event stream counts 0, as the recorder's do.
        # The core checks the declaration: the estimate leaves out a type it does not know.
        kinds = [f.get("type", "") for f in declaration.get("fields", [])]
        payload = sum(
            app_field_bytes(k) for k in kinds if k in APP_TYPES or re.fullmatch(r"f32\[\d+\]", k)
        )
        rate_bytes += float(declaration.get("rate_hz", 0)) * (payload + 8)
    return {
        "permissions": permissions,
        "bytes_per_second": rate_bytes,
        "encoder_sessions": sessions,
    }


def _with_preset(config: dict, presets: dict, errors: list[str]) -> dict:
    """The preset's values, replaced by the configuration's own."""
    if "preset" not in config:
        return config
    name = config["preset"]
    if not isinstance(name, str):
        errors.append("preset: must be a string")
        return config
    if name not in presets:
        errors.append(f"preset: no preset {name}")
        return config
    preset = presets[name]
    merged = {k: v for k, v in preset.items() if k not in ("streams", "measured")}
    merged |= {k: v for k, v in config.items() if k != "streams"}
    streams = {n: dict(o) for n, o in preset["streams"].items()}
    own = config.get("streams", {})
    if not isinstance(own, dict):
        return merged | {"streams": own}
    for n, options in own.items():
        streams[n] = {**streams.get(n, {}), **options} if isinstance(options, dict) else options
    return merged | {"streams": streams}


def _checked(
    config: dict, registry: dict, errors: list[str]
) -> tuple[dict, set[str], dict, list[str]]:
    """The enabled streams with the options given, the streams switched off, the session options,
    and the wanted outputs."""
    known = {"version", "preset", "streams", "outputs", "app_streams", *registry["session"]}
    errors += [f"{key}: unknown" for key in config if key not in known]
    if type(config.get("version")) is not int or config["version"] != VERSION:
        errors.append(f"version: must be {VERSION}")
    session = {}
    for key, option in registry["session"].items():
        session[key] = config.get(key, option["default"])
        problem = _problem(session[key], option)
        if problem:
            errors.append(f"{key}: {problem}")
    streams: dict[str, dict] = {}
    off: set[str] = set()
    given = config.get("streams")
    if not isinstance(given, dict):
        errors.append("streams: must be an object")
        given = {}
    for name, options in given.items():
        if name not in registry["streams"]:
            errors.append(f"streams.{name}: no such stream")
            continue
        if not isinstance(options, dict):
            errors.append(f"streams.{name}: must be an object")
            continue
        entry = registry["streams"][name]
        for key, value in options.items():
            path = f"streams.{name}.{key}"
            if key == "enabled":
                if not isinstance(value, bool):
                    errors.append(f"{path}: must be true or false")
                elif not value and entry.get("always"):
                    errors.append(f"{path}: {name} is in every recording")
            elif key not in entry.get("options", {}):
                errors.append(f"{path}: unknown")
            else:
                problem = _problem(value, entry["options"][key])
                if problem:
                    errors.append(f"{path}: {problem}")
        if options.get("enabled", True) is not False:
            streams[name] = {k: v for k, v in options.items() if k != "enabled"}
        else:
            off.add(name)
    wanted = config.get("outputs", [])
    names = [o for o in wanted if isinstance(o, str)] if isinstance(wanted, list) else []
    if not isinstance(wanted, list) or len(names) < len(wanted):
        errors.append("outputs: must be a list of strings")
    errors += [f"outputs: no output {o}" for o in names if o not in registry["outputs"]]
    return streams, off, session, names


def _problem(value, option: dict) -> str | None:
    if option["type"] == "boolean":
        return None if isinstance(value, bool) else "must be true or false"
    if option["type"] == "choice":
        choices = option["choices"]
        ok = isinstance(value, str) and value in choices
        return None if ok else f"must be one of {', '.join(choices)}"
    integer = option["type"] == "integer"
    if type(value) is int or (type(value) is float and not integer):
        if option["min"] <= value <= option["max"]:
            return None
    kind = "an integer" if integer else "a number"
    return f"must be {kind} from {option['min']} to {option['max']}"


def _check_conflicts(streams: dict, session: dict, registry: dict, errors: list[str]) -> None:
    limit = registry.get("max_encoder_sessions")
    if limit is not None:
        sessions = sum(registry["streams"][name].get("encoder_sessions", 0) for name in streams)
        if sessions > limit:
            errors.append(f"streams: needs {sessions} encoder sessions, limit is {limit}")
    for name in streams:
        entry = registry["streams"][name]
        for key, value in entry.get("needs_session", {}).items():
            if session[key] != value:
                errors.append(f"streams.{name}: needs {key} to be {value}")
        for other, options in entry.get("same_options", {}).items():
            for key in options:
                if other in streams and streams[name][key] != streams[other][key]:
                    errors.append(f"streams.{name}.{key}: must equal streams.{other}.{key}")
        for option, needs in entry.get("option_needs", {}).items():
            if streams[name][option] == entry["options"][option]["default"]:
                continue
            path = f"streams.{name}.{option}"
            for key, value in needs.get("session", {}).items():
                if session[key] != value:
                    errors.append(f"{path}: needs {key} to be {value}")
            for other, reason in needs.get("not_with", {}).items():
                if other in streams:
                    errors.append(f"{path}: not while {other} is recorded: {reason}")
