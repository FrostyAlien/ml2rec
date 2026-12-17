"""Matches the IMU's gyroscopes with the head pose, to check the IMU's times and find its rotation.

Both measure how the head turns. Shifting the gyroscope in time until it fits the head pose best gives
its delay against the head pose, which is not the delay against true time. The fit also gives the fixed
rotation from the sensor to the head and the gyroscope's bias.

It needs a worn recording with fast head turns about every axis. How far the head pose follows the
gyroscope in frequency (gain and coherence) shows whether dense head poses are real samples: record with
a high `headrate` for that.

usage: python tools/device/gyro_match.py recording.vrs
"""

from __future__ import annotations

import sys
from dataclasses import dataclass

import numpy as np

from ml2rec.reader import Recording

MAX_DELAY_MS = 40.0
SEGMENT_S = 10.0
MOVING_RAD_PER_S = 0.3
SPECTRUM_SIZE = 512
# XrSpaceLocationFlags: orientation valid and tracked.
ORIENTATION_OK = 0x1 | 0x4


@dataclass
class Match:
    delay_ms: float
    rotation: np.ndarray  # from the sensor's axes to the head's
    bias_rad_per_s: np.ndarray  # in the sensor's axes
    residual_rad_per_s: float  # root mean square, per axis
    explained: float  # share of the head's variance


