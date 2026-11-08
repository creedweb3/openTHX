"""Live A/B of real THX against openTHX on the headphones in use.

Plays one test signal as Spotify.exe through each path (Windows output set to
"Speakers (THX Spatial)", then to "CABLE Input" with the openTHX engine
running), records what reaches the headphone endpoint by WASAPI loopback, and
compares the two recordings: level, per-band response per ear, stereo image
and null depth. Restores the default output afterwards.

Usage: ab_live.py [--out "Px7 S3"] [--rate 44100] [--name ab]
"""
import argparse
import subprocess
import threading
import time
from pathlib import Path

import comtypes  # noqa: F401  (must load before soundcard; see FINDINGS)
import numpy as np
import soundcard as sc
from scipy.signal import fftconvolve, resample_poly

ROOT = Path(__file__).resolve().parent.parent
HOST = ROOT / "host"
PLAYER = HOST / "as_spotify" / "Spotify.exe"
SRC_RATE = 48000


def pink(n, rng):
    spec = np.fft.rfft(rng.standard_normal(n))
    f = np.arange(len(spec))
    spec[1:] /= np.sqrt(f[1:])
    spec[0] = 0
    x = np.fft.irfft(spec, n)
    return x / np.sqrt((x ** 2).mean())


def sweep(seconds, rate=SRC_RATE, f1=20.0, f2=20000.0):
    t = np.arange(int(seconds * rate)) / rate
    k = np.log(f2 / f1)
    s = np.sin(2 * np.pi * f1 * seconds / k * (np.exp(t * k / seconds) - 1))
    fade = int(0.01 * rate)
    s[:fade] *= np.linspace(0, 1, fade)
    s[-fade:] *= np.linspace(1, 0, fade)
    return s


def stimulus():
    rng = np.random.default_rng(1)
    r = SRC_RATE
    n = 6 * r
    common, l, rr = pink(n, rng), pink(n, rng), pink(n, rng)
    noise = np.stack([0.8 * common + 0.6 * l, 0.8 * common + 0.6 * rr], 1) * 10 ** (-18 / 20)
    sw = sweep(4) * 10 ** (-12 / 20)
    z = lambda s: np.zeros((int(s * r), 2))
    swl = np.stack([sw, 0 * sw], 1)
    swr = np.stack([0 * sw, sw], 1)
    parts = [z(1.0), noise, z(0.5), swl, z(0.5), swr, z(1.0)]
    marks = {}
    pos = 0
    for name, p in zip(["lead", "noise", "g1", "sweepL", "g2", "sweepR", "tail"], parts):
        marks[name] = (pos, pos + len(p))
        pos += len(p)
    return np.concatenate(parts).astype(np.float32), marks


def set_default(name):
    subprocess.run([str(HOST / "set_default.exe"), name], check=True)


def record(path_name, stim_file, seconds, out_name, rate):
    mic = sc.get_microphone(out_name, include_loopback=True)
    # Record on this thread (soundcard's COM is initialised here); the player
    # runs as a separate process.
    with mic.recorder(samplerate=rate, channels=2) as r:
        r.record(numframes=int(0.1 * rate))  # stream running before playback
        player = subprocess.Popen([str(PLAYER), str(stim_file), "2", str(SRC_RATE)])
        x = r.record(numframes=int(seconds * rate))
    player.wait()
    print(f"{path_name}: recorded {len(x) / rate:.1f} s")
    return x.astype(np.float64)


def db(v):
    return 20 * np.log10(np.maximum(v, 1e-20))


def align(a, b):
    """Shift b to line up with a (integer lag by cross-correlation of ch0+ch1)."""
    xa, xb = a.sum(1), b.sum(1)
    xc = fftconvolve(xa, xb[::-1], "full")
    lag = int(np.argmax(np.abs(xc))) - (len(xb) - 1)
    if lag >= 0:
        b = np.vstack([np.zeros((lag, 2)), b])
    else:
        b = b[-lag:]
    n = min(len(a), len(b))
    return a[:n], b[:n], lag


