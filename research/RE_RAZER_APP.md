# Razer THX Spatial Audio app: byte-level settings specification

Analysed 2026-10-16. Static analysis and read-only registry reads only. Nothing
on the system was changed and the Razer app was not run.

Builds on `research/FEATURES.md` (feature list), `research/PROFILES.md` and
`research/hp_22AD.proto`. This file adds what those leave open: the exact
bytes each UI action makes the Razer stack write.

## 0. Targets, method and evidence

| Component | File | sha256 (prefix) | How it was read |
|---|---|---|---|
| UI (React web app, v1.0.257, bridge "SurroundSoundFull 0.0.21.0") | `research/sophie_app/main.js` (copy of the cached `apps.razer.com/sophie` chunk) | - | Text. Evidence as byte offsets (`grep -a -b`) |
| Native bridge | `%LOCALAPPDATA%\Razer\RzAppEngine\User Data\Apps\SpatialAudio\ThxNativeFull.dll` | - | Ghidra 12.1.4 headless, full decompile dump |
| Settings API (builds every protobuf) | `C:\Windows\System32\THXServiceApi.dll` | `ce4828633f16` | Ghidra 12.1.4 headless, full decompile dump; REA `procedure_pseudo_code` for `THXService::setFloatSetting` |
| Stored results | `HKLM\Software\RAZER\THX Spatial\Settings\Devices\*`, `...\Apps\*` | - | `winreg` read-only |

There is no separate Razer UI binary. `RzAppEngine\1.14.0.0` is a stock
Chromium host. The UI is the web app; all settings logic is in
`THXServiceApi.dll`, which the bridge DLL calls.

REA note: the REA Ghidra session holds one program at a time and is shared with
the agents working on the service, helper and APO, so `open_binary` switched
their target. After one REA decompile, the same Ghidra 12.1.4 install was run
headless on private copies of the two DLLs (one dump script, no execution of
target code).

**Verification.** `THXServiceApi`'s preset logic (section 2) was re-implemented
in Python. The model was run against the live registry:

- `PRESET 3` on a copy of the stored `Devices\HP_22AD` blob gives **byte-for-byte**
  the 744-byte message stored for Spotify, Discord, brave, TIDAL, Cursor,
  claude, ChatGPT, Resolve, WDC, Perplexity, python, steamwebhelper and VALORANT.
  steam, vlc, Launcher, Telegram, SocialClubHelper, DiscordHookHelper(64) and
  ArmouryCrate.UserSessionHelper match in every field except field 8 (an older
  snapshot of the global settings, see 3.2).
- `PRESET 0` + custom preset `RedDeadRedemption_IMM` on that blob gives the
  stored `Apps\RDR2.exe` message byte-for-byte (731 bytes, field 8 taken from
  the stored blob).
- `Rainbow6_IMM` gives `Apps\RainbowSix.exe` except the post-processor band
  `center_freq`s, which come from that app's earlier blob (see 2.4).
- The never-touched apps (`rundll32.exe`, `Riot Client.exe`,
  `ArmouryCrate.Service.exe`) equal the device blob except the field 8 snapshot.
- The device blob round-trips exactly through the model encoder (479 bytes).

The model is in Appendix A.

---

## 1. How the app talks to the service

```
main.js (class Mr, @548090..582778)
  window.FFILibrary(ThxNativeFull.dll)       getProc signatures @~551000
  -> ThxNativeFull.dll  THX_* exports         thin: log + forward
  -> THXServiceApi.dll  THXService::*         builds protobufs (protobuf-lite, proto3)
  -> RZTHXService.exe   COM IRzThxSrvApp      stores blobs, writes registry
```

### 1.1 Bridge exports used by the UI (ThxNativeFull.dll)

FFI signature letters as in `main.js` @~551000: b bool, i int, c char*, d double, v void.

| Export (sig) | VA | Forwards to |
|---|---|---|
| `THX_Initialize` (b) | 0x180003e00 | `THXService::get`, init (below) |
| `THX_SetFloatSetting(setting, a, b, double v)` (biiid) | 0x180004aa0 | `FUN_18000c3a0` -> `THXService::setFloatSetting(setting, a, b, (float)v)`. **The JS double is cast to float32 (round to nearest) here.** |
| `THX_GetFloatSetting` (ciii) | 0x180004b50 | returns JSON `{"value":..}` |
| `THX_SelectStream(int id)` (bi) | 0x180004d30 | `THXService::selectStream(int)` |
| `THX_SelectAppEngineStream` (b) | 0x180005680 | `GetModuleFileNameW(NULL)` -> `selectStream(wstring path)` |
| `THX_SendChanges` (b) | 0x180004f70 | `THXService::sendChanges` |
| `THX_SetListenerOrientation` (bddd) | 0x180004ff0 | service `SetListenerOrientation` |
| `THX_AddCustomPreset(name, "b,b,b,...", n)` (icci) | 0x180005a60 | parses the comma list with `atoi` per byte -> `THXService::addCustomPreset` |
| `THX_SetOutputDevice`, `THX_GetDeviceList`, `THX_GetAudioStreams`, ... | | as FEATURES.md 2.2 |

### 1.2 THXService state (THXServiceApi.dll)

Offsets are from the `THXInternal` object (`*(THXService*)this`).

