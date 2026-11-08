"""Windows reference set for the Linux port (docs/LINUX_PORT.md section 6).

Offline (L0): renders the ab_matrix signal set through test_offline.exe and
test_multi.exe in every mode (crisp, stereo, spatial, game IMM/COM, SPATIAL
OFF; DSP off; second and later instances) and records each output's SHA-256.
The kit in captures/reference/ is self-contained (programs, DLL, inputs,
settings, cases.txt in tools/wine_s1 format, ref/hashes.txt), so the same
cases can be rerun under Wine and compared.

Live (--live, L2/L4): plays the stereo and 7.1 signals as Game71.exe through
the cable in Stereo and THX Spatial Audio mode and records the headphones by
loopback. Start the engine alone first with OPENTHX_NO_FADE=1 and
OPENTHX_DUMP=captures\\reference\\dump, so its per-app THX input and output
are dumped as well.

Usage: make_reference.py [--live] [--only name,...]
Personal use only: the outputs contain Razer/THX data and are not committed.
"""
import argparse
import hashlib
import json
import os
import shutil
import socket
import openthx_ctl
import subprocess
import time

import ab_live as A  # loads comtypes before soundcard
import numpy as np

from ab_matrix import signals

ROOT = A.ROOT
KIT = ROOT / "captures" / "reference"
PROFILES = ROOT / "profiles"
# Settings per mode: (stream, device, comm), file names in the kit.
MODES = {
    "crisp": ("device.pb", "device.pb", "comm.pb"),
    "stereo": ("stereo.pb", "device.pb", "comm.pb"),
    "spatial": ("spatial.pb", "device.pb", "comm.pb"),
    "imm": ("rdr2_imm.pb", "device.pb", "comm.pb"),
    "com": ("valorant_com.pb", "device.pb", "comm.pb"),
    "off": ("stereo.pb", "off_device.pb", "off_comm.pb"),
}


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def make_kit(names):
    KIT.mkdir(parents=True, exist_ok=True)
    for d in ("in", "out", "ref"):
        (KIT / d).mkdir(exist_ok=True)
    for exe in ("test_offline.exe", "test_multi.exe"):
        shutil.copy(ROOT / "engine" / exe, KIT / exe)
    shutil.copy(ROOT / "thx" / "RZTHXHPAPO.dll", KIT / "RZTHXHPAPO.dll")
    for name, src in (("device.pb", "device.pb"), ("comm.pb", "comm.pb"), ("spatial.pb", "spatial.pb"),
                      ("rdr2_imm.pb", "apps/RDR2.exe.IMM.pb"), ("valorant_com.pb", "apps/VALORANT-Win64-Shipping.exe.COM.pb")):
        shutil.copy(PROFILES / src, KIT / name)
    mk = str(ROOT / "host" / "mkpreset.exe")
    subprocess.run([mk, "preset0", str(KIT / "spatial.pb"), str(KIT / "stereo.pb")], check=True)
    subprocess.run([mk, "off_device", str(KIT / "device.pb"), str(KIT / "off_device.pb")], check=True)
    subprocess.run([mk, "off_comm", str(KIT / "comm.pb"), str(KIT / "off_comm.pb")], check=True)
    inputs = {}
    for name, (x, ch, rate) in signals().items():
        if rate != 48000 or name == "long_60s" or (names and name not in names):
            continue
        x.astype(np.float32).tofile(KIT / "in" / f"{name}.f32")
        inputs[name] = ch
    return inputs


def cases(inputs):
    """(name, env, args) in tools/wine_s1 cases.txt form; OUT is the output path."""
    out = []
    for sig, ch in inputs.items():
        for mode, (s, d, c) in MODES.items():
            out.append((f"{sig}.{mode}", "", f"test_offline.exe in/{sig}.f32 {ch} OUT {s} {d} {c}"))
        spatial = f"test_offline.exe in/{sig}.f32 {ch} OUT spatial.pb device.pb comm.pb"
        out.append((f"{sig}.dsp_off", "OPENTHX_DSP_OFF=1", spatial))
        out.append((f"{sig}.second", "OPENTHX_SECOND=1", spatial))
        out.append((f"{sig}.probe", "OPENTHX_PROBE=1", spatial))
    return out


def run_offline(inputs):
    lines, hashes = [], []
    for name, env, args in cases(inputs):
        out = f"out/{name}.f32"
        e = dict(os.environ)
        if env:
            k, v = env.split("=")
            e[k] = v
        argv = args.replace("OUT", out).split()
        r = subprocess.run([str(KIT / argv[0]), *argv[1:]], cwd=KIT, env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if r.returncode:
            raise SystemExit(f"{name}: exit {r.returncode}")
        h = sha256(KIT / out)
        lines.append(f"{name}|{env}|{args}")
        hashes.append(f"{name} {h[:16]} {h}")
        print(f"{name:28s} {h[:16]}")
    # Later instances: four instances in one process, interleaved block by block.
    for sig, ch in inputs.items():
        streams = ["spatial.pb", "rdr2_imm.pb", "valorant_com.pb", "spatial.pb"]
        prefix = f"out/{sig}.multi"
        r = subprocess.run([str(KIT / "test_multi.exe"), f"in/{sig}.f32", str(ch), "device.pb", "comm.pb", prefix, *streams], cwd=KIT,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if r.returncode:
            raise SystemExit(f"{sig}.multi: exit {r.returncode}")
        for i in range(1, len(streams) + 1):
            h = sha256(KIT / f"{prefix}{i}.f32")
            hashes.append(f"{sig}.multi{i} {h[:16]} {h}")
            print(f"{sig + '.multi' + str(i):28s} {h[:16]}")
    (KIT / "cases.txt").write_text("# name | env | exe args (paths relative to the kit)\n" + "\n".join(lines) + "\n")
    (KIT / "ref" / "hashes.txt").write_text("\n".join(hashes) + "\n")


def set_mode(app, mode):
    with openthx_ctl.connect(timeout=2) as s:
        s.sendall((json.dumps({"cmd": "set_app_mode", "app": app, "mode": mode}) + "\n").encode())
        time.sleep(0.3)


def run_live(inputs):
    import soundcard as sc

    from ab_real import play_and_record

    live = KIT / "live"
    live.mkdir(exist_ok=True)
    player = ROOT / "host" / "as_test" / "Game71.exe"
    player.parent.mkdir(exist_ok=True)
    shutil.copy(ROOT / "host" / "play_f32.exe", player)
    previous = sc.default_speaker().name
    try:
        A.set_default("(VB-Audio Virtual Cable)")
        time.sleep(2)
        for mode in ("stereo", "spatial"):
            set_mode("Game71.exe", mode)
            for sig, ch in inputs.items():
                f = KIT / "in" / f"{sig}.f32"
                seconds = f.stat().st_size / 4 / ch / 48000 + 1.5
                x = play_and_record(player, str(f), ch, 1.0, seconds)
                x.astype(np.float32).tofile(live / f"{mode}.{sig}.f32")
                print(f"live {mode} {sig}: peak {np.abs(x).max():.3f}")
    finally:
        A.set_default(previous)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--live", action="store_true")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    inputs = make_kit([n for n in args.only.split(",") if n])
    h = sha256(KIT / "RZTHXHPAPO.dll")
    (KIT / "ref" / "dll.txt").write_text(f"RZTHXHPAPO.dll {h}\n")
    run_offline(inputs)
    if args.live:
        run_live(inputs)
    print(f"reference set in {KIT}")


if __name__ == "__main__":
    main()
