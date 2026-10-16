"""Which settings is real THX applying to an app right now?

With Windows' output on Speakers (THX Spatial) and the app playing, records
the app's own audio (process loopback, before THX) and the headphones
(loopback, after THX) at the same time, renders the app's audio offline
through THX (host/thx_host.exe) with each candidate stream setting, and
nulls every render against the recording. The deepest null names the
settings real THX used. Spatial candidates null only to about -38 dB (THX's
random reverb); others match to the app-volume floor (about -73 dB).

Usage: thx_state.py [--app TIDALPlayer.exe] [--seconds 8]
"""
import argparse
import subprocess
import tempfile
import threading
import winreg
from pathlib import Path

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc
from pycaw.pycaw import AudioUtilities

ROOT = A.ROOT
DLL = r"C:\Windows\System32\RZTHXHPAPO.dll"
KEY = r"Software\RAZER\THX Spatial\Settings"


def reg_blob(sub, name):
    """A registry blob without the heap bytes the service stores after it."""
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, KEY + "\\" + sub) as k:
        v, _ = winreg.QueryValueEx(k, name)
    return bytes(v[: len(v) // 2])


def razer_apps():
    out = {}
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, KEY + "\\Apps") as k:
        for i in range(winreg.QueryInfoKey(k)[1]):
            name = winreg.EnumValue(k, i)[0]
            out[name] = reg_blob("Apps", name)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", default="TIDALPlayer.exe")
    ap.add_argument("--seconds", type=float, default=8)
    ap.add_argument("--watch", action="store_true",
                    help="log real THX's crosstalk every 20 s while it plays the app, to captures/thx_watch.log")
    args = ap.parse_args()
    if args.watch:
        return watch(args)
    rate = 48000
    if "THX Spatial" not in sc.default_speaker().name:
        raise SystemExit("Windows' output is not Speakers (THX Spatial): click REAL THX first")
    sess = [s for s in AudioUtilities.GetAllSessions() if s.Process and s.Process.name() == args.app and s.State == 1]
    if not sess:
        raise SystemExit(f"{args.app} is not playing")
    pid, volume = sess[0].ProcessId, sess[0].SimpleAudioVolume.GetMasterVolume()

    work = Path(tempfile.mkdtemp(prefix="thx_state_"))
    rec = {}

    def record():
        mic = sc.get_microphone("Headphones (Px7 S3)", include_loopback=True)
        rec["out"] = mic.record(numframes=int((args.seconds + 1) * rate), samplerate=rate).astype(np.float64)

    t = threading.Thread(target=record)
    t.start()
    subprocess.run([str(ROOT / "host" / "proc_loopback.exe"), "include", str(pid), str(args.seconds), "2", str(work / "in.f32")],
                   capture_output=True)
    t.join()
    x = np.fromfile(work / "in.f32", np.float32).reshape(-1, 2)
    # Windows applies the app's volume after THX: undo it on the capture.
    (x / volume).astype(np.float32).tofile(work / "in_full.f32")

    device = reg_blob("Devices", "HP_22AD")
    comm = reg_blob("Devices", "COM_22AD")
    (work / "device.pb").write_bytes(device)
    (work / "comm.pb").write_bytes(comm)
    cands = {"crisp: device settings": device}
    apps = razer_apps()
    if args.app in apps:
        own = apps[args.app]
        cands[f"{args.app}'s own blob"] = own
        (work / "own.pb").write_bytes(own)
        mk = ROOT / "host" / "mkpreset.exe"  # host/mkpreset.cpp, built with -I engine
        if mk.exists():
            subprocess.run([str(mk), "preset0", str(work / "own.pb"), str(work / "p0.pb")])
            cands[f"PRESET 0 of {args.app}'s blob"] = (work / "p0.pb").read_bytes()
    seen = {v: k for k, v in cands.items()}
    for name, b in apps.items():
        if b not in seen:
            seen[b] = name
            cands[f"blob of {name}"] = b

    rec["out"].astype(np.float32).tofile(work / "out.f32")
    print("work files:", work)
    x_in = np.fromfile(work / "in_full.f32", np.float32).reshape(-1, 2).astype(np.float64)
    real = transfer(x_in, rec["out"], rate)
    print(f"{args.app} (pid {pid}, volume {volume:.2f}) on real THX: left-to-right crosstalk "
          f"{crosstalk(real):.1f} dB (no virtual speakers: below -40)")
    results = []
    for i, (name, blob) in enumerate(cands.items()):
        (work / f"c{i}.pb").write_bytes(blob)
        subprocess.run([str(ROOT / "host" / "thx_host.exe"), DLL, str(work / "in_full.f32"), "2", str(work / f"o{i}.f32"),
                        str(work / f"c{i}.pb"), str(work / "device.pb"), str(work / "comm.pb")], capture_output=True)
        y = np.fromfile(work / f"o{i}.f32", np.float32).reshape(-1, 2).astype(np.float64)
        h = transfer(x_in, y, rate)
        results.append((distance(real, h), crosstalk(h), name))
    for d, xt, name in sorted(results):
        print(f"  response differs by {d:5.2f} dB rms (crosstalk {xt:6.1f} dB)  {name}")


def capture(app, seconds, rate=48000):
    """The app's audio before THX (volume undone) and the headphones after it."""
    sess = [s for s in AudioUtilities.GetAllSessions() if s.Process and s.Process.name() == app and s.State == 1]
    if not sess:
        return None
    pid, volume = sess[0].ProcessId, sess[0].SimpleAudioVolume.GetMasterVolume()
    work = Path(tempfile.mkdtemp(prefix="thx_watch_"))
    rec = {}

    def record():
        mic = sc.get_microphone("Headphones (Px7 S3)", include_loopback=True)
        rec["out"] = mic.record(numframes=int((seconds + 1) * rate), samplerate=rate).astype(np.float64)

    t = threading.Thread(target=record)
    t.start()
    subprocess.run([str(ROOT / "host" / "proc_loopback.exe"), "include", str(pid), str(seconds), "2", str(work / "in.f32")],
                   capture_output=True)
    t.join()
    x = np.fromfile(work / "in.f32", np.float32).reshape(-1, 2).astype(np.float64) / max(volume, 1e-6)
    return x, rec["out"], volume


def watch(args):
    import time
    log = ROOT / "captures" / "thx_watch.log"
    log.parent.mkdir(exist_ok=True)
    print(f"watching {args.app}; log: {log} (Ctrl+C to stop)")
    while True:
        line = None
        out_name = sc.default_speaker().name
        if "THX Spatial" in out_name:
            got = capture(args.app, 6)
            if got:
                x, y, volume = got
                h = transfer(x, y, 48000)
                xt = crosstalk(h)
                level = A.db(np.sqrt((y ** 2).mean()))
                state = "VIRTUAL SPEAKERS (spatial)" if xt > -25 else "dry (crisp, no virtualizer)"
                line = f"{time.strftime('%H:%M:%S')}  real THX  crosstalk {xt:6.1f} dB  level {level:6.1f} dBFS  volume {volume:.2f}  {state}"
        else:
            line = f"{time.strftime('%H:%M:%S')}  output: {out_name}"
        if line:
            print(line, flush=True)
            with open(log, "a") as f:
                f.write(line + "\n")
        time.sleep(20)


def transfer(x, y, rate):
    """Per third-octave band, the 2x2 transfer matrix |H| (dB) from input
    channels to output ears, by least squares over STFT frames. The lag
    between the two captures is found first."""
    _, y, _ = A.align(np.vstack([x, np.zeros((max(0, len(y) - len(x)), 2))]), y)
    n = min(len(x), len(y))
    x, y = x[:n], y[:n]
    seg = 8192
    win = np.hanning(seg)
    frames = range(0, n - seg, seg // 2)
    X = np.array([np.fft.rfft(x[i:i + seg] * win[:, None], axis=0) for i in frames])  # frames, bins, 2
    Y = np.array([np.fft.rfft(y[i:i + seg] * win[:, None], axis=0) for i in frames])
    f = np.fft.rfftfreq(seg, 1 / rate)
    out = []
    for c in 1000 * 2 ** (np.arange(-13, 14) / 3):  # 125 Hz .. 8 kHz
        sel = (f >= c / 2 ** (1 / 6)) & (f < c * 2 ** (1 / 6))
        xs, ys = X[:, sel, :].reshape(-1, 2), Y[:, sel, :].reshape(-1, 2)
        h, *_ = np.linalg.lstsq(xs, ys, rcond=None)  # ys = xs @ h; h[in, ear]
        out.append(20 * np.log10(np.abs(h) + 1e-9))
    out = np.array(out)  # bands, in, ear
    return np.maximum(out, out.max() - 60)  # leakage below -60 dB counts as none


def crosstalk(h):
    """Median level of input left reaching the right ear relative to the left ear."""
    return float(np.median(h[:, 0, 1] - h[:, 0, 0]))


def distance(a, b):
    """RMS difference of two responses after removing their overall gain."""
    d = a - b
    return float(np.sqrt(((d - np.median(d)) ** 2).mean()))


if __name__ == "__main__":
    main()
