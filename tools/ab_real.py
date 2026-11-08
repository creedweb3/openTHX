"""Real THX against openTHX through the same output path, for one test app.

Plays the test file as --app through Speakers (THX Spatial) and then
through the cable (openTHX), at --volume app volume, records the headphones
by loopback each time and nulls the two recordings per aligned 0.5 s window.
openTHX should have the app in the mode that real THX applies (see --mode;
it is set through the engine's control port when the engine runs alone).

Usage: ab_real.py --app Game71.exe --mode stereo [--volume 1.0] [--file captures/ab1/stim.f32]
"""
import argparse
import json
import os
import shutil
import socket
import openthx_ctl
import subprocess
import time

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc
from pycaw.pycaw import AudioUtilities

from ab_floor import windowed_null

ROOT = A.ROOT
# Recording rate: the headphones' own rate avoids a conversion (AB_RATE=44100 for 44.1 kHz devices).
RATE = int(os.environ.get("AB_RATE", "48000"))


def play_and_record(player, file, channels, volume, seconds):
    mic = sc.get_microphone(os.environ.get("AB_DEV", "Headphones (Px7 S3)"), include_loopback=True)
    with mic.recorder(samplerate=RATE, channels=2) as r:
        r.record(numframes=4800)
        p = subprocess.Popen([str(player), file, str(channels), "48000"], stdout=subprocess.DEVNULL)
        for _ in range(400):
            ss = [x for x in AudioUtilities.GetAllSessions() if x.ProcessId == p.pid]
            if ss:
                ss[0].SimpleAudioVolume.SetMasterVolume(volume, None)
                break
            time.sleep(0.002)
        x = r.record(numframes=int(seconds * RATE)).astype(np.float64)
    p.wait()
    return x


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", default="Game71.exe")
    ap.add_argument("--mode", default="stereo")
    ap.add_argument("--volume", type=float, default=1.0)
    ap.add_argument("--file", default=str(ROOT / "captures" / "ab1" / "stim.f32"))
    ap.add_argument("--channels", type=int, default=2)
    ap.add_argument("--name", default="real")
    args = ap.parse_args()
    work = ROOT / "captures" / args.name
    work.mkdir(parents=True, exist_ok=True)
    player = ROOT / "host" / "as_test" / args.app
    player.parent.mkdir(exist_ok=True)
    shutil.copy(ROOT / "host" / "play_f32.exe", player)
    try:
        with openthx_ctl.connect(timeout=2) as s:
            s.sendall((json.dumps({"cmd": "set_app_mode", "app": args.app, "mode": args.mode}) + "\n").encode())
            time.sleep(0.3)
    except OSError:
        print("engine control port busy (app connected?); mode not set")

    n = np.fromfile(args.file, np.float32).size // args.channels
    seconds = n / 48000 + 1.5
    previous = sc.default_speaker().name
    recs = {}
    try:
        for name, device in (("real", "THX Spatial"), ("openthx", "(VB-Audio Virtual Cable)")):
            A.set_default(device)
            time.sleep(2)
            recs[name] = play_and_record(player, args.file, args.channels, args.volume, seconds)
            recs[name].astype(np.float32).tofile(work / f"{name}.f32")
    finally:
        A.set_default(previous)
    a, b, _ = A.align(recs["real"], recs["openthx"])
    m = np.abs(a).max(1) > 1e-4
    g = (a[m] * b[m]).sum() / (b[m] ** 2).sum()
    med, p90 = windowed_null(a, b, 48000)
    print(f"{args.app} ({args.mode}) at {args.volume:.2f}: gain real/openTHX {A.db(g):+.4f} dB, "
          f"windowed null median {med:.1f} dB, 90th percentile {p90:.1f} dB")


if __name__ == "__main__":
    main()