def turn_rates(t_ns: np.ndarray, qxyzw: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """The mean angular velocity between poses that follow each other, in the head's axes."""
    v, w = qxyzw[:, :3], qxyzw[:, 3:]
    # conj(q0) * q1
    dv = w[:-1] * v[1:] - w[1:] * v[:-1] - np.cross(v[:-1], v[1:])
    dw = np.sum(v[:-1] * v[1:], axis=1, keepdims=True) + w[:-1] * w[1:]
    dv = np.where(dw < 0, -dv, dv)
    n = np.linalg.norm(dv, axis=1, keepdims=True)
    angle = 2 * np.arctan2(n, np.abs(dw))
    axis = np.divide(dv, n, out=np.zeros_like(dv), where=n > 0)
    dt = np.diff(t_ns) * 1e-9
    return t_ns[:-1], t_ns[1:], axis * angle / dt[:, None]


class MeanRate:
    """The gyroscope's mean over any interval."""

    def __init__(self, t_ns: np.ndarray, rates: np.ndarray):
        self._t0 = t_ns[0]
        self._t = (t_ns - t_ns[0]) * 1e-9
        steps = (rates[1:] + rates[:-1]) / 2 * np.diff(self._t)[:, None]
        self._sum = np.vstack([np.zeros(3), np.cumsum(steps, axis=0)])

    def __call__(self, from_ns: np.ndarray, to_ns: np.ndarray, shift_s: float) -> np.ndarray:
        a = (from_ns - self._t0) * 1e-9 + shift_s
        b = (to_ns - self._t0) * 1e-9 + shift_s
        turned = [
            np.interp(b, self._t, self._sum[:, k]) - np.interp(a, self._t, self._sum[:, k])
            for k in range(3)
        ]
        return np.stack(turned, axis=1) / (b - a)[:, None]


def fit_rotation(gyro: np.ndarray, head: np.ndarray) -> tuple[np.ndarray, np.ndarray, float]:
    """R and bias with head = R (gyro - bias), and the mean square that is left."""
    mg, mh = gyro.mean(axis=0), head.mean(axis=0)
    u, _, vt = np.linalg.svd((gyro - mg).T @ (head - mh))
    flip = np.diag([1, 1, np.sign(np.linalg.det(vt.T @ u.T))])
    r = vt.T @ flip @ u.T
    bias = mg - r.T @ mh
    return r, bias, float(np.mean((head - (gyro - bias) @ r.T) ** 2))


def match(mean_rate: MeanRate, from_ns, to_ns, head: np.ndarray) -> Match:
    """Positive delay: the gyroscope's times are late."""

    def left(delay_ms: float) -> float:
        return fit_rotation(mean_rate(from_ns, to_ns, delay_ms * 1e-3), head)[2]

    best, step = 0.0, 2.0
    low, high = -MAX_DELAY_MS, MAX_DELAY_MS
    while step > 0.005:
        delays = np.arange(low, high + step / 2, step)
        best = float(delays[np.argmin([left(d) for d in delays])])
        low, high, step = best - step, best + step, step / 5
    r, bias, rest = fit_rotation(mean_rate(from_ns, to_ns, best * 1e-3), head)
    return Match(best, r, bias, float(np.sqrt(rest)), 1 - rest / float(np.mean(head.var(axis=0))))


def spectra(gyro: np.ndarray, head: np.ndarray, rate_hz: float, size: int = SPECTRUM_SIZE):
    """Gain and coherence of the head pose against the gyroscope, over frequency."""
    window = np.hanning(size)[:, None]
    sgg = shh = 0.0
    sgh = 0j
    for i in range(0, len(gyro) - size + 1, size // 2):
        g = np.fft.rfft(window * (gyro[i : i + size] - gyro[i : i + size].mean(axis=0)), axis=0)
        h = np.fft.rfft(window * (head[i : i + size] - head[i : i + size].mean(axis=0)), axis=0)
        sgg = sgg + np.sum(np.abs(g) ** 2, axis=1)
        shh = shh + np.sum(np.abs(h) ** 2, axis=1)
        sgh = sgh + np.sum(np.conj(g) * h, axis=1)
    f = np.fft.rfftfreq(size, 1 / rate_hz)
    return f, np.abs(sgh) / sgg, np.abs(sgh) ** 2 / (sgg * shh)


def angle_deg(a: np.ndarray, b: np.ndarray) -> float:
    return float(np.degrees(np.arccos(np.clip((np.trace(a.T @ b) - 1) / 2, -1, 1))))


def main(path: str) -> int:
    rec = Recording(path)
    h = rec.table("head_pose")
    ok = (h["xr_location_flags"] & ORIENTATION_OK) == ORIENTATION_OK
    t, q = h["capture_timestamp_ns"], h["T_world_head_qxyzw"]
    from_ns, to_ns, head = turn_rates(t, q)
    period = np.median(np.diff(t))
    keep = ok[:-1] & ok[1:] & (np.diff(t) < 1.5 * period)
    print(
        f"head pose {1e9 / period:.1f} Hz, {np.mean(keep):.1%} of the steps tracked, "
        f"speed p50 {np.degrees(np.median(np.linalg.norm(head[keep], axis=1))):.0f} "
        f"p95 {np.degrees(np.percentile(np.linalg.norm(head[keep], axis=1), 95)):.0f} deg/s"
    )
    rotations = {}
    for side in ("left", "right"):
        s = rec.samples(f"imu_{side}_gyroscope")
        g_t = s["capture_timestamp_ns"]
        rate = MeanRate(g_t, s["angular_velocity_rad_per_s"])
        margin = int(MAX_DELAY_MS * 1e6)
        use = keep & (from_ns > g_t[0] + margin) & (to_ns < g_t[-1] - margin)
        a, b, w = from_ns[use], to_ns[use], head[use]
        m = match(rate, a, b, w)
        rotations[side] = m.rotation
        delays = []
        for start in np.arange(a[0], a[-1], SEGMENT_S * 1e9):
            part = (a >= start) & (a < start + SEGMENT_S * 1e9)
            # A turn about one axis does not fix the rotation, so it is kept.
            if np.mean(np.linalg.norm(w[part], axis=1) > MOVING_RAD_PER_S) < 0.3:
                continue
            grid = np.arange(m.delay_ms - 8, m.delay_ms + 8, 0.1)
            errors = [
                np.mean((w[part] - (rate(a[part], b[part], d * 1e-3) - m.bias_rad_per_s)
                         @ m.rotation.T) ** 2)
                for d in grid
            ]  # fmt: skip
            delays.append(grid[int(np.argmin(errors))])
        print(
            f"{side} gyroscope: delay {m.delay_ms:+.2f} ms against the head pose"
            + (
                f" ({np.mean(delays):+.2f} +- {np.std(delays):.2f} in {len(delays)} parts)"
                if delays
                else ""
            )
        )
        print(
            f"  explains {m.explained:.2%} of the head's turning, rest "
            f"{np.degrees(m.residual_rad_per_s):.2f} deg/s; bias "
            f"{np.degrees(m.bias_rad_per_s).round(2).tolist()} deg/s"
        )
        print(f"  rotation sensor to head\n{m.rotation.round(4)}")
        moved = (rate(a, b, m.delay_ms * 1e-3) - m.bias_rad_per_s) @ m.rotation.T
        if len(w) < SPECTRUM_SIZE:
            print(f"  no spectra: fewer than {SPECTRUM_SIZE} head pose steps")
        elif np.all(np.diff(a) < 1.5 * period):
            f, gain, coherence = spectra(moved, w, 1e9 / period)
            marks = [x for x in (2, 5, 10, 15, 20, 25, 40, 60, 80, 100, 150, 200) if x < f[-1]]
            print("  frequency Hz   " + " ".join(f"{x:6g}" for x in marks))
            at = [int(np.argmin(np.abs(f - x))) for x in marks]
            print("  gain           " + " ".join(f"{gain[i]:6.2f}" for i in at))
            print("  coherence      " + " ".join(f"{coherence[i]:6.3f}" for i in at))
    print(f"left and right differ by {angle_deg(rotations['left'], rotations['right']):.2f} deg")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
