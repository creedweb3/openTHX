# THX Spatial Audio: how it works (reverse-engineering notes)

Analysed with REA + Ghidra 12.1.4 on 2026-10-14. Target build:
`C:\Windows\System32\RZTHXHPAPO.dll` (SHA-256 `64eebc3c...0ea86c`), driver
`rzthxspatial.inf` 21.13.12.850.

## Signal chain

```
Game/app audio
  -> "THX Spatial" virtual 7.1 endpoint (RZTHXSpatial.sys, 8 ch, 48 kHz, 16-bit)
  -> RZTHXHPAPO.dll (Windows APO, SFX + MFX on that endpoint)
       Dysonics engine:
       per-channel virtual speakers (azimuth, distance, gain)
       -> ambisonics (HOA) encode, order 1-5
       -> virtual speaker decode
       -> per-speaker L/R HRIR convolution (FFT, DSConvolver)
       -> room model (geoRoom, room_type, late_field_gain)
       -> EQ (RazerEQNode: 10 constant-Q peaking bands, bass/treble boost, voice clarity)
       -> compressor / limiter (DSCompressor, DSLimiter)
  -> RZTHXService.exe forwards the binaural stereo to the real headphones
UI (RzAppEngine web app) -> ThxNativeFull.dll -> THXServiceApi.dll -> service -> APO settings
```

The DSP engine is **Dysonics** (class names `DysonicsVirtualizerSource`,
`DysonicsSpeakerRenderer`, protobuf namespace `dysonics.protobufs.razer.apo.pid22AD`).

## HRTF data

- Embedded in the DLL's `.data` section as float32 tables, not loaded from files.
- One table per sample rate (44.1 kHz, 48 kHz) and ambisonics order (1-5).
- Loader: `FUN_180204160` (source `src/audio/graph/nodes/DSHOADecoderNode.cpp`).
- Table layout: `[inputChannels, speakers, length]` header, then speaker positions
  (3 floats each), a decode matrix (speakers x inputChannels), then per speaker a
  left and a right HRIR of `length` samples.
- FFT size = next power of two >= `length + blockSize - 1`.

## Settings storage

`HKLM\Software\RAZER\THX Spatial\Settings\Devices\HP_22AD` holds a protobuf blob.
Decode it with `python -I tools/dump_thx_settings.py`.

Current values on this machine:

| Setting | Value |
|---|---|
| EQ bands (Hz) | 37, 64, 125, 250, 500, 1k, 2k, 4k, 8k, 16k |
| EQ gains (dB) | +4, +4, +4, 0, 0, +1, +2, +3, +4, 0 |
| FL / FR | azimuth -30 / +30, distance 0.53 |
| Center | azimuth 0, distance 0.35 |
| Side L / R | azimuth -90 / +90, distance 0.53 |
| Rear L / R | azimuth -120 / +120, distance 0.53 |
| All speakers | gain 1.0, field 6 = -24 (unconfirmed: likely room/late level in dB) |

The exact schema is embedded in the DLL as a serialized descriptor
(`22AD/hp_22AD.proto`). `tools/extract_proto_schema.py` prints it; a copy is in
`research/hp_22AD.proto`. `tools/dump_thx_settings.py` decodes settings with real
field names. Per-app settings live under `Settings\Apps\<exe>` (e.g. Spotify and
VALORANT use preset Gaming, room Medium, reverb 0.48).

The stored blobs are followed by leftover memory from a fixed-size buffer;
the dump tool trims to the valid protobuf prefix.

## Non-linear parts

- `normalization_enabled` (level 0.7 here) drives the compressor/limiter. It is
  on in the current settings. A captured impulse response cannot reproduce it,
  so turn it off while capturing and reimplement it separately.
- `pre_processor.upmix` (stereo to 5.1/7.1 upmixer) is empty in the current
  settings, so it is not active.

## How the APO gets its settings (and how openTHX feeds them)

