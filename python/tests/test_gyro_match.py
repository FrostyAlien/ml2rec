"""The gyroscope match finds a known delay, rotation and bias."""

import sys
from pathlib import Path
from unittest.mock import patch

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/device"))
from gyro_match import MeanRate, angle_deg, main, match, spectra, turn_rates  # noqa: E402

RATE_HZ = 60
ROTATION = np.array([[0, 0, 1], [1, 0, 0], [0, 1, 0]]) @ np.array(
    [[np.cos(0.1), -np.sin(0.1), 0], [np.sin(0.1), np.cos(0.1), 0], [0, 0, 1]]
)
BIAS = np.array([0.01, -0.02, 0.005])


def head_rates(t_s):
    """In the head's axes, like someone looking around."""
    return np.stack(
        [
            1.5 * np.sin(2 * np.pi * 0.7 * t_s) + 0.5 * np.sin(2 * np.pi * 2.3 * t_s),
            2.0 * np.sin(2 * np.pi * 0.5 * t_s + 1),
            0.8 * np.sin(2 * np.pi * 1.1 * t_s + 2),
        ],
        axis=1,
    )


def multiply(a, b):
    av, aw, bv, bw = a[:3], a[3], b[:3], b[3]
    return np.append(aw * bv + bw * av + np.cross(av, bv), aw * bw - av @ bv)


def recording(delay_ms, noise=0.0, seconds=30):
    """Head poses and gyroscope samples, whose times are late by the delay."""
    fine = 2048
    t = np.arange(seconds * fine) / fine
    rates = head_rates(t + 0.5 / fine)
    q = np.array([0.0, 0, 0, 1])
    poses = [q]
    for w in rates[:-1]:
        angle = np.linalg.norm(w) / fine
        step = np.append(np.sin(angle / 2) * w / np.linalg.norm(w), np.cos(angle / 2))
        q = multiply(q, step)
        poses.append(q)
    poses = np.array(poses)
    head_t = np.arange(0, seconds - 0.05, 1 / RATE_HZ)
    at = np.rint(head_t * fine).astype(int)
    gyro_t = np.arange(seconds * 1024) / 1024
    gyro = head_rates(gyro_t) @ ROTATION + BIAS
    gyro += np.random.default_rng(0).normal(0, noise, gyro.shape)
    start = 10**12
    return (
        start + np.rint(at / fine * 1e9).astype(np.int64),
        poses[at],
        start + np.rint((gyro_t + delay_ms * 1e-3) * 1e9).astype(np.int64),
        gyro,
    )


@pytest.mark.parametrize("delay_ms", [-7.3, 0.0, 2.5, 11.0])
def test_finds_delay_rotation_and_bias(delay_ms):
    t, q, gyro_t, gyro = recording(delay_ms, noise=0.02)
    a, b, head = turn_rates(t, q)
    inside = (a > gyro_t[0] + 5e7) & (b < gyro_t[-1] - 5e7)
    m = match(MeanRate(gyro_t, gyro), a[inside], b[inside], head[inside])
    assert m.delay_ms == pytest.approx(delay_ms, abs=0.1)
    assert angle_deg(m.rotation, ROTATION) < 0.1
    np.testing.assert_allclose(m.bias_rad_per_s, BIAS, atol=2e-3)
    assert m.explained > 0.999


def test_short_clip_skips_spectra(capsys):
    t, q, gyro_t, gyro = recording(0, seconds=1)
    with patch("gyro_match.Recording") as rec:
        rec.return_value.table.return_value = {
            "xr_location_flags": np.full(len(t), 5),
            "capture_timestamp_ns": t,
            "T_world_head_qxyzw": q,
        }
        rec.return_value.samples.return_value = {
            "capture_timestamp_ns": gyro_t,
            "angular_velocity_rad_per_s": gyro,
        }
        assert main("short.vrs") == 0
    lines = capsys.readouterr().out.splitlines()
    assert lines.count("  no spectra: fewer than 512 head pose steps") == 2


def test_spectra_show_what_the_head_pose_does_not_follow():
    rng = np.random.default_rng(1)
    gyro = rng.normal(size=(20000, 3))
    f = np.fft.rfftfreq(len(gyro), 1 / 500)[:, None]
    head = np.fft.irfft(np.fft.rfft(gyro, axis=0) * (f < 50), n=len(gyro), axis=0)
    f, gain, coherence = spectra(gyro, head, 500)
    assert gain[f < 40].min() > 0.9
    assert coherence[(f > 5) & (f < 40)].min() > 0.95
    assert gain[f > 60].max() < 0.1
