"""Capture THX Spatial's binaural impulse responses on Windows.

Plays an exponential sine sweep into each channel of the "THX Spatial"
endpoint, one channel at a time inside a single continuous stream, and records
the processed stereo output from the real headphone endpoint via WASAPI
loopback. Deconvolving the recording gives one left/right impulse response per
input channel, with their relative timing preserved.

Outputs (in captures/<name>/):
  ir.wav      2*N channels: ch0-L, ch0-R, ch1-L, ch1-R, ... (float32)
  hesuvi.wav  14-channel HeSuVi layout (only for 8-channel captures)
  meta.json   capture parameters, latency, THX settings snapshot
  raw.wav     the full loopback recording

Disable THX "normalization" (the compressor) before capturing; it is not a
fixed filter and would distort the measurement.
"""
import argparse
import json
import subprocess
import sys
import threading
from pathlib import Path

import numpy as np
import soundfile as sf

RATE = 48000
F1, F2 = 10.0, 23500.0
WAVE_ORDER_71 = ["FL", "FR", "FC", "LFE", "BL", "BR", "SL", "SR"]
# HeSuVi hrir.wav channel order: (speaker, ear)
HESUVI_ORDER = [("FL", "L"), ("FL", "R"), ("SL", "L"), ("SL", "R"), ("BL", "L"), ("BL", "R"),
                ("FC", "L"), ("FR", "R"), ("FR", "L"), ("SR", "R"), ("SR", "L"), ("BR", "R"),
                ("BR", "L"), ("FC", "R")]


def make_sweep(seconds, level, rate=RATE):
    """Exponential sine sweep with short fades, peak amplitude `level`."""
    t = np.arange(int(seconds * rate)) / rate
    k = np.log(F2 / F1)
    sweep = np.sin(2 * np.pi * F1 * seconds / k * (np.exp(t * k / seconds) - 1))
    fade = int(0.01 * rate)
    sweep[:fade] *= np.linspace(0, 1, fade)
    sweep[-fade:] *= np.linspace(1, 0, fade)
    return (level * sweep).astype(np.float32)


def build_stimulus(sweep, channels, slot, lead, rate=RATE):
    """One stream with the sweep on channel k starting at lead + k*slot."""
    out = np.zeros((int((lead + slot * channels) * rate), channels), np.float32)
    for k in range(channels):
        s = int((lead + k * slot) * rate)
        out[s:s + len(sweep), k] = sweep
    return out


def deconvolve(recording, sweep):
    """Impulse response of each recording column, by regularised spectral division."""
    n = 1 << int(np.ceil(np.log2(len(recording) + len(sweep))))
    x = np.fft.rfft(sweep, n)
    freqs = np.fft.rfftfreq(n, 1 / RATE)
    # Regularise outside the sweep band with smooth (log-frequency) edges, so the
    # result is not a brick-wall filter that rings for a long time.
    lf = np.log2(np.maximum(freqs, 1e-3))
    lo = np.clip((lf - np.log2(F1)) / np.log2(15 / F1), 0, 1)     # F1 up to 15 Hz
    hi = np.clip((np.log2(F2) - lf) / np.log2(F2 / 22000), 0, 1)  # 22 kHz up to F2
    w = np.sin(0.5 * np.pi * np.minimum(lo, hi)) ** 2
    eps = (1e-12 + (1 - w) * 1e3) * np.max(np.abs(x)) ** 2
    inv = np.conj(x) / (np.abs(x) ** 2 + eps)
    y = np.fft.rfft(recording, n, axis=0)
    return np.fft.irfft(y * inv[:, None], n, axis=0)[:len(recording)]


def extract_irs(h, channels, slot, lead, length, pre=64, rate=RATE):
    """Slice per-channel IRs from the deconvolved stream.

    The loopback latency is common to all channels, so it is found once (the
    earliest strong onset over all slots) and every slice uses it. This keeps
    interaural and inter-channel timing intact.
    """
    starts = [int((lead + k * slot) * rate) for k in range(channels)]
    win = int(slot * rate * 0.5)
    onsets = []
    for s in starts:
        seg = np.abs(h[s:s + win]).max(axis=1)
        if seg.max() > 0:
            onsets.append(int(np.argmax(seg > 0.1 * seg.max())))
    latency = max(min(onsets) - pre, 0)
    irs = np.stack([h[s + latency:s + latency + length] for s in starts])  # (ch, len, ears)
    return irs.astype(np.float32), latency