| Offset | Content |
|---|---|
| +0x08 | `IRzThxSrvApp*` |
| +0x40 | **device** `Settings` (in memory copy of `Devices\HP_<tag>`) |
| +0x88 | **global** `GlobalSettings` (EQ, effects, calibration). Copied into the device `Settings.global_settings` on send |
| +0xe0 | **comm** `CommSettings` (`Devices\COM_<tag>`) |
| +0x108 | pointer to the **selected stream** `Settings` (device +0x40 when id -1) |
| +0x110 | map id -> stream `Settings` |
| +0x120 | mic `Preset` (`microphone` package) |
| +0x140 / 141 / 142 / 143 | dirty flags: stream / device / comm / mic |
| +0x1a0 | selected id (0 for device, -1000 for AppEngine path) |
| +0x2f8, +0x300 | custom-preset id counter and map id -> Settings |

### 1.3 Every COM call the API makes for the UI

From `THXService::sendChanges` (0x1800175e0), `setFloatSetting` (0x180017ad0)
and init `FUN_18001d940`. vt = vtable offset of `IRzThxSrvApp` (FEATURES.md 3).

| When | Call | Payload |
|---|---|---|
| `selectStream(id)` (0x180017030), id != -1 | `GetHPStreamSettings(id)` vt 0x50 | 4096-byte buffer. Parsed into map[id]. **If the service returns 0 bytes, map[id] = copy of the device Settings (+0x40).** |
| `selectStream(-1)` | none | +0x108 = device, selected id = **0** |
| `selectStream(path)` (0x180017300) | none | map[-1000] = **fresh copy of the device Settings** every time; selected id = -1000 |
| setting 0 VIRTUALIZER | `SetHPDSPEnabled(v!=0)` vt 0x28 and `SetMicDSPEnabled(v!=0)` vt 0x98, immediately | + stream dirty |
| setting 14 / 15 | `IAudioEndpointVolume` SetMasterVolumeLevelScalar / SetMute | |
| setting 20 | `SetMicPreviewVolume` vt 0x100 | |
| `sendChanges`, selected id -1000 | `SetHPStreamSettingsWithPath(wchar[260] path, data, n)` vt 0x58 | serialized map[-1000]. **Returns at once: device, comm and mic stay dirty until the next send** |
| `sendChanges`, device dirty | device.global_settings = copy of +0x88, then `SetHPDeviceSettings(data, n)` vt 0x60 | serialized device Settings |
| `sendChanges`, comm dirty | `SetHPCommSettings(data, n)` vt 0x70 | serialized CommSettings |
| `sendChanges`, stream dirty, selected 0 (device) | device.global_settings = copy of +0x88; `SetHPDeviceSettings`; then **`SetHPStreamSettings(0, device bytes)`** vt 0x48 | pid 0 = the service applies it to **every known stream** (FEATURES.md 3, `0x140002140`) |
| `sendChanges`, stream dirty, other id | `SetHPStreamSettings(id, data, n)` vt 0x48 | serialized map[id]. **global_settings is not refreshed** for a non-device stream |
| `sendChanges`, mic dirty | `SetMicDeviceSettings` vt 0xa8 | mic Preset |

Each send serializes into a 4096-byte global buffer (zeroed first) and passes
the exact message length. The extra bytes after the message in the registry
values come from the service, not from the API.

### 1.4 Wire format rules (apply to every blob below)

- Runtime: protobuf-lite (`google::protobuf::MessageLite::vftable`), proto3
  semantics. There are no has-bits: the setters write the field memory
  directly (e.g. case 3 writes one byte at +0xb8).
- **A scalar equal to 0 / false / 0.0 is not written.** Examples in the
  registry: center `azimuth` 0 and all `elevation`s are absent, and a
  zero-gain band is `12 00`.
- **A sub-message that exists is always written, even when empty.** Examples:
  `pre_processor` = `22 00`, `eq_band {}` = `12 00`.
- Fields are written in ascending field-number order. Repeated fields are
  written in insertion order. Floats are little-endian fixed32 (wire 5).
- Float values: UI number -> JS double -> `(float)` in the bridge. Levels are
  `convertToTHXLevel(x) = x/100*1+0` (`main.js` @582716), so 55 -> 0.55 ->
  `0x3F0CCCCD`, 53 -> `0x3F07AE14`.
- C++ in-memory field offsets used below (from the setter code):
  - `Settings`: +0x10 channel_settings, +0x18 environment, +0x20 pre_processor,
    +0x28 post_processor, +0x30 global_settings, +0x38 virtualizer_enabled,
    +0x3c preset.
  - `PostProcessor`: +0x10 eq_band, +0x28 eq_en, +0x29 bass_en, +0x2a treble_en,
    +0x2b norm_en, +0x2c bass, +0x30 treble, +0x34 norm, +0x38 vocal_level,
    +0x3c vocal_en, +0x3d did_change_volume, +0x40 scalar_volume, +0x44 reverb.
  - `Environment`: +0x10 walls, +0x28 room_type, +0x2c/30/34 room size,
    +0x38 direct, +0x39 early, +0x3a late, +0x3b source_model,
    +0x3c num_reflections, +0x40 clutter, +0x44 clutter_color.
  - `AudioChannel`: +0x10 spherical, +0x18 cartesian, +0x20 index, +0x24 muted,
    +0x28 model_size, +0x2c model_offaxis, +0x30 model_orienation, +0x34 gain_db.
    `SphericalCoord`: +0x10 az, +0x14 el, +0x18 range.
  - `GlobalSettings` (THXInternal +0x88): +0x98 eq_band (count +0xa0),
    +0xb0 channel_settings, +0xb8 eq_en, +0xb9 bass_en, +0xbb norm_en,
    +0xbc bass, +0xc4 norm, +0xd1 is_volume_set, +0xd4 volume_scalar.
  - `CommSettings` (+0xe0): +0xf0 enabled, +0xf1 voice_clarity_enabled,
    +0xf4 voice_clarity_level, +0xfc volume_scalar.

---