The APO does not read per-app settings from the registry. In LockForProcess it
starts a worker thread (0x1803b7d50) that CoCreates `CRzThxSrvHPStreamAPO`
(CLSID {107B6B1C-F65D-4DAD-A794-6D276DEABD6E}, out-of-process in
RZTHXService.exe) and pulls protobuf blobs through `IRzThxSrvHPStreamAPO`
(IID {F9956117-ED1F-4007-BCDD-C04E4696410E}). Signatures from the type library
in RZTHXService.exe:

| vtable | Method |
|---|---|
| +0x18 | SetAPOId(wchar[260]) |
| +0x20 | WaitForAppMixer(long* wait) |
| +0x28 | GetDSPEnabled(long*) |
| +0x30 | GetRenderMode(ulong*) |
| +0x38 | GetLastParamUpdate(uint64*) |
| +0x40 | NeedsUpdate(long*) |
| +0x48 / +0x50 / +0x58 | GetStream/Device/CommSettings(byte[4096], uint*) |
| +0x60 | GetListenerOrientation(float* yaw, pitch, roll) |
| +0x68 | SetStreamInfo(byte[4096], uint) |
| +0x70 | ShouldProcessStream(long*) |
| +0x78 | SignalStreamInfoEvent() |

The service decides which app's blob a stream gets. Without DSP enabled and
"process this stream" the APO falls back to a plain downmix (also after more
than 500 consecutive buffers below -60 dB). Changes are picked up when
`GetLastParamUpdate` changes or `Global\RazerTHXHPStreamAPOEvent` fires.

`host/thx_host.cpp` patches the APO's `CoCreateInstance` import and answers
with an in-process stand-in that serves chosen .pb files. With the Spotify
blob as stream settings and HP_22AD as device settings, the hosted APO produces
full spatial output (every channel reaches both ears with level differences,
centre and LFE present).

The `{23CC1F1A…}` interface listed in the registry has no methods; it is a
marker, not a settings channel.

### Settings order matters

THX's trace log from the real audio engine (captured with
`tools/trace_real_thx.ps1`, which temporarily sets `EnableLogging`) shows the
service serves settings in two rounds: the renderer is created with the device
settings as the stream settings, then "found stream process" re-applies with
the app's blob. The APO applies only changed fields, so a host must follow the
same order; `thx_host` does (device blob first, app blob as an update).

The live service's device settings can differ from the registry copy; read them
through `IRzThxSrvHPStreamAPO::GetDeviceSettings` (464 bytes here). Comm
settings are `08 01` (enabled).

### Equivalence check (2026-10-15)

Stereo test signal played as Spotify.exe through real THX, captured by
loopback on the Px7 S3, versus openTHX on the same input with the same blobs:

- THX log lines match one-for-one (same branches, channel gains and positions).
- Transfer function matches within ±0.05 dB from 30 Hz to 8 kHz in both ears,
  after a constant +0.5 dB level offset.
- Above 16 kHz the real path rolls off (-3.3 dB): the Px7 runs at 44.1 kHz and
  the MFX resamples.
- The real output drifts about -9.5 ppm against openTHX (MFX uses
  `AUDCLNT_STREAMFLAGS_RATEADJUST` to follow the Bluetooth clock).
- After modelling the 44.1 kHz round trip and the drift, the whole-file null is
  -25 dB, uniform across bands and present in the first 10 ms of direct sound,
  so it comes from the playback path (Windows' resampler and continuous rate
  adjustment), not from the DSP. A bit-exact proof needs a 48 kHz output
  device without rate adjustment.

Repeated over USB (Px7 S3 USB endpoint, 48 kHz, no resampling, no drift):

- Level difference 0.002 dB; transfer function within ±0.02 dB and 0.0° phase
  from 20 Hz to 22 kHz in both ears; silences match to -110 dB.
- Null while signal plays: -37 to -38 dB, unchanged with Windows enhancements
  off and with any processing block size.
- Two captures of real THX against each other null to -38.4 dB, so THX itself
  varies run to run by that much (non-linear normalization and settings-update
  timing). openTHX is within THX's own repeatability; openTHX runs are
  bit-identical to each other.

## Replication options