def third_octave(x, y, rate):
    """Per third-octave band level of y relative to x, in dB."""
    X, Y = np.abs(np.fft.rfft(x)) ** 2, np.abs(np.fft.rfft(y)) ** 2
    f = np.fft.rfftfreq(len(x), 1 / rate)
    out = []
    for c in 1000 * 2 ** (np.arange(-17, 15) / 3):
        sel = (f >= c / 2 ** (1 / 6)) & (f < c * 2 ** (1 / 6))
        if sel.any() and c < rate / 2:
            out.append((c, 10 * np.log10(Y[sel].sum() / X[sel].sum())))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="Px7 S3")
    ap.add_argument("--rate", type=int, default=44100)
    ap.add_argument("--name", default="ab")
    args = ap.parse_args()

    stim, marks = stimulus()
    work = ROOT / "captures" / args.name
    work.mkdir(parents=True, exist_ok=True)
    stim_file = work / "stim.f32"
    stim.tofile(stim_file)
    seconds = len(stim) / SRC_RATE + 1.5

    previous = sc.default_speaker().name
    recs = {}
    try:
        for path_name, device in [("real", "THX Spatial"), ("openthx", "(VB-Audio Virtual Cable)")]:
            set_default(device)
            time.sleep(2.0)
            recs[path_name] = record(path_name, stim_file, seconds, args.out, args.rate)
            recs[path_name].astype(np.float32).tofile(work / f"{path_name}.f32")
    finally:
        set_default(previous)

    rate = args.rate
    real, opn, lag = align(recs["real"], recs["openthx"])
    print(f"\nlag {lag} samples")
    # Find the stimulus sections in the recording: start = first loud sample.
    env = np.abs(real).max(1)
    start = int(np.argmax(env > 1e-3)) - int(0.002 * rate)
    sec = lambda m: slice(start + int((marks[m][0] - marks["noise"][0]) * rate / SRC_RATE),
                          start + int((marks[m][1] - marks["noise"][0]) * rate / SRC_RATE))
    floor = np.sqrt((real[: max(start - int(0.2 * rate), 1)] ** 2).mean())
    print(f"noise floor before signal {db(floor):.1f} dBFS (should be very low; otherwise something else was playing)")

    n = real[sec("noise")], opn[sec("noise")]
    for ch, ear in enumerate("LR"):
        print(f"noise {ear}: real {db(np.sqrt((n[0][:, ch] ** 2).mean())):6.2f} dBFS, "
              f"openTHX {db(np.sqrt((n[1][:, ch] ** 2).mean())):6.2f} dBFS")
    g = (n[0] * n[1]).sum() / (n[1] ** 2).sum()
    resid = n[0] - g * n[1]
    print(f"gain real/openTHX {db(g):+.2f} dB; gain-matched null {db(np.sqrt((resid ** 2).mean() / (n[0] ** 2).mean())):.1f} dB")
    corr = lambda x: (x[:, 0] * x[:, 1]).sum() / np.sqrt((x[:, 0] ** 2).sum() * (x[:, 1] ** 2).sum())
    print(f"L/R correlation (stereo width): real {corr(n[0]):.3f}, openTHX {corr(n[1]):.3f}")

    print("\nband   real minus openTHX (dB), noise section, L / R")
    bl = third_octave(n[1][:, 0], n[0][:, 0], rate)
    br = third_octave(n[1][:, 1], n[0][:, 1], rate)
    for (c, a), (_, b) in zip(bl, br):
        print(f"{c:7.0f} Hz  {a:+6.2f} / {b:+6.2f}")

    for m in ("sweepL", "sweepR"):
        a, b = real[sec(m)], opn[sec(m)]
        print(f"\n{m}: real/openTHX band diff (dB) L / R ear")
        dl = third_octave(b[:, 0], a[:, 0], rate)
        dr = third_octave(b[:, 1], a[:, 1], rate)
        print("  " + "  ".join(f"{c:.0f}:{x:+.1f}/{y:+.1f}" for (c, x), (_, y) in zip(dl[::3], dr[::3])))


if __name__ == "__main__":
    main()
