"""Bypass (spatial off) check: what reaches the headphones must be the app's
audio itself, sample for sample.

Starts with the engine running alone, switches it to bypass, plays the test
file as --app through the cable at 100 % app volume, records the headphones
by loopback and nulls the recording against the file. Restores the default
output afterwards.

With --live the recording is nulled instead against real THX with its DSP
switched off (Razer's service, SetHPDSPEnabled 0: the APO then copies its
input), which also covers headphones that do not run at 48 kHz (set AB_RATE
to their rate). DSP is switched on again afterwards.

Usage: ab_raw.py [--app Game71.exe] [--file captures/ab1/stim.f32] [--live]
"""
import argparse
import ctypes
import json
import shutil
import socket
import time

import ab_real as R  # loads comtypes before soundcard
import ab_live as A
import comtypes
import comtypes.client as cc
import numpy as np
import soundcard as sc

from ab_floor import windowed_null


def razer_dsp(enabled):
    """Real THX's DSP switch, through Razer's service (no admin needed)."""
    m = cc.GetModule(r"C:\Windows\System32\RZTHXService.exe")
    names = [x[1] for x in m.IRzThxSrvApp._methods_]
    o = cc.CreateObject(m.RzThxSrvApp, clsctx=comtypes.CLSCTX_LOCAL_SERVER, interface=m.IRzThxSrvApp)
    p = ctypes.cast(o, ctypes.c_void_p).value
    vt = ctypes.cast(p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
    call = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.c_ulong)(vt[3 + names.index("SetHPDSPEnabled")])
    return call(p, 1 if enabled else 0) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", default="Game71.exe")
    ap.add_argument("--file", default=str(R.ROOT / "captures" / "ab1" / "stim.f32"))
    ap.add_argument("--live", action="store_true")
    args = ap.parse_args()
    if args.live:
        return live(args)
    player = R.ROOT / "host" / "as_test" / args.app
    player.parent.mkdir(exist_ok=True)
    shutil.copy(R.ROOT / "host" / "play_f32.exe", player)
    with socket.create_connection(("127.0.0.1", 47800), timeout=2) as s:
        s.sendall((json.dumps({"cmd": "set_mode", "mode": "bypass"}) + "\n").encode())
        time.sleep(0.3)

    stim = np.fromfile(args.file, np.float32).reshape(-1, 2).astype(np.float64)
    previous = sc.default_speaker().name
    try:
        A.set_default("CABLE Input (")
        time.sleep(2)
        rec = R.play_and_record(player, args.file, 2, 1.0, len(stim) / 48000 + 1.5)
    finally:
        A.set_default(previous)
    a, b, lag = A.align(stim, rec)
    loud = np.abs(a).max(1) > 1e-4
    g = (a[loud] * b[loud]).sum() / (b[loud] ** 2).sum()
    med, p90 = windowed_null(a, b, 48000)
    exact = int((a[loud] != b[loud]).sum())
    print(f"{args.app} bypass: gain file/headphones {A.db(g):+.4f} dB, windowed null median {med:.1f} dB, "
          f"90th percentile {p90:.1f} dB, samples that differ {exact} of {loud.sum() * 2}, lag {lag}")


def live(args):
    player = R.ROOT / "host" / "as_test" / args.app
    player.parent.mkdir(exist_ok=True)
    shutil.copy(R.ROOT / "host" / "play_f32.exe", player)
    n = np.fromfile(args.file, np.float32).size // 2
    seconds = n / 48000 + 1.5
    previous = sc.default_speaker().name
    recs = {}
    print("razer dsp off:", hex(razer_dsp(False)))
    try:
        with socket.create_connection(("127.0.0.1", 47800), timeout=2) as s:
            s.sendall((json.dumps({"cmd": "set_mode", "mode": "bypass"}) + "\n").encode())
            time.sleep(0.3)
        for name, device in (("real", "THX Spatial"), ("openthx", "CABLE Input (")):
            A.set_default(device)
            time.sleep(2)
            recs[name] = R.play_and_record(player, args.file, 2, 1.0, seconds)
    finally:
        print("razer dsp on:", hex(razer_dsp(True)))
        with socket.create_connection(("127.0.0.1", 47800), timeout=2) as s:
            s.sendall((json.dumps({"cmd": "set_mode", "mode": "openthx"}) + "\n").encode())
            time.sleep(0.3)
        A.set_default(previous)
    a, b, lag = A.align(recs["real"], recs["openthx"])
    loud = np.abs(a).max(1) > 1e-4
    g = (a[loud] * b[loud]).sum() / (b[loud] ** 2).sum()
    med, p90 = windowed_null(a, b, R.RATE)
    exact = int((a[loud] != b[loud]).sum())
    print(f"{args.app} bypass vs real THX (dsp off) at {R.RATE} Hz: gain {A.db(g):+.4f} dB, windowed null median {med:.1f} dB, "
          f"90th percentile {p90:.1f} dB, samples that differ {exact} of {loud.sum() * 2}, lag {lag}")


if __name__ == "__main__":
    main()
