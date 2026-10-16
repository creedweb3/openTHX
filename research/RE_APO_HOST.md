# How audiodg hosts RZTHXHPAPO.dll, and where openTHX differs

Analysed 2026-10-16 with REA + Ghidra 12.1.4 (static only) and the real-THX
trace `research/traces/thx_real.xml` (captured 2026-10-15 from audiodg).
Target: `C:\Windows\System32\RZTHXHPAPO.dll`, SHA-256 `64eebc3c...0ea86c`.
Addresses are Ghidra VAs at image base `0x180000000`.

"Observed" means read from code or from the trace. "Inferred" is marked.
Earlier notes are not repeated: `FINDINGS.md`, `THX_GLOBAL_STATE.md` (rand),
`MFX_RESAMPLER.md`, `COMM_AND_MIC.md`, `FEATURES.md`.

## Summary

The biggest hosting difference is the **input format**. Real THX's SFX gets
the app's own stream format. For a stereo app that is 2 channels, mask 3
(trace). openTHX always gives THX the cable's 8 channels, mask `0x63F`. THX
builds one virtual source per input channel from the channel mask
(`0x180191aa0`). So openTHX runs 8 sources where real THX runs 2. This
changes three things:

1. **rand() draws.** Each source draws its own reverb permutation. So the
   permutations after the app-blob update differ from real THX's. The
   difference is about -37 dB in spatial mode, even with the per-instance
   rand fix.
2. **The upmix setting.** `pre_processor.upmix` (stereo to 5.1/7.1) only
   builds an upmixer when the target count is greater than the source count
   (`0x180193990`). With 8 sources it never runs in openTHX.
3. **Mono and 5.1 apps.** These get a different source count and different
   positions.

The second difference is **threads and timing of the settings rounds**:

- Real THX runs LockForProcess on an audiodg control thread.
- It applies the app blob on the audio processing thread, about 100 ms after
  the stream started. By then real audio has already gone through THX with
  the device settings.
- openTHX runs both on one thread and carries one rand state between them.
- openTHX applies the app blob before any audio, after 40 silent warm-up
  buffers. It also does one forced re-apply of the device blob that real THX
  does not do.

The rest of the host interface matches or has no effect on audio:

- Initialize v1 and v2 store the same state.
- The only property THX reads is PKEY_DYS_APO_ID.
- Reset is a no-op and GetLatency returns 0.
- The block size is fixed at rate/100.
- The output format is 2 channels in both hosts.

## 1. The APO lifecycle as audiodg drives it

### Objects and interfaces

`CDysHPAPOSFX` (CLSID {9F114604-...}) is an ATL object built on
`CBaseAudioProcessingObject`. Its vtables are at `0x1804c0098` and the
following addresses. Sub-objects:

| Offset in object | Interface | Methods (address) |
|---|---|---|
| +0x00 | IAudioProcessingObject | Reset `0x1801854d0`, GetLatency `0x18017fed0`, GetRegistrationProperties `0x180184db4` (base), Initialize `0x180180570`, IsInputFormatSupported `0x1801809b0`, IsOutputFormatSupported `0x180180b30`, GetInputChannelCount `0x180184d7c` (base) |
| +0x08 | IAudioProcessingObjectRT | APOProcess `0x1803b6b80` (RT_CODE), CalcInputFrames `0x180184d68`, CalcOutputFrames `0x180184d6c` |
| +0x10 | IAudioProcessingObjectConfiguration | LockForProcess `0x18017fef0`, UnlockForProcess `0x1801804a0` |
| +0x60 | IAudioSystemEffects2 | GetEffectsList `0x180180c00` |
| +0x68 | IAudioSystemEffects | marker, no methods |

- The registered interface list at `0x180734188` is {23CC1F1A...} (THX
  marker), IAudioSystemEffects and IAudioSystemEffects2.
- These IIDs do not occur in the binary (byte search):
  - IAudioSystemEffects3
  - IAudioSystemEffectsCustomFormats
  - IAudioProcessingObjectNotifications
  - IAudioProcessingObjectConfiguration2
  - IAudioClockAdjustment