1. **Measure** (recommended): capture per-channel binaural impulse responses
   through the live THX chain on Windows, then convolve on Linux with PipeWire
   `filter-chain` (HeSuVi-style 7.1 virtual sink). Exact for the linear part.
2. **Rebuild** with the same architecture using open HRTF data (SOFA files,
   e.g. KEMAR/SADIE) plus the decoded EQ and speaker layout. Close in character,
   not identical.

Do not redistribute THX/Dysonics HRTF tables or captured responses; keep them
for personal use on hardware you own.

## What real THX applies per app (live A/B, 2026-10-15)

`tools/ab_live.py` plays one test signal as an app through each path and
compares loopback recordings of the headphones; offline renders with
`host/thx_host.exe` identify which settings were used.

- Played as Spotify.exe and as TIDALPlayer.exe, real THX output nulls to
  -18 dB against the **device** blob as stream settings (virtualizer off) and
  only -4 dB against the app's own blob. A left-only sweep gives no signal in
  the right ear, so no virtual speakers are applied. The per-app ("found
  stream process") round did not happen; THX applied EQ, effects and
  normalization from the device settings to plain stereo.
- Cause (found later the same day): `RZTHXHelper.exe` had crashed. It watches
  the THX device's audio sessions (`OnSessionCreated`) and reports them to
  `RZTHXService.exe`, which pairs a new THX stream with the first unpaired
  session and serves that app's blob. With the helper gone the APO waits
  forever and keeps the device blob. The helper crashed three times on
  2026-10-15 (access violation at +0x44ef, in its thread that releases
  session listener objects). With the helper restarted, a left-only sweep
  reaches the right ear at -3.9 dB (virtual speakers) against -24 dB before.
  The engine now restarts the helper when it is missing.
- Second cause, for the REAL THX button: the service clears its session
  list whenever Windows' default output changes ("default device change
  detected...clearing audio sessions"). An app already playing that moves
  onto THX Spatial with that switch keeps a session the service never hears
  of again (the helper reports only newly created sessions, also after a
  restart of the helper), so real THX gives it the device settings only.
  Measured with TIDAL (restarted, helper running): real THX nulls to
  -67.5 dB against openTHX's "Razer THX device live" profile. An app that
  starts playing after THX Spatial is already the default is virtualized.
- Spatial A/B done that way (tools/ab_live.py, fresh Spotify.exe process,
  2026-10-15 late): real THX and openTHX agree within 0.1 dB in every
  third-octave band, both ears, for noise and both sweeps; L/R correlation
  0.842 / 0.841; null -18.8 dB (THX's random reverb). The softer, roomier
  sound of spatial mode is THX's own.
- Full RE of service, helper, APO hosting and Razer's app: research/RE_SERVICE.md,
  RE_HELPER.md, RE_APO_HOST.md, RE_RAZER_APP.md. The engine now starts THX on an
  app's first audible block with 2 input channels when the cable's channels 3-8
  are silent (Windows gives real THX the app's own format; THX builds one
  virtual source per input channel), and restarts the pipe with 8 channels if
  surround appears. tools/ab_real.py as Spotify.exe in spatial mode: gain
  -0.0006 dB, windowed null -38.2 dB, the same as real THX against itself.
  Starting the processing rand() state at 1 (RE_APO_HOST.md fix 2,
  OPENTHX_RAND_DRAWS2=0) is wrong: null -5 dB, gain -3.3 dB.
- Per-app blobs are now built with Razer's own algorithm (engine/core/razer_presets.h,
  RE_RAZER_APP.md 2.4). engine/test_presets.exe checks it against the registry:
  PRESET 3 on device.pb gives Spotify/TIDAL/brave/vlc byte for byte, the game
  preset on the previous blob gives RDR2 (from spatial) and RainbowSix (from
  the device copy) byte for byte. Game modes without an imported blob are built
  that way (before: the raw preset file, with 2-3 reflections and fixed speaker
  orientations); Stereo is PRESET 0 of the app's previous blob (keeps
  normalization and reverb, as Razer does); SPATIAL OFF is PRESET 0 per app
  with only the global EQ/bass/normalization switches and comm voice clarity
  off; a new app starts in Stereo (device copy), as with Razer. Deliberate
  deviation: Razer's rebuilds overwrite the global speaker calibration with
  the preset layout; openTHX keeps the user's calibration.
  ab_real.py after the change: Stereo bit-identical (-400 dB), spatial -38 dB.
