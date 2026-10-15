# THX Spatial MFX output path and resampler

Target: `C:\Windows\System32\RZTHXHPAPO.dll`, SHA-256 `64eebc3c...0ea86c`
(driver 21.13.12.850). Analysed with REA + Ghidra 12.1.4 on 2026-10-15 and
verified at runtime by calling the DLL's own resampler functions (see
"Verification"). Addresses are Ghidra VAs (image base 0x180000000).
"Inferred" marks conclusions that the code does not state directly.

## Summary

- The MFX is `CDysHPAPOMFX`, CLSID {AD965E99-C6C3-473E-A421-07226B2582D0}.
  It is registered in `HKCR\CLSID` with InprocServer32 = `RZTHXHPAPO.dll`
  (display name "THX Spatial SFX APO", same as the SFX CLSID). The THX endpoint
  lists it under `{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},6`
  (PKEY_FX_ModeEffectClsid). The SFX {9F114604-...} is in slot `,5`.
- The MFX itself opens the real headphone device through WASAPI ("Razer THX
  Spatial VAD Router" session). RZTHXService.exe only tells it which device
  to use. This corrects the "RZTHXService.exe forwards the binaural stereo"
  line in FINDINGS.md.
- The resampler is a home-grown polyphase windowed sinc: 8 taps, 1024 phases,
  a fixed 20 kHz cutoff, a Hann window, float32, 16.16 fixed-point position,
  nearest phase (no interpolation between phases), and no gain normalisation
  (+1.57 dB).
- The MFX does no rate adjustment. It passes `AUDCLNT_STREAMFLAGS_RATEADJUST`
  but never gets `IAudioClockAdjustment`. The step is truncated to 16.16
  fixed point, so output runs 9.82 ppm slow. This explains the "-9.5 ppm
  drift" in FINDINGS.md (inferred).
- The reference C++ below is bit-exact against the DLL for 900,000 blocks
  (2.5 h) when it uses the DLL's coefficient table. With the table computed
  from the formula, the output differs by at most 2.4e-7 (-132.5 dBFS). The
  cause is a vectorised `cosf` in the DLL that current MSVC does not reproduce.

## 1. How the MFX opens the device

Thread `FUN_1803b6840` (started from MFX LockForProcess `FUN_18017df50`)
CoCreates `CRzThxSrvHPModeAPO` (CLSID {AA1D1BE1-20A7-4D8A-832C-CBC936E4288B},
IID {8B1D7BC8-1BF3-4B3E-B08A-A84FC4358989}, out of process in
RZTHXService.exe). It then calls `InitVirtualClient` = `FUN_1803b61f0`:

| Step | Evidence in `FUN_1803b61f0` |
|---|---|
| Device ID | `modeApo->vtbl[0x18](id)`; empty ID logs "No route device selected" |
| Device | `IMMDeviceEnumerator::GetDevice(id)` (`this+0xe0`, vtbl 0x28); continues only if `GetState == DEVICE_STATE_ACTIVE (1)` |
| Activate | `IMMDevice::Activate(IID_IAudioClient {1CB9AD4C-...}, CLSCTX_ALL 0x17)`, stored at `this+0x158` |
| Period | `GetDevicePeriod(&def, &min)` (vtbl 0x48) |
| Requested format | WAVEFORMATEXTENSIBLE: tag 0xFFFE, 2 ch, `nSamplesPerSec = this+0xbc` (THX endpoint rate, 48000), block align 8, 32 bit, cbSize 22, valid bits 32, mask 3 (FL, FR), SubFormat {00000003-0000-0010-8000-00AA00389B71} (IEEE float) |
| Format check | `IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &fmt, &closest)` |
| Initialize | `Initialize(SHARED, 0x00100000 = AUDCLNT_STREAMFLAGS_RATEADJUST, hnsBufferDuration = 2 * defaultPeriod, hnsPeriodicity = 0, &fmt, &session {3C111568-1C9E-4663-A1E7-35B627168EA0})` |
| Session | `GetService(IAudioSessionControl)`; `SetDisplayName("Razer THX Spatial VAD Router")`, `SetIconPath("%windir%\System32\mmsys.cpl,-100")` |
| Render | `GetService(IAudioRenderClient {F294ACFC-...})` at `this+0x160`; `Start()` |
| State | `this+0x168 = 1` (active), `this+0x169 = 1` (pre-roll pending); per-channel `std::vector<float>` reserves of 480 at `this+0x248` (in) and `this+0x260` (out) |

Rate handling:

- `IsFormatSupported` returns S_OK (the device mix is float stereo at 48 kHz,
  for example USB): no resampler. `this+0x240 = 0`.
- It returns S_FALSE with a closest format whose rate differs (Bluetooth
  44.1 kHz): the MFX copies the closest format whole (it then uses the device
  mix format), calls `IsFormatSupported` again, and initialises two
  resamplers with the THX rate. `FUN_180187fa0(this+0x1b0, 48000)` is left
  and `(this+0x1f8, 48000)` is right. It sets `this+0x240 = 1` and
  `this+0x244 = closest.nSamplesPerSec`.
- S_FALSE with the same rate: the closest format is ignored and the float
  stereo 48 kHz request is used.
- The copy loop always writes 2 floats per frame. A non-float or non-stereo
  closest format is not handled (inferred).

Stream flags: only RATEADJUST. There is no EVENTCALLBACK and no
AUTOCONVERTPCM. Nothing waits on the device. The THX endpoint's APOProcess
pushes data (the audio engine pump), so the writes are clocked by the THX
virtual endpoint, not by the headphones.

The thread waits on (stop, reinit, `Global\RazerTHXHPModeAPOEvent`). On the
mode event it re-reads the device ID and calls `StopVirtAudClient`
(`FUN_1803b67b0`). It reconnects on the next loop. When there is no mode
event, it retries every 1000 ms while the client is inactive. On exit it
plays out the device buffer: it polls `GetCurrentPadding` every 10 ms until
the padding is 0.

## 2. The resampler

Object layout (`FUN_180187fa0` init, called with rate = 48000):

| Offset | Value | Meaning |
|---|---|---|
| +0x00 | float[4096] | history ring (zeroed) |
| +0x0c | 1024 | phases |
| +0x10 | 8 | taps |
| +0x14 | 8192 | table length (phases x taps) |
| +0x18 | float[8192] | coefficient table |
| +0x20 | float 4091.0 | read position in samples (`4096 - 8/2 - 1`) |
| +0x28 | 0 | write index |
| +0x2c | 4096 | ring size (`powf(2, 12)`) |
| +0x30 | - | samples available, set by push |
| +0x34 | 0x0FFFFFFF | 16.16 position mask (`(int)(4095 * 65536.0f) + 0xFFFF`) |
| +0x38 | 4095 | ring mask |
| +0x3c | 6 | `(int)(16.0 - log2(1024.0))`, fraction to phase shift |
| +0x40 | 32 | `(int)powf(2, (int)(16 - log2f(1024) - 1))`, half a phase step (rounding) |
| +0x44 | float | accumulator scratch |

### Coefficients (`FUN_180187b20`, `FUN_1801879a0`)

For `j = 0..8191`, `i = j - 4096`, all in float32 and in this operation order:

```
inv = 1/rate                          // 1/48000
x   = ((float)i * ((inv / 1024) * pi)) * rate * (inv * 40000)
h[j] = (x == 0) ? 1 : sinf(x) / x     // sinc, zeros every 1.2 input samples
w[j] = (1 - cos((j * 2pi) / 8191)) * 0.5     // Hann over 8192 points
w[8191] = 0
table[j] = h[j] * w[j]                // ippsMul_32f (FUN_1801ac9f0 -> IPP)
```

- `pi = 3.14159274f` (0x1804c5908), `2pi = 6.28318548f` (0x1804c590c), and
  40000.0 (0x1804c5918). The cutoff is `40000/2 = 20 kHz` absolute, which is
  0.833 of 24 kHz Nyquist. It does not depend on the output rate.
- `sinf` (0x1803595d0) matches the MSVC CRT `sinf` bit for bit (tested on all
  8192 arguments). The window uses a 4-wide vector cos (0x18032f1c0). It
  differs from CRT `cosf` and from current `_mm_cos_ps` in about 1,300 of 8192
  values (1 ulp). To get a bit-exact table, take it from the DLL (snippet
  below).
- There is no normalisation. The per-phase DC gain is 1.19725 to 1.19792
  (+1.564 to +1.569 dB).
- Frequency response of the kernel at 48 kHz input (dB, absolute): 0 Hz
  +1.57; 10 kHz +1.58; 12 kHz +1.32; 14 kHz +0.74; 16 kHz -0.31; 18 kHz
  -1.99; 19 kHz -3.11; 20 kHz -4.44; 22.05 kHz -7.96; 24 kHz -12.55. Relative
  to DC, the response is -1.9 dB at 16 kHz and -6.0 dB at 20 kHz. Input from
  22.05 to 24 kHz folds to 20.1 to 22.05 kHz with only 8 to 12.5 dB of
  rejection.

### Push (`FUN_180187e80`)

```
for each sample: ring[write] = x; write = (write + 1) & 4095
w = (float)write
if (w <= readPos) w = (float)(4095 + write)     // sic: 4095, not 4096
avail = (int)(w - readPos)
```

### Pull (`FUN_1801880b0(obj, out, n, inRate, outRate)`)

```
pos  = (uint32)(readPos * 65536.0f)                     // cvttss2si
need = ((float)inRate / (float)outRate) * (float)n
step = (int)((need / (float)n) * 65536.0f)              // 48000->44100: 71331
if (avail < (int)need) { out[0..n) = 0; return; }       // state unchanged
for k in 0..n-1:
    p     = pos + 32
    idx   = p >> 16
    phase = 1024 - ((p & 0xFFFF) >> 6) - 1
    acc = 0
    for t in 0..7: acc = ring[(idx + t) & 4095] * table[phase + 1024 t] + acc   // FUN_180187d00, mulss/addss in order
    out[k] = acc
    pos = (pos + step) & 0x0FFFFFFF
readPos = (float)pos * (1.0f / 65536)                   // rounds pos to float: 16 units above 2^27
```

Notes:

- The phase is the nearest of 1024 (round via +32, then `>> 6`). There is no
  linear interpolation between phases.
- Precision is float32 throughout. The read position is stored as a float
  between blocks, so its fractional part is quantised (up to 2^-12 sample
  near the top of the ring).
- The table phase is `1023 - fp`, so the kernel centre falls 1/1024 sample
  away from the fractional position. The group delay is about 2 input
  samples (inferred from the table alignment; the bit-exact check covers it).
- `step` is truncated: 71331 / 65536 = 1.0884399 against
  48000/44100 = 1.0884354. Each 441-sample block consumes 479.99528 input
  samples, so the output plays 9.82 ppm slow and the backlog grows by 0.0047
  samples per block. After about 768,970 blocks (2.14 h) the ring wraps. The
  `avail` check then fails for 2 blocks (20 ms of silence), and the ring
  re-locks. This was observed in the runtime check.

### How the MFX drives it (`FUN_1803b5000`, MFX APOProcess in RT_CODE)

Per APO call (`p = this + 8`):

1. Silent input buffer (flag 2): zero the MFX output. Nothing goes to the
   headphones.
2. Valid buffer: zero the MFX output. `TryEnterCriticalSection`; if it is
   busy, the block is dropped.
3. `free = GetBufferSize() - GetCurrentPadding()`.
4. Resampling active: de-interleave channels 0 and 1 (stride = input channel
   count) into the 480-float vectors. Then
   `nOut = (uint)((float)outRate / 100.0 + 0.5)` (441 at 44.1 kHz). This is a
   fixed 10 ms block, independent of the input frame count. Then
   `push(L, frames)`, `pull(L, nOut, 48000, outRate)`, and the same for R.
   The result is interleaved back into the APO input buffer, and
   `frames = nOut`.
5. First block after (re)connect: if `free > frames`, write `frames` frames
   of zeros (`GetBuffer` / `memset` / `ReleaseBuffer`) and reduce `free`.
6. If `free <= frames`, the block is dropped. Otherwise `GetBuffer(frames)`
   is called, channels 0 and 1 of each frame are copied as float, and
   `ReleaseBuffer(frames, 0)` follows.
7. `FUN_1803b56d0` copies the (resampled) input to the MFX output for the
   THX endpoint itself. It is a straight copy for equal channel counts and a
   mono duplicate for 1 channel. For 6 or 8 to 2 channels it downmixes
   `L + 0.7071 C + 0.7071 LFE + 0.5 Ls (+ 0.5 Rs)`. That output goes to the
   virtual driver, not to the headphones (inferred).

The 480-float vectors are sized once. The code assumes 480-frame (10 ms)
APO buffers (inferred: a larger buffer would overflow them).

## 3. Rate adjustment

There is none:

- The IID of `IAudioClockAdjustment` {F6E4C0A0-46D9-4FB8-BE21-57A3EF2B626C}
  does not appear anywhere in the DLL. The IIDs of `IAudioClock`,
  `IAudioClient2/3`, `ISimpleAudioVolume` and `IAudioStreamVolume` are also
  absent. The only `GetService` calls are for IAudioSessionControl and
  IAudioRenderClient. `SetSampleRate` is therefore never called, and
  `AUDCLNT_STREAMFLAGS_RATEADJUST` has no effect.
- The resampler ratio is fixed: 480 input frames give 441 output frames per
  block, with the truncated 16.16 step above.
- Clock mismatch between the THX endpoint and the headphones is handled only
  by whole-block drops (device buffer full) or device underruns (buffer
  empty). The device buffer is 2 x the default period.

## 4. Other processing on the output path

- Only channels 0 and 1 of the APO input are sent. There is no gain, volume,
  dither, clipping or limiting. Samples are written as float32. Values above
  1.0 pass through to the shared-mode engine.
- There is one block of pre-roll silence after each (re)connect.
- Blocks are dropped when the critical section is busy, when the device
  buffer has no room for a whole block, and when the input buffer is flagged
  silent (no write happens).
- The MFX's own endpoint output is a copy or downmix (step 7). It does not
  reach the headphones.

## Reference implementation

Drop-in, float32, no dependencies. Push 480-frame blocks at 48 kHz and pull
`(int)((float)outRate / 100.0 + 0.5)` frames per block.

```cpp
// Reimplementation of the THX Spatial MFX resampler (RZTHXHPAPO.dll 21.13.12.850:
// init 0x180187fa0, push 0x180187e80, pull 0x1801880b0). One instance per channel.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

class ThxMfxResampler {
public:
    static constexpr int kPhases = 1024;
    static constexpr int kTaps = 8;
    static constexpr int kTable = kPhases * kTaps;  // 8192
    static constexpr int kRing = 4096;
    static constexpr uint32_t kRingMask = kRing - 1;
    static constexpr uint32_t kPosMask = 0x0FFFFFFF;  // 16.16 position wraps at 4096 samples

    // rate: THX endpoint rate (48000). table: optional 8192 coefficients taken from
    // the DLL (bit-exact); without it the formula is used (window differs by 1 ulp).
    void init(int rate, const float *table = nullptr) {
        table_.assign(kTable, 0.0f);
        if (table) {
            memcpy(table_.data(), table, sizeof(float) * kTable);
        } else {
            const float inv = 1.0f / (float)rate;
            const float phase_scale = (inv / (float)kPhases) * 3.14159274f;
            const float cut_scale = inv * 40000.0f;  // 20 kHz cutoff
            const float fr = (float)rate;
            for (int j = 0, i = -kTable / 2; j < kTable; ++j, ++i) {
                float x = (float)i * phase_scale;
                x = x * fr;
                x = x * cut_scale;
                table_[j] = (x == 0.0f) ? 1.0f : sinf(x) / x;
            }
            for (int n = 0; n < kTable; ++n) {
                float w = (n == kTable - 1) ? 0.0f
                        : (1.0f - cosf(((float)n * 6.28318548f) / (float)(kTable - 1))) * 0.5f;
                table_[n] *= w;
            }
        }
        ring_.assign(kRing, 0.0f);
        read_pos_ = (float)(kRing - kTaps / 2 - 1);  // 4091
        write_ = 0;
        avail_ = 0;
    }

    void push(const float *in, int n) {
        for (int k = 0; k < n; ++k) {
            ring_[write_] = in[k];
            write_ = (write_ + 1) & kRingMask;
        }
        float w = (float)write_;
        if (w <= read_pos_) w = (float)(uint32_t)(kRingMask + write_);  // sic: 4095
        avail_ = (uint32_t)(int64_t)(w - read_pos_);
    }

    void pull(float *out, int n, int in_rate, int out_rate) {
        uint32_t pos = (uint32_t)(int64_t)(read_pos_ * 65536.0f);
        const float need = ((float)in_rate / (float)out_rate) * (float)n;
        const uint32_t step = (uint32_t)(int64_t)((need / (float)n) * 65536.0f);
        if (avail_ < (uint32_t)(int32_t)need) {  // underflow: silence, state unchanged
            for (int k = 0; k < n; ++k) out[k] = 0.0f;
            return;
        }
        for (int k = 0; k < n; ++k) {
            const uint32_t p = pos + 32;  // half a phase step: nearest phase
            const uint32_t idx = p >> 16;
            const int phase = kPhases - (int)((p & 0xFFFF) >> 6) - 1;
            float acc = 0.0f;
            for (int t = 0; t < kTaps; ++t)
                acc = ring_[(idx + t) & kRingMask] * table_[phase + t * kPhases] + acc;
            out[k] = acc;
            pos = (pos + step) & kPosMask;
        }
        read_pos_ = (float)(int64_t)pos * (1.0f / 65536.0f);
    }

private:
    std::vector<float> table_, ring_;
    float read_pos_ = 0.0f;
    uint32_t write_ = 0, avail_ = 0;
};
```

Compile without FMA contraction (MSVC default `/fp:precise` is fine). An FMA
would change the rounding of the accumulation.

### Bit-exact table from the DLL

`engine/thx_apo.cpp` already loads `RZTHXHPAPO.dll`. This helper lets the
DLL build the table. It is tied to this build, so it checks the function's
first bytes:

```cpp
// Returns false if the DLL build differs; then fall back to init(rate) without a table.
static bool thx_mfx_table_from_dll(HMODULE mod, int rate, float *out /*8192*/) {
    static const BYTE sig[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20,
                               0x8b, 0xda, 0xc7, 0x41, 0x0c, 0x00, 0x04, 0x00, 0x00};
    BYTE *init = (BYTE *)mod + 0x187fa0;    // FUN_180187fa0(obj, rate)
    BYTE *destroy = (BYTE *)mod + 0x187920; // FUN_180187920(obj): frees ring and table
    if (memcmp(init, sig, sizeof(sig)) != 0) return false;
    alignas(16) BYTE obj[0x48] = {};
    ((void (*)(void *, int))init)(obj, rate);
    memcpy(out, *(float **)(obj + 0x18), sizeof(float) * 8192);
    ((void (*)(void *))destroy)(obj);
    return true;
}
```

The THX license terms that apply to the HRTF tables (FINDINGS.md) apply to
this table too: do not redistribute it. Generate it at run time from the
installed DLL.

### Engine integration (to replace Windows' resampler)

1. Open the headphones in shared mode with their mix format (float stereo at
   44.1 kHz). Do not use `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM` or
   `SRC_DEFAULT_QUALITY`. THX uses `RATEADJUST` with a buffer of 2 x the
   default period; the flag is harmless but unused.
2. If the mix rate is 48000, copy channels 0 and 1 straight through (THX does
   not resample).
3. Otherwise keep one `ThxMfxResampler` per ear, initialised with 48000. For
   every 480-frame THX block, `push(480)` and then
   `pull(441, 48000, 44100)`, and write 441 frames.
4. To match THX sample for sample, keep exactly 480-frame blocks and start
   from a fresh resampler at stream start. The block grid and the
   float-rounded read position make the output depend on block boundaries.
   Device timing (pre-roll block, dropped blocks) is not content and only
   matters for a timing-exact capture.

## Verification

A test harness (`check.cpp`, kept outside the repo) loads the installed DLL.
It calls `FUN_180187fa0`, `FUN_180187e80` and `FUN_1801880b0` directly at
their RVAs and runs the class above side by side on a 997 Hz sine plus noise,
in 480 to 441 blocks at 44.1 kHz:

- Every field the DLL sets matches the layout table.
- Formula table against the DLL table: 1324 of 8192 entries differ, by at
  most 5.96e-8.
- With the DLL table: 0 of 900,000 output blocks differ (bit-exact). Both
  sides show 2 silent blocks at block 768,971.
- With the formula table: maximum output error 2.38e-7 (-132.5 dBFS).
- The DLL's `sinf` and scalar `cosf` match the CRT. Its 4-wide cos
  (0x18032f1c0) explains every table difference.

## Open questions

- FINDINGS.md reports a +0.5 dB level offset on the Bluetooth path. The
  resampler alone adds +1.57 dB. The remaining difference is not explained
  here (capture gain or device volume is possible).
- Behaviour with a non-float or non-stereo device mix format is untested.
