"""How close real THX is to itself, and openTHX to real THX, sample by sample.

Records the ab_live test signal through real THX twice and through openTHX
once, then nulls each pair in 0.5 s windows (each window aligned to the
sample, gain-matched), so clock drift between the paths does not count.

Usage: ab_floor.py [--out "Px7 S3"] [--rate 48000] [--name floor]
"""
import argparse
import time

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc
from scipy.signal import fftconvolve

from ab_live import ROOT, SRC_RATE, db, record, set_default, stimulus


def windowed_null(a, b, rate, win=0.5):
    """Median gain-matched null of b against a over aligned windows, in dB."""
    n = int(win * rate)
    out = []
    for i in range(0, min(len(a), len(b)) - 2 * n, n):
        x = a[i + n // 2:i + n // 2 + n]
        if np.sqrt((x ** 2).mean()) < 1e-3:
            continue  # silence
        y = b[i:i + 2 * n]
        xc = fftconvolve(y.sum(1), x.sum(1)[::-1], "valid")
        k = int(np.argmax(np.abs(xc)))
        y = y[k:k + n]
        if (y * y).sum() < 1e-12:
            continue
        g = (x * y).sum() / (y * y).sum()
        out.append(db(np.sqrt(((x - g * y) ** 2).mean() / (x ** 2).mean())))
    return np.median(out), np.percentile(out, 90)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="Px7 S3")
    ap.add_argument("--rate", type=int, default=48000)
    ap.add_argument("--name", default="floor")
    args = ap.parse_args()

    stim, _ = stimulus()
    work = ROOT / "captures" / args.name
    work.mkdir(parents=True, exist_ok=True)
    stim_file = work / "stim.f32"
    stim.tofile(stim_file)
    seconds = len(stim) / SRC_RATE + 1.5
    previous = sc.default_speaker().name
    recs = {}
    try:
        for name, device in [("real1", "THX Spatial"), ("real2", "THX Spatial"), ("openthx", "(VB-Audio Virtual Cable)")]:
            set_default(device)
            time.sleep(2.0)
            recs[name] = record(name, stim_file, seconds, args.out, args.rate)
            recs[name].astype(np.float32).tofile(work / f"{name}.f32")
    finally:
        set_default(previous)

    for x, y in [("real1", "real2"), ("real1", "openthx"), ("real2", "openthx")]:
        a, b, _ = A.align(recs[x], recs[y])
        med, p90 = windowed_null(a, b, args.rate)
        print(f"{x} vs {y}: windowed null median {med:.1f} dB, 90th percentile {p90:.1f} dB")


if __name__ == "__main__":
    main()
