# THX Spatial: "communication" settings and the Mic feature

Analysed 2026-10-15 with Ghidra 12.1.4 (REA and a private headless run on a
copy of the service). Targets:

- `C:\Windows\System32\RZTHXHPAPO.dll` (SHA-256 `64eebc3c...0ea86c`)
- `C:\Windows\System32\RZTHXService.exe` (SHA-256 `b4ef4873...4eaa00`)
- `research/sophie_app/main.js` (Razer Synapse THX module)
- Driver INF `rzthxspatial.inf_amd64_e96d1ff6ba7e0505\rzthxspatial.inf`

"Observed" means read from code or registry. "Inferred" is marked as such.

## Summary

1. **Comm settings do not select a separate stream path on this install.** The
   APO has a dedicated `DysonicsCommRenderer`, but it is only built when the
   audio engine initialises the SFX with processing mode
   `AUDIO_SIGNALPROCESSINGMODE_COMMUNICATIONS`. The THX endpoint declares only
   DEFAULT and RAW, so Windows never asks for COMMUNICATIONS mode. Voice-chat
   streams (Discord, Teams, `AudioCategory_Communications`) go through the
   normal headphone renderer with their per-app blob, like any other app.
2. **Comm settings still change the sound of every stream.** After each
   settings update the APO copies `CommSettings.voice_clarity_enabled` and
   `voice_clarity_level` onto the headphone renderer's `rzeq` node. This
   overrides `PostProcessor.vocal_clarity_*` from the stream blob. With
   `COM_22AD = 08 01`, voice clarity is forced off (gain 0 dB) for every
   stream.
3. The Synapse "Voice Clarity" toggle and knob write these comm fields
   (`THX_SETTING_COMM_VOCALCLARITY_*` on stream -1), not the per-app post
   processor.
4. `CommSettings.enabled`, `audio_ducking_percent` and `volume_scalar` are not
   read by the APO. No ducking is implemented in the render APO.
5. **Mic is not processed on this machine.** No Razer/THX APO is installed on
   any capture endpoint. `Settings\Mic\Enabled` is served only through
   `IRzThxSrvMicModeAPO`, an interface for a capture-side Razer APO that this
   driver package does not ship. The APO DLL contains only the mic protobuf
   schema and no mic DSP.
6. `GetRenderMode` returns a global that the UI sets through
   `IRzThxSrvApp::SetRenderMode`. The SFX parameter thread never calls it.

