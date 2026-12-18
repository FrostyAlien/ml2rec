"""Writes docs/configuration.md from the registry, so that the page cannot drift from it.

    python tools/registry_doc.py            # writes the page
    python tools/registry_doc.py --check    # exits 1 if the page differs from what it would write

Reads `registry/registry.json` and `registry/presets.json`. Every stream, option, session option
and output needs a `description`; a missing one stops it with a KeyError that names it.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
PAGE = REPO / "docs" / "configuration.md"

INTRO = """\
# Configuration reference

<!-- Written by tools/registry_doc.py from registry/registry.json and registry/presets.json.
     Do not edit: change the registry, then run `python tools/registry_doc.py`. -->

What a recording records is one JSON document. It comes from code (`RecordingConfig`), from a
`RecordingConfigAsset` in the Inspector, or from a file; [the integration guide](integration.md)
shows each way. This page lists everything the document can say. It is written from
`registry/registry.json` and `registry/presets.json`, which the Unity package, the Python package
and the native core's tests all read.

```json
{"version": 1, "preset": "cv_mr", "main_camera_owner": "library", "outputs": ["gaze_ray_in_world"],
 "streams": {"rgb_mr": {"enabled": false}, "head_pose": {"rate_hz": 120}}}
```

- `version`: always 1.
- `preset`: a [preset](#presets) to start from; the other keys change it.
- `streams`: one entry per stream. An entry records the stream with the options it gives;
  options it leaves out take their defaults. `{"enabled": false}` switches a stream off.
- `outputs`: [outputs](#outputs) the recording must support. What they need is added, or the
  configuration is refused with the reason.
- `app_streams`: the app's own typed streams ([format](format.md#app-streams)). Declare them in
  code with `RecordingConfig.RegisterStream<T>`: the Unity package refuses them in a JSON document,
  while `ml2rec resolve` passes them through unchecked and the core checks them.
- the [session options](#session-options), which hold for the whole recording.

The resolver turns the document into the configuration the core records: every stream with every
option, plus what it added and why. It adds streams that others need, and the streams that are in
every recording, but never a sensitive stream (a camera or the eye tracker): it asks for that
instead. Check a configuration file on your computer with `ml2rec resolve config.json`.

An `integer` option takes a whole number only (`20000000`, not `20000000.0`); a `number` option takes
either. In C#, `RecordingConfig.Set` has a `long` overload for the first and a `double` overload for
the second, and an `int` literal picks `long`, which suits both.

Each stream is of a kind, which sets how it is judged, live and by `ml2rec check`. A `periodic`
stream (the default) has a record every period while its source is ready. An `event` stream has a
record per change or event, and none for a long time is normal.

A video stream in a file's `config_json` may also have `"source"`. It is not an option of this page,
and the resolver refuses it: only programs that call the C ABI themselves and bring their own frames
set it ([C ABI](api/c.md)), as ml2rec's synthetic test recording does.
"""


def _code(value) -> str:
    return f"`{json.dumps(value) if not isinstance(value, str) else value}`"


def _names(names) -> str:
    return ", ".join(f"`{n}`" for n in names)


def _number(value: float) -> str:
    return str(value) if isinstance(value, int) else f"{value:g}"


def _limits(option: dict) -> str:
    if option["type"] == "choice":
        return _names(option["choices"])
    if option["type"] == "boolean":
        return "true or false"
    return f"{_number(option['min'])} to {_number(option['max'])}"


def _cell(text: str) -> str:
    return text.replace("|", "\\|")


def _options_table(options: dict) -> list[str]:
    lines = ["| Option | Type | Default | Limits | What it does |", "|---|---|---|---|---|"]
    for name, option in options.items():
        lines.append(
            f"| `{name}` | {option['type']} | {_code(option['default'])} | {_limits(option)} "
            f"| {_cell(option['description'])} |"
        )
    return lines


def _rate(entry: dict) -> str:
    if entry.get("kind") == "event":
        return "a record per change or event"
    if "rate_option" in entry:
        return f"the option `{entry['rate_option']}`"
    if "rate_hz" in entry:
        return f"{_number(entry['rate_hz'])} Hz"
    return "no fixed rate"


def _per_second(entry: dict) -> float | None:
    """Bytes a second at the options' defaults, as the Unity package estimates them."""
    options = entry.get("options", {})
    if "rate_option" in entry:
        rate = options[entry["rate_option"]]["default"]
    else:
        rate = entry.get("rate_hz")
    if rate is None:
        return None
    if "default_bits_per_pixel" in entry:
        bits = options["bitrate_bps"]["default"]
        if bits == 0:
            pixels = options["width"]["default"] * options["height"]["default"]
            bits = pixels * rate * entry["default_bits_per_pixel"]
        return bits / 8
    return rate * entry.get("bytes_per_sample", 0)


def _bytes_per_second(value: float) -> str:
    if value >= 1e6:
        return f"{value / 1e6:.2f} MB/s"
    if value >= 1e3:
        return f"{value / 1e3:.1f} kB/s"
    return f"{value:.0f} B/s"


def _size(entry: dict) -> str:
    if "default_bits_per_pixel" in entry:
        size = f"{entry['default_bits_per_pixel']:g} bits a pixel while `bitrate_bps` is 0"
    else:
        size = f"{entry['bytes_per_sample']} bytes a sample"
    per_second = _per_second(entry)
    if per_second is not None:
        size += f"; about {_bytes_per_second(per_second)} at the defaults"
    return size


def _stream(name: str, entry: dict) -> list[str]:
    lines = [f"### `{name}`", "", entry["description"], ""]
    facts = [
        f"VRS stream class {entry['vrs_class']}, flavor `{entry['flavor']}`; "
        f"its samples' own clock: {entry['source_clock']}.",
        f"Rate: {_rate(entry)}. Size: {_size(entry)}.",
    ]
    if entry.get("kind") == "event":
        facts.append("An event stream: none for a long time is normal.")
    if entry.get("source_state") is False:
        facts.append("Written by the recorder itself: it has no source and no `source_state`.")
    if entry.get("encoder_sessions"):
        facts.append(f"Hardware encoder sessions: {entry['encoder_sessions']}.")
    if entry.get("always"):
        facts.append("In every recording: it cannot be switched off.")
    if entry.get("sensitive"):
        facts.append("Sensitive: the resolver never adds it by itself.")
    if entry.get("needs_streams"):
        facts.append(f"Needs {_names(entry['needs_streams'])}, which the resolver adds with it.")
    for key, value in entry.get("needs_session", {}).items():
        facts.append(f"Needs the session option `{key}` to be {_code(value)}.")
    for other, keys in entry.get("same_options", {}).items():
        facts.append(f"Recorded with `{other}`, these options must equal its own: {_names(keys)}.")
    if entry.get("permissions"):
        facts.append(f"Android permissions: {_names(entry['permissions'])}.")
    if entry.get("openxr_extensions"):
        facts.append(f"OpenXR extensions: {_names(entry['openxr_extensions'])}.")
    lines += [f"- {fact}" for fact in facts]
    if entry.get("options"):
        lines += ["", *_options_table(entry["options"])]
    for option, needs in entry.get("option_needs", {}).items():
        lines.append("")
        parts = [f"`{key}` = {_code(value)}" for key, value in needs.get("session", {}).items()]
        text = f"`{option}` other than its default"
        if parts:
            text += f" needs the session option {', '.join(parts)}"
        for other, reason in needs.get("not_with", {}).items():
            text += f"{' and' if parts else ''} cannot be recorded with `{other}`: {reason}"
        lines.append(text + ".")
    return lines + [""]


def _preset_streams(preset: dict) -> str:
    out = []
    for name, options in preset["streams"].items():
        given = ", ".join(f"{k} {_code(v)}" for k, v in options.items())
        out.append(f"`{name}`" + (f" ({given})" if given else ""))
    return ", ".join(out)


def render(registry: dict | None = None, presets: dict | None = None) -> str:
    """The page, from the registry and the presets (by default the files in `registry/`)."""
    registry = registry or json.loads((REPO / "registry" / "registry.json").read_text())
    presets = presets or json.loads((REPO / "registry" / "presets.json").read_text())
    streams = registry["streams"]
    lines = [INTRO, "## Session options", ""]
    lines += _options_table(registry["session"])
    lines += [
        "",
        "## Streams",
        "",
    ]
    if "max_encoder_sessions" in registry:
        lines += [
            f"A recording may use at most {registry['max_encoder_sessions']} hardware encoder "
            "sessions across its streams.",
            "",
        ]
    lines += [
        "| Stream | In every recording | Rate | About, at the defaults |",
        "|---|---|---|---|",
    ]
    for name, entry in streams.items():
        per_second = _per_second(entry)
        size = _bytes_per_second(per_second) if per_second is not None else "varies"
        always = "yes" if entry.get("always") else ""
        lines.append(f"| [`{name}`](#{name.lower()}) | {always} | {_rate(entry)} | {size} |")
    lines.append("")
    for name, entry in streams.items():
        lines += _stream(name, entry)
    lines += [
        "## Permissions",
        "",
        "ml2rec adds nothing to the app's manifest: the app declares the permissions its streams "
        "need (Project Settings > Magic Leap > Permissions, or its own manifest). A stream whose "
        "permission is not granted at the start is skipped: it stays in the file, empty, and its "
        "`source_state` says `unavailable`, `permission_missing`, with the permission. Android "
        "grants a declared normal permission (hand tracking, markers) at install, never an "
        "undeclared one, and asks for a dangerous one (camera, eye tracking, pupil size, facial "
        "expression, the scene mesh) at run time.",
        "",
        "## Source states",
        "",
        "Each stream whose source the recorder opens says, in the events stream's `source_state` "
        "records, when it was opening, ready or failed, or unavailable from the start "
        "([format](format.md)). The reason is `permission_missing` (a skip; the detail names the "
        "permission) or `error` (the detail gives the runtime's result code); "
        "`ml2rec_stream_stats.reason` gives it as `ml2rec_source_reason`.",
        "",
        "## Outputs",
        "",
        "What the Python tools compute from a recording, and the streams each needs. "
        "`ml2rec` refuses an output that the recording cannot support.",
        "",
        "| Output | Needs | Better with | What it is |",
        "|---|---|---|---|",
    ]
    for name, output in registry["outputs"].items():
        better = _names(output.get("improved_by", []))
        lines.append(
            f"| `{name}` | {_names(output['needs'])} | {better} | {_cell(output['description'])} |"
        )
    lines += [
        "",
        "## Presets",
        "",
        "The streams that are in every recording, and those the streams need, come with each "
        "preset.",
        "",
        "| Preset | Session options | Streams | Measured on the headset |",
        "|---|---|---|---|",
    ]
    for name, preset in presets["presets"].items():
        session = [f"`{k}` = {_code(v)}" for k, v in preset.items() if k in registry["session"]]
        lines.append(
            f"| `{name}` | {', '.join(session)} | {_preset_streams(preset)} "
            f"| {_cell(preset.get('measured', ''))} |"
        )
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="exit 1 if the page is out of date")
    args = parser.parse_args(argv)
    page = render()
    if args.check:
        current = PAGE.read_text() if PAGE.exists() else ""
        if current != page:
            print(f"{PAGE.relative_to(REPO)} is out of date: run python tools/registry_doc.py")
            return 1
        return 0
    PAGE.write_text(page)
    print(PAGE.relative_to(REPO))
    return 0


if __name__ == "__main__":
    sys.exit(main())
