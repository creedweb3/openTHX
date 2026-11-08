"""Run real THX against openTHX over a set of different test signals.

For each signal, ab_real's method: play it as the test app through real THX
and through openTHX (app in Stereo mode, which real THX currently applies),
record the headphones each time, and null the recordings per aligned 0.5 s
window. Needs the engine running alone (control port free).

Usage: ab_matrix.py [--only name,...] [--volume 1.0]
"""
import argparse
import json
import shutil
import socket
import openthx_ctl
import subprocess
import time

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc

from ab_real import play_and_record

ROOT = A.ROOT
R = 48000


def tones(seconds, rate, freqs, level_db, rng):
    t = np.arange(int(seconds * rate)) / rate
    x = sum(np.sin(2 * np.pi * f * t + rng.uniform(0, 6.28)) / (1 + i) for i, f in enumerate(freqs))
    env = 0.6 + 0.4 * np.sin(2 * np.pi * 0.5 * t) ** 2
    x = x * env + 0.05 * A.pink(len(t), rng)
    return x / np.sqrt((x ** 2).mean()) * 10 ** (level_db / 20)


def signals():
    rng = np.random.default_rng(11)
    z = lambda s, ch=2, rate=R: np.zeros((int(s * rate), ch))
    out = {}
    loud = np.stack([A.pink(8 * R, rng), A.pink(8 * R, rng)], 1) * 10 ** (-9 / 20)
    out["loud_noise"] = (np.vstack([z(1), loud, z(1)]), 2, R)
    music = np.stack([tones(10, R, [110, 220, 330, 440, 660], -40, rng), tones(10, R, [147, 294, 441, 588], -40, rng)], 1)
    out["quiet_music"] = (np.vstack([z(1), music, z(1)]), 2, R)
    clicks = np.zeros(8 * R)
    for k in range(0, 8 * R, R // 4):
        n = np.arange(2400)
        clicks[k:k + 2400] += 0.7 * np.exp(-n / 300) * np.sin(2 * np.pi * 60 * n / R) + 0.3 * rng.standard_normal(2400) * np.exp(-n / 80)
    out["transients"] = (np.vstack([z(1), np.stack([clicks, np.roll(clicks, 37)], 1), z(1)]), 2, R)
    mono = tones(8, R, [200, 400, 800, 1600, 3200], -18, rng)
    out["mono"] = (np.vstack([z(1), np.stack([mono, mono], 1), z(1)]), 2, R)
    surround = np.stack([A.pink(8 * R, rng) * 10 ** (-24 / 20) for _ in range(8)], 1)
    out["surround_71"] = (np.vstack([z(1, 8), surround, z(1, 8)]), 8, R)
    burst = np.stack([A.pink(3 * R, rng), A.pink(3 * R, rng)], 1) * 10 ** (-18 / 20)
    out["silence_reset"] = (np.vstack([z(1), burst, z(6.5), burst, z(1)]), 2, R)
    r44 = 44100
    music44 = np.stack([tones(8, r44, [100, 300, 1000, 5000, 12000], -16, rng), tones(8, r44, [150, 450, 1500, 7000, 15000], -16, rng)], 1)
    out["rate_44k"] = (np.vstack([z(1, 2, r44), music44, z(1, 2, r44)]), 2, r44)
    long = np.stack([A.pink(60 * R, rng), A.pink(60 * R, rng)], 1) * 10 ** (-20 / 20)
    out["long_60s"] = (np.vstack([z(1), long, z(1)]), 2, R)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    ap.add_argument("--volume", type=float, default=1.0)
    ap.add_argument("--app", default="Game71.exe")
    args = ap.parse_args()
    work = ROOT / "captures" / "matrix"
    work.mkdir(parents=True, exist_ok=True)
    player = ROOT / "host" / "as_test" / args.app
    player.parent.mkdir(exist_ok=True)
    shutil.copy(ROOT / "host" / "play_f32.exe", player)
    with openthx_ctl.connect(timeout=2) as s:
        s.sendall((json.dumps({"cmd": "set_app_mode", "app": args.app, "mode": "stereo"}) + "\n").encode())
        time.sleep(0.3)
    only = set(filter(None, args.only.split(",")))
    previous = sc.default_speaker().name
    results = []
    try:
        for name, (x, ch, rate) in signals().items():
            if only and name not in only:
                continue
            f = work / f"{name}.f32"
            x.astype(np.float32).tofile(f)
            seconds = len(x) / rate + 2
            recs = {}
            for path, device in (("real", "THX Spatial"), ("openthx", "(VB-Audio Virtual Cable)")):
                A.set_default(device)
                time.sleep(2)
                # play_f32 takes the file's rate; Windows converts other rates.
                recs[path] = play_and_record(player, str(f), ch, args.volume, seconds) if rate == R else \
                    play_rate(player, str(f), ch, rate, args.volume, seconds)
            a, b, _ = A.align(recs["real"], recs["openthx"])
            m = np.abs(a).max(1) > 1e-5
            g = (a[m] * b[m]).sum() / max((b[m] ** 2).sum(), 1e-30)
            # Exactness over the whole aligned recording (the windowed null
            # misaligns periodic signals, so it is only a guide here).
            exact = np.array_equal(a[m].astype(np.float32), b[m].astype(np.float32))
            diff = np.abs(a[m] - b[m])
            null = A.db(np.sqrt((diff ** 2).mean() / max((a[m] ** 2).mean(), 1e-30)))
            line = (f"{name:14} gain {A.db(g):+.4f} dB  null {null:7.1f} dB  max diff {diff.max():.2e}  "
                    f"samples differing {np.mean(diff > 0) * 100:.4f} %  all samples equal: {exact}")
            print(line, flush=True)
            results.append(line)
    finally:
        A.set_default(previous)
    (work / "results.txt").write_text("\n".join(results) + "\n")


def play_rate(player, file, channels, rate, volume, seconds):
    from pycaw.pycaw import AudioUtilities
    mic = sc.get_microphone("Px7 S3", include_loopback=True)
    with mic.recorder(samplerate=R, channels=2) as r:
        r.record(numframes=4800)
        p = subprocess.Popen([str(player), file, str(channels), str(rate)], stdout=subprocess.DEVNULL)
        for _ in range(400):
            ss = [x for x in AudioUtilities.GetAllSessions() if x.ProcessId == p.pid]
            if ss:
                ss[0].SimpleAudioVolume.SetMasterVolume(volume, None)
                break
            time.sleep(0.002)
        y = r.record(numframes=int(seconds * R)).astype(np.float64)
    p.wait()
    return y


if __name__ == "__main__":
    main()
