"""A/B real THX against openTHX with a real song in a real player app.

Start a song in the player first (Spotify, TIDAL, ...). For each path the
script sets Windows' output (THX Spatial, then CABLE Input), restarts the
track with the "previous track" media key (more than 3 s into a track it
restarts it) and records the headphones by loopback. The two recordings hold
the same audio, so they are aligned and nulled window by window. The track is
paused and the output restored afterwards.

Usage: ab_song.py [--seconds 20] [--out "Px7 S3"] [--name song]
"""
import argparse
import ctypes
import time

import ab_live as A  # loads comtypes before soundcard
import numpy as np
import soundcard as sc
from pycaw.pycaw import AudioUtilities

from ab_floor import windowed_null
from ab_live import ROOT, db, set_default, third_octave

VK_MEDIA_PREV_TRACK, VK_MEDIA_PLAY_PAUSE = 0xB1, 0xB3


def media_key(vk):
    ctypes.windll.user32.keybd_event(vk, 0, 0, 0)
    ctypes.windll.user32.keybd_event(vk, 0, 2, 0)


def audio_on(device):
    """Peak of what is playing on a render device (loopback, 0.3 s)."""
    x = sc.get_microphone(device, include_loopback=True).record(numframes=14400, samplerate=48000)
    return float(np.abs(x).max())


def playing_app():
    for s in AudioUtilities.GetAllSessions():
        if s.Process and s.State == 1:
            return s.Process.name()
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=20)
    ap.add_argument("--out", default="Px7 S3")
    ap.add_argument("--name", default="song")
    args = ap.parse_args()
    rate = 48000
    work = ROOT / "captures" / args.name
    work.mkdir(parents=True, exist_ok=True)

    previous = sc.default_speaker().name
    app = playing_app()
    if not app:
        media_key(VK_MEDIA_PLAY_PAUSE)
        time.sleep(1.5)
        app = playing_app()
    if not app:
        raise SystemExit("nothing is playing; start a song in the player first")
    print(f"playing app: {app}")

    mic = sc.get_microphone(args.out, include_loopback=True)
    recs = {}
    try:
        for name, device in [("real", "THX Spatial"), ("openthx", "(VB-Audio Virtual Cable)")]:
            set_default(device)
            time.sleep(6)  # stream moves over, and the track is > 3 s in
            with mic.recorder(samplerate=rate, channels=2) as r:
                r.record(numframes=int(0.3 * rate))
                media_key(VK_MEDIA_PREV_TRACK)  # restart the track
                recs[name] = r.record(numframes=int((args.seconds + 1.5) * rate)).astype(np.float64)
            recs[name].astype(np.float32).tofile(work / f"{name}.f32")
            # The app must really play to this path: some players keep their
            # old output after Windows' default changes.
            on_cable, on_thx = audio_on("(VB-Audio Virtual Cable)"), audio_on("THX Spatial")
            print(f"{name}: recorded (audio on cable {on_cable:.3f}, on THX Spatial {on_thx:.3f})")
            # Loopback on the THX Spatial endpoint can read silent while THX
            # plays to the headphones, so for real THX only the cable is checked.
            if (on_cable > 1e-4) if name == "real" else (on_cable < 1e-4 or on_thx > 1e-4):
                raise SystemExit(f"{app} did not follow the switch to {device}; result would be invalid")
    finally:
        media_key(VK_MEDIA_PLAY_PAUSE)
        set_default(previous)

    a, b, lag = A.align(recs["real"], recs["openthx"])
    lv = lambda x: db(np.sqrt((x[np.abs(x).max(1) > 1e-6] ** 2).mean()))
    print(f"\n{app}: level real {lv(a):.2f} dBFS, openTHX {lv(b):.2f} dBFS")
    med, p90 = windowed_null(a, b, rate)
    print(f"windowed null median {med:.1f} dB, 90th percentile {p90:.1f} dB")
    corr = lambda x: (x[:, 0] * x[:, 1]).sum() / np.sqrt((x[:, 0] ** 2).sum() * (x[:, 1] ** 2).sum())
    print(f"L/R correlation: real {corr(a):.3f}, openTHX {corr(b):.3f}")
    worst = max(abs(d) for ch in (0, 1) for c, d in third_octave(b[:, ch], a[:, ch], rate) if 30 < c < 16000)
    print(f"largest third-octave difference 30 Hz-16 kHz: {worst:.2f} dB")


if __name__ == "__main__":
    main()