**What openTHX must do:** keep serving the comm blob unchanged, and keep the
settings order. No comm-stream routing is needed, and no mic processing.
Details are in the [Recommendation](#recommendation-for-openthx) section.

---

## 1. APO: processing modes and the COMM renderer

### Initialize picks the mode (FUN_180180570)

`IAudioProcessingObject::Initialize` reads `APOInitSystemEffects2`
(size 0x58). It takes `AudioProcessingMode` at offset +0x40 and stores the
GUID at `this+0xbc`. The GUID constants in the code are:

| GUID | Log name |
|---|---|
| `{98951333-B9CD-48B1-A0A3-FF40682D73F7}` (COMMUNICATIONS) | `COMM` |
| `{9E90EA20-B493-4FD1-A1A8-7E1361A956CF}` (RAW) | `RAW` |
| `{9CF2A70B-F377-403B-...}` NOTIFICATION, `{FC1CFC9B-B9D6-4CFA-...}` SPEECH, `{4780004E-7133-41D8-...}` MEDIA, `{B26FEB0D-EC94-477C-...}` MOVIE | as named |
| anything else | `DEFAULT` |

For a size-0x38 init struct (`APOInitSystemEffects`, no mode) it sets the
DEFAULT GUID and logs `<modes not supported>`. This is what `thx_host` does.
Real THX logs `Audio processing mode = DEFAULT`
(`research/traces/thx_real.xml`).

### Renderer creation (FUN_180182760)

```c
lVar1 = mode.lo - 0x48b1b9cd98951333;            // COMMUNICATIONS GUID?
if (lVar1 == 0) lVar1 = mode.hi + 0x88cd297bf005c60;
if (lVar1 == 0 || this[0x189] == 1) {            // COMM mode
    r = FUN_18019ad80(in_ch, block, rate);        // new DysonicsCommRenderer
    ... "COMM Renderer, create SUCCESS"
} else if (in_ch < 2) {
    "input is mono (1 channel), not creating headphone renderer"
} else {
    r = FUN_18018e4a0(block, rate);                // DysonicsHeadphoneRenderer
    ... "Headphone renderer, create SUCCESS ..."
}
```

`this+0x189` is never written with a byte store in `.text`. A search for
`C6 ?? 89 01 00 00` found nothing. Inferred: this is a debug override that
stays 0.

### The endpoint never offers COMMUNICATIONS mode (observed)

The INF and the live registry for the THX Spatial endpoint
`{ea1861cc-a3c7-46c7-a6bf-10fb574bd6ba}` have these FX properties:

```
PKEY_SFX_ProcessingModes_Supported_For_Streaming = {C18E2F7E-...} DEFAULT, {9E90EA20-...} RAW
PKEY_MFX_ProcessingModes_Supported_For_Streaming = DEFAULT, RAW
PKEY_FX_StreamEffectClsid = {9F114604-...} THX Spatial SFX APO
PKEY_FX_ModeEffectClsid   = {AD965E99-...} THX Spatial MFX APO
```

Windows gives a stream an unsupported mode as DEFAULT. So a communications
stream gets the DEFAULT-mode SFX and the headphone renderer. The
`DysonicsCommRenderer` path is dead code on this driver.

### What the COMM renderer would do (reference only; unreachable here)

`FUN_180199c20` builds a per-channel chain:

- 2-stage biquad. Stage 0 is a low-pass, b = {0.0407, 0.0812, 0.0407},
  a = {-1.4025, 0.6507}. Stage 1 is a high-pass, b = {1, -2, 1},
  a = {-1.8804, 0.8976}. Inferred at 48 kHz, assuming the `1 + a1 z^-1 + a2 z^-2`
  convention: a voice band of about 700 Hz to 5 kHz. It is -14 dB at 500 Hz
  and 8 kHz.
- A dynamics node `FUN_1801db4f0(-15.0, 4.0, ...)` with setters 4.0 and 200.0.
  Inferred: a compressor with -15 dB threshold and 4:1 ratio.
- A further node `FUN_1801dac30` and two `FUN_1801c4390` blocks (not decoded).

Its parameter setters are `FUN_18019b3a0`, which stores voice clarity enable
at `+0x193`, and `FUN_18019b3b0`, which stores gain at `+0x18c` as
`clamp(level,0,1)*0.5*12` dB.

## 2. APO: how comm settings are fetched and applied

### Fetch (parameter thread FUN_1803b7d50)

The thread calls `IRzThxSrvHPStreamAPO` methods +0x18, 0x20, 0x28, 0x38/0x40,
0x48, 0x50, 0x58, 0x68, 0x70 and 0x78. `GetCommSettings` (+0x58) is called
once at start-up. It is called again on every parameter change, as is
`GetDeviceSettings`. The result is parsed into the `CommSettings` object at
`this+0x310`. When it differs from the last applied copy at `this+0x228`, the
thread sets the "changed" flag `this+0x184`. **`GetRenderMode` (+0x30) and
`GetListenerOrientation` (+0x60) are not called from this thread.**

### Apply in DEFAULT mode (update FUN_1801833e0, end of function)

```asm
0x180184741  lea  rcx,[rsi+0x310] ; call 0x18016ed10   ; has comm (always 1)
0x18018475b  lea  rdx,[rsi+0x228] ; lea rcx,[rsi+0x310]
0x180184769  call 0x180294360                          ; MessageDifferencer::Equals(new, last)
0x18018476e  test al,al ; jz apply
0x180184772  cmp  byte [rsp+0x30],0 ; jz skip          ; "force" flag
apply:
0x180184779  "did update COMM parameters"
0x180184785  movzx edx, byte [rsi+0x321]               ; CommSettings.voice_clarity_enabled
0x18018478f  call 0x180195830                          ; rzeq.voice_clarity_enable = edx
0x180184794  movss xmm1, [rsi+0x324]                   ; CommSettings.voice_clarity_level
0x18018479f  call 0x180195a40                          ; rzeq.voice_clarity_gain = clamp(x,0,1)*6 dB
...
0x180184... call 0x18016a230                           ; last(+0x228) = CopyFrom(new)
```

- `FUN_180195830` and `FUN_180195a40` set the node `"rzeq"` (RazerEQNode)
  parameters `"voice_clarity_enable"` (type 3, bool) and
  `"voice_clarity_gain"` (type 2, float, `clamp(level,0,1) * 0.5 * 12.0`).
- The same two setters run in the POST-PROCESSOR branch of the same function,
  earlier, with the stream blob's `PostProcessor.vocal_clarity_enabled`
  (+0x3c) and `vocal_clarity_level` (+0x38). Asm at 0x180183cc2..0x180183ce7.
  These two functions have no other callers.
- The comm block runs **after** the post-processor block. So when both apply
  in the same update, the comm values win.
- The force flag is `param_2 || this[0x1d0] != this[0x2b8]`. It is set when
  the caller forces a full update or when the field at stream-settings +0x38
  changed. In the real trace the COMM block runs after the POST-PROCESSOR
  block in both rounds (device round, then "found stream process" round):

```
40 detected PRE-PROCESSOR ... 43 detected POST-PROCESSOR ... 44 detected DEVICE ... 47 did update COMM parameters
49 found stream process ...
50 detected PRE-PROCESSOR ... 54 detected POST-PROCESSOR ... 55 detected DEVICE ... 58 did update COMM parameters
```

**Field layout** (from the asm offsets above; protobuf-2-style layout with
fields after the 16-byte header): `+0x10 enabled` (bool), `+0x11
voice_clarity_enabled`, `+0x14 voice_clarity_level`, `+0x18
audio_ducking_percent`, `+0x1c volume_scalar`. The layout is inferred, but it
matches field order and the `CopyFrom` clear of +0x10..+0x1f. A byte search
for displacements 0x320..0x32f in the APO's settings code (0x18017e000 to
0x180186000) finds only the reads of +0x321 and +0x324. **Fields 1, 4 and 5 are
never read by the DSP.**