## 2. Every UI control: calls, fields, bytes

`Dr = -1`, so `SelectStream(-1)` means the device. In the API that sets
selected id 0, and section 1.3 then decides what is sent.

### 2.1 `THXService::setFloatSetting` (0x180017ad0): what each setting writes

| # | Setting | Writes | Dirty |
|---|---|---|---|
| 0 | VIRTUALIZER | COM `SetHPDSPEnabled`, `SetMicDSPEnabled` (not a protobuf field) | stream |
| 1 | SURROUND_UPMIX_ENABLE | selected `pre_processor.surround_upmix_enabled = v!=0`. If on: `num_input/num_output` = 2/6 (a=0), 2/8 (a=1), 6/8 (a=2). `surround_upmix_algorithm` is **not** set. `upmix` cleared, then type 2 (five_dot_one), two bools at +0x38/+0x39 = 1, back/side delay 20, center_extraction 0.43, +0x3c 5.0, +0x40 -1.0, +0x44 5.0, 6 upmix eq bands {enable 0, freq 0, gain 0, q 1.0}. The order of the three trims (fields 6..8) is inferred from layout | stream |
| 2 | VOLUME | clamp 0..1. a==1: global `volume_scalar` + `is_volume_set`=1 (device). Else stream `post.scalar_volume` + `did_change_volume`=1 | device / stream |
| 3 | EQ_ENABLE | global `eq_enabled = v>0` | device |
| 4 | EQ_BAND | `global.eq_band[a].gain_db = v`. Fails if a >= band count (10). Lower clamp -12. The decompiled upper clamp is lost (`fVar15 = (-12 <= min(v,12)) ? v : -12`), so v > 12 passes. The UI never sends more than 12 | device |
| 5 / 6 | BASSBOOST_ENABLE / BASSBOOST | global `bass_boost_enabled = v>0` / `bass_boost_level = v` | device |
| 7 / 8 | NORMALIZATION_ENABLE / NORMALIZATION | global `normalization_enabled` / `normalization_level` | device |
| 9 | CHANNEL_MUTE | `global.channel_settings.channel[a].isMuted` | device |
| 10 | CHANNEL_POSITION | `global...channel[a].spherical_coord`: b=0 azimuth, b=1 elevation, b=2 range (**0 becomes 0.0001**). `model_orienation` is **not** updated | device |
| 11 | CHANNEL_GAIN | `global...channel[a].gain_db` | device |
| 12 | PRESET | rebuilds the selected stream, see 2.4 | stream (+ device for 1..4) |
| 13 | REVERB_LEVEL | stream `post.reverb_level` | stream |
| 16..28 | MICROPHONE_* | mic `PreProcessor` (see 2.10) | mic |
| 29 | COMM_ENABLE | no case: ignored | - |
| 30 / 31 / 32 | COMM_VOCALCLARITY_ENABLE / _LEVEL / COMM_VOLUME | comm `voice_clarity_enabled = v>0` / `voice_clarity_level` / `volume_scalar` | comm |

Global (`GlobalSettings`) is never written into a non-device stream blob by the
API (section 1.3).

### 2.2 Start-up defaults (init `FUN_18001d940`, "initializing headphone settings")

1. Device Settings = parsed `GetHPDeviceSettings` (if the parse fails: log
   "failed to prase DEVICE settings" and keep the defaults).
2. Comm = parsed `GetHPCommSettings`. If none: `voice_clarity_enabled=0`,
   `level=0`, `volume_scalar=1.0`. Then always `enabled = 1`.
3. Device `post_processor`: missing bands are added up to 10, with
   `center_freq` from the table at `0x180122190` = 37, 64, 125, 250, 500, 1000,
   2000, 4000, 8000, 16000 and gain 0. Then `scalar_volume = 1.0`.
4. Device `environment`: missing walls are added up to 6, material 9 (Curtains).
5. If the device blob has `global_settings`, it is copied into +0x88.
6. Global `channel_settings`: missing channels are added up to 8 with
   `index = i`. Global `eq_band`: missing bands are added up to 10, same table,
   gain 0.

The stored device blob (`Devices\HP_22AD`, 479-byte message) has this shape:
`3: env{6 walls Curtains, num_reflections 1.0}`, `4: {}`, `5: post{10 bands
with center only, scalar_volume 1.0}`, `8: global`. Fields 1 and 7 are absent.
The env `num_reflections`, `early=0` and the empty `pre_processor` come from
`PRESET 0` on the device (`setVirtualSurround`, 2.3).

### 2.3 Master switch, output device and app exit

**SPATIAL ON** (`Ci(true)` @745352), in this order. Each step ends with its own `SendChanges`.

1. `pi(true)` -> `setAppEngineSpatial(true)` (@574109): `SelectAppEngineStream`,
   `PRESET 3`, `SURROUND_UPMIX(ALL_TO_7P1, 1)`, send. This sends only the
   AppEngine stream (`SetHPStreamSettingsWithPath`). **PRESET 3 also copied
   the Gaming speaker layout into global `channel_settings` (2.4) and left
   the device dirty.**
2. `ni(true)` -> `setEQ(true)`: `SelectStream(-1)`, `EQ_ENABLE=1`, send. The
   device blob now holds global `eq_enabled=1` and the Gaming layout as
   global channels.
3. `ri(selected EQ profile)` (2.5).
4. `jo(apps)` (@724454): for each listed active app whose stream preset is 0,
   `setStreamPreset(id, app.preset.id)` (2.6). If any changed, `Yo(calibrationData)`
   (2.8).
5. `ti(allChannelsRange)` -> `setAllChannelRange` (2.8).

**SPATIAL OFF** (`Ci(false)`):

