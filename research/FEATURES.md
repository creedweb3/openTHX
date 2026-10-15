# Razer THX Spatial Audio: feature inventory and openTHX gap analysis

Analysed 2026-10-15 with REA + Ghidra 12.1.4 and by reading the web app as
text. Read-only: nothing on the system was changed.

Targets:

| Component | File | Notes |
|---|---|---|
| Web app (UI) | `research/sophie_app/main.js` (React/Redux, 945,135 bytes) | Hosted by Razer App Engine. App version string "1.0.257", bridge "SurroundSoundFull 0.0.21.0" |
| Native bridge | `%LOCALAPPDATA%\Razer\RzAppEngine\User Data\Apps\SpatialAudio\ThxNativeFull.dll` | Thin `THX_*` C exports over THXServiceApi; loaded by the web app via `window.FFILibrary` |
| Settings API | `C:\Windows\System32\THXServiceApi.dll` | `THXService::setFloatSetting` etc.; builds the protobufs, talks COM to the service |
| Service | `C:\Windows\System32\RZTHXService.exe` (`sc qc RzThxSrv`: auto-start, LocalSystem, depends on RPCSS) | COM server, type library `RzThxSrvLib` |
| Session helper | `C:\Windows\System32\RZTHXHelper.exe` | `CDysSessionManager`, `DeviceVolumeListener` (IAudioEndpointVolumeCallback) |
| APO | `C:\Windows\System32\RZTHXHPAPO.dll` | SFX + MFX, Dysonics engine |

Conventions: JS evidence is given as the byte offset in `main.js` (`grep -a -b`).
Binary addresses are Ghidra VAs. "Inferred" marks conclusions the code does
not state directly. openTHX status: **implemented**, **partial**, **missing**,
or **n/a** (not needed to replace Razer).

---

## 1. How the pieces talk

```
web app (main.js)
  -> ThxNativeFull.dll  THX_Initialize/THX_SetFloatSetting/THX_SendChanges/...
  -> THXServiceApi.dll  THXService::setFloatSetting(THX_SETTING, a, b, value) edits
                        in-memory protobufs; sendChanges() pushes dirty ones:
                          +0x141 device dirty  -> IRzThxSrvApp::SetHPDeviceSettings (vt 0x60)
                          +0x142 comm dirty    -> SetHPCommSettings (vt 0x70)
                          +0x140 stream dirty  -> SetHPStreamSettings(appPid) (vt 0x48)
                                                  (stream id -1000 = AppEngine: SetHPStreamSettingsWithPath, vt 0x58)
                          +0x143 mic dirty     -> SetMicDeviceSettings (vt 0xa8)
                        (THXServiceApi 0x1800175e0)
  -> RZTHXService.exe   stores blobs, persists to HKLM\Software\RAZER\THX Spatial\Settings,
                        PulseEvent(Global\RazerTHXHPStreamAPOEvent)
  -> RZTHXHPAPO.dll     pulls blobs through IRzThxSrvHPStreamAPO
RZTHXHelper.exe -> IRzThxSrvAudSes (AudSessionCreated/StateChanged/Terminated/Updated)
                   tells the service which process owns which audio session.
```

Global settings (`GlobalSettings`, THXService object +0x88) are copied into
**both** the device blob and the selected stream blob on every send
(sendChanges, `FUN_180002800` copy before serialize). That is why every
per-app blob carries a stale `global_settings` (field 8).

### 1.1 THX_SETTING enum and what each one writes

Enum from `main.js` @548516; behaviour from `THXService::setFloatSetting`
(THXServiceApi 0x180017ad0, switch on the enum). Columns: `a`, `b` are the
two int arguments.