- So THX has no per-effect control, no custom formats and no endpoint or
  volume notifications.
- The MFX `CDysHPAPOMFX` shares Initialize, Reset, GetLatency and the
  format methods (vtable `0x1804c0200`).

Registration properties are built at static-init time:

- SFX: `FUN_18015bf90` calls `FUN_18017e6d0(&DAT_180735450, CLSID, "THX SFX APO", ..., flags 0xc, 1, 1, 1, 1, maxInstances 0xffffffff)`.
- MFX: `FUN_18015bdb0` makes the same call with flags `0xe`.

Inferred from the arguments and from how the base LockForProcess
(`0x180185060`) uses them:

- SFX flags `0xc` = FRAMESPERSECOND_MUST_MATCH | BITSPERSAMPLE_MUST_MATCH. The
  SFX may change the channel count.
- MFX flags `0xe` also has SAMPLESPERFRAME_MUST_MATCH.

### Call order seen in audiodg (trace, thread IDs)

| Time (ms) | Thread | Call |
|---|---|---|
| 0.0 | 21472 | SFX Initialize ("Audio processing mode = DEFAULT", "discovery only = FALSE") |
| 0.0 | 21472 | IsInputFormatSupported (2 ch, mask 3, 48000) |
| 6.2 | 21472 | **MFX** LockForProcess; MFX parameter thread starts |
| 6.7 | 21472 | SFX LockForProcess: IsOutputFormatSupported (2 ch, mask 3), IsInputFormatSupported (2 ch) |
| 6.8 | 21472 | parameter thread (26300) created; LockForProcess blocks until it signals |
| 10.1 | 21472 | "got APO ID, " (empty); then renderer created: blocksize 480, 48000 Hz, **in 2, out 2** |
| 10.1 | 21472 | first settings apply (device blob as stream blob): PRE-PROC ("disabling channel upmixing"), ENV, POST, DEVICE, COMM |
| 111 | 26300 | "found stream process, sending stream information, ch=2" |
| 113.8 | **18528** | second apply (app blob, forced), on the audio processing thread |
| 5313 | 26252 | UnlockForProcess (another thread again) |

So three threads touch one stream:

- 21472, a control thread: Initialize, LockForProcess, renderer build and
  the first settings.
- 26300, THX's own parameter thread.
- 18528, the audio processing thread that calls APOProcess: the app-blob
  apply and all audio.

The MFX is locked before the SFX.

### Initialize (`0x180180570`)

- Size `0x38` (APOInitSystemEffects):
  - It stores pAPOEndpointProperties at `this+0xd0` and
    pAPOSystemEffectsProperties at `this+0xd8`.
  - It sets the mode GUID at `this+0xbc` to DEFAULT {C18E2F7E-...}.
  - Discovery-only is false.
- Size `0x58` (APOInitSystemEffects2):
  - It stores the same two property stores.
  - It calls `pDeviceCollection->Item(nSoftwareIoDeviceInCollection)`, then
    `Activate(IDeviceTopology)` and
    `GetConnector(nSoftwareIoConnectorIndex)`. These are used only as a
    check and are released.
  - It accepts only COMMUNICATIONS, RAW or DEFAULT as the mode at `+0x40`.
    With any other mode it returns without creating anything.
  - It reads InitializeForDiscoveryOnly at `+0x50`.
- Both sizes then run the same code (when not discovery-only):
  - CoCreate MMDeviceEnumerator into `this+0xe0`.
  - Create three unnamed events at `+0x160`, `+0x170` and `+0x178`.
  - Set `this+0x19 = 1`.
- **Result: v1 with DEFAULT gives exactly the state that v2 with DEFAULT
  gives.** The mode matters for two things:
  - COMMUNICATIONS selects the COMM renderer. The endpoint never offers it
    (COMM_AND_MIC.md).
  - RAW: Initialize accepts and stores it, and the renderer choice in
    `0x180182760` treats it like DEFAULT. Inferred: no other check for the
    RAW GUID was seen, so a RAW stream would get the normal renderer.

### Format negotiation

