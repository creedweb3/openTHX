"""Check that capture_thx recovers known impulse responses from a simulated THX chain."""
import sys
from pathlib import Path

import numpy as np
from scipy.signal import butter, fftconvolve, sosfilt

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import capture_thx as cap  # noqa: E402

RNG = np.random.default_rng(0)
IR_LEN = 4096


def fake_irs(channels):
    """Decaying-noise binaural IRs with per-ear delays, shape (ch, IR_LEN, 2).

    Band-limited to 30 Hz-20 kHz like real audio: content near Nyquist cannot
    be excited by the sweep and would only show up as unmeasurable ringing.
    """
    t = np.arange(IR_LEN)
    irs = RNG.standard_normal((channels, IR_LEN, 2)) * np.exp(-t / 400)[None, :, None] * 0.3
    irs = sosfilt(butter(8, [30, 20000], "bandpass", fs=cap.RATE, output="sos"), irs, axis=1)
    for k in range(channels):
        irs[k, :, 1] = np.roll(irs[k, :, 1], 5 + k)  # interaural delay differs per channel
        irs[k, :5 + k, 1] = 0
    return irs


def simulate(stimulus, irs, latency):
    """What the loopback would record: sum over channels of channel * IR, delayed."""
    out = np.zeros((len(stimulus) + latency + IR_LEN, 2))
    for k in range(stimulus.shape[1]):
        for e in range(2):
            y = fftconvolve(stimulus[:, k], irs[k, :, e])
            out[latency:latency + len(y), e] += y
    return out[:len(stimulus) + 48000]


def band_error_db(est, ref):
    """RMS complex error within 20 Hz-18 kHz, relative to the reference RMS, in dB."""
    n = 1 << 14
    f = np.fft.rfftfreq(n, 1 / cap.RATE)
    band = (f > 20) & (f < 18000)
    e = np.fft.rfft(est, n)[band]
    r = np.fft.rfft(ref, n)[band]
    return 20 * np.log10(np.sqrt(np.mean(np.abs(e - r) ** 2) / np.mean(np.abs(r) ** 2)))


def run(channels):
    level, slot, lead, latency = 0.1, 2.0, 0.5, 1234
    sweep = cap.make_sweep(1.5, level)
    stim = cap.build_stimulus(sweep, channels, slot, lead)
    truth = fake_irs(channels)
    rec = simulate(stim, truth, latency)
    irs, found = cap.extract_irs(cap.deconvolve(rec, sweep), channels, slot, lead, IR_LEN + 128)

    pre = latency - found  # extract_irs keeps a short pre-delay before the onset
    # Band-limited deconvolution rings slightly before the true onset.
    assert 0 <= pre <= 64 + 16, f"latency {found} vs true {latency}"
    for k in range(channels):
        for e in range(2):
            est = irs[k, pre:pre + IR_LEN, e]
            err = band_error_db(est, truth[k, :, e])
            assert err < -60, f"ch{k} ear{e}: error {err:.1f} dB"
            assert np.argmax(np.abs(est)) == np.argmax(np.abs(truth[k, :, e])), f"ch{k} ear{e} timing"
    return irs


def test_stereo():
    run(2)


def test_71_and_hesuvi_order():
    irs = run(8)
    hes = cap.to_hesuvi(irs)
    assert hes.shape == (irs.shape[1], 14)
    fl, fr, fc = 0, 1, 2
    assert np.array_equal(hes[:, 0], irs[fl, :, 0])   # FL-L
    assert np.array_equal(hes[:, 7], irs[fr, :, 1])   # FR-R
    assert np.array_equal(hes[:, 13], irs[fc, :, 1])  # FC-R


if __name__ == "__main__":
    test_stereo()
    test_71_and_hesuvi_order()
    print("ok")