- New per-app mode "crisp" (THX Crisp, no room): the device settings as the
  app's settings, which is what real THX plays for a stream its service has
  not matched to an app. The user prefers it to spatial; TIDAL uses it.
  ab_real.py (Game71.exe, unknown to Razer): bit-identical in every window.
- TIDAL's own volume slider sets its Windows session volume (0.13 here).
  Windows applies it after THX in both paths, so loud passages reach full
  scale inside THX and clip, then are scaled to 13 %: identical peaks of
  exactly 0.1300 in real THX and openTHX.
- Stereo and crisp render identically (2026-10-17, host/thx_host.exe on the
  ab1 stimulus, 0 of 1,632,000 samples differ): with the virtualizer off THX
  ignores the stream's own post-processor (normalization 0.66, reverb 0.48
  kept by Razer's PRESET 0), so an app's "Stereo" equals the device settings
  (crisp). This settles RE_RAZER_APP.md 4.3.
- Bypass (spatial off) is now raw (2026-10-17): the engine does not feed THX
  at all; stereo is copied as is, surround gets a plain downmix (C and LFE at
  0.7071, sides and rears at 0.5). Checked with OPENTHX_DUMP: in bypass every
  output sample equals its input sample (0 of 1,565,760 differ). Before, it ran
  THX with Razer's SPATIAL OFF settings (79-sample latency, THX's downmix).
  tools/ab_raw.py checks it against the file on a 48 kHz device, or with
  --live against real THX with its DSP off. The Px7 over Bluetooth runs at
  44.1 kHz and its loopback capture drops data (soundcard "data discontinuity"),
  so exactness checks need the USB entry or another 48 kHz device.
- Reporting an already-playing app to the service through IRzThxSrvAudSes
  (StateChanged 2, Created, StateChanged 1) returns S_OK but did not make real
  THX virtualize TIDAL (still -68.6 dB against device-only); the pairing likely
  went to another unmapped APO. Not solved; restart the app after switching.
- `ab_song.py`'s routing check now ignores loopback on the THX Spatial
  endpoint, which reads silent while THX plays to the headphones.
- The engine's "Razer THX device live" profile (default) follows the
  registry device blob and uses it as stream settings. Against real THX it
  matches within 0.1 dB in every third-octave band, both ears, with equal
  level and identical L/R correlation (0.630).
- "Razer THX live" follows the per-app blob (what THX is meant to apply).
- Registry per-app blobs: every app in "THX Spatial Audio" mode shares one
  blob (preset Gaming, Medium room, small post EQ, bass 0.3, normalization
  0.66, vocal 0.2, reverb 0.48); "Stereo" apps carry the device blob with the
  virtualizer off; game-profile apps carry their own blob.
- For stereo apps the SFX gets 2 input channels and logs "disabling channel
  upmixing", so only the front pair positions matter.
- The MFX resampler (used when the headphones do not run at 48 kHz) is
  documented in `research/MFX_RESAMPLER.md` and reproduced in
  `engine/thx_mfx_resampler.h`. It is not used while the Px7 runs at 48 kHz.

## Engine v2: per-app capture (2026-10-15)

- VB-Cable's integer path limits input accuracy to about -95 dB (24-bit)
  and it rejects float formats. THX is chaotically sensitive: changing 8 %
  of input samples by one float step changes its output by -73 dB.
- The engine now captures each app on the cable with Windows' process
  loopback (8 channels, float): bit-exact, after the app's session volume.
  Each app gets its own THX instance in its own mode and its output is
  mixed, as Windows runs one THX effect per stream.
- Windows applies an app's volume as exactly fl32(x * v) after THX. The
  engine undoes it before THX and re-applies it after. The multiply loses
  information (19-58 % of samples map from more than one input), so this
  is exact only at 100 % (and powers of two such as 50 %).