1. AppEngine `PRESET 0` (+ upmix).
2. `EQ_ENABLE=0`.
3. `BASSBOOST_ENABLE=0` and `NORMALIZATION_ENABLE=0`.
4. `COMM_VOCALCLARITY_ENABLE=0`. This is skipped if already 0. **`Yr`
   (@589245) then calls `setAppEngineSpatial(true)` and `setAllChannelRange`,
   so the AppEngine stream ends up spatial again (Razer bug).**
5. `Bo(apps)`: every listed app gets `PRESET 0` (2.6).
6. `setAllChannelRange`.

Not touched by OFF: treble, global vocal (10/11), the EQ bands and levels,
`Settings.virtualizer_enabled` of the device (already absent), and each app's
post-processor normalization, bass level and reverb.

**Output device chosen** (`Wo` @728776, `Go` @727424):

1. `THX_SetOutputDevice(dev, true)`, then `THX_SetOutputDevice(thx, false)`.
2. If requested, `setVirtualSurround(true)` (@565130): `VIRTUALIZER=1` (COM),
   `SelectStream(-1)`, `SetListenerOrientation(0,0,0)`, `PRESET 0` on the
   device, send. **This send is "stream dirty with selected id 0", so it
   ends with `SetHPStreamSettings(0, device bytes)`: every live app stream is
   reset to a copy of the device blob.**
3. `setEQ(true)`, then `ri(profile)`, then `jo(apps)` (re-applies each app's
   mode on its fresh device copy), then `pi(true)`.

**App exit / logout** (`Di` @746323):

1. `Bo` (all apps `PRESET 0`).
2. `setEQ(false)`.
3. `setVirtualSurround(false)`: DSP off, plus the device broadcast to all streams.
4. `THX_Terminate`.

### 2.4 PRESET (setting 12): the stream rebuild

Done on the **selected stream object in place**. Every field the preset does
not set keeps its earlier value.

**Prelude (all values, also 0 and >= 100)**: `pre_processor.surround_upmix_enabled=0`
(this creates `22 00`), `env.early_response_enabled=0`, `env.num_reflections=1.0`,
`post.vocal_clarity_enabled=0`. Stream dirty.

**0 (and 5..99): off.** `virtualizer_enabled=0`, `post.eq_enabled=0`,
`preset=0`. Everything else is kept.

**3 Gaming ("THX Spatial Audio" in the app list).** Used by the UI.

| Field | Value (bytes) |
|---|---|
| `virtualizer_enabled` (1) | 1 |
| `preset` (7) | 3 |
| `channel_settings` (2) | **deleted and rebuilt**, 8 channels. azimuth [-30, 30, 0, 0, -90, 90, -120, 120]. Elevation 0. range 0.35 (`0x3EB33333`) for ch 2, else 0.53 (`0x3F07AE14`). `model_size` 1.0, `model_offaxis` -24.0. **`model_orienation` = azimuth + 180** (150, 210, 180, 180, 90, 270, 60, 300). `gain_db` 4.0 for ch 2, else 0. No `index`, `isMuted` or `cartesian`. Then this layout is **copied over global `channel_settings`** (`FUN_1800069a0`), and the device is marked dirty |
| `environment` (3) | room_type 2 (Medium). walls[0..5] = 6, 1, 9, 3, 3, 3 (ThinCarpet, SmoothConcrete, Curtains, WoodWall x3). direct 1, early 0, late 1, source_model 1, num_reflections 1.0, clutter 0.3, clutter_color 0.5. Room size untouched |
| `pre_processor` (4) | surround_upmix_enabled 0. Other pre fields untouched |
| `post_processor` (5) | eq_enabled 0. bass 0/0.3, treble 0/0, normalization **1/0.66**, vocal_clarity 0/0.2, reverb 0.48. **eq_band cleared, then 10 bands with gain only** [0, 0.8, 1.6, 1.0, 0, 2.1, 1.2, 2.2, 2.1, -0.3] (no `center_freq`). `scalar_volume` / `did_change_volume` untouched |

**1 Music, 2 Movie, 4 Voice.** In the API but not used by this UI. Each sets
virtualizer 1, preset n, the post/env values below, and the channel loop.
Unlike 3, the channel loop runs over the stream's **existing** channels. A
stream copied from the device blob has none, so this copies an **empty**
channel list over the global calibration.

| | 1 Music | 2 Movie | 4 Voice |
|---|---|---|---|
| post bass / treble | 0/0.5, 1/0.33 | 0/0.3, 0/0 | 0/0, 1/0.66 |
| post norm / vocal / reverb | 0/0, 0/0, 0 | 1/0.66, 0/0.2, 0.48 | 1/0.66, 1/0.66, 0 |
| post eq | en 1, existing bands gain 0 | en 0, existing bands as Gaming | bands cleared, en 1, loop never runs (no bands) |
| env | Medium, walls 3,3,9,3,3,9, clutter 0.2/0 | as Gaming | Small, walls 10 x6, clutter 0/0 |
| channels | size 0.8, offaxis -15, az [-40, 40, 0, 0, -90, 90, -120, 120], range 0.37 | as Gaming | size 1, offaxis -24, az as Gaming, range 0.87 |
| extra | | `pre.surround_upmix_enabled=1` + upmix defaults (trims 2.0, -1.0, 2.0) | |

**>= 100: custom (game) preset** (`FUN_18001f3a0`). This is **not a copy of
the preset blob.** Fields are copied one by one from the stored preset into
the stream:

- `virtualizer_enabled` = the preset's. **`preset` = 3** (constant).
- post: bass_en, bass, treble_en, treble, vocal_en, vocal_level, norm_en,
  norm, reverb. `eq_enabled`. Then `eq_band[i].gain_db` for i < the
  **stream's** existing band count. `center_freq` is not copied.