### Effective behaviour with the current registry

`COM_22AD = 08 01 00 00` decodes to `enabled = true`, with fields 2 and 3
absent. The trailing `00 00` is a tag 0, which protobuf treats as end of
message. So the APO applies `voice_clarity_enable = false` and
`voice_clarity_gain = 0 dB` after every post-processor update. Per-app blobs
that carry `vocal_clarity` (FINDINGS.md: "vocal 0.2") do **not** get voice
clarity in practice. The exception is a later stream-only update that
changes the post-processor without forcing the COMM block. Inferred: rare,
because the force flag usually triggers when stream settings change.

## 3. Service side (RZTHXService.exe)

From the type library strings and the RTTI vtables (Ghidra decompile of a
copy):

| Interface / slot | Function | Behaviour |
|---|---|---|
| `IRzThxSrvHPStreamAPO` +0x30 `GetRenderMode` | `FUN_140002120` | `*mode = DAT_14004fa0c` |
| `IRzThxSrvApp` +0x38 `SetRenderMode` | `FUN_1400020f0` | `DAT_14004fa0c = v; DAT_14004fa40 = GetTickCount64(); PulseEvent(...)` |
| `IRzThxSrvHPStreamAPO` +0x58 `GetCommSettings` | `FUN_1400074e0` | Takes the APO id tag from `SetAPOId` (e.g. `HP_22AD`). Replaces the prefix up to `_` with `COM_` and returns blob `COM_22AD` from the device-settings map. The length is the stored length (4 bytes here). Nothing depends on the stream, process or category. |
| `IRzThxSrvHPStreamAPO` +0x28 `GetDSPEnabled` | `FUN_140006950` | `DAT_14004e000` (`Settings\HP\Enabled`) |
| `IRzThxSrvHPStreamAPO` +0x20 `WaitForAppMixer` | `FUN_1400067f0` | `1` while the stream is unmapped (`app id == -1`) and the app mixer is pending |
| `IRzThxSrvHPStreamAPO` +0x68 `SetStreamInfo` | `FUN_140007ac0` | Maps stream info to an app by id. No category or role handling. |
| `IRzThxSrvApp` `Set/GetHPCommSettings` | strings only | UI path that writes `COM_<tag>` |
| `IRzThxSrvApp` +0x98 `SetMicDSPEnabled` | `FUN_140003ab0` | `DAT_14004e004 = v; PulseEvent(Global\RazerTHXMicModeAPOEvent); write HKLM\...\Settings\Mic\Enabled` |
| start-up (`FUN_14000c7e0`) | | Reads `Settings\HP\Enabled` into `DAT_14004e000` and `Settings\Mic\Enabled` into `DAT_14004e004` |
| `IRzThxSrvMicModeAPO` (CLSID `{95B5833E-4BC3-42F3-A89B-DBE22FBFC36F}`) | | +0x18 `SetAPOId`, +0x20 `GetMicDSPEnabled` (`DAT_14004e004`), +0x28 `GetMicDeviceSettings` (blob `MIC_<tag>`), +0x30 `GetMicPreviewEnabled`, +0x38 `GetMicPreviewVolume`, +0x40 last-update tick |

