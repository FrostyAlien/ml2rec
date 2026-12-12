"""Every package gives the same version, which every recording tags as ml2rec_version."""

import json
import re

import tomllib
from conftest import REPO

import ml2rec
from ml2rec.reader import Recording


def versions() -> dict[str, str]:
    cmake = (REPO / "native/CMakeLists.txt").read_text()
    feature = (
        REPO / "unity/Packages/io.github.frostyalien.ml2rec/Runtime/Ml2RecFeature.cs"
    ).read_text()
    package = REPO / "unity/Packages/io.github.frostyalien.ml2rec/package.json"
    return {
        "native": re.search(r"project\(ml2rec VERSION (\S+)", cmake).group(1),
        "python": tomllib.loads((REPO / "python/pyproject.toml").read_text())["project"]["version"],
        "python module": ml2rec.__version__,
        "unity package": json.loads(package.read_text())["version"],
        "openxr feature": re.search(r'Version = "([^"]+)"', feature).group(1),
    }


def test_every_package_has_the_same_version():
    found = versions()
    assert len(set(found.values())) == 1, found


def test_a_recording_is_tagged_with_it(synthetic):
    assert Recording(synthetic).file_tags["ml2rec_version"] == versions()["native"]