- env: direct, early, late, source_model, clutter, clutter_color, room_type,
  `walls[0..5].material`. **`num_reflections` and room size are not copied**,
  so the prelude's 1.0 stays.
- channels: the stream's list is cleared, then one per preset channel:
  model_size, model_offaxis, gain_db, azimuth, elevation and range from the
  preset, and **`model_orienation = azimuth + 180.0`** (constant
  `0x180126fb4` = 180.0). The preset's own `model_orienation` is ignored.
  The preset azimuth and range are also written into **global** channel[i]
  (gain is not). No dirty flag is set; the next device send carries it.
- **Not copied**: anything else in the preset (pre_processor, scalar_volume,
  `center_freq`, `num_reflections`, room size, global settings).

### 2.5 Global EQ tab

Profile selected, created or deleted (`ri` @733794). Every step does
`SelectStream(-1)` and its own send:

1. `setEQLevel_MultiBand`: `EQ_BAND(i, 0, level)` for i = 0..9, then **one**
   send. level is an integer dB: the curve drag uses `Math.floor` and the
   built-ins are integers. Bytes per band: `12 0a 0d <center> 15 <gain>`, or
   `12 05 0d <center>` when gain is 0.
2. `BASSBOOST_ENABLE(isEnabled)`, then `BASSBOOST(value/100)`. Both are always
   sent (`Fr` @587141, `Vr` @587653).
3. `NORMALIZATION_ENABLE`, then `NORMALIZATION(value/100)` (`Wr`, `Zr`).
4. `COMM_VOCALCLARITY_ENABLE` (`Yr`). Skipped when the current value is the
   same. Then `setAppEngineSpatial(true)` + `setAllChannelRange(allChannelsRange||53)`.
5. `COMM_VOCALCLARITY_LEVEL(value/100)` (`Kr` @589926, `setRenderVocalClarityLevel`
   @557078). **Ignored when vocal clarity is off**, so the stored level is
   then the last level set while it was on. Then the same AppEngine + range calls.

A single knob or switch (`ii`/`si`/`ci`/`ui`/`li`/`Ei`) sends only its own
setting. The vocal ones also send the AppEngine + range calls.

Default profile values (`ba` @508941): bands as PROFILES.md; bass,
normalization and vocal each `{value: 55, isEnabled: false}`. Knob range
10..100 (integer).

Resulting bytes: device `global_settings` fields 1 (eq_enabled), 2 (10
bands), 4/5 (bass), 8/9 (norm). Comm: `08 01` + `10 01` when vocal on +
`1d <level>` when level != 0. With vocal off the comm blob is `08 01`, plus
`1d <level>` if a level was ever set while on. Today it is `08 01`.

### 2.6 Per-app output mode (Audio tab)

Dropdown values (@831509): 0 Stereo, 3 THX Spatial Audio, 5 Environmental,
6 Competitive. These map to the UI output codes 0/1/3/4. `vo` (@717365)
turns the code into a preset: 0 -> 0, 1 -> **3**, 3 -> the game's `_IMM` id
(else its `_COM`), 4 -> `_COM` id. Then `zo` (@722389) calls
`setStreamPreset(id, preset)` (@577528):

- preset < 100: `SelectStream(id)`, `PRESET p`, send.
- preset >= 100: `SelectStream(id)`, `PRESET 0`, `SetListenerOrientation(0,0,0)`,
  send, wait 150 ms, `SelectStream(id)`, `PRESET p`, send.
- After any preset > 0: `Yo(calibrationData)` re-sends the calibration (2.8),
  then `ti(allChannelsRange)` (`mi` @742575).

**No SURROUND_UPMIX for app streams.** `setStreamSpatial` (@579967, the
only method with upmix besides the AppEngine one) is never called by the
UI. So every app blob has `pre_processor` = `22 00`. This answers the open
question in FEATURES.md 4.

Resulting app blobs (verified, section 0):

- **Stereo** = the app's previous blob + `PRESET 0`. For a never-set app that
  equals the device copy.
- **THX Spatial** = previous blob + Gaming rebuild. Starting from a device
  copy this is exactly the 744-byte Spotify blob.
- **Environmental / Competitive** = previous blob + `PRESET 0` + custom
  copy (2.4).

Firefox quirk (`mi`, inferred from code): the clicked Firefox stream gets the
mapped preset. The other Firefox streams get `setStreamPreset(ffId, outputCode)`
with the raw code, so "THX Spatial" (code 1) gives them **PRESET 1 Music**.
VALORANT's choice is applied to the `RiotClientServices.exe` stream (`jo`).

### 2.7 Custom-preset upload

At start (`Ni` @~743712, bridge >= 1.0.7, only when the name list differs)
the 73 presets in `Eo` (@~592700, signed byte arrays) go to
`THX_AddCustomPreset(name, "8,1,18,...", size)`. The API parses each with
`ParseFromArray` and stores it under id `counter++` (+0x2f8; ids >= 100).
Nothing is sent to the service.

### 2.8 Calibration tab

Speaker ids map to channels with `xr` @583673. `gu.speakers` (@848160) holds
7 speakers (no sub): angle FR 30, C 0, FL -30, SL -90, SR 90, RL -150,
RR 150, range 53, volume 0.

- `Yo` (@729967), used at start-up (`Ai` @738741: `Ko(calibrationData ||
  gu.speakers)`), on reset, and after app mode changes. For each of the 7
  speakers: `CHANNEL_POSITION(ch, 0, angle)`, `(ch, 1, 0)`, `(ch, 2, range/100)`,
  send. Then `CHANNEL_GAIN(ch, 0, volume)` (integer -6..12, `Lr`), send.
  Elevation is always 0, so it is omitted from the bytes.