| # | Name | What THXServiceApi does | Used by Razer UI? |
|---|---|---|---|
| 0 | VIRTUALIZER | Calls service `SetHPDSPEnabled(v!=0)` (vt 0x28) **and** `SetMicDSPEnabled(v!=0)` (vt 0x98). This is the global DSP on/off, not `Settings.virtualizer_enabled` | Yes: on output-device change (on) and on app exit/logout (off) |
| 1 | SURROUND_UPMIX_ENABLE | Selected stream `pre_processor.surround_upmix_enabled = v!=0`; `a` = upmix type (0 ALL_TO_5P1 -> in 2/out 6, 1 ALL_TO_7P1 -> in 2/out 8, 2 5P1_TO_7P1 -> in 6/out 8); also fills `upmix` defaults (type 2, back/side delay 20, center extraction 0.43, ...) and 6 upmix EQ bands | Yes: ALL_TO_7P1 when an app is set to a spatial mode |
| 2 | VOLUME | `a==1`: global `volume_scalar` (clamped 0..1) + `is_volume_set`; else stream `post_processor.scalar_volume` + `did_change_volume` | No |
| 3 | EQ_ENABLE | `global_settings.eq_enabled` | Yes |
| 4 | EQ_BAND | `global_settings.eq_band[a].gain_db`, clamped -12..+12 | Yes |
| 5 / 6 | BASSBOOST_ENABLE / BASSBOOST | `global_settings.bass_boost_enabled` / `bass_boost_level` | Yes |
| 7 / 8 | NORMALIZATION_ENABLE / NORMALIZATION | `global_settings.normalization_enabled` / `normalization_level` | Yes |
| 9 | CHANNEL_MUTE | `global_settings.channel_settings.channel[a].isMuted` | No |
| 10 | CHANNEL_POSITION | `global ... channel[a].spherical_coord`: `b=0` azimuth, `b=1` elevation, `b=2` range (0 is replaced by 0.0001) | Yes (calibration) |
| 11 | CHANNEL_GAIN | `global ... channel[a].gain_db` | Yes (calibration) |
| 12 | PRESET | Rebuilds the **selected stream** blob: 0 = off (virtualizer off), 1 Music, 2 Movie, 3 Gaming, 4 Voice (hard-coded tables in this function), `>=100` = custom preset id (`FUN_18001f3a0`) | Yes: 0, 3 and custom ids |
| 13 | REVERB_LEVEL | Stream `post_processor.reverb_level` | Read only (`getStreamReverb`, never called) |
| 14 | DEVICE_VOLUME | `IAudioEndpointVolume` of the output device (vt 0x38, SetMasterVolumeLevelScalar) | No |
| 15 | DEVICE_MUTE_ENABLE | `IAudioEndpointVolume::SetMute` (vt 0x70) | No (wrapper exists, never called) |
| 16-28 | MICROPHONE_* (volume, sidetone, preview, normalization, auto sensitivity, sensitivity, vocal clarity, noise reduction) | Mic preset (+0x120, `mic_22AD.proto`); preview = mic preview thread + service `SetMicPreviewVolume` | No (no mic UI, no mic APO installed here) |
| 29 | COMM_ENABLE | **No case** in the switch: ignored | No |
| 30 / 31 | COMM_VOCALCLARITY_ENABLE / _LEVEL | `CommSettings.voice_clarity_enabled` / `voice_clarity_level` (object +0xe0, dirty +0x142) | **Yes: this is the "Vocal Clarity" knob** |
| 32 | COMM_VOLUME | `CommSettings.volume_scalar` | No |

`CommSettings.audio_ducking_percent` has no setter at all.

---

## 2. Feature inventory (A to Z of the user-visible app)

The app has four tabs (`Nu` @~848000): **AUDIO**, **EQ**, **CALIBRATION**,
**DEMO**, plus header menus (settings, account, updates). Every tab except
Demo shows a "Spatial Audio is disabled" overlay with an Enable button while
the master switch is off.

### 2.1 Master switch "THX Spatial Audio" on/off (Audio tab)

- User sees: toggle next to the title (`#swSpatial`).
- Behaviour (`Ci` @745352, `SetSpatialSound`):
  - ON: AppEngine stream spatial (preset 3 + upmix 7.1, so the app's own
    test sounds are spatial); EQ enable; re-applies the selected EQ profile
    (bands, bass, normalization, vocal clarity); re-applies every listed
    app's saved mode (`jo` "turnOnStreamApps"); re-sends calibration; re-sends
    "allChannelsRange".
  - OFF: AppEngine stream stereo; EQ disabled; bass, normalization and vocal
    clarity disabled (not saved to the profile); every listed app set to
    preset 0 (`Bo` "turnOffStreamApps"). DSP itself stays on.
  - State persisted in app localStorage `spatialSound`.
- openTHX: **partial**. Header "SPATIAL ON/OFF" switches to `bypass`
  (raw audio, no APO). Razer OFF still runs the APO with virtualizer off and
  EQ/effects off; audibly close, not identical. Fix if exactness matters:
  OFF = feed device blob with `global_settings.eq_enabled=false` and effects
  off, virtualizer off.

### 2.2 Output device selection + Windows default device (Audio and Calibration tabs)

- User sees: "Output Device" dropdown (350 px) listing physical render
  devices; warning icon + tooltip when THX Spatial is not the Windows
  default or the chosen device is missing; "Open windows sound properties"
  link (`RazerApp.openAudioProperties`).