The meaning of the `GetRenderMode` values is not determinable from the service
alone. The service stores whatever the UI sends. Since the SFX worker does not
read the value, it has no effect on SFX output. Inferred: it may be read by
another component (e.g. THXServiceApi); this is not checked here.

## 4. Mic

- **No capture APO.** `HKLM\SOFTWARE\Classes\AudioEngine\AudioProcessingObjects`
  has only two Razer entries: `{9F114604-...}` "THX Spatial SFX APO" and
  `{AD965E99-...}` "THX Spatial MFX APO". No `MMDevices\Audio\Capture\*\FxProperties`
  references either of them.
- **APO DLL.** It contains `22AD/mic_22AD.proto`, extracted with
  `tools/extract_proto_schema.py` with `FILE_NAME` changed:

  ```proto
  package dysonics.protobufs.apo.razer.pid22AD.microphone;
  message PreProcessor {
    optional bool voice_clarity_enabled = 1;  optional float voice_clarity_level = 2;
    optional bool sensitivity_enabled = 3;    optional float sensitivity_level = 4;
    optional bool normalization_enabled = 5;  optional float normalization_level = 6;
    optional bool noise_reduction_enabled = 7; optional float noise_reduction_level = 8;
  }
  message Preset { optional bool processing_enabled = 1; optional PreProcessor pre_processor = 2; }
  ```

  There is no mic class, no `IRzThxSrvMicModeAPO` client, and no
  `RazerTHXMicModeAPOEvent` in the DLL. The schema comes from the shared
  messaging library.
- **Service.** `Mic\Enabled` and `MIC_<tag>` are served only to a
  `IRzThxSrvMicModeAPO` client. No such client exists on this machine, and
  `Settings\Devices` has no `MIC_*` value.
- **UI (main.js).** The enum
  `THX_SETTING_MICROPHONE_VOLUME:16 ... THX_SETTING_MICROPHONE_NOISEREDUCTION:28`
  exists, but no code reads or writes these IDs. The bundle has no
  "microphone" text.

Conclusion: `Mic\Enabled = 1` is a stored flag for a capture APO that a
different Razer device driver would provide. It has no audible effect with
the THX Spatial virtual device.

## 5. UI mapping (main.js)