- IsInputFormatSupported (`0x1801809b0`) calls the base class first. It then
  only logs. The checks it makes are that the subtype matches the opposite
  format and that dwSamplesPerFrame is below 9.
- IsOutputFormatSupported (`0x180180b30`) is the base class plus logging.
- The base class enforces the registration flags (rate and bit depth must
  match). Any channel count from 1 to 8 is accepted at 48 kHz float.
- Real negotiated formats on this endpoint (trace):

| Stage | Input | Output |
|---|---|---|
| SFX (stereo app, e.g. Spotify) | 2 ch, mask 3, 48000, float32 | 2 ch, mask 3, 48000 |
| MFX | 2 ch | 2 ch (MFX_RESAMPLER.md) |
| EFX | none registered on the endpoint (COMM_AND_MIC.md lists only `,5` and `,6`) | - |

- The SFX input rate is 48000 even for a 44.1 kHz app. The engine converts
  the rate before the SFX.

### LockForProcess (`0x18017fef0`; `this` = object+0x10)

1. Base validation (`0x180185060`): connection signatures `'ACDS'`, counts
   1..1, the registration flags, then `ValidateAndCacheConnectionInfo`
   (`0x18018551c`, returns 0).
2. Input `GetUncompressedAudioFormat`:
   - in-ch goes to object `+0xa8`.
   - The mask goes to `+0xb0`. **If in-ch is 2, the mask is forced to 3.**
   - fFramesPerSecond goes to `+0xb8`.
   - **The block goes to `+0xb4` as `(int)(rate / 100.0)` = 480.** It does
     not depend on `u32MaxFrameCount`.
3. Output format: out-ch goes to `+0xac`.
4. Endpoint store `GetValue(PKEY_DYS_APO_ID {DA29E02B-...},0)`. If the
   string contains "COM", `+0x189 = 1` and the COMM renderer is forced. The
   THX endpoint's value is "VAD", so this stays 0. **This is the only
   endpoint property THX reads.**
   - PKEY_AudioEndpoint_Disable_SysFx (`0x1804c07a8`) and
     PKEY_AudioEngine_DeviceFormat (`0x1804c0820`) are in `.rdata` but have
     no references.
   - THX never reads `pAPOSystemEffectsProperties`.
5. Channel-layout code at `+0x274`: 1 gives 1, 2 gives 2, 6 gives 3, 8 gives
   4. It is only sent to the service as stream info.
6. `CreateThread(FUN_180182280 -> FUN_1803b7d50)`, then
   `WaitForSingleObject(+0x178, INFINITE)`. The parameter thread has fetched
   all three blobs before LockForProcess continues.
7. The flag at object `+0x13f8` is set by the parameter thread. It means
   "the default render endpoint's PKEY_DYS_APO_ID == VAD". If it is set,
   THX also searches the empty string at `+0x13d8` for "COM". If out-ch is
   above 7, it also enables live channel-count detection (`+0x13b1`). With
   2 output channels nothing changes.
