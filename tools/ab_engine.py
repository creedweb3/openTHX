"""Check the live openTHX engine against an offline THX render, sample by sample.

Plays a test file as an app (a copy of the test player under the app's
name) into the cable, records what openTHX sends to the headphones, renders
the same file offline with engine/test_offline.exe and the settings that
app's mode uses, and nulls the two (aligned, per 0.5 s window).

Optionally sets the app's mode through the engine's control port first.
Needs the engine running without the openTHX app connected.

Usage: ab_engine.py --app Game71.exe --mode stereo [--volume 0.2] [--file captures/ab1/stim.f32]
"""
import argparse
import json
import shutil
import socket
import openthx_ctl
import subprocess
import time
from pathlib import Path

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc
from pycaw.pycaw import AudioUtilities

from ab_floor import windowed_null

ROOT = A.ROOT


def settings_file(app, mode):
    prof = ROOT / "profiles"
    if mode == "stereo":
        return prof / "device.pb"
    if mode == "spatial":
        return prof / "spatial.pb"
    own = prof / "apps" / f"{app}.{mode}.pb"
    if own.exists():
        return own
    for line in (prof / "games.txt").read_text(encoding="utf-8").splitlines():
        exe, _, imm, com = line.split("|")
        if exe == app:
            return prof / f"{imm if mode == 'IMM' else com}.pb"
    raise SystemExit(f"no {mode} settings for {app}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", default="Game71.exe")
    ap.add_argument("--mode", default="stereo")
    ap.add_argument("--volume", type=float, default=1.0)
    ap.add_argument("--file", default=str(ROOT / "captures" / "ab1" / "stim.f32"))
    ap.add_argument("--channels", type=int, default=2)
    ap.add_argument("--name", default="engine")
    args = ap.parse_args()
    work = ROOT / "captures" / args.name
    work.mkdir(parents=True, exist_ok=True)
    player = ROOT / "host" / "as_test" / args.app
    player.parent.mkdir(exist_ok=True)
    shutil.copy(ROOT / "host" / "play_f32.exe", player)

    with openthx_ctl.connect() as s:
        s.sendall((json.dumps({"cmd": "set_app_mode", "app": args.app, "mode": args.mode}) + "\n").encode())
        time.sleep(0.3)

    stim = np.fromfile(args.file, np.float32).reshape(-1, args.channels)
    seconds = len(stim) / 48000 + 1.5
    previous = sc.default_speaker().name
    A.set_default("(VB-Audio Virtual Cable)")
    time.sleep(1.5)
    try:
        mic = sc.get_microphone("Px7 S3", include_loopback=True)
        with mic.recorder(samplerate=48000, channels=2) as r:
            r.record(numframes=4800)
            p = subprocess.Popen([str(player), args.file, str(args.channels), "48000"], stdout=subprocess.DEVNULL)
            for _ in range(400):
                ss = [x for x in AudioUtilities.GetAllSessions() if x.ProcessId == p.pid]
                if ss:
                    ss[0].SimpleAudioVolume.SetMasterVolume(args.volume, None)
                    break
                time.sleep(0.002)
            live = r.record(numframes=int(seconds * 48000)).astype(np.float64)
        p.wait()
    finally:
        A.set_default(previous)

    offline = work / "offline.f32"
    subprocess.run([str(ROOT / "engine" / "test_offline.exe"), args.file, str(args.channels), str(offline),
                    str(settings_file(args.app, args.mode)), str(ROOT / "profiles" / "device.pb"),
                    str(ROOT / "profiles" / "comm.pb")], check=True)
    ref = np.fromfile(offline, np.float32).reshape(-1, 2).astype(np.float64) * args.volume
    live.astype(np.float32).tofile(work / "live.f32")
    a, b, lag = A.align(ref, live)
    med, p90 = windowed_null(a, b, 48000)
    m = np.abs(a).max(1) > 1e-4
    g = (a[m] * b[m]).sum() / (b[m] ** 2).sum()
    print(f"{args.app} {args.mode} at {args.volume:.2f}: gain offline/live {A.db(g):+.4f} dB, "
          f"windowed null median {med:.1f} dB, 90th percentile {p90:.1f} dB")


if __name__ == "__main__":
    main()