- Live A/B through the same output (tools/ab_real.py, app in Stereo mode,
  which real THX currently applies to every app): at 100 % app volume real
  THX and openTHX are bit-identical (null -400 dB in every window); at 20 %
  the difference is -73 dB.
- Windows' audio engine limits the headphone mix near full scale (THX
  output peaks at 1.0 are recorded at 0.986); real THX goes through the
  same limiter, so comparisons must use recordings of both paths.

### Headroom and the full test matrix

- Windows limits the cable's mix (and so the capture) above about 0.985
  of full scale; real THX sees app audio before that limiter.
- The engine sets each cable session's channel volumes (not the app's own
  slider) to exactly 0.5. The cable then receives x0.5, and process
  loopback, which applies channel volumes twice and the master volume once,
  delivers x0.25 times the master volume: exact powers of two, far below
  the limiter. The engine divides by that before THX and re-applies only
  the app's master volume after it, as Windows does for real THX.
- tools/ab_matrix.py, app in Stereo mode at 100 % app volume, real THX vs
  openTHX recorded on the headphones: every sample equal for loud pink
  noise with peaks of +4 dBFS, quiet music-like tones at -40 dBFS, drum
  transients, mono, true 7.1 (8-channel stream), silence longer than
  THX's 5 s reset, a 44.1 kHz source and 60 s of continuous noise.
- openTHX's fade-in after a switch to openTHX is the one intended
  difference (first 0.3 s after switching).
- THX switched off (GetDSPEnabled = 0, what Razer does when its app
  exits) copies stereo unchanged and downmixes 7.1 as
  L = FL + 0.7071 C + 0.7071 LFE + 0.5 SL + 0.5 RL (R likewise).
- Razer's SPATIAL OFF toggle instead keeps THX running with the
  virtualizer off (preset 0) and EQ, bass, treble, normalization and vocal
  clarity off: stereo comes out unchanged after THX's 79-sample latency,
  7.1 through THX's renderer downmix (-7 dB from the plain downmix above).
  openTHX's Stereo mode now applies those settings (exact against an
  offline render; not yet compared with Razer's toggle itself).
- Full matrix on a freshly started engine (OPENTHX_NO_FADE=1 to leave out
  the intended fade-in after a switch): all eight signals bit-identical.

### THX's per-thread rand() state (research/THX_GLOBAL_STATE.md)

- THX's reverb shuffles its reflection directions with rand() from its
  statically linked C runtime, whose state is per thread. Each new THX
  instance on a thread therefore got a different shuffle (-37 dB in
  spatial mode); this also explains real THX's -38 dB run-to-run variation
  inside audiodg. Device settings (virtualizer off) are unaffected.
- ThxApo now keeps a rand() state per instance and swaps it in around
  LockForProcess and APOProcess, so every instance behaves like the first
  stream in a fresh process: later and concurrent instances are
  bit-identical to a single one, and live app pipes equal a fresh offline
  replay of their input.

## Live output switching (2026-10-16)

- The engine switches its output device without restarting
  ({"cmd":"set_output","name":..} on the control port, saved to
  profiles/output.txt). Only the render stream, the headphone loopback meter
  and the endpoint volume move to the new device; app captures and THX
  instances keep running. The new device is opened before the old one is
  closed. A device not at 48 kHz gets THX's MFX resampler as at startup.
- Px7 S3 over USB (48 kHz) and Bluetooth (44.1 kHz), a test tone playing
  through the cable, ten switches recorded by loopback on both devices:
  26-101 ms of silence per switch, and 0.3-0.4 s for the first switch to
  the Bluetooth entry after it had been idle, against 1-2 s for the old
  engine restart.
- When the device playing goes away, the engine plays to another entry of
  the same headphones ("Headphones (Px7 S3)" and "Headphones (Px7 S3 USB)"),
  else Windows' default output if openTHX can play to it, else the first
  device; it returns to the device picked when that reappears. It no longer
  exits on "audio device lost".