8. `FUN_180182760`: create the renderer.
   - COMM renderer, or nothing for mono ("input is mono ..., not creating
     headphone renderer"), or `DysonicsHeadphoneRenderer(block, rate)`.
   - Then `FUN_180191a80(mask)` and `FUN_180193310(out-ch)`.
   - Renderer constructor `0x180189320`: the first renderer builds the
     engine singleton. Every renderer sets an engine parameter
     (`DAT_180701cc0`) if it differs.
9. `FUN_1801833e0(this, 1)`: forced apply of the first settings.

**Mask to source count (`0x180191aa0`, observed):**

| Mask | Sources |
|---|---|
| `0x4` | 1 |
| `0x3` | 2 |
| `0x33`, `0x107` | 4 |
| `0x3F`, `0x60F` | 6 |
| `0xFF`, `0x63F` | 8 |
| anything else | 2 |

The function then calls vtable slot 0 at `0x1804c7130`, which is
`0x180193990(n, rate)`. That function builds one source object per channel.
The return address `0x180193e68` that THX_GLOBAL_STATE.md attributed to the
"initial settings" DSPinhead group lies in this per-source loop. Inferred: one
DSPinhead per source, which explains the "8 nodes" seen with 8-channel input.

**Upmix (`0x180193990`):** an upmixer is created only when
`upmix_enabled (+0x74) && target (+0x78) > n`. When it is created, the
source count becomes the target.

### Parameter thread (`0x1803b7d50`, COINIT_MULTITHREADED)

Before the loop:

1. `OpenEventW("Global\RazerTHXHPStreamAPOEvent")`. If it is missing, THX
   polls with `GetLastParamUpdate`.
2. CoCreate the service (CLSCTX_LOCAL_SERVER).
3. Default-endpoint check, as in step 7 of LockForProcess.
4. `SetAPOId(the endpoint's APO ID)`.
5. GetDSPEnabled, then GetDeviceSettings (+0x50), GetStreamSettings (+0x48)
   and GetCommSettings (+0x58). This sets dirty `+0x184`.
6. Signal LockForProcess.
7. ShouldProcessStream.

The loop waits on (stop, reinit, global event) with a timeout. The timeout
is 100 ms while WaitForAppMixer still says "wait", and infinite after.

- When WaitForAppMixer returns 0 it logs "found stream process", then calls
  SetStreamInfo (+0x68) and SignalStreamInfoEvent (+0x78).
- It then fetches with `bVar17 = true`. That re-reads all three blobs and
  sets **force** `+0x186`.
- On later wake-ups it fetches only when `NeedsUpdate == 1` (event mode).
- `+0x186` is also set when GetDSPEnabled changes. It is also set when
  Settings field `+0x3c` of the new stream blob differs from the current one
  (inferred: the preset).

### APOProcess (`0x1803b6b80`; `this` = object+8)

Input flags `BUFFER_VALID` (1):

1. `MXCSR |= 0x8040` (FTZ|DAZ). It is never restored.
2. **-60 dB gate.**
   - Renderer vtable +0x30 is `0x18018e9b0`. Through `0x1801e3360` it gives
     the RMS in dB of **channel 0 only**: the stride-`nch` loop starts at
     `buf[0]`.
   - Above -60 dB, the counter at object `+0x13ac` is set to 0.
   - At or below -60 dB, the counter goes up by 1. Above 500, the flag
     `+0x13b0` is set.
   - While the flag is set, THX calls renderer vtable +0x08 (`0x180191170`,
     graph reset) and **returns without writing the output buffer, its
     frame count or its flags.**
3. Passthrough or downmix (`0x1803b7230`) runs when any of these holds:
   - there is no renderer;
   - ShouldProcessStream is 0 (`+0x188`);
   - DSPEnabled is 0 (`+0x180`);
   - the gate is closed.
4. Otherwise:
   - If dirty or force, apply settings (`0x1801833e0`). This runs on this
     thread.
   - Renderer vtable +0x18 (`0x180192440`) sets `eq_enable` from settings.
   - THX calls the service's `GetListenerOrientation` (+0x60) **every
     buffer**, from the processing thread. If the orientation changed, it
     updates it (`0x1801932b0` / `0x180196050`).
   - Renderer vtable +0x28 (`0x1801908e0`):
     - It pushes the input and runs the graph in 480-frame blocks.
     - It writes the output as stereo, or into channels 0 and 1 with
       stride = out-ch.
     - If too little is buffered it logs "!! Buffer not ready" and writes
       zeros.
   - It sets output frames = input frames and flags = 1.

Input flags `BUFFER_SILENT` (2):

- THX zeroes the input buffer (in place) and the output buffer.
- It copies the frame count and flags = 2.
- It calls renderer vtable +0x08 (graph reset) **on every silent buffer**.
- The gate counter is left as it is.

### Other entry points

| Method | Behaviour |
|---|---|
| Reset (`0x1801854d0`) | Returns S_OK and does nothing |
| GetLatency (`0x18017fed0`) | Returns 0. The real latency is 79 samples |
| UnlockForProcess (`0x1801804a0`) | Signals the thread to stop, destroys the renderers, decrements `DAT_1807011e0` |
| GetEffectsList (`0x180180c00`) | Returns {6F64ADC7-...} VIRTUAL_HEADPHONES and {6F64ADC6-...} VIRTUAL_SURROUND; duplicates the event handle (not used for audio) |
| CalcInputFrames / CalcOutputFrames | Base class; frames in = frames out |

## 2. openTHX against audiodg

| Item | Real (audiodg) | openTHX | Same? |
|---|---|---|---|
| Init struct | v2 (0x58), DEFAULT, discovery false | v1 (0x38), so DEFAULT and false | yes (same stored state) |
| PKEY_DYS_APO_ID | "VAD" | "VAD" (`EndpointProperties`) | yes |
| Other property reads | none | none | yes |
| SFX in format | **app format; stereo app: 2 ch, mask 3** | **cable: 8 ch, mask 0x63F** (`main_windows.cpp:1209-1218`, `thx_apo.cpp:477`) | **no** |
| SFX out format | 2 ch, mask 3 | 2 ch, mask 3 | yes |
| Block / frames per call | 480 per call; THX block = rate/100 | `kBlock = 480` | yes |
| Rate | 48000 (engine converts before SFX) | 48000 (process loopback converts) | yes (FINDINGS: 44.1 kHz source bit-identical) |
| LockForProcess thread | audiodg control thread (21472) | thread that calls `start()` (engine main thread) | different thread, matters only for rand and MXCSR |
| App-blob apply thread | audiodg processing thread (18528), a separate CRT rand state | same thread as LockForProcess, one carried `rand_state` (`thx_apo.cpp:512, 557`) | **no** |
| MXCSR at LockForProcess | control thread, presumably default `0x1F80` | main thread after other pipes' APOProcess: FTZ/DAZ on | differs; earlier test showed no audio effect |
| Settings rounds | LockForProcess: device (forced). About 100 ms later on the processing thread: app (forced, `bVar17`) | LockForProcess: device. 1st APOProcess: **device again, forced** (WaitForAppMixer returns 0 at once). Block 21: app via NeedsUpdate (forced only if field `+0x3c` differs) | **no** |
| Audio before the app blob | about 10 buffers (about 100 ms) of real audio with **device** settings | none; 40 silent VALID buffers before audio (`thx_apo.cpp:528, 537`) | **no** |
| BUFFER_SILENT input | sent by the engine for silent buffers (inferred: client buffers released with AUDCLNT_BUFFERFLAGS_SILENT, starvation). Causes a graph reset per buffer | never; silent capture packets become zeros with BUFFER_VALID (`app_pipes.h:297`, `thx_apo.cpp:554`) | **no** (reverb tail rings out instead of being cut) |
| Gate closed (>500 quiet buffers) | output buffer untouched (inferred: audiodg keeps the last contents and flags) | `out_buf` keeps the last block and is copied out | probably the same; unverified |
| -60 dB counter at stream start | 0, then real audio | 40 by the first real block (warm-up zeros) | differs only for streams that start with >460 quiet buffers |
| GetListenerOrientation | service globals, 0/0/0 unless an app set them | 0/0/0 | yes by default |
| GetDSPEnabled / ShouldProcessStream | service | 1 / 1, or Stereo-mode blobs | yes |
| Stream lifetime | the app's IAudioClient; pause and resume keep the same instance | pipe ends after 10 s without packets, then a new instance | low impact (both deterministic) |
| Upmix setting | works (2 -> N sources) | **never builds an upmixer** (8 >= target) | **no** |
| Mono app | no renderer; L = R = mono | Windows maps mono into 8 ch, then a full spatial render | **no** (inferred) |
| 5.1 app with mask 0x60F | 6 sources; side pair = sources 4/5 = settings[4/5] (+-90 deg) | side pair lands on cable channels 6/7, so settings[6/7] (+-120 deg) | **no** (inferred) |
| MFX on the Px7 | 2 ch in, THX resampler 48 -> 44.1 (BT) | `ThxMfxResampler` | yes (MFX_RESAMPLER.md) |
| EFX | none | none | yes |

Channel order note:

- The real trace prints positions in THX's settings order: FL -30, FR +30,
  C 0, LFE, then index 4/5 at +-90 and index 6/7 at +-120.
- For an 8-channel stream, input index *i* goes to settings[*i*]. So
  WAVEFORMAT BL/BR (index 4/5) are drawn at +-90 and SL/SR (index 6/7) at
  +-120. That is the same in both hosts.

## 3. Nondeterminism and process-wide state

| Source | Where | Effect | Can openTHX reproduce it? |
|---|---|---|---|
| CRT `rand()` per thread | `0x18036848c`; shuffle `0x180224390`; one DSPinhead per source, plus one per renderer and one per singleton | reverb permutation, about -37 dB | Partly. In real THX each stream's state depends on the draw history of the audiodg control thread and processing thread. Best match is "fresh audiodg, first stream": LockForProcess state from seed 1 (+48 for the singleton when first) and processing-thread state from seed 1. This needs the right **source count** and **two** states (Fixes 1 and 2) |
| Engine singleton `DAT_180701bc0` | `0x1801bc910`, first renderer | 48 extra draws; engine parameter `DAT_180701cc0` set by every renderer (`0x180189320`) | yes (handled in `thx_apo.cpp:503`) |
| Time of the app-blob apply | thread polls WaitForAppMixer every 100 ms; applied at the next APOProcess | which buffer first gets app settings (real: about 10, with jitter) | only as a fixed choice (Fix 3) |
| Unchecked `TryEnterCriticalSection` | `0x1801833e0` ignores the result | settings apply can race the parameter thread's blob parse (inferred: rare torn read) | both hosts share it; avoid by not updating during playback |
| BUFFER_SILENT resets | `0x1803b6b80` silent branch | graph reset per silent buffer | needs per-block silent flags (Fix 4) |
| -60 dB gate counter | object `+0x13ac/+0x13b0` | reset and no output after 5 s quiet on **FL** | yes, if no warm-up buffers (Fix 3) |
| MXCSR | APOProcess sets FTZ/DAZ and never restores | LockForProcess math runs with the caller's MXCSR | yes: set `0x1F80` around LockForProcess (Fix 5) |
| QueryPerformanceCounter | `0x1801ceab0` <- `0x1801d23a0` (graph node) | per-node timing average at node `+0x2b8`, refreshed every 100 calls. Readers were not checked; inferred to be profiling only | n/a |
| Renderer counters | `DAT_1807011e0` (log), `DAT_1807011e4` (>6 sets `+0x18a`, read only in Unlock `0x180180547`) | none on audio | n/a |
| GetTickCount / GetSystemTimeAsFileTime | CRT only (`0x18030a940`, `0x18032eb3c`) | none | n/a |
| MFX clock | MFX_RESAMPLER.md | drops and underruns | timing only |

## 4. Prioritised differences and fixes

Impact estimates are inferred unless a measurement is cited.

| # | Difference | Evidence | Audible impact | Fix in openTHX |
|---|---|---|---|---|
| 1 | THX gets 8 ch / `0x63F` instead of the app's format. So 8 sources instead of 2, the upmix setting never works, and mono and 5.1-side apps are rendered differently | trace "num input channels = 2"; `0x18017fef0` (mask, block); `0x180191aa0` (mask to count); `0x180193990` (per-source loop, upmix condition); `main_windows.cpp:1209`, `1325`; `thx_apo.cpp:477` | Spatial mode: different reverb permutations, about -37 dB null. With upmix on: **large** (no upmix at all). Mono: spatialised instead of a plain L=R copy. 5.1 side: +-120 deg instead of +-90 deg | Keep capturing 8 ch (bit-exact). Add `DWORD mask` to `ThxApo::start(in_ch, frames, mask)` and use it in `MediaType`. In `start_pipe`, delay `thx.start` until the first non-silent block (the capture holds 2 s). Choose from that block: ch 2-7 all bit-zero gives **2 ch, mask 3**, feeding THX `fifo[f*8+0..1]`. Ch 4/5 zero with 6/7 non-zero gives 6 ch, mask `0x60F`, feeding [0,1,2,3,6,7]. Ch 6/7 zero gives 6 ch, mask `0x3F`, feeding [0..5]. Otherwise 8 ch, `0x63F`. If surround content appears later in a 2-ch pipe, restart that pipe at 8 ch. Optional: treat L==R at all times with C non-zero as mono. That needs Windows' mono mapping first (unverified) |
| 2 | One rand state carried from LockForProcess into APOProcess. In real THX these are different audiodg threads, so they have independent CRT states | trace tids 21472 vs 18528; `thx_apo.cpp:395, 512, 557` | about -37 dB in spatial mode (THX_GLOBAL_STATE.md magnitudes) | `Impl`: replace `rand_state` with `lock_rand` and `proc_rand`. Set `lock_rand` as now (1, or LCG^48(1) once the singleton exists). Wrap LockForProcess with `lock_rand`. Start `proc_rand = 1` and wrap every APOProcess with it. This equals `OPENTHX_RAND_DRAWS2=0`, which already exists at `thx_apo.cpp:515`; make it the default. Exact only for the first THX stream since audiodg started |
| 3 | Settings rounds and start-up: an extra forced device round in the 1st APOProcess, 40 silent warm-up buffers, and the app blob applied before audio (real: about 100 ms of audio with the device blob) | `0x1803b7d50` (found path sets force; 100 ms poll); trace +111 / +113.8 ms; `thx_apo.cpp:222-226, 522-538` | Normalisation and compressor state at the first real block differ. The real first ~100 ms has no virtual speakers (audible at every stream start in real THX). Gate counter offset by 40 | `StreamService::WaitForAppMixer`: return `*wait = app_ready ? 0 : 1`. In `start()`: keep `stream = device` through LockForProcess. Then set `stream = m.stream` and `app_ready = 1`, `SetEvent(svc.event)`. Wait until `stream_fetches` rises again and `*(volatile BYTE*)((BYTE*)m.apo + 0x184)` (dirty) is 1. **Remove both 20-buffer silent loops.** The first real block then applies the app blob forced, as real THX's second round does. Optional exact-real mode: hold `app_ready = 0` for the first N = 10 real blocks |
| 4 | BUFFER_SILENT is never sent. Real THX resets the graph on every silent-flagged buffer | `0x1803b6b80` flag==2 branch; `app_pipes.h:297`; `thx_apo.cpp:554` | Reverb and room tail rings out in openTHX but is cut at once in real THX when the app's buffers are flagged silent (pauses, gaps). Inferred moderate | Keep a per-frame silent mask next to `fifo` in `AppPipe::drain` (from `AUDCLNT_BUFFERFLAGS_SILENT`). Add `ThxApo::process(in, out, bool silent)` that sets `ip.u32BufferFlags = BUFFER_SILENT` when the whole 480-frame block came from silent packets. Check first with a loopback capture that audiodg really passes the flag to the SFX (unverified) |
| 5 | MXCSR at LockForProcess: FTZ/DAZ on in openTHX (left by earlier APOProcess calls), presumably off in audiodg's control thread | `0x1803b6b80` sets `0x8040` and does not restore it | none measured (THX_GLOBAL_STATE.md) | Around LockForProcess in `start()`: `unsigned m = _mm_getcsr(); _mm_setcsr(0x1F80); ...; _mm_setcsr(m);` |
| 6 | Output buffer while the gate is closed: THX writes nothing, so openTHX repeats the last block | `0x1803b6b80` early return; `thx_apo.cpp:555-558` | very low (block level below -60 dB on FL) | Keep as is (probably matches audiodg). To test: play -70 dBFS for 6 s through both paths and compare |
| 7 | Instance lifetime: openTHX recreates after 10 s without packets; real THX keeps the instance for the stream | `main_windows.cpp` idle check; `0x1801804a0` | low (both reset by the gate; recipe deterministic) | none needed; optionally keep the pipe while the session exists |

## Notes

- `thx_apo.cpp` `channel_mask(6)` returns `0x3F`, but the loopback is
  opened with `0x60F` (`app_pipes.h`). Both give 6 sources
  (`0x180191aa0`), so this has no audible effect. It matters once Fix 1
  passes real masks.
- The channel-0-only level measure (`0x1801e3360`) means a stream with
  sound only on the right or centre channels is gated after 5 s in both
  hosts.
