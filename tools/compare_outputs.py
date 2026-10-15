"""Compare a real-THX loopback recording with openTHX output for the same input.

Usage: compare_outputs.py <real.f32> <openthx.f32>   (interleaved stereo float32, 48 kHz)

Aligns by cross-correlation, then reports sample equality, residual level and
per-burst levels for the stereo test signal made for the bit-exact check
(left burst 0.5-1.5 s, right 2.0-3.0 s, centre 3.5-4.5 s).
"""
import sys

import numpy as np
from scipy.signal import fftconvolve

RATE = 48000


def db(v):
    return 20 * np.log10(max(v, 1e-20))


def rms(v):
    return np.sqrt((v ** 2).mean())


def main():
    a = np.fromfile(sys.argv[1], np.float32).reshape(-1, 2).astype(np.float64)
    b = np.fromfile(sys.argv[2], np.float32).reshape(-1, 2).astype(np.float64)
    xc = fftconvolve(a[:, 0], b[::-1, 0], "full")
    lag = int(np.argmax(np.abs(xc))) - (len(b) - 1)
    a = a[lag:lag + len(b)] if lag >= 0 else np.vstack([np.zeros((-lag, 2)), a])[:len(b)]
    n = min(len(a), len(b))
    a, b = a[:n], b[:n]
    print(f"lag {lag} samples; exact match: {np.array_equal(a.astype(np.float32), b.astype(np.float32))}")
    print(f"max |diff| {np.abs(a - b).max():.3e}; residual {db(rms(a - b) / rms(a)):.1f} dB")
    g = (a * b).sum() / (b * b).sum()
    print(f"gain real/openTHX {db(g):+.3f} dB; gain-matched residual {db(rms(a - g * b) / rms(a)):.1f} dB")
    for name, s0, s1 in [("left", 0.5, 1.5), ("right", 2.0, 3.0), ("centre", 3.5, 4.5)]:
        i, j = int(s0 * RATE) + RATE // 10, int(s1 * RATE)
        sa, sb = a[i:j], b[i:j]
        print(f"{name:6} real L/R {db(rms(sa[:, 0])):6.1f}/{db(rms(sa[:, 1])):6.1f}  "
              f"openTHX L/R {db(rms(sb[:, 0])):6.1f}/{db(rms(sb[:, 1])):6.1f}  "
              f"residual {db(rms(sa - sb) / rms(sa)):6.1f} dB")


if __name__ == "__main__":
    main()
