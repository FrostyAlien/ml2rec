"""The resolver against the cases it shares with the C# one, and the registry's copies."""

import copy
import json

import pytest
from conftest import REPO

from ml2rec.resolver import ConfigError, load_presets, load_registry, parse, resolve

REGISTRY = REPO / "registry"
CASES = json.loads((REGISTRY / "resolver_cases.json").read_text())["cases"]


@pytest.mark.parametrize("case", CASES, ids=[c["name"] for c in CASES])
def test_resolves_as_the_shared_case_says(case):
    def config():
        return parse(case["json"]) if "json" in case else case["config"]

    registry = None
    if "max_encoder_sessions" in case:
        registry = copy.deepcopy(load_registry())
        registry["max_encoder_sessions"] = case["max_encoder_sessions"]

    if "errors" in case:
        with pytest.raises(ConfigError) as e:
            resolve(config(), registry=registry)
        assert e.value.errors == case["errors"]
    else:
        resolved = resolve(config(), registry=registry)
        assert resolved == case["resolved"]
        assert list(resolved["streams"]) == list(case["resolved"]["streams"])


@pytest.mark.parametrize("name", ["registry.json", "presets.json"])
def test_the_package_has_the_registry(name):
    copy = REPO / "python/src/ml2rec/data" / name
    assert copy.read_bytes() == (REGISTRY / name).read_bytes()


@pytest.mark.parametrize("preset", load_presets())
def test_every_preset_resolves(preset):
    resolved = resolve({"version": 1, "preset": preset})
    assert resolved["warnings"] == []
    assert set(load_presets()[preset]["streams"]) <= set(resolved["streams"])


def test_a_resolved_configuration_resolves_to_itself():
    resolved = resolve({"version": 1, "preset": "cv_mr"})
    again = resolve({"version": 1, "streams": resolved["streams"]})
    assert again["streams"] == resolved["streams"]


def test_the_registry_names_only_what_it_has():
    registry = load_registry()
    streams = registry["streams"]
    for entry in streams.values():
        named = [*entry.get("needs_streams", []), *entry.get("same_options", {})]
        assert set(named) <= set(streams)
        assert set(entry.get("needs_session", {})) <= set(registry["session"])
        assert "rate_option" not in entry or entry["rate_option"] in entry["options"]
    for output in registry["outputs"].values():
        assert set(output["needs"] + output.get("improved_by", [])) <= set(streams)


def test_does_not_change_what_it_is_given():
    config = {"version": 1, "preset": "cv_mr", "streams": {"rgb_cv": {"width": 640}}}
    before = json.dumps(config), json.dumps(load_presets())
    presets = load_presets()
    resolve(config, presets=presets)
    assert (json.dumps(config), json.dumps(presets)) == before


def test_an_on_off_option_takes_true_or_false_only():
    registry = copy.deepcopy(load_registry())
    registry["session"]["keep"] = {"type": "boolean", "default": False}
    registry["streams"]["head_pose"]["options"]["flag"] = {"type": "boolean", "default": True}

    def config(**session):
        return {"version": 1, "streams": {"head_pose": {}}, **session}

    resolved = resolve(config(), registry=registry)
    assert resolved["keep"] is False
    assert resolved["streams"]["head_pose"]["flag"] is True
    assert resolve(config(keep=True), registry=registry)["keep"] is True
    for wrong in (1, "true", None):
        with pytest.raises(ConfigError) as e:
            resolve(config(keep=wrong), registry=registry)
        assert e.value.errors == ["keep: must be true or false"]


def test_an_output_warns_without_what_improves_it():
    registry = copy.deepcopy(load_registry())
    registry["outputs"]["gaze_ray_in_world"]["improved_by"] = ["imu_left_gyroscope"]
    config = {
        "version": 1,
        "streams": {"eye_gaze": {}, "head_pose": {}},
        "outputs": ["gaze_ray_in_world"],
    }
    resolved = resolve(config, registry=registry)
    assert resolved["warnings"] == ["outputs.gaze_ray_in_world: better with imu_left_gyroscope"]


def test_no_needed_stream_needs_a_permission():
    """A stream is skipped only for a missing permission. A needed stream with a permission could be
    skipped and leave the streams that need it without their input."""
    streams = load_registry()["streams"]
    for name, entry in streams.items():
        for needed in entry.get("needs_streams", []):
            assert not streams[needed].get("permissions"), (
                f"{name} needs {needed}, which needs a permission: "
                "a skip of a needed stream must be designed first"
            )
