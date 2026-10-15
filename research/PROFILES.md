# THX Spatial profiles and presets

Source: the THX Spatial web app (`apps.razer.com/sophie`, main.0dad7d2f.chunk.js),
cached by Razer App Engine under
`%LOCALAPPDATA%\Razer\RzAppEngine\User Data\Default\Service Worker\CacheStorage`.
A copy is in `research/sophie_app/main.js`. Regenerate the files below with
`python tools/extract_thx_presets.py research/sophie_app/main.js`.

## Per-app output modes

| Mode | What it is |
|---|---|
| Stereo | No processing |
| THX Spatial Audio | Generic 8-speaker virtualizer using the global EQ/calibration |
| THX Competitive Mode (`<Game>_COM`) | Per-game tuning for locating sounds |
| THX Environmental Mode (`<Game>_IMM`) | Per-game tuning for immersion |

The game list maps each executable to its COM and/or IMM preset:
`research/thx_game_profiles.json` (56 games, 76 executables).

## Game presets

73 presets ship in the app, each a full `Settings` protobuf (speaker layout,
room, wall materials, EQ, bass/treble boost, normalization, vocal clarity,
reverb). Decoded copies: `research/presets/<Name>.txt` (readable) and `.pb`
(raw bytes, loadable by the APO). Four presets are not referenced by the game
map: `WatchDogsLegion_IMM`, `HITMAN3_IMM`, `CallOfDuty_ModernWarfare_*`,
`CallOfDuty_BlackOpsColdWar_COM`.

Example, CS:GO:

| | Competitive | Environmental |
|---|---|---|
| Front speakers | +/-46 deg | +/-33 deg |
| Rear speakers | +/-135 deg | +/-170 deg |
| Room | Recital hall, open-window walls | Medium, smooth concrete |
| EQ | Gentle treble lift (up to +5 dB at 4 kHz) | Strong lift, +2.5 to +7.5 dB |
| Extras | Normalization on, vocal clarity on (0.4) | Bass boost 0.35, treble boost 0.5, vocal clarity off |

## Global EQ presets

From the same file (`research/presets/eq_presets.json`). Bands are labelled
31 Hz-16 kHz in the UI; the APO stores the first centre as 37 Hz.

| Preset | 31 | 63 | 125 | 250 | 500 | 1k | 2k | 4k | 8k | 16k |
|---|---|---|---|---|---|---|---|---|---|---|
| Default | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| Game | 3 | 4 | 5 | 0 | 0 | 0 | 4 | 3 | 4 | 2 |
| Movie | 3 | 3 | 3 | 1 | 4 | 3 | 3 | 1 | 3 | 3 |
| Music | 4 | 4 | 4 | 0 | 0 | 1 | 2 | 3 | 4 | 0 |

All four ship with bass boost, sound normalization and vocal clarity at 55
and switched off. Custom presets are user data in the app's localStorage.

## How the app applies them

`THX_SetFloatSetting(THX_SETTING_PRESET=12, 0, 0, presetNumber)` on the selected
stream, then `THX_SendChanges` (via ThxNativeFull.dll). Full setting enum:
VIRTUALIZER 0, SURROUND_UPMIX_ENABLE 1, VOLUME 2, EQ_ENABLE 3, EQ_BAND 4,
BASSBOOST_ENABLE 5, BASSBOOST 6, NORMALIZATION_ENABLE 7, NORMALIZATION 8,
CHANNEL_MUTE 9, CHANNEL_POSITION 10, CHANNEL_GAIN 11, PRESET 12,
REVERB_LEVEL 13, DEVICE_VOLUME 14, ... COMM_VOLUME 32.