- Drag one speaker: `setChannelPosition` / `setChannelRange` for that channel only.
- Distance slider (`ti`, `setAllChannelRange` @569997): `CHANNEL_POSITION(ch, 2, v/100)`
  for all **8** channels (sub included), one send. 0 is stored as 0.0001.
- RESET (`resetCalibrator` @814782): `Yo(defaults)` (7 speakers, angle =
  defaultAngle, range 53, gain 0), then `setAllChannelRange(53)`. The sub's
  azimuth and gain are not touched.

All of this goes to **device `global_settings.channel_settings` only**. The
app blobs' own `channel_settings` (field 2) are never changed by calibration,
and `model_orienation` keeps the value from the last preset copy.

**Razer quirk that decides the real device blob.** Every Gaming rebuild copies
the Gaming layout over global `channel_settings`: rear ±120, center range 0.35
and **gain +4 dB**, sub 0. This happens on AppEngine spatial (master on,
output device, every vocal clarity change) and on any app set to THX Spatial.
`Yo` restores the calibration only at app start and after an app mode change.
`setAllChannelRange` restores only the ranges. The stored device blob is in
that state now: global ch 6/7 at ±120, ch 2 range 0.35 and gain 4.0. The
stereo app blobs hold an older snapshot with ±150, 0.53 and 0 dB.

### 2.9 Room, reverb, listener, volume

No UI control. Room/environment and `post.reverb_level` come only from
presets (Gaming 0.48 or the game preset). `REVERB_LEVEL` is read-only in the
UI (`getStreamReverb`, never called). The listener orientation is always 0,0,0
(not persisted). `VOLUME` and `DEVICE_VOLUME/MUTE` are not called.

### 2.10 Microphone

There is no mic UI. API only. The setter offsets map to `mic_22AD.proto`
`PreProcessor` (`FUN_1800100b0`, 0x28-byte object):

| Offset | Field |
|---|---|
| +0x10 | voice_clarity_level (2) |
| +0x14 | sensitivity_level (4) |
| +0x18 | voice_clarity_enabled (1) |
| +0x19 | sensitivity_enabled (3) |
| +0x1a | normalization_enabled (5) |
| +0x1b | noise_reduction_enabled (7) |
| +0x1c | normalization_level (6) |
| +0x20 | noise_reduction_level (8) |

Settings to fields: 16 MICROPHONE_VOLUME sets `sensitivity_enabled=1` and
`sensitivity_level=v`. 23 sets 3, 24 sets 4, 25 sets 1, 26 sets 2, 21 sets 5,
22 sets 6, 27 sets 7, 28 sets 8. Settings 17/18 are endpoint sidetone and 19
is the preview thread. Sent with `SetMicDeviceSettings` when mic dirty.
Nothing is stored here (no `MIC_*` value).

---

## 3. Per-app blob for a newly seen app

### 3.1 Template

1. The service serves a new exe its saved `Apps\<exe>` blob, else the device blob
   (FEATURES.md 3, `GetStreamSettings` 0x140006b60).
2. The API falls back to a copy of its in-memory device Settings when the
   service returns nothing (`selectStream`, 0x180017030).

Either way **the template is the full device blob**:

- env (6 Curtains walls, num_reflections 1.0)
- empty pre_processor
- post (10 bands 37..16000 Hz with gain 0, scalar_volume 1.0)
- global_settings (field 8, a snapshot)
- no fields 1, 2 or 7

The UI default for a new app is output 0, Stereo (`Ri` @741701 returns 0
except for Firefox). So nothing is applied, and the stored blob stays a device
copy (`rundll32.exe`, `Riot Client.exe`, `ArmouryCrate.Service.exe` today).

### 3.2 Fields carried over by the mode change

- From the template: `post.scalar_volume` 1.0, `did_change_volume`, room size,
  `pre_processor` fields other than `surround_upmix_enabled`, and `global_settings`.
- THX Spatial deletes and rebuilds the post `eq_band`s. A custom preset after
  it then has no `center_freq`. A custom preset straight on a device copy
  keeps the template's `center_freq`s (`RainbowSix.exe`).
- **`global_settings` (field 8) in an app blob is a stale snapshot.** It is
  never refreshed by the API for non-device streams (1.3). It is renewed only
  when the stream is re-created from the device blob: at the device broadcast
  in `setVirtualSurround`, or for a new exe.

### 3.3 Exact algorithm to reproduce Razer's per-app blob

```
template = device_blob                                   # current Devices\HP_22AD
stereo   = PRESET0(previous or template)
spatial  = GAMING(template)                              # = 744-byte Spotify blob today
game     = CUSTOM(PRESET0(previous), preset)             # previous is usually `spatial`
```

`PRESET0`, `GAMING` and `CUSTOM` are as in 2.4. Encode per 1.4.

---

## 4. Differences in openTHX

Each item lists Razer, openTHX, the audible impact and the fix. Files:
`app/lib/settings.dart` (ThxSettings), `app/lib/eq_profiles.dart`,
`app/lib/pb.dart`, `engine/main_windows.cpp`. Items are ordered by impact.

### 4.1 Game modes without an imported Razer blob (audible)

- **Razer:** the blob comes from `CUSTOM(PRESET0(prev), preset)` (2.4).
- **openTHX:** `mode_settings` (main_windows.cpp:1117) loads
  `profiles\<Preset>.pb`, the raw preset blob, when `apps\<exe>.<MODE>.pb`
  is missing.