```js
yr = {..., THX_SETTING_COMM_ENABLE:29, THX_SETTING_COMM_VOCALCLARITY_ENABLE:30,
          THX_SETTING_COMM_VOCALCLARITY_LEVEL:31, THX_SETTING_COMM_VOLUME:32}, Dr = -1
setRenderVocalClarity(a):      THX_SelectStream(Dr); THX_SetFloatSetting(COMM_VOCALCLARITY_ENABLE,0,0,a?1:0); THX_SendChanges()
setRenderVocalClarityLevel(a): if (getRenderVocalClarity()) { THX_SelectStream(Dr);
                               THX_SetFloatSetting(COMM_VOCALCLARITY_LEVEL,0,0,convertToTHXLevel(a)); THX_SendChanges() }
convertToTHXLevel(e) = e/100        // UI 0..100 -> 0..1
```

`setVoiceClarityEnabledToDevice` and `setVoiceClarityLevelToDevice` (the EQ
profile "voiceClarity" knob, default `{value:55, isEnabled:false}`) call
these functions. So:

- UI level L maps to `CommSettings.voice_clarity_level = L/100`.
- The APO gain is `min(L/100,1) * 6` dB. The default L = 55 gives 3.3 dB.
- `COMM_ENABLE` and `COMM_VOLUME` (fields 1 and 5) are never called from the UI.

## Recommendation for openTHX

1. **No separate comm stream.** Keep one stream path. Real THX processes
   communications-category streams in DEFAULT mode with the headphone renderer
   and the app's own blob, chosen by process. `Discord.exe` has its own entry
   under `Settings\Apps`. Do **not** initialise the hosted APO with
   COMMUNICATIONS mode. That would build `DysonicsCommRenderer`, which real
   THX never uses here. Keep the size-0x38 init, or pass DEFAULT; both give
   DEFAULT.
2. **Serve the comm blob byte-for-byte and keep the order.** This is needed
   for bit-exactness, because comm overrides voice clarity on `rzeq`.
   - `GetCommSettings` must return the `COM_22AD` registry value: `08 01`, or
     the full 4 bytes. Both parse the same. Never return an empty blob. With an
     empty blob the APO keeps the stream's `vocal_clarity_*`, so output differs
     for blobs with vocal clarity enabled.
   - Keep: device blob first, then the app blob as an update, then re-fetch
     comm on each update. This is the current `thx_host` / `thx_apo.cpp`
     behaviour, and `host/apo*.log` shows "did update COMM parameters".
   - Verify with an offline render. Use an app blob with
     `vocal_clarity_enabled=true, level=1.0`. Render with comm `08 01`, then
     with comm `08 01 10 01 1d 00 00 80 3f` (voice clarity on, level 1.0). Then
     render with an empty comm blob. Expect: the first render equals the same
     blob with vocal clarity off. The second and third are identical (+6 dB
     clarity).
3. **The voice clarity control belongs in the comm blob.** If openTHX exposes
   Voice Clarity, write `CommSettings` fields 2 and 3 (level = UI/100), not
   `PostProcessor.vocal_clarity_*`. The comm values win anyway.
4. **Ignore `enabled`, `audio_ducking_percent` and `volume_scalar`.** The APO
   does not read them, so there is no ducking or comm volume to reproduce.
5. **No mic processing.** No capture APO is installed and the THX DLL has no
   mic DSP. `Mic\Enabled` has no effect on this system.
6. **`GetRenderMode` / `GetListenerOrientation`.** The SFX worker does not call
   them. Returning 0 is fine.

## Open points

- RAW-mode streams: the endpoint declares RAW. The APO's renderer choice does
  not distinguish RAW from DEFAULT, so a RAW stream would be virtualised too.
  Whether `APOProcess` bypasses RAW was not checked.
- `this+0x189`, which forces the COMM renderer: no writer was found.
- The comm-renderer filter sign convention and its `FUN_1801dac30` node are
  not decoded. This does not matter here, because the path is unreachable.