- tools/ab_real.py after the change (Game71.exe, USB entry): Stereo and Crisp
  bit-identical (-400 dB in every window). Over Bluetooth the comparison
  cannot run here: real THX's endpoint plays to the USB entry.
- Linux (engine/linux, PipeWire): the same command and fallback. At the same
  rate only the links from openTHX's output ports move to the new sink and
  the queued mix plays on; at another rate the output side is rebuilt
  (Mode A <-> Mode B filter) and the worker starts a fresh MFX resampler.
  WSL Arch with stand-in sinks "Switch HP" (48 kHz) and "Switch HP 44k"
  (44.1 kHz), a tone playing, five switches: no silence beyond the 10 ms
  measuring step; removing the 44k sink moved playback to "Switch HP", and
  it returned when the sink came back. L5 8/8; L4 7/8 and 8/8 with
  loud_noise crisp alone 3/3 (its known flake).

## Linux on real headphones, music A/B and hardening (2026-10-18)

The Px7 S3 on its USB cable was passed into WSL2 (usbipd-win 9-1, kernel
snd-usb-audio; PipeWire needs pipewire-audio for its ALSA plugin, and in
WSL `/run/user/0/pulse/native` belongs to WSLg, so pipewire-pulse runs on
`unix:/tmp/pw-pulse` and Brave is started with that PULSE_SERVER). Flutter
3.47.7 is installed in WSL (~/Tools/flutter), so the Linux app builds
there too; after a WSL build, run `flutter pub get` on Windows again
(.dart_tool is shared).

- Live Linux A/B with music (tools/linux_m4/run_l4.sh with L4_HP=<Px7
  sink>, L4_CASES=music, L4_DIRECT=0; a 30 s raw clip recorded off the
  cable on Windows, Windows references by captures/reference/test_offline.exe):
  Stereo equal for 1,438,417 frames (45 ms app to headphones), THX
  Spatial Audio equal for all 1,438,560 frames (60 ms). The first spatial
  run differed because Brave was still streaming into openTHX during it.
- The at-your-ears meter and volume were missing on Linux (never filled);
  now measured in the output callback and read from the sink's Props. A
  NaN in it broke the status JSON and froze the app; the JSON now never
  carries nan/inf, and non-finite samples are zeroed before the device.
- A live calibration edit does not silence THX, except at distance 0: a
  speaker range of exactly 0 makes the instance output 0 within half a
  second, for good (even after the range changes back). Razer's app never
  sends 0 (its slider's 0 is 0.0001); openTHX's "all speakers" slider did.
  The app now sends 0.0001 and the engine turns any range <= 0 into 0.0001
  before THX (fix_zero_ranges). engine/test_live_edit.cpp RANGE=0 shows it.
  (An earlier test edited to 0.26 only, and blamed the frozen app.)
- Hardening after a code review: app, profile and mode names are checked
  (safe_name: no separators, ':', '=', control characters) at the control
  port, in apps.txt and before any path is built; the Linux backend takes
  the base name of the stream's binary and a numeric pid; the icon script
  refuses paths and writes only under icons/; the protobuf parser's
  length check no longer overflows (an 11-byte blob hung it); JSON escapes
  control bytes and bad UTF-8, and the app skips lines it cannot parse;
  settings blobs over 4096 bytes are refused; the control port drops a
  connection whose first line is not JSON (a web page's HTTP request) or
  that sends 64 KB without a newline; the Linux engine refuses a DLL other
  than the analysed build (OPENTHX_ANY_DLL=1 overrides); check_setup.ps1
  installs VB-Cable only when the downloaded installer is signed by
  VB-Audio. The control port now needs a token first: the engine writes a
  random one to profiles/control.token (0600) at start and serves nothing
  until a client sends {"cmd":"auth","token":...}; a client that does not
  within 5 s is dropped. The app, openthx-ctl and the Python tools
  (tools/openthx_ctl.py) send it. The elevated THX restart is passed to
  PowerShell inline (-EncodedCommand), not as a script file in the
  user-writable folder.