Byte differences against Razer's applied blob (checked on RDR2 and R6):

- `env.num_reflections` is 2.0 or 3.0 in **all 73 presets** (57 have 2.0, 16 have 3.0). Razer sends 1.0.
- `model_orienation` is fixed per channel (150, 210, ...) in **53 of 73**. Razer sends azimuth + 180, e.g. RDR2 FL 128.2 instead of 150.
- `Settings.preset` is absent. Razer sends 3.
- `pre_processor` is absent. Razer sends `22 00`.
- The post bands carry `center_freq`. Razer has none after a Gaming blob.
- `scalar_volume` 1.0 and field 8 come from the template in Razer.

Impact: early-reflection count and speaker-model orientation change the
room and timbre of every game mode not imported from Razer. The
`center_freq` difference matters only if the APO reads the post-processor
band frequencies. This needs checking on the APO side.

Fix: build the blob with `CUSTOM(PRESET0(spatial.pb), preset)` (Appendix A)
instead of loading the preset file, and save it as `apps\<exe>.<MODE>.pb`.
Also stop editing the shared `profiles\<Preset>.pb`: `stream_path` points at
it, so the edits write into it (main_windows.cpp:1548).

### 4.2 Default mode of a newly seen app (audible)

- **Razer:** Stereo (device copy, no virtual speakers) until the user picks a mode.
- **openTHX:** `effective_mode` (main_windows.cpp:352) defaults to `"spatial"`.

Fix: default to `"stereo"` for strict parity. This is a product decision.
openTHX's default is arguably nicer, so state it as a deliberate deviation.

### 4.3 Stereo mode and SPATIAL OFF stream blob (possibly audible)

- **Razer:** the app's previous blob + `PRESET0`. For an app that was THX
  Spatial this keeps `post.normalization_enabled=1` (0.66), `reverb 0.48`,
  `vocal_level 0.2`, `bass 0.3` (off), the room and the speaker list. Only
  `virtualizer_enabled`, `post.eq_enabled`, `post.vocal_en` and `preset` are
  cleared.
- **openTHX:** uses the device blob (`mode_settings` "stereo"). For SPATIAL
  OFF it uses `spatial_off_device(device)` as the stream blob too
  (main_windows.cpp:1275).

Impact: audible if the APO applies the stream post-processor (normalization,
reverb) while the virtualizer is off. Verify with an A/B test against real
THX.

Fix: stereo / off stream = `PRESET0(app's spatial blob)`. That means:

- clear fields 1 and 7
- post field 1 (eq_enabled) and field 10 (vocal_clarity_enabled) = 0
- env field 11 (early) = 0, field 14 (num_reflections) = 1.0
- pre field 1 = 0

For apps never set to spatial, keep the device copy, which already matches.

### 4.4 SPATIAL OFF device blob (byte-level; audible only through 4.3)

- **Razer:** global `eq_enabled`, `bass_boost_enabled`, `normalization_enabled`
  -> false (omitted), comm field 2 -> omitted. Treble (6), global vocal (10),
  the levels and device fields 1/7 are untouched.
- **openTHX:** `spatial_off_device` (main_windows.cpp:608) writes explicit
  `08 00` / `38 00` into device fields 1 and 7, and `08 00`, `20 00`, `30 00`,
  `40 00`, `50 00` into global fields 1/4/6/8/10. It appends fields that were
  missing out of order. `spatial_off_comm` writes `10 00`.

Impact: none on parsing. These are byte differences only.

Fix: delete these fields instead of writing 0. Leave fields 6/10 and device 1/7 alone.

### 4.5 proto3 zero omission (byte-level, not audible)

- **Razer:** never writes a 0 / false / 0.0 scalar.
- **openTHX:** `Pb.setBool(false)` / `setFloat(0)` (pb.dart) write the field.
  Examples: `setEffect(on:false)` writes `20 00`; `resetCalibration` writes
  elevation `15 00000000`, center azimuth 0 and gain 0; `setEq` writes a 0 dB
  band as `15 00000000`; comm writes `10 00`.

Fix: in `Pb.setBool` / `setFloat` / varint setters, remove the field when the
value is zero, matching the Razer runtime.

### 4.6 Field order (byte-level, not audible)

- **Razer:** writes fields in ascending field-number order.
- **openTHX:** `Pb._put` appends new fields at the end. For example, the first
  calibration gain on a channel without field 8, or treble on a global
  without field 6, lands out of order. `setMsgs` keeps the old position.

Fix: insert new fields before the first field with a larger number.

### 4.7 Stream `global_settings` edited (byte-level; inaudible if the APO takes global from the device)

- **Razer:** the API never updates field 8 of an app blob (1.3).
- **openTHX:** `ThxSettings._globals` (settings.dart) edits both
  `stream.global_settings` and `device.global_settings` for EQ, effects and
  calibration, and the engine saves the stream file.

Fix for byte parity: edit only `device`. Leave the stream's field 8 as the
template snapshot.

### 4.8 Vocal Clarity level while off (byte-level, not audible while off)

- **Razer:** writes the level only while vocal clarity is on
  (`setRenderVocalClarityLevel` checks `getRenderVocalClarity`). It skips an
  unchanged enable. The comm blob today is `08 01`.
- **openTHX:** `ThxSettings.setEffect(vocal)` always writes level 3 and switch
  2. `EqProfile.applyTo` sends level 0.55 with vocal off, so `profiles\comm.pb`
  = `08 01 10 00 1d cdcc0c3f`.

Impact: when the user turns vocal clarity on with the knob untouched, Razer
uses the last level set while it was on, and openTHX the profile level. This
is a small audible difference in that one case.