- List: `THX_GetDeviceList` JSON `{Devices:[{name, isVirtual, hasAPO, ...}]}`.
  Devices with `isVirtual=="true"` or in `outputDevicesHidden` are hidden
  (default list: "Razer Surround Audio Controller", "7.1 Surround Sound",
  "THX Spatial Audio", "THX Spatial - Synapse", @506213). Devices with
  `hasAPO=="true"` or in `outputDevicesDisabled` ("Razer Odessa T2",
  "Razer BlackShark V2", "Razer USB Sound Card") are greyed with tooltip
  TEXT_TOOLTIP_DEVICE_SELECTOR_DISABLED ("already comes with THX Spatial
  Audio"). Both lists can be overridden by cloud settings.
- Action (`Go`/`Wo` @~720000): `THX_SetOutputDevice(chosen, true)` = route
  device for the MFX (service `SetVirtAudDeviceId` + `SetVirtAudDeviceTag`,
  persisted as `HP\HPVirtAudDeviceId` / `HPVirtAudDeviceTag`, signals
  `Global\RazerTHXHPModeAPOEvent`); `THX_SetOutputDevice(thxIndex, false)` =
  make THX Spatial the Windows default (inferred from call order and the
  setup text); then `setVirtualSurround(true)` (VIRTUALIZER=1, listener
  orientation 0/0/0, PRESET 0 on device stream), EQ on, profile re-applied,
  apps re-applied, AppEngine spatial.
- Native events refresh the list: `didUpdateDevices`,
  `didChangeDefaultDevice`, `didChangeAudioStreams`.
- openTHX: **missing (device picker)**. `engine.dart` starts the engine with
  a hard-coded `--out 'Headphones (Px7 S3'`; `--in`/`--volume` default to VB-Cable.
  The engine already exits on device loss (exit code 3). Needed: enumerate
  render endpoints (control command `list_devices`), a `set_output` command
  that reopens the render stream, persist the choice, show "device not
  found" state, hide virtual devices (cable, THX Spatial). Default-device
  switching is **implemented** (`set_mode` via IPolicyConfig).

### 2.3 First-run setup wizard

- Two-step overlay ("setup" 1/2 and 2/2, @~832000): step 1 explains that THX
  Spatial must be the default playback device; step 2 asks for the output
  device, Done is enabled once one is chosen. Shown on first launch, when no
  device was ever chosen, or by clicking the warning icon. On first launch
  the app also turns the master switch on.
- openTHX: **missing**. Needed only once the device picker exists: first run
  = pick headphones, check VB-Cable presence, set cable as default.

### 2.4 Spatialization modes + test sounds (Audio tab)

- User sees: three descriptions (THX Spatial Audio "accurate positional
  audio with 8 virtual speakers", Game Profile, Stereo "native sound without
  any processing") and two buttons **TEST STEREO** / **TEST THX SPATIAL
  AUDIO** (toggle to STOP).
- Behaviour (`xc` @~826000): `setActiveSound(0)` plays
  `Helicopter_All_StereoWithPanning_44_16.wav`, `setActiveSound(1)` plays the
  spatial helicopter clip, through the app's own audio (the "Razer AppEngine"
  stream, which is kept at preset 3 + upmix 7.1, so the same clip sounds
  spatial vs stereo depending on which button). Clips loop (seek to a random
  position < 0.1 when they pass 15.5 s). Stops when the tab changes.
- openTHX: **missing**. Needed: bundle own test clips (do not ship Razer's
  WAVs), play stereo clip through the engine in bypass vs spatial, or
  render a 7.1 test through `thx.process` directly.

### 2.5 Per-application mixer: "GAME PROFILES & APPLICATION MIXER" (Audio tab)

- User sees: list of apps that have opened an audio stream on the THX
  endpoint (icon, name, THX badge if it is a supported game, "Output"
  dropdown). Inactive apps are greyed; hovering an inactive app's icon shows
  a close icon to remove it (`REMOVE_STREAM_APP`). Empty state "You do not
  have any active audio applications". Footer link "Supported Games"
  (https://rzr.to/thx-supported-games).
- Dropdown options (@831509): Stereo (0), THX Spatial Audio (3), and for
  supported games a "THX GAME PROFILE" title with THX Environmental Mode (5)
  and/or THX Competitive Mode (6), filtered by which modes the game has.
- What each choice sends (`mi` -> `setSurroundUpmix` -> `vo` @717365 ->
  `setStreamPreset` @577528):
  - Stereo: `SelectStream(id)`, PRESET=0, SURROUND_UPMIX=0.
  - THX Spatial Audio: PRESET=3 (Gaming, built in THXServiceApi), SURROUND_UPMIX
    ALL_TO_7P1 = on.
  - Environmental/Competitive: PRESET = custom preset id of `<Game>_IMM` /
    `<Game>_COM`. For ids >= 100 the app first sends PRESET 0, resets listener
    orientation, waits 150 ms, then sends the id. Calibration is re-sent after.
  - The service saves the stream blob per exe in `Settings\Apps\<exe>` and
    re-serves it next time that exe opens a stream (`GetStreamSettings`
    0x140006b60: session blob, else saved-by-path blob, else device blob).
- Stream list (`THX_GetAudioStreams` JSON: name, path, deviceName,
  deviceProductStr, numInputChannels, isActive, inputChannelMap). Filtered:
  names containing Shell, Bootstrapper, Service, Razer Synapse 3, Razer
  AppEngine, Windows Audio Device Graph Isolation, ChromaVisualizer, Riot
  Client (`_e` @279288). Display-name overrides for DOOMEternalx64vk.exe,
  re3.exe, ShooterGame.exe (`pe`). Max 50 remembered apps (@742056), sorted
  active-first then by name. Icons via `window.getApplicationIcons`.
- Special cases: all Firefox streams share one setting (`Te="Firefox"`,
  `fireFoxStreamList`); for VALORANT-Win64-Shipping.exe the preset is applied
  to the RiotClientServices.exe stream if present.
- Game table: `_o` (56 games / 76 exes), 73 presets added at start through
  `THX_AddCustomPreset(name, bytes)` (`Ni` @743712, only for bridge DLL >= 1.0.7
  and only when the name list differs).
- openTHX: **partial**.
  - Implemented: modes stereo/spatial/IMM/COM per exe, game table, preset
    blobs, import from Razer, app list of seen apps, saved in `apps.txt`.
  - Architectural gap: Razer processes **every app stream separately and
    concurrently** with its own blob; openTHX captures one mixed cable stream
    and applies the mode of the **loudest app** (AppVolume). Two apps with
    different modes (game + Spotify, game + Discord) cannot both be right.
    Fixing this needs per-app capture (Windows 10 2004+ process loopback,
    `ActivateAudioInterfaceAsync` with `AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`,
    one APO instance per app, mix after THX) or per-app virtual devices.
  - Missing UI bits: remove inactive app, app icons, greyed inactive apps,
    filtered system streams list, Firefox/Valorant special cases.

### 2.6 Global EQ (EQ tab)

- User sees: profile list "GLOBAL EQ" (Default, Game, Movie, Music, then
  custom ones) with toolbar New / Rename / Delete / Move up / Move down; a
  10-point draggable EQ curve 31 Hz-16 kHz, -12..+12 dB, **integer** steps
  (drag value = `Math.floor`), y-axis ticks every 6 dB, reset-to-flat button;
  three knobs below.
- Profiles (`ba` @508941): every built-in profile also carries bass boost,
  sound normalization and vocal clarity, each `{value:55, isEnabled:false}`.
  Selecting a profile applies bands **and** the three effects (`ri`).
- Custom profiles: "Custom N" (lowest free N), new ones start flat with the
  same 55/off effects (`La` @510942); rename up to 25 characters
  (@748180), names must be unique; delete asks for confirmation;
  move up/down reorders. Editing the curve of a built-in profile creates a
  new Custom profile with those bands (`io` @592422). Changing a knob on a
  built-in profile edits it in place. Stored in app localStorage `eqProfile`
  (not in the service). The tray can pick a profile
  (`setSpatialAudioProfile` message).
- Sends: `SelectStream(-1)` (device), EQ_BAND x10, BASSBOOST_ENABLE/BASSBOOST,
  NORMALIZATION_ENABLE/NORMALIZATION, COMM_VOCALCLARITY_ENABLE/_LEVEL, then
  SendChanges -> device blob `global_settings` + comm blob.
- openTHX: **partial**.
  - Implemented: 10 bands, -12..+12, 4 built-in presets (bands only),
    "Custom" detection.
  - Missing: named custom profiles (create/rename/delete/reorder/persist);
    presets do not set the effects (Razer sets bass/norm/vocal to 55 + off
    when a built-in preset is chosen); edits to a built-in preset do not fork
    a Custom profile. Band sliders already step 1 dB (`divisions: 24`).

### 2.7 Bass Boost / Sound Normalization knobs (EQ tab)

- Knob 10..100 (dot ring starts at 10, `startedDot=10` @770696; value =
  dot index, so the minimum is 10, not 0), on/off switch in the knob label.
  Level sent as `value/100` (`convertToTHXLevel`), so 0.10..1.00.
- Fields: `global_settings.bass_boost_enabled/level`,
  `normalization_enabled/level` (device blob).
- openTHX: **implemented** (same fields, both stream and device copies).
  Minor: slider is 0..100 with no divisions (fractional levels); Razer's
  knob is integer 10..100.

### 2.8 Vocal Clarity knob (EQ tab)

- Same knob UI. **It does not write GlobalSettings.vocal_clarity.** The
  bridge reads and writes THX_SETTING_COMM_VOCALCLARITY_ENABLE/LEVEL
  (`getRenderVocalClarity` @~557000), which THXServiceApi maps to
  `CommSettings.voice_clarity_enabled` / `voice_clarity_level` (cases 0x1e/0x1f)
  and sends with `SetHPCommSettings`; the service saves it as
  `Devices\COM_22AD`.
- The APO creates a separate **COMM renderer** (`DysonicsCommRenderer`) only
  when the stream's processing mode is
  `AUDIO_SIGNALPROCESSINGMODE_COMMUNICATIONS` {98951333-B9CD-48B1-...}
  (`FUN_180182760` compares the mode GUID at +0xbc; logs "COMM Renderer,
  create SUCCESS"), and logs "did update COMM parameters". So Vocal Clarity
  applies to voice-chat streams opened in communications mode (Discord,
  Teams), not to games or music (inferred from the mode check; not measured).
- Side effect in the UI: toggling or turning the knob also re-sends
  AppEngine spatial and `setAllChannelRange(allChannelsRange)` (`Yr` @589245).
- On this machine `COM_22AD` = `08 01` (enabled, vocal clarity off).
- openTHX: **mismatch**. openTHX's "Vocal clarity" edits
  `GlobalSettings.vocal_clarity_enabled/level` (fields 10/11), which Razer
  never sets. openTHX hosts the APO with `APOInitSystemEffects` v1 (no
  processing mode), so the COMM renderer is never created and `comm.pb` has
  no effect. Needed: (a) relabel or drop openTHX's GlobalSettings vocal
  clarity (it is an extra, not a Razer feature), (b) to support Razer's
  feature: a second APO instance initialised in communications mode
  (APOInitSystemEffects2 with `AudioProcessingMode`), fed by the
  communications device's stream (e.g. a second cable set as default
  *communications* device), with comm blob fields 2/3 editable.

### 2.9 Calibration (Calibration tab)

- User sees: circular speaker map (339 px) with 7 draggable speaker points
  (no subwoofer), a volume stepper next to each speaker, "Distance" slider
  0..100, TEST / STOP button, RESET, output-device dropdown + warning (as
  2.2), description text.
- Defaults (`gu.speakers` @848156): FL -30, FR +30, C 0, SL -90, SR +90,
  RL -150, RR +150, range 53, volume 0. Channel index map (`xr`):
  frontLeft 0, frontRight 1, center 2, subwoofer 3, **sideLeft 4,
  sideRight 5, rearLeft 6, rearRight 7**. The device blob on this machine
  matches: ch4 -90, ch5 +90, ch6 -150, ch7 +150.
- Angle: drag a point around the ring; each speaker is clamped to its sector
  (`Os.angleRange` @787378, e.g. front ±30..±75, side ±75..±105, rear
  ±105..±150 / 150..180 in UI coordinates). Sends CHANNEL_POSITION
  (azimuth, elevation 0, range).
- Per-speaker distance: dragging a point radially also sets that speaker's
  range (radius - 36 px, clamped 0..100, sent as /100).
- Global "Distance" slider: 0..100 step 1, default 53; sends CHANNEL_POSITION
  b=2 for all 8 channels including the subwoofer (`setAllChannelRange`);
  stored as `allChannelsRange`.
- Per-speaker volume: integer -6..+12 dB (`Lr` @548471, `parseInput` @788474,
  up/down arrows and keys); CHANNEL_GAIN; bridge throws E_INVALIDARG
  outside that range.
- TEST: plays per-speaker helicopter clips (`Helicopter6105_91_<Speaker>_44k.wav`)
  in the order C, FR, FL, RR, RL, SR, SL (`nc=[2,1,0,5,6,4,3]` @806760), 1.5 s
  each, highlighting the speaker; clicking a sector plays that speaker.
  Clips go through the AppEngine stream (spatial). Inferred: each clip is
  a multichannel file with signal only in that speaker's channel.
- RESET (`resetCalibrator` @814780): default angles, volume 0, range 53.
- Persisted in localStorage `calibrationData`, re-sent on start and after
  every app mode change.
- openTHX: **partial**.
  - Implemented: global distance slider (0..100, all channels), per-speaker
    gain, map display.
  - Wrong: channel labels. `CalibrationPage.names` uses Windows order
    (4 = Rear left, 6 = Side left); THX uses 4 = Side left (-90), 6 = Rear left
    (-150). Gain range is -12..+12; Razer allows -6..+12.
  - Missing: drag to change azimuth (with Razer's sector clamps), per-speaker
    range, test sequence and per-speaker test, Razer-style reset (openTHX
    "RESET TO PROFILE" reloads the file instead of restoring defaults).

### 2.10 Demo tab

- Video `thx-spatial-audio-demo-video.webm` from Razer's CDN, needs internet
  (@845424). No settings.
- openTHX: **n/a** (marketing; do not redistribute).

### 2.11 Settings menu

- General: Language (en, es, de, fr, ja, ko, ru, pt-br, zh-cn, zh-tw; re-labels
  "Custom N" profiles); Auto-Launch "Start THX Spatial Audio automatically
  when system starts" with child "Minimize to system tray on startup"
  (`RazerApp.setAppAutoStart`, `setMinimizedOnStartUp`).
- About: version 1.0.257, Check For Updates (appcast
  `appcasts.razer.com/sophie/appcast-thx.xml`, RzSparkle.dll), patch notes
  modal, legal and social links.
- openTHX: auto-start **missing** (needed for a replacement: the engine must
  run at logon, e.g. HKCU Run key or a scheduled task, with a tray icon);
  minimize to tray **missing**; language **n/a**; updates **n/a** (or own).

### 2.12 System tray / Synapse integration

- Cross-app message bus (`case"toggleSpatialAudio"` @932638): the tray or
  Synapse can `toggleSpatialAudio`, `setSpatialAudioProfile` (EQ profile),
  query `getSpatialAudioOn/Profiles/CurrentProfileId/Disabled/Hidden`; the app
  broadcasts `spatialAudioOnChange`, `profilesListOnChange`,
  `currentProfileIdOnChange`, `spatialAudioDisabledOnChange`.
- openTHX: **missing**. Needed: tray icon with on/off, EQ profile submenu,
  open window, quit.

### 2.13 Account, licensing, trial, offline limit

- Razer ID login required; 15-day trial; activation/redemption codes; Lite vs
  Premium; "one session per account" check; offline use limited to 7 days
  (`REACT_APP_OFFLINE_USE_MAX_TIME` 604800000 ms, `checkOfflineUse` @933394),
  after which the app disables itself and turns spatial and EQ off; cloud
  settings refresh every 8 h.
- openTHX: **n/a** (deliberately not replicated).

### 2.14 What happens when the Razer app exits or logs out

- `Di` (@746323, on `exitAllApps`, `beforeunload`, logout): all app streams
  to preset 0, EQ off, VIRTUALIZER=0 (service HP and Mic DSP disabled ->
  APO falls back to plain downmix), `THX_Terminate`.
- So Razer's processing depends on its UI running; openTHX's engine is
  independent of the window. openTHX: **n/a** (openTHX behaviour is better);
  only relevant if openTHX ever drives the real service.

### 2.15 Listener orientation / head tracking

- Bridge: `THX_SetListenerOrientation(yaw, pitch, roll)` -> service
  `SetListenerOrientation` (0x140003a90) stores three floats in globals; no
  event, not persisted; the APO reads them with `GetListenerOrientation`.
- The UI only ever sends 0,0,0 (on device change and before custom presets).
  `TEXT_DEVICE_ORIENTATION` exists in the locale table but no component uses
  it. No head tracking in this app version.
- openTHX: **implemented** (stand-in returns 0,0,0). Head tracking would be
  a new feature, not a gap: it could feed a tracker's yaw here.

### 2.16 Visualizer / stream levels

- APO -> service: `SetStreamInfo(StreamInfo)` (visualizer: per-channel peak,
  rms, azimuth, elevation, range; energy tracker bands + angle; input channel
  count and map). Service: `GetVisualizationData(app)` (per-app map at
  0x14004faf0, fallback latest). Bridge: `THX_GetStreamLevels`.
- The UI never calls `getStreamLevels`; only `numInputChannels` /
  `inputChannelMap` appear in the stream list JSON.
- openTHX: **n/a** for parity (stand-in discards StreamInfo). openTHX already
  shows its own level meters. Optional: decode StreamInfo to draw a speaker
  activity view.

### 2.17 Volume handling

- RZTHXHelper.exe has a `DeviceVolumeListener` (IAudioEndpointVolumeCallback):
  inferred to mirror the THX endpoint's volume/mute onto the real device.
  Service `SetVirtAudDeviceVolume`/`Get...` only store `HP\HPVirtVolume`
  (DWORD, absent on this machine, no caller in the UI).
- openTHX: **implemented** (mirrors cable volume/mute to the headphones,
  re-applies app volume after THX).

### 2.18 Built-in presets Music / Movie / Voice, reverb, per-stream volume, channel mute

- Available in THXServiceApi (PRESET 1/2/4, REVERB_LEVEL, VOLUME, CHANNEL_MUTE)
  but not exposed by this UI. openTHX: **n/a**.

### 2.19 Microphone features

- Service: `SetMicDSPEnabled` (persists `Mic\Enabled`), `Set/GetMicDeviceSettings`,
  mic preview enable/volume, `IRzThxSrvMicModeAPO`; THXServiceApi has a mic
  preview thread and `mic_22AD.proto`. No mic UI in the web app and no mic
  APO DLL installed here. openTHX: **n/a**.

---

## 3. RZTHXService.exe: IRzThxSrvApp (36 methods)

IID {6A5234CC-0FF7-4F42-83E0-FBF0E7D3D3F4}, CLSID RzThxSrvApp
{E141EF06-406E-429A-940F-F4F9A398BE6F}. Vtable at 0x140034000. Signatures from the
embedded type library (read with pywin32 `pythoncom.LoadTypeLib`).

| vt | Method | Implementation | What it does |
|---|---|---|---|
| 0x18 | SetDeviceId(wchar[260]) | 0x140001f00 | Stores the caller's model/device id string on the connection object (+0x40); used as tag prefix in logs and keys |
| 0x20 | GetDeviceId | 0x140001ff0 | Returns it |
| 0x28 | SetHPDSPEnabled(long) | 0x140002020 | Global DSP flag, `GetTickCount64` -> last-update, `PulseEvent(stream event)`, writes `HKLM\...\Settings\HP\Enabled` (DWORD) |
| 0x30 | GetHPDSPEnabled | 0x140006950 | Returns flag |
| 0x38 | SetRenderMode(ulong) | 0x1400020f0 | Global render mode, bumps last-update, pulses event; not persisted; APO reads it with GetRenderMode |
| 0x40 | GetRenderMode | 0x140002120 | |
| 0x48 | SetHPStreamSettings(app pid, byte[4096], n) | 0x140002140 | n > 4096 -> E_INVALIDARG. pid 0 = every known stream; else that stream. Marks stream "needs update" (+0x4b1) and saves it (`FUN_140010430` -> `Settings\Apps\<exe>`) |
| 0x50 | GetHPStreamSettings(app) | 0x140002a20 | Returns the stream's blob |
| 0x58 | SetHPStreamSettingsWithPath(path, data, n) | 0x1400024d0 | n = 0 deletes the saved-by-path entry; else applies to running streams whose exe path matches (case-insensitive) or saves it as "initial settings" for that path (used for the AppEngine stream, id -1000) |
| 0x60 | SetHPDeviceSettings(data, n) | 0x140002b50 | Saves `Devices\HP_<tag>` (`HP_` + device id), marks every stream dirty |
| 0x68 | GetHPDeviceSettings | 0x140002d40 | |
| 0x70 | SetHPCommSettings(data, n) | 0x1400031b0 | Saves `Devices\COM_<tag>`, pushes to every stream, marks dirty |
| 0x78 | GetHPCommSettings | 0x140003430 | |
| 0x80 | SignalHPEvent | 0x140003a60 | Pulses the stream event |
| 0x88 | GetVisualizationData(app) | 0x1400038a0 | StreamInfo bytes for that app, else the last one received |
| 0x90 | SetListenerOrientation(yaw, pitch, roll) | 0x140003a90 | Stores three floats only |
| 0x98 | SetMicDSPEnabled | 0x140003ab0 | `Mic\Enabled`, pulses mic event |
| 0xa0 | GetMicDSPEnabled | 0x140003b70 | |
| 0xa8 | SetMicDeviceSettings | 0x140003b80 | |
| 0xb0 | GetMicDeviceSettings | 0x140003ce0 | |
| 0xb8 | SetVirtAudDeviceId(wchar[260]) | 0x140004150 | MFX route device; persists `HP\HPVirtAudDeviceId`; signals `Global\RazerTHXHPModeAPOEvent` (MFX reconnects) |
| 0xc0 | GetVirtAudDeviceId | 0x140005d10 | |
| 0xc8 | GetApplicationList(num, ulong[20]) | 0x1400045d0 | Up to 20 app ids (pids) |
| 0xd0 | GetApplicationName(app) | 0x1400046f0 | From the exe's FileDescription |
| 0xd8 | GetApplicationDevice(app) | 0x140004900 | Device name + tag of the app's stream |
| 0xe0 | GetApplicationState(app) | 0x1400049f0 | Active flag |
| 0xe8 | GetApplicationData(app) | 0x140004a70 | Stream info bytes |
| 0xf0 / 0xf8 | Set/GetMicPreviewEnabled | 0x140004b00 / 0x140004b30 | Global, pulses mic event |
| 0x100 / 0x108 | Set/GetMicPreviewVolume(float) | 0x140004b40 / 0x140001ca0 | |
| 0x110 | GetLastUpdate(uint64) | 0x140004b70 | Tick count of the last change |
| 0x118 | SetVirtAudDeviceTag(wchar[260]) | 0x140004270 | Persists `HP\HPVirtAudDeviceTag` (e.g. `HP_22AD`, selects which `Devices\HP_*` blob applies) |
| 0x120 / 0x128 | Set/GetVirtAudDeviceVolume(ulong) | 0x140004470 / 0x140004510 | Only `HP\HPVirtVolume` DWORD |
| 0x130 | GetApplicationPath(app) | 0x1400047c0 | |

Other interfaces in the type library:

- `IRzThxSrvHPStreamAPO` (vtable 0x140033d80): see FINDINGS.md. Details found
  here: `WaitForAppMixer` (0x1400067f0) returns 1 while a global flag is set
  and the APO is not yet mapped to an app (pid -1) and logs "There are %d APOs
  active, %d are unmapped"; `NeedsUpdate` (0x140006a60) returns the stream's
  dirty flag (+0x4b1), 1 while unmapped; `ShouldProcessStream` (0x140007ce0)
  returns the per-stream flag +0x4b0, 0 for pid 0; `GetStreamSettings`
  (0x140006b60) returns session blob, else the saved-by-path blob (and adopts
  it), else falls back to `GetDeviceSettings`.
- `IRzThxSrvHPModeAPO` (MFX): `GetVirtAudioDeviceId` only.
- `IRzThxSrvMicModeAPO`: SetAPOId, GetDSPEnabled, GetDeviceSettings,
  GetMicPreviewEnabled/Volume, GetLastParamUpdate.
- `IRzThxSrvAudSes` (from RZTHXHelper.exe): AudSessionCreated(pid, deviceId,
  apoId), AudSessionStateChanged(pid, state), AudSessionTerminated(pid),
  GetVirtAudDeviceId, AudSessionUpdated(pid, displayName, groupGuid).

Events (all `Global\`): RazerTHXHPStreamAPOEvent, RazerTHXHPModeAPOEvent,
RazerTHXMicModeAPOEvent, RazerTHXAppNotifyEvent (THXServiceApi waits on it:
"processing stream update notification from service" -> `didChangeAudioStreams`),
RazerTHXAudSesNotifyEvent (helper). "default device change detected...clearing
audio sessions" in the service. No timers found beyond tick-count stamps.

Registry (HKLM\Software\RAZER\THX Spatial\Settings), current values here:

| Key / value | Type | Written by |
|---|---|---|
| `EnableLogging` (root Settings) | DWORD | read by service, APO, API; logging switch |
| `HP\Enabled` = 1 | DWORD | SetHPDSPEnabled |
| `HP\HPVirtAudDeviceId` = `{0.0.0.00000000}.{c440f2a2-...}` | SZ | SetVirtAudDeviceId |
| `HP\HPVirtAudDeviceTag` = `HP_22AD` | SZ | SetVirtAudDeviceTag |
| `HP\HPVirtVolume` | DWORD (absent) | SetVirtAudDeviceVolume |
| `Mic\Enabled` = 1 | DWORD | SetMicDSPEnabled |
| `Devices\HP_22AD` (948 B) | BINARY Settings | SetHPDeviceSettings |
| `Devices\COM_22AD` (4 B: `08 01 ..`) | BINARY CommSettings | SetHPCommSettings |
| `Apps\<exe>` (25 entries) | BINARY Settings | SetHPStreamSettings(WithPath) |

---

## 4. APO (RZTHXHPAPO.dll): fields consumed and not used by openTHX

- Settings / GlobalSettings / PostProcessor / Environment / ChannelSettings:
  consumed; openTHX passes Razer's or its own blobs unchanged, so these are
  **implemented** by construction. openTHX's editor only edits
  `global_settings` (EQ, bass, normalization, "vocal", channel gain, range).
- `AudioChannel` fields 5/6/7 (`model_size` 1, `model_offaxis` -24,
  `model_orienation` = azimuth+180) are present in every blob; FINDINGS'
  "field 6 = -24 unconfirmed" is `model_offaxis`.
- CommSettings: consumed only by the COMM renderer (communications mode, 2.8).
  openTHX: **missing** (APO hosted in default mode).
- Listener orientation: consumed; openTHX returns 0 (same as Razer's UI).
- StreamInfo / Visualizer / EnergyTracker: produced by the APO; Razer UI does
  not show it.
- Mono input: "input is mono (1 channel), not creating headphone renderer"
  (no spatial processing for mono streams). openTHX always feeds 2-8 ch from
  the cable, so this case never occurs there.
- Upmix discrepancy (open question): setStreamSpatial sends
  SURROUND_UPMIX ALL_TO_7P1, yet every saved app blob has an empty
  `pre_processor` (`4: {}`) and the APO logs "disabling channel upmixing"
  for stereo apps (FINDINGS). Either PRESET rebuild clears it or it is not
  serialized; openTHX matches what the APO actually receives.

---

## 5. Prioritised gap list

1. **Per-app concurrent processing** (2.5). Razer applies each app's mode to
   its own stream at the same time; openTHX applies one mode (loudest app)
   to the whole cable mix. Needs process-loopback capture per app, one hosted
   APO per active app, and a mixer after THX. Largest functional gap.
2. **Output device picker + first-run setup** (2.2, 2.3). Output is
   hard-coded to the Px7 S3. Needs device enumeration/selection commands,
   persistence, missing-device state, hidden virtual devices.
3. **Auto-start, tray icon, run without window** (2.11, 2.12). A replacement
   must start at logon and be controllable from the tray (on/off, EQ profile).
4. **Calibration correctness** (2.9). Fix channel labels (4/5 = side ±90,
   6/7 = rear ±150), clamp gain to -6..+12, add azimuth drag with sector
   limits, per-speaker range, Razer defaults for reset.
5. **Vocal Clarity semantics + voice chat path** (2.8). Razer's knob is
   CommSettings voice clarity for communications-mode streams. Relabel
   openTHX's GlobalSettings vocal clarity as an openTHX extra; to replicate
   Razer, host a second APO in communications mode for the default
   communications device and expose comm fields 2/3.
6. **EQ profiles** (2.6). Named custom profiles (new/rename/delete/reorder,
   persisted), built-in presets also setting bass/norm/vocal to 55 + off,
   fork-on-edit of built-ins, effect knob integer 10..100.
7. **Test sounds** (2.4, 2.9). Stereo vs spatial test and per-speaker test
   with own clips.
8. **Master OFF semantics** (2.1). Optional: run the APO with EQ/effects/
   virtualizer off instead of raw bypass, to match Razer exactly.
9. **App list polish** (2.5). Remove inactive apps, icons, system-stream
   filter, Firefox/Valorant stream grouping.
10. Not needed: licensing/login/trial/offline limit, Razer updater, demo
    video, language packs, mic features, Music/Movie/Voice presets, visualizer,
    head tracking (no Razer UI uses it).