def interleave(irs):
    """(ch, len, 2) -> (len, 2*ch) ordered ch0-L, ch0-R, ch1-L, ..."""
    return irs.transpose(1, 0, 2).reshape(irs.shape[1], -1)


def to_hesuvi(irs):
    idx = {name: i for i, name in enumerate(WAVE_ORDER_71)}
    ear = {"L": 0, "R": 1}
    return np.stack([irs[idx[spk], :, ear[e]] for spk, e in HESUVI_ORDER], axis=1)


def play_and_record(stimulus, thx_name, headphone_name):
    import soundcard as sc  # Windows-only dependency, imported here so tests run anywhere

    spk = next(s for s in sc.all_speakers() if thx_name in s.name)
    mic = next(m for m in sc.all_microphones(include_loopback=True)
               if m.isloopback and headphone_name in m.name)
    tail = int(1.0 * RATE)
    frames = len(stimulus) + tail
    with mic.recorder(samplerate=RATE, channels=2, blocksize=1024) as rec, \
            spk.player(samplerate=RATE, channels=stimulus.shape[1], blocksize=1024) as player:
        t = threading.Thread(target=player.play, args=(stimulus,))
        t.start()
        data = rec.record(numframes=frames)
        t.join()
    return data.astype(np.float32)


def settings_snapshot():
    tool = Path(__file__).with_name("dump_thx_settings.py")
    try:
        return subprocess.run([sys.executable, str(tool)], capture_output=True, text=True,
                              check=True, cwd=tool.parent).stdout
    except (subprocess.CalledProcessError, OSError) as e:
        return f"unavailable: {e}"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("name", help="capture name, e.g. gaming-preset")
    p.add_argument("--channels", type=int, help="input channels (default: THX endpoint's channel count)")
    p.add_argument("--level-db", type=float, default=-20.0, help="sweep peak level in dBFS")
    p.add_argument("--sweep", type=float, default=6.0, help="sweep length in seconds")
    p.add_argument("--slot", type=float, default=8.0, help="seconds between channel sweeps")
    p.add_argument("--ir-length", type=int, default=32768, help="IR length in samples")
    p.add_argument("--thx", default="THX Spatial", help="THX endpoint name substring")
    p.add_argument("--headphones", default="Px7 S3", help="real headphone endpoint name substring")
    a = p.parse_args()

    if a.channels is None:
        import soundcard as sc
        a.channels = next(s for s in sc.all_speakers() if a.thx in s.name).channels

    level = 10 ** (a.level_db / 20)
    sweep = make_sweep(a.sweep, level)
    lead = 0.5
    stim = build_stimulus(sweep, a.channels, a.slot, lead)
    print(f"Playing {a.channels} sweeps, {len(stim) / RATE:.0f} s. Keep other audio silent.")
    rec = play_and_record(stim, a.thx, a.headphones)

    peak = float(np.abs(rec).max())
    if peak >= 0.999:
        sys.exit("Recording clipped; lower --level-db and retry.")
    if peak < 1e-4:
        sys.exit("Recording is silent; check that THX outputs to the headphone endpoint.")

    h = deconvolve(rec, sweep)
    irs, latency = extract_irs(h, a.channels, a.slot, lead, a.ir_length)

    out = Path(__file__).resolve().parent.parent / "captures" / a.name
    out.mkdir(parents=True, exist_ok=True)
    sf.write(out / "raw.wav", rec, RATE, subtype="FLOAT")
    sf.write(out / "ir.wav", interleave(irs), RATE, subtype="FLOAT")
    if a.channels == 8:
        sf.write(out / "hesuvi.wav", to_hesuvi(irs), RATE, subtype="FLOAT")
    names = WAVE_ORDER_71 if a.channels == 8 else ["FL", "FR"] if a.channels == 2 else list(range(a.channels))
    meta = {"rate": RATE, "channels": a.channels, "channel_names": names, "level_db": a.level_db,
            "sweep_s": a.sweep, "slot_s": a.slot, "ir_length": a.ir_length,
            "loopback_latency_samples": latency, "recording_peak": peak,
            "thx_settings": settings_snapshot()}
    (out / "meta.json").write_text(json.dumps(meta, indent=2))
    print(f"Saved {out}  (latency {latency} samples, peak {20 * np.log10(peak):.1f} dBFS)")


if __name__ == "__main__":
    main()