Fix: in `setEffect(Effect.vocal)`, write the level only when the switch is on.
Write the switch only when it changes.

### 4.9 Global calibration after Gaming rebuilds (audible if the APO uses global `channel_settings`)

- **Razer:** after master on, an output change or a vocal clarity change, the
  device global channels are the Gaming layout (2.8): rear ±120, center 0.35
  range and +4 dB, until the next app start or app mode change.
- **openTHX:** always keeps the user's calibration.

This is a Razer bug. Recommendation: do **not** copy it, but list it as a
known deviation. If strict parity is wanted, copy the Gaming layout into
`device.global_settings.channel_settings` at those events, and re-apply
calibration only at start-up and after per-app mode changes.

### 4.10 Calibration reset and distance details (minor)

- `resetCalibration` (settings.dart) also resets channel 3 (sub) azimuth and
  gain. Razer leaves the sub's azimuth and gain, and sets only its range (0.53).
- `setDistance(0)` writes 0.0 (omitted). Razer stores 0.0001 for a range of
  0, and that may matter if the renderer divides by range. Fix: use the same
  `range <= 0 ? 0.0001` rule as `setSpeakerRange`.
- Razer's per-speaker angle comes from a mouse drag and need not be an
  integer. openTHX rounds to whole degrees. This is not reproducible either way.

### 4.11 No Razer import (fresh install)

- **Razer:** builds THX Spatial blobs with `GAMING(device)`.
- **openTHX:** `spatial.pb` exists only after `import_razer`. Without it,
  `mode_settings("spatial")` returns an empty blob and the pipe gets no
  settings (`apply_settings` returns on `s.empty()`).

Fix: synthesize `spatial.pb = GAMING(device.pb)` (2.4 / Appendix A). It is
byte-exact against Razer.

### 4.12 Things that already match

- `profiles\device.pb` equals the registry device blob (479 bytes, 0 field differences).
- `profiles\spatial.pb` equals `GAMING(device)` except the field 8 snapshot
  (calibration ±150 vs ±120).
- Band centers 37..16000 Hz, integer EQ steps, the -12..+12 dB range, and the
  10..100 effect knobs. Levels are value/100 rounded to float32, bit-identical
  to Razer: Dart `setFloat32(v/100)` and the C `(float)` cast of the JS double
  round the same way.
- Comm enable `08 01`. Vocal clarity in `CommSettings` 2/3. Gain clamp
  -6..+12. Speaker sectors. The `range 0 -> 0.0001` rule per speaker.

---

## Appendix A. Reference model (Python, validated against the registry)

Encoding (proto3 rules from 1.4) plus the three rebuilds. `m(d,k)` gets or
creates the sub-message `k`. `f32` rounds to float32.

```python
def preset_prelude(s):
    m(s,4)[1] = 0; m(s,3)[11] = 0; m(s,3)[14] = 1.0; m(s,5)[10] = 0

def PRESET0(s):
    preset_prelude(s); s[1] = 0; m(s,5)[1] = 0; s[7] = 0

def GAMING(s, glob):                       # PRESET 3
    preset_prelude(s); s[1] = 1; s[7] = 3
    p = m(s,5); p.update({4:0, 5:f32(.3), 6:0, 7:0.0, 10:0, 11:f32(.2), 8:1, 9:f32(.66), 14:f32(.48), 1:0})
    e = m(s,3); e.update({10:1, 11:0, 12:1, 13:1, 15:f32(.3), 16:.5, 1:2})
    for i, mat in enumerate([6,1,9,3,3,3]): e[5][i][1] = mat     # template has 6 walls
    az = [-30,30,0,0,-90,90,-120,120]
    s[2] = {1: [{2:{1:a, 2:0.0, 3:f32(.35 if i == 2 else .53)}, 5:1.0, 6:-24.0,
                 7:a + 180.0, 8:(4.0 if i == 2 else 0.0)} for i, a in enumerate(az)]}
    glob[3] = deepcopy(s[2])                # global calibration overwritten
    p[2] = [{2:f32(x)} for x in [0,.8,1.6,1.0,0,2.1,1.2,2.2,2.1,-.3]]   # no center_freq

def CUSTOM(s, pr, glob):                   # PRESET >= 100; caller does PRESET0 first
    s[1] = pr.get(1,0); s[7] = 3
    for k in (4,5,6,7,10,11,8,9,14): m(s,5)[k] = pr[5].get(k,0)
    for k in (10,11,12,13,15,16,1):  m(s,3)[k] = pr[3].get(k,0)
    for i in range(6): s[3][5][i][1] = pr[3][5][i].get(1,0)
    s[2] = {1: []}
    for i, c in enumerate(pr[2][1]):
        sp = c.get(2,{})
        s[2][1].append({2:{1:sp.get(1,0.0), 2:sp.get(2,0.0), 3:sp.get(3,0.0)},
                        5:c.get(5,0.0), 6:c.get(6,0.0), 7:f32(sp.get(1,0.0) + 180), 8:c.get(8,0.0)})
        g = m(glob[3][1][i], 2); g[1] = sp.get(1,0.0); g[3] = sp.get(3,0.0)
    m(s,5)[1] = pr[5].get(1,0)
    for i, b in enumerate(s[5].get(2,[])):
        if i < len(pr[5].get(2,[])): b[2] = pr[5][2][i].get(2,0.0)
```

Results:

- `encode(GAMING(device))` equals `Apps\Spotify.exe`, 744 bytes.
- `encode(CUSTOM(PRESET0(GAMING(device)), RedDeadRedemption_IMM))` with
  field 8 from the stored blob equals `Apps\RDR2.exe`, 731 bytes.
