# openTHX on Linux (Arch, PipeWire): design and work plan

Status: design, 2026-10-15. Goal: leave Windows for Arch Linux and keep exactly
the THX sound openTHX produces on Windows today, bit for bit where the input
is the same.

Inputs: FINDINGS.md, research/FEATURES.md, research/MFX_RESAMPLER.md,
research/COMM_AND_MIC.md, research/THX_GLOBAL_STATE.md, engine/thx_apo.{h,cpp},
engine/app_pipes.h, engine/main_windows.cpp, engine/thx_mfx_resampler.h,
app/lib/engine.dart.

Approach ("Part 1 Option B"): Razer's RZTHXHPAPO.dll runs unchanged inside one
Wine-hosted Windows process built from the same `thx_apo.cpp`. A native Linux
engine does the PipeWire side and talks to that process over IPC.

Already done on Windows (2026-10-15): the per-instance `rand()` state fix in
`thx_apo.cpp` (section 3.5), so instance order and threads no longer change
THX's output.

---

## 1. Architecture

### 1.1 Processes

    apps (native, Flatpak, Proton/Wine games)
       | each app = one or more PipeWire Stream/Output/Audio nodes
       v
    [stream adapter: format conversion, resampling to 48 kHz, (volume, see 1.4)]
       |                                   \
       | link (as today: to default sink)    \ extra links made by openthx-engine
       v                                      v
    "openTHX" sink (null sink, 8 ch 7.1,    openthx-engine (native ELF)
     48 kHz, default sink; discards audio)    - PipeWire: tap ports per app stream,
                                                output ports to the headphones
                                              - engine core (shared with Windows):
                                                app modes, profiles, mixing, volume,
                                                fade, MFX resampler, control port 47800
                                              - ThxRemote: one per app stream
                                                    | pipes (stdin/stdout), framed
                                                    v
                                            openthx-thxhost.exe (PE64, under Wine)
                                              - thx_apo.cpp (unchanged) x N instances
                                              - RZTHXHPAPO.dll (user's own copy)
                                                    |
    headphones (ALSA/USB or bluez sink) <---- engine output ports (stereo F32)

    Flutter app (Linux GTK build) <-- TCP 127.0.0.1:47800, same JSON protocol --> engine

- **openthx-engine** (new, native): everything that talks to PipeWire, plus
  the platform-neutral engine core taken out of `main_windows.cpp`.
- **openthx-thxhost.exe** (new `main`, reused DSP host): a console PE built with
  llvm-mingw exactly like `test_offline.exe`; runs under `wine` in a private
  prefix, started and owned by the engine, exits when its stdin closes.
- **Flutter app**: same code, Linux build (`app/linux` runner exists).

### 1.2 Reuse

| Piece | Windows today | Linux |
|---|---|---|
| `engine/thx_apo.{h,cpp}` | in the engine process | unchanged source, compiled into `openthx-thxhost.exe` with the same toolchain; runs under Wine |
| `thx_mfx_resampler.h` | engine | engine (portable); `thx_mfx_table_from_dll` runs in the host and sends the 8192-float table once |
| Settings, profiles, app modes, games table, `spatial_off_*`, protobuf helpers, `status_json`, control server, block mixer, fade, volume ramp | `main_windows.cpp` | moved to `engine/core/` (portable C++17), used by both mains |
| WASAPI, process loopback, IPolicyConfig, registry import, VB-Cable | `main_windows.cpp`, `app_pipes.h` | replaced by `engine/linux/pw_backend.cpp` |
| Control protocol (JSON lines, port 47800; first line the token from profiles/control.token) | `control_server` | identical; Windows-only fields empty/false |
| `test_offline.exe` | Windows | runs unchanged under Wine (bit-exact gate, section 6) |

`AppPipe` holds a `ThxBackend` with the same calls as `ThxApo`; on Linux it is
`ThxRemote`, which forwards each call to the host.

### 1.3 Per-app streams

On PipeWire every app stream is its own node, so the engine can do **one THX
instance per app stream node**, closer to real THX than Windows process
loopback:

1. Create a null sink **openTHX** (`support.null-audio-sink`, 8 ch
   FL FR FC LFE RL RR SL SR, 48 kHz, `object.linger=false`, low
   `priority.driver`) and make it the default (`default.configured.audio.sink`
   in the `default` metadata). If the engine dies, WirePlumber moves apps to
   the headphones: sound continues unprocessed.
2. Watch the registry for `Stream/Output/Audio` nodes linked to the sink; add
   8 input ports per app to the engine's `pw_filter` and link from the app's
   output ports (an output port may feed several links). Audio arrives
   unmixed.
3. Exclude the engine's own nodes, capture streams and monitors. Apps routed
   straight to the headphones bypass openTHX (listed as "direct").
4. Channel layout must match the 7.1 cable on Windows: stereo to FL/FR with
   zeros elsewhere, so ship `stream.properties = { channelmix.upmix = false }`
   drop-ins for pipewire-pulse, client and client-rt. 7.1 order matches mask
   0x63F. Verify mono, 5.1-side and 5.1-back mapping against Windows captures
   (test L3).
5. THX instances start per stream in the same order and with the same blobs
   as `ThxApo::start`; the stream's input is buffered (up to 2 s) while its
   instance starts; close after 10 s of silence.

### 1.4 Full-level input: where PipeWire applies stream volume

Per-stream volume is applied inside the stream's own adapter, before its
output ports, so a tap sees post-volume audio (the same problem as process
loopback). Primary plan (spike S5 must confirm): audioconvert keeps
`channelVolumes` (reported) separate from `softVolumes`/`softMute` (applied).
The engine reads `channelVolumes`/`mute`, holds `softVolumes = 1.0` and
`softMute = false` via `pw_node_set_param(SPA_PARAM_Props)` (re-applied on
every Props change), and applies the volume itself after THX with the same
per-block ramp, as Windows does for real THX (`fl32(x * v)` after the effect).
THX then sees exact full-level input at every slider position (on Windows only
at 100 % and powers of two). Unequal per-channel volumes (balance): let
PipeWire apply them.

Fallback: capture after the volume and divide by it before THX, as on
Windows. PipeWire mixes in float and does not limit before the device, so no
headroom trick is needed.

### 1.5 Mixing and output

The core block mixer is unchanged (480-frame blocks, per-app volume ramp,
fade after a switch, peaks, speaker test pipe, volume mirroring from the
openTHX sink to the headphones).

- **Mode A (headphones at 48 kHz):** one graph driven by the headphones; app
  streams, null sink and engine share one clock. No drift, no FIFO trimming.
- **Mode B (44.1 kHz only):** the null sink drives a 48 kHz graph; the engine
  plays a separate 44.1 kHz `pw_stream` (`resample.disable=true`) through THX's
  MFX resampler with THX's behaviour (no rate adjustment; whole blocks dropped
  or underrun when the clocks part; research/MFX_RESAMPLER.md section 3).
  As built (M5): a second `pw_filter` with `node.force-rate`, see the M5
  result.

`default.clock.rate = 48000`; engine node `node.latency = 480/48000`.

### 1.6 Real-time path

The PipeWire quantum may not be 480, so the engine re-blocks:

1. **RT data thread:** append each app's quantum to its input ring, pull a
   quantum of mixed stereo from the output ring (silence on underrun), signal
   the worker (`eventfd`). Never waits on Wine.
2. **Worker thread** (SCHED_FIFO below PipeWire): when every active app has
   480 frames, send one `PROCESS_BATCH` to the host, wait for the reply,
   apply volumes, mix, fade, resample (Mode B), push the block.
3. **Host processing thread** (Wine): runs the batch.

The output ring is primed with one block, so a round trip has 10 ms.

---

## 2. IPC between the engine and the Wine host

### 2.1 Transport

| Option | Verdict |
|---|---|
| A. Pipes (host stdin/stdout; `ReadFile`/`WriteFile` in the host) | Phase 1: simplest; host lifetime tied to the engine; about 2 MB/s per app |
| B. POSIX shm file (`/dev/shm/openthx-<pid>`, mapped in Wine through `Z:\dev\shm\...` + `CreateFileMappingW`) + doorbell | Only if copies show up in profiles |
| D. Spin-polling sequence counters in shm | Fallback if pipe wake-ups are too slow |
| E. Winelib/unixlib host (winegcc, as yabridge) | Fallback for eventfd/futex |
| Raw futex syscalls from PE code | No (breaks under syscall user dispatch) |

Frame: `u32 'OTHX'`, `u16 type`, `u16 instance`, `u32 seq`, `u32 len`, payload.

| Type | Payload | Reply |
|---|---|---|
| HELLO | DLL path, verbose | DLL SHA-256, CPU features seen by the DLL, MXCSR, MFX table or "build differs" |
| CREATE / DESTROY | id | ok |
| SETTINGS | stream, device, comm blobs | ok |
| ENABLE | 0/1 | ok |
| START | channels, frames | ok + ms |
| PROCESS_BATCH | n x (id, 480 x ch f32) | n x (id, 480 x 2 f32) |
| LOG | THX trace lines (verbose) | |

`START` runs on a setup thread in the host so batches keep flowing (safe with
the rand-state fix).

### 2.2 Latency budget (Mode A)

Re-block up to 10 ms (0 if the quantum is 480); THX + IPC round trip target
p99.9 < 2 ms; one primed output block (10 ms); ALSA 1-2 quanta. Total about
25-35 ms, against about 30 ms for real THX and 40-60 ms for openTHX on Windows.

### 2.3 Real-time scheduling

The PipeWire data thread is SCHED_FIFO (RTKit); the worker requests RT through
`pw_thread_utils`. Wine threads are not real-time upstream: the host names its
thread (`SetThreadDescription(L"othx-rt")`), the engine finds it in
`/proc/<pid>/task/*/comm` and raises it (RTKit or `sched_setscheduler`).
Measure wineserver involvement in pipe reads. `WINEDEBUG=-all` in production.

---

## 3. What the THX DLL needs from Wine

### 3.1 Import table (llvm-objdump -p on this machine)

`RZTHXHPAPO.dll`, 7,599,096 bytes, SHA-256 `64eebc3c...`, PE32+, no delay
imports; exports `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`,
`DllUnregisterServer`.

| DLL | Use | Notes |
|---|---|---|
| KERNEL32 | static MSVC CRT, threads, events, critical sections, QPC, TLS/FLS, LoadLibraryExW | all in Wine; two events hooked |
| USER32 | `CharNextW`, `UnregisterClassW` | ATL registration only |
| ADVAPI32 | registry, `Event*` (TraceLogging) | `RegQueryValueExW` and `EventWriteTransfer` hooked |
| ole32 | `CoInitializeEx`, `CoCreateInstance`, `CoTaskMem*`, `PropVariantClear`, GUID strings | `CoCreateInstance` hooked |
| OLEAUT32 | BSTR, type library (registration path) | not used for processing |

The CRT and Intel IPP are statically linked: the DLL is the only file to copy.

### 3.2 Registry

The DLL reads `Software\RAZER\THX Spatial\Settings` (EnableLogging, hooked)
and `...\Settings\HP` (probably the MFX route device). Missing keys behave
like a Windows install without logging. Spike S2 traces all keys
(`WINEDEBUG=+reg`).

### 3.3 COM

`CoCreateInstance(CLSID_RzThxSrvHPStreamAPO)` is answered by the stand-in;
others pass to Wine. The DLL also holds MMDeviceEnumerator/IAudioClient GUIDs
(MFX path, not instantiated by openTHX). S2 lists what the SFX actually
creates (`WINEDEBUG=+ole`).

### 3.4 CPU and floating point

IPP picks its code path with cpuid/xgetbv, which Wine passes through; Linux
enables AVX state. Same PC, same path; HELLO reports what the DLL sees. Both
Windows and Wine start threads with MXCSR 0x1F80; the spike logs it.

### 3.5 Threads and state

The APO's parameter thread waits on the private event and calls the stand-in;
a normal Win32 thread under Wine. THX's reverb permutations come from the
calling thread's static-CRT `rand()` state; `thx_apo.cpp` now keeps a state
per instance (research/THX_GLOBAL_STATE.md), so the host may use a separate
setup thread and parallel processing threads.

### 3.6 Wine setup

Arch `wine` or `wine-staging`, 64-bit, private prefix
`~/.local/share/openthx/wine` created with
`WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i`; `HKCU\Software\Wine\Drivers`
`Audio=""` and `Graphics="null"`. No winetricks or native overrides. The DLL
goes to `drive_c/windows/system32/RZTHXHPAPO.dll` (the path `test_offline.exe`
uses). Run `WINEPREFIX=... WINEDEBUG=-all wine openthx-thxhost.exe`.

### 3.7 Spike tests (milestone 0)

| # | Question | How |
|---|---|---|
| S1 | Bit-identical `APOProcess` under Wine? | WSL2 + Wine on this PC: run `test_offline.exe`/`test_multi.exe` with the same inputs and blobs, compare SHA-256 with Windows (also OPENTHX_SECOND, OPENTHX_DSP_OFF, OPENTHX_REALTIME) |
| S2 | Registry keys, CLSIDs, files touched | `WINEDEBUG=+reg,+ole,+file,+loaddll` |
| S3 | `APOProcess` and start time per instance | timing in the host vs Windows |
| S4 | Pipe round-trip latency/jitter through Wine; RT for Wine threads | 15 KiB ping-pong every 10 ms for 10 min |
| S5 | `softVolumes` held at 1; tap bit-exact; upmix off; mono/5.1 mapping | `pw-cli`/`pw-dump` scripts, `pw-cat` known files |
| S6 | App names (native, Flatpak, Proton) | `pw-dump` properties, `/proc/<pid>/cmdline` |

S1 decides the approach. If it fails, fall back to measured impulse responses
(FINDINGS "Replication options"), not more Wine work.

---

## 4. Settings, app identification, Flutter app

- Profiles (`device.pb`, `comm.pb`, `spatial.pb`, `apps/*.pb`, `apps.txt`,
  `games.txt`, `output.txt`, presets) are platform-neutral: copy `profiles/`.
  The live Razer profiles read a snapshot written on Windows by a new
  `openthx-engine --export-razer <dir>` before leaving.
- App identity per stream node: for Wine/Proton loaders, the basename of the
  first argument in `/proc/<pid>/cmdline` (the Windows exe), so `games.txt`
  and imported modes work unchanged; else `application.process.binary`
  mapped through `profiles/linux_aliases.txt` (`spotify=Spotify.exe`,
  `firefox=firefox.exe`, `tidal-hifi=TIDAL.exe`, ...). Title:
  `application.name`. Flatpak may hide the pid: fall back to
  `application.name` / portal app id.
- Control protocol on Linux: `mode` openthx/bypass/other (never thx),
  `thx_available` false, `outputs` = real `Audio/Sink` nodes,
  `cable_channels` 8, `set_mode` sets the default sink, `import_razer` reads
  the snapshot.
- Flutter: Linux texts for engine failures; `startsWithWindows` gets a
  `systemd --user` branch (`openthx-engine.service`, `After=pipewire.service`,
  `Restart=on-failure`); Windows-only panels already gated. Install to a
  user folder (`~/.local/opt/openthx/{engine,profiles,app}`).

## 5. Legal and practical

Nothing of Razer's is in openTHX. `tools/linux_setup.sh` takes the user's own
`RZTHXHPAPO.dll`, checks its SHA-256 against the analysed build (thx_apo.cpp
depends on its IAT and offsets) and installs it into the private prefix.
HRTF and MFX tables, preset blobs and captures are Razer/THX data: personal
use only, never published. Before wiping Windows, collect the DLL and hash,
`profiles/`, the Razer snapshot and `reg export` of
`HKLM\Software\RAZER\THX Spatial`, the Windows reference renders (section 6),
`captures/`, and the daily profile and app modes.

## 6. Verification plan

Make the Windows references before Windows is gone.

| Level | Test | Pass |
|---|---|---|
| L0 | `test_offline.exe`/`test_multi.exe` under Wine vs Windows: ab_matrix signal set, every mode (stereo, spatial, IMM/COM, DSP off, spatial off), first/second/later instances | SHA-256 equal |
| L1 | Native `test_offline_remote` driving the Wine host | equal to L0 |
| L2 | Windows `OPENTHX_DUMP` session through the Linux mixer vs Windows engine output | bit-identical (`OPENTHX_NO_FADE=1`) |
| L3 | PipeWire input parity (`pw-cat` with `application.process.binary`), stereo/mono/5.1/7.1/44.1 kHz | equal to the source; channel map as on Windows |
| L4 | Live Mode A: `pw-record` of the headphone monitor vs Windows offline render | bit-identical after alignment |
| L5 | Live Mode B vs Windows MFX path | bit-identical content |
| L6 | 2 h multi-app endurance | 0 underruns at idle |
| L7 | Listening check vs Windows recordings | no audible difference |

New tools: `tools/ab_linux.py` (L3/L4), `tools/make_reference.py` (L0 renders
and dumps on Windows).

## 7. Milestones

| # | Milestone | Effort |
|---|---|---|
| M0 | Spikes S1-S6 (S1-S3 in WSL2 + Wine on this PC) - go/no-go | 2-3 days |
| M1 | On Windows: split `main_windows.cpp` into `engine/core/` + Windows backend, `ThxBackend`, `--export-razer`, reference set (rand-state fix done) | 4-5 days |
| M2 | Wine host and IPC; L0, L1 | 3-4 days |
| M3 | PipeWire backend, Mode A; L2, L3 | 7-9 days |
| M4 | Live tuning (RT, latency, xruns); L4, L6 | 3-4 days |
| M5 | Mode B (44.1 kHz); L5 | 2-3 days |
| M6 | Flutter on Linux, systemd autostart, snapshot import | 2-3 days |
| M7 | Setup script and docs; L7 | 2 days |

About 25-33 working days. M0 and M1 should be done while still on Windows.

Main risks: (1) THX under Wine (load, parameter thread, registry/COM calls,
bit-exactness) - S1/S2; (2) unmixed full-level per-app input from PipeWire
with Windows' channel layout - S5/S6, with the divide method as fallback;
(3) real-time behaviour across the Wine boundary - S3/S4, with spin-polling or
a winelib host as fallback.

---

## Result of spike S1 (2026-10-15): PASS

Arch Linux in WSL2 on the same PC, `wine-11.19` from Arch multilib, fresh
prefix, no overrides beyond `mscoree,mshtml=`. The unchanged Windows
`test_offline.exe` with the user's `RZTHXHPAPO.dll` copied into the prefix's
system32 produced **byte-identical output** to Windows (SHA-256) in all
seven cases: spatial 8 ch, device-only loud stereo, 7.1, RDR2 game mode,
second instance (rand-state fix), DSP off, real-time paced. Processing ran
about 10x faster than real time per instance (17 s of audio in 1.6 s,
spatial). Kit: `tools/wine_s1/` (cases and runner; inputs, DLL and Windows
reference hashes are made locally, see FINDINGS).

## Result of milestone M1 (2026-10-16): done

`engine/main_windows.cpp` is split into:

- `engine/core/` (portable C++17, no Windows headers outside `#ifdef _WIN32`
  in `util.cpp` and `control.cpp`): `engine.{h,cpp}` (settings selection per
  app, following apps, speaker test, block mixer, fade, volume ramp; the
  `AudioBackend` interface and the `AppPipe` base), `thx_backend.h`
  (`ThxBackend`, the calls of `ThxApo`), `control.{h,cpp}` (status JSON and
  the control server), `settings.{h,cpp}` (state, `apps.txt`, `games.txt`,
  app modes, Razer import), `razer.{h,cpp}` (`RazerSource`, the snapshot
  reader and writer, protobuf field helpers), `razer_presets.h` (now with
  `spatial_off_*`), `util.{h,cpp}`.
- `engine/windows/`: `main.cpp` (WASAPI, the loop, default device,
  headphone meter, Razer registry and helper, `ThxLocal`, `WindowsAudio`)
  and `app_pipes.h` (process loopback, `CapturePipe`).

The Windows loop calls the core in the same order as before. A Linux main
calls the same `Engine` steps from its worker thread (section 1.6).

`openthx-engine --export-razer <dir>` writes the Razer snapshot
(`Devices/HP_22AD.pb`, `Devices/COM_22AD.pb`, `Apps/<exe>.pb`, trimmed as
openTHX reads them) and checks it by reading it back; `RazerSnapshot` reads
it on Linux.

Reference set: `tools/make_reference.py` builds a self-contained kit in
`captures/reference/` (programs, DLL, inputs, settings, `cases.txt` in the
`tools/wine_s1` format, `ref/hashes.txt`): 6 signals x (crisp, stereo,
spatial, IMM, COM, SPATIAL OFF, DSP off, second instance, probe) with
`test_offline.exe` and 4 interleaved instances with `test_multi.exe`, 78
SHA-256 in all, reproducible. Second, probed and later instances hash equal
to the first. `--live` adds Game71.exe recordings through the engine in
Stereo and THX Spatial Audio with `OPENTHX_DUMP` per-app dumps (L2/L4).

No behaviour change on Windows: `tools/ab_real.py` with the engine alone
(`OPENTHX_NO_FADE=1`) before and after the split: Game71.exe Stereo and
Crisp bit-identical to real THX (-400 dB in every window), Spotify.exe THX
Spatial Audio -38.5 dB before, -38.2 and -37.3 dB after (THX's own
randomness). `test_presets.exe` passes.

## Result of milestone M2 (2026-10-16): done

- `engine/core/thx_ipc.h`: the frame and message types of section 2.1
  (HELLO, CREATE, DESTROY, SETTINGS, ENABLE, START, STOP, PROCESS_BATCH).
  Every request gets a reply with the same seq and an int32 status.
- `engine/wine/thxhost.cpp` -> `engine/openthx-thxhost.exe` (built by
  `engine/build.cmd` with llvm-mingw, like `test_offline.exe`): `ThxApo`
  unchanged, one per instance id, requests on stdin, replies on stdout, exits
  when stdin closes. HELLO reports the DLL's SHA-256, MXCSR, cpuid and XCR0
  as the DLL sees them (in WSL2: `64eebc3c...`, MXCSR 0x1F80, XCR0 7). Its
  thread is named `othx-rt` for section 2.3.
- `engine/linux/thx_remote.{h,cpp}`: `ThxHost` starts `wine
  openthx-thxhost.exe` with pipes and makes the calls; `ThxRemote` is the
  `ThxBackend` for one instance; `ThxHost::process_batch` sends all
  instances' blocks of a period in one round trip.
- `engine/linux/test_offline_remote` (`engine/linux/build.sh`, g++): the L1
  tool, with the arguments and switches of `test_offline.exe` and, with
  `--multi`, of `test_multi.exe`.
- `tools/wine_m2/run_l0_l1.sh <kit>`: runs L0 and L1 on a kit and compares
  with the Windows hashes.

Simpler than section 2.1, for now:
- START runs on the host's one thread and the client waits for it. A setup
  thread only pays off once the M3 worker keeps sending batches while an app
  starts.
- No LOG message: the host's stderr (THX's trace with verbose) goes straight
  to the engine's stderr.
- HELLO does not send the MFX table yet (Mode B, M5).

Results in Arch WSL2 (wine-11.19), host built from this commit:

| Kit | L0 (Windows exes under Wine) | L1 (native client + Wine host) |
|---|---|---|
| S1 kit (7 cases) | 7/7 byte-identical | 7/7 byte-identical |
| M1 reference set (54 `test_offline` + 6 x 4 `test_multi`) | 78/78 | 78/78 |

Latency (L1, unpaced unless noted; round trip = request written to reply
read, THX processing included):

| Case | p50 | p99 | p99.9 | max |
|---|---|---|---|---|
| DSP off, 2-8 ch (IPC floor) | 36-43 us | 70-91 us | 99-171 us | 171 us |
| Crisp, 2-8 ch | 170-193 us | 236-311 us | 331-406 us | 406 us |
| Spatial, 2 ch | 409 us | 734 us | 1.09 ms | 1.09 ms |
| Spatial, 8 ch (7.1) | 665-734 us | 919-1041 us | 1.2-1.7 ms | 4.0 ms (once) |
| Spatial 2 ch, paced 10 ms (S1 `paced`) | 607 us | 741 us | 771 us | 771 us |
| 4 instances in one batch, 2 ch | 1.35 ms | 2.05 ms | 2.39 ms | 2.39 ms |
| 4 instances in one batch, 8 ch | 2.31 ms | 3.02 ms | 3.54 ms | 3.54 ms |

- THX start (START, measured in the host): 6-35 ms per instance, median 24.
- Host start with HELLO: about 0.1 s with wineserver running, 1.5 s cold.
- L0 wall time per run (Wine start included): 0.2-2.3 s, as in S1.

One instance meets the p99.9 < 2 ms target of section 2.2 with room; the IPC
itself costs under 0.2 ms. Four instances processed one after another in the
host do not (2.4-3.5 ms); THX's own processing dominates, so M4 should
process the instances of a batch on parallel host threads (safe with the
per-instance rand state). WSL2 is not a real-time system: repeat on the Arch
machine with RT scheduling in M4.

No change on Windows: `engine/build.cmd` only adds the host; the engine,
`test_offline.exe` and `test_multi.exe` sources are untouched;
`test_presets.exe` passes.

## Result of milestone M3 (2026-10-16): Mode A done, L2 and L3 pass in WSL2

- `engine/linux/pw_backend.{h,cpp}` (`PwAudio`, the `AudioBackend`):
  sections 1.3-1.6 as planned. The null sink `openthx` ("openTHX", 8 ch
  FL FR FC LFE RL RR SL SR, 48 kHz, `object.linger=false`,
  `priority.driver=1`) becomes `default.configured.audio.sink`; on exit the
  default goes back to the headphones. The `openthx-engine` `pw_filter` (no
  media.class, `node.autoconnect=false`, `node.latency=480/48000`,
  `RT_PROCESS`) has two output ports linked to the headphones and gets 8
  input ports per `Stream/Output/Audio` node linked to the sink, linked from
  the app's output ports by `audio.channel`. The engine makes and drops these
  links itself (link-factory) from the registry. One THX instance per app
  stream: an `AppSession`'s pid is the stream's node id on Linux.
- `engine/linux/tap.{h,cpp}`: the lock-free rings between the data thread and
  the worker (2 s per app while THX starts, 0.5 s of output) and `TapPipe`.
  The data thread only copies: each app's quantum into its ring (only while
  its node runs, plus 1 s of silence once it stops, `Tap::tail`; a paused
  app's pipe then closes after 10 s as on Windows), a
  quantum of the mix out (one 480 block primed; over 100 ms queued is trimmed
  as on Windows), and an eventfd to wake the worker.
- `engine/linux/main.cpp` -> `engine/linux/openthx-engine`: starts the Wine
  host, then the core's steps on the worker thread in the Windows order;
  `--profiles --profile --out --port --thxhost --dll --razer --verbose`
  (`--out`: node.name or part of the description; default `output.txt`, else
  the default output). Control protocol unchanged. Logs underruns and
  glitches when they change, and a graph rate other than 48 kHz.
- App names (section 4): `application.process.binary` ending in `.exe` is
  used as is; for Wine/Proton (`wine*`, `*preloader`) the first `.exe`
  argument in `/proc/<pid>/cmdline`; else `profiles/linux_aliases.txt`
  (`binary=Exe.exe`), the binary, `application.name`.
- Volume (1.4, spike S5): while a stream plays into openTHX (from its first
  link, before its THX pipe exists) its `softVolumes` are held at 1 and
  `softMute` off; the engine applies `channelVolumes` (0 when muted) after
  THX with the core's ramp. **Finding:** a stream reports
  `softVolumes = 1.0` while it applies `channelVolumes` (it never had its own
  soft volume), so the reported value cannot show whether the hold is in
  place; the engine sends the hold whenever `channelVolumes` or `mute`
  change. An explicit `softVolumes` does take effect (checked with `pw-cli`
  on its own). 200 ms after a stream leaves openTHX (moved to another
  output) its own volume is given back. Unequal channel volumes (balance)
  are left to the stream. openTHX's sink volume (the system volume) scales
  the mix in the engine instead of being mirrored onto the headphones'
  device volume as on Windows; it is 1.0 (bit-exact) by default.
- `engine/linux/conf/openthx-upmix.conf`: `channelmix.upmix = false` for
  `client.conf.d/` and `pipewire-pulse.conf.d/`, so stereo reaches THX as
  stereo (section 1.3 point 4).
- Tests: `engine/linux/test_l2` (L2 harness: tap ring, core, Wine host),
  `engine/linux/test_pw` (player/recorder in place of `pw-cat`/`pw-record`:
  raw f32, exact channel positions, `application.process.binary`,
  `state.restore-props=false` so WirePlumber does not carry volumes between
  tests), `tools/linux_m3/run_l2.sh`, `run_l3.sh`, `l3_compare.py`.

Results in Arch WSL2 (wine-11.19, PipeWire 1.6.9, WirePlumber 0.5.18; no
sound card, so a 2-channel null sink `test-hp` with `priority.driver=2000`
stands in for the headphones):

| Test | Result |
|---|---|
| L2: the 12 Windows `OPENTHX_DUMP` sessions of `make_reference.py --live` (6 signals x Stereo, THX Spatial Audio; 2 and 8 ch) through the Linux path, quanta 128/256/333/480/1024/2048 | 72/72 byte-identical to the Windows engine's mix |
| L3 input: loud noise, quiet music, transients, mono (L=R), silence/reset, 7.1, as Game71.exe | 6/6 THX input = source, and = the Windows engine's dump of the same signal |
| L3 layouts Windows has no capture of: 1-ch mono, 5.1 side, 5.1 back | mono to FL+FR at full level; 5.1 side to FL FR FC LFE . . SL SR; 5.1 back to FL FR FC LFE RL RR . . (the 0x63F cable's positions) |
| L3 app volume 0.5 (and 0.25 by hand) | THX input = full-level source for the whole stream; headphones = THX output x volume, byte for byte |
| L3 two apps at once (stereo + 7.1) | one THX instance each, each gets only its own audio |
| L3 app moved to the headphones while playing | its own volume is back (softVolumes = channelVolumes) |
| Live output (L4-style, every case above) | the stand-in headphones get exactly the THX output as mixed (0 + x * volume), contiguous, no lost audio |
| 44.1 kHz app | resampled by PipeWire to 48 kHz before openTHX (486k frames for 480k); not bit-exact by nature |
| M2 L1 regression (S1 kit) | 7/7 |

L2 detail: the Windows engine's mix of one app at full volume is
`0 + x * 1`, which turns THX's `-0.0` into `+0.0`; the reference is the
dumped THX output put through that, not the raw dump (14 such samples in
one stereo session, none in spatial).

Live output against the Windows engine's output (true L4) is not comparable
yet: THX works in 480-frame blocks, and the test signals started at frame
128-416 of the first block here against 64 on Windows. L4 needs playback
aligned to THX's blocks (M4).

Known, for M4:
- One underrun per app start, in silence before its first sound: the worker
  blocks on THX's START (6-35 ms) with one 10 ms block primed. Section 2.1's
  START on a setup thread in the host fixes it.
- The core's mixer calls THX per app, one IPC round trip each, not one
  `PROCESS_BATCH` per period (M2 measured 4 instances serially over the 2 ms
  target either way; batching and parallel host threads go together in M4).
- When an app changes its volume while playing, THX gets the stream's new
  soft volume for the moments until the hold is sent again (one Props round
  trip); the engine applies the new volume too.
- Audio an app plays before the engine's links to it exist (its first
  milliseconds) reaches only the null sink. Not seen in the tests.
- With the default output set to anything but openTHX, mode is "other" and
  the core stops processing, also for apps routed to openTHX by hand.

Only on a real Arch install with the headphones: a real device driving the
graph at 48 kHz (BT A2DP may run at 44.1 kHz: Mode B, M5), RT scheduling
(rtkit) and xruns, latency, pipewire-pulse apps (Spotify, TIDAL, browsers):
the upmix drop-in and the volume hold for pulse streams (pipewire-pulse is
not installed in WSL), Flatpak and Proton app names, the system volume keys,
L4 aligned, L6, listening.

WSL2 test setup (kept): `pipewire` and `wireplumber` installed from the Arch
repos (approved), run as root with `systemd-run --user --unit=othx-pipewire
pipewire` and `--unit=othx-wireplumber wireplumber` (the packaged user units
refuse root), `openthx-upmix.conf` in `~/.config/pipewire/client.conf.d/`,
`test-hp` created by `run_l3.sh`.

Windows unchanged: no core or Windows source changed; `engine/build.cmd`
builds (engine linked to a scratch path while the live engine runs) and
`test_presets.exe` passes.

## Result of milestone M6 (2026-10-16): app side done, needs the M3 engine and Arch to verify

- `app/lib/engine.dart`: on Linux the app finds the engine at
  `<root>/engine/openthx-engine` (install layout) or
  `<root>/engine/linux/openthx-engine` (build tree, where the engine finds
  `engine/openthx-thxhost.exe`), with root found by walking up from the app,
  `OPENTHX_ROOT`, or `~/.local/opt/openthx`; `OPENTHX_ENGINE` overrides the
  binary. It starts it with `--profiles profiles [--out <output.txt>]` (no
  `--managed`, which the Linux engine rejects), `WINEPREFIX` defaulting to
  `~/.local/share/openthx/wine` and `WINEDEBUG=-all`. When the systemd unit is
  enabled the app runs `systemctl --user start openthx-engine.service`
  instead of spawning, so there is never a second engine. After a lost
  connection the Linux app always starts the engine again (it never
  relaunches itself; starting the unit again is harmless). Same control
  protocol on 127.0.0.1:47800.
- STARTS AT LOGIN (the Windows Run-entry button) on Linux writes
  `~/.config/systemd/user/openthx-engine.service` for the app's folder and
  enables it; off disables it and leaves the running engine alone, as on
  Windows. `packaging/linux/openthx-engine.service` is the same unit for
  `~/.local/opt/openthx` (`After=pipewire.service`, `Restart=on-failure`).
- `app/lib/main.dart`: Linux texts for the output line, the IN meter and
  engine failures (PipeWire, Wine, `journalctl --user -u openthx-engine`);
  REAL THX, restart THX and the 7.1 cable panel stay Windows only.
- Snapshot import: `packaging/windows/export_for_linux.ps1` (run on Windows
  with Razer THX installed) copies `profiles/` and writes the Razer snapshot to
  `profiles/razer` with `openthx-engine --export-razer` (tested: 29 blobs, 27
  apps). `packaging/linux/import_windows.sh <folder>` puts them into
  `~/.local/opt/openthx/profiles` (old folder kept as `profiles.bak-<date>`,
  `output.txt` renamed to `output.windows.txt` since Windows device names do
  not match PipeWire's); the engine's default `--razer` is `profiles/razer`,
  so IMPORT FROM RAZER THX reads it. Tested in Arch WSL2.
- `packaging/linux/openthx.desktop`: launcher for `~/.local/opt/openthx/app`.
- Windows unchanged: `flutter build windows` builds, `flutter test` passes,
  the built app connects to the running engine without starting another.

Not verified yet (no Flutter, clang, cmake or ninja in Arch WSL2; nothing
installed): `flutter build linux`; the app starting and controlling the M3
engine; the unit under a real `systemd --user` session with PipeWire; the
engine reading the imported snapshot. Open for M7: the install layout
(`engine/openthx-engine` needs `openthx-thxhost.exe` one folder up, at
`<root>/openthx-thxhost.exe`, or an explicit `--thxhost`).

## Result of milestone M4 (2026-10-16): RT, latency, xruns tuned; L4 8/8 in WSL2, L6 not run

Changes:
- Host (`engine/wine/thxhost.cpp`): a setup thread (`othx-setup`) runs
  CREATE, DESTROY, SETTINGS, ENABLE, START and STOP in order; the main
  thread (`othx-rt`) runs HELLO and PROCESS_BATCH, so an app whose THX
  starts no longer holds up the others. HELLO loads the DLL (a probe
  instance, as the Windows engine does), so the first app does not wait
  82 ms for it. THX's own threads are created on the setup thread and
  inherit its name, so only the processing thread is `othx-rt`.
- `ThxApo::poll_ms` (default 10, Windows unchanged): how often `start()`
  checks that THX read its settings. The host uses 1 ms: START 25 ms -> 9 ms
  median, same output (SHA-256 equal).
- Engine IPC (`engine/linux/thx_remote.*`): `ThxHost::async` (set by the
  engine, not by the offline tests): instance requests are sent without
  waiting; replies are matched by seq. Until START's reply is in, an app's
  blocks wait in `ThxRemote` and silence comes out; then they play in order,
  so that app (only) is late by 1-3 blocks (10-30 ms) for the rest of its
  stream. The worker never blocks on THX setup.
- Real time (section 2.3): the worker gets SCHED_FIFO one below PipeWire's
  data thread through PipeWire's RT module (`spa_thread_utils`, so RTKit
  works for it); the host's `othx-rt` thread gets the same with
  `sched_setscheduler` (needs CAP_SYS_NICE or RLIMIT_RTPRIO: the
  `realtime` group, realtime-privileges package; RTKit is not asked for
  the Wine thread). WSL2 as root: data thread 83, worker 82, host 82.
  `WINEDEBUG=-all` is set unless given.
- Block grid (`Tap::next`, `Engine::lockstep`): the core waited up to 30 ms
  for an app that was short of a block, which on Linux only starved the
  output (one underrun at every app start and stop: the new app's blocks
  were up to a block out of phase with the others'). Now the data thread
  puts every tap on one 480-frame grid of the graph clock
  (`clock.position`): an app's first audio, or audio after a pause, gets up
  to 479 frames of silence first. All apps' blocks then fill in the same
  cycle and the core (with `lockstep`, Linux only; Windows unchanged) never
  waits. An app that starts its sound on the grid gives THX the blocks
  test_offline gives it.
- Tail (`Tap::tail`): a tap was read only while its
  node ran. A player whose node goes idle at once at a song change (TIDAL:
  44 ms after "next", running again 510 ms later with silence first) left
  the end of the old song in the pipeline: the last partial block, the
  blocks that waited for THX's start (`ThxRemote::waiting_`, 20 ms here)
  and THX's tail. They played when the node ran again, as a burst of
  the old song (about 20 ms at full level, decaying over 250 ms) in the
  silence before the next one. Now the data thread queues 1 s of silence
  behind a node that stops, so that audio plays out where it belongs (0.5 s
  in 0.5.5: as long as TIDAL's idle gap, so the output queue was part
  drained or run dry just before the next song, on some skips).
  A stream that closes (its pipe goes within 50 ms) left the same audio in
  its parked THX instance, mostly the blocks that waited for the instance's
  start (`ThxRemote::waiting_`); the app's next stream played it with its
  first sound. A parked instance now gets 0.5 s of silence, unheard, before
  it is taken back (`AudioBackend::parked_flush_blocks`, Linux only); a
  stream that comes back sooner gets a new instance.
- Output delay (`PwAudio::spare`, `over_cushion`; test_queue): before the tail every
  skip ran the output queue dry, and it was built again at the 80 ms
  cushion. With the queue fed through the gap, what it gained stayed: on
  0.5.5 the delay from an app's stream to the headphones grew from about
  120 ms to 233 ms in 20 minutes of skips (one step of 992 frames seen at a
  song change where the graph skipped the engine for one cycle, a quantum
  of zeros at the output), towards the 200 ms trim, which cuts audio. Now
  the worker does not queue a mixed block below -80 dB while more than the
  cushion (plus a block and a quantum) is queued: the queue comes back to
  the cushion in every silence, and nothing that can be heard is left out.
- Output rebuilds (`PwAudio::close_output`): a switch from Mode A to Mode B
  removes the engine filter's two output ports, but they stayed in `ports_`
  until their `global_remove`, and the `reconcile` in `open_output`'s sync
  linked one of them first (`link-factory: unknown output port N (Invalid
  argument)`, on every A -> B switch). The dropped output's ports are now
  forgotten at once: 0 errors in 10 switches (was 3 in 3).
- Stuck node (`StuckWatch`, `stuck.h`, `PwAudio::stuck_node`; test_stuck):
  after Px7 S3 headphones dropped at 44.1 kHz and came back at 48 kHz, the
  engine rebuilt its output (Mode B -> A) and PipeWire left the engine's
  node in its error state (`error changing node state: Invalid argument`):
  apps played into openTHX and nothing reached the headphones until the
  engine was restarted by hand, though the engine itself ran on. The engine
  now binds its own nodes (its filter, and the output filter in Mode B) for
  their state, logs one entering or leaving the error state, and when one
  stays there for 1 s the worker quits through the normal stop (the default
  output goes back to the headphones) with exit code 1, which the unit's
  `Restart=on-failure` restarts 2 s later. A node passing through the error
  state during a switch is not stuck. `OPENTHX_TEST_STUCK=<ms>` makes the
  engine's filter count as in error from <ms> after start, to test that
  path (checked live: exit 1, one restart, playing to the Px7 again).
- `OPENTHX_STATS=<s>`: the worker's time per wake-up (p50/p99/p99.9/max)
  and the mix queued for the data thread (the engine's output latency).
- Tests: `tools/linux_m4/run_l4.sh` (L4), `l4_compare.py`,
  `make_l4_refs.py` (Windows: the signals without their 100 leading silent
  blocks, `captures/reference/l4/`, rendered by the kit's test_offline.exe
  with the real DLL, THX Spatial Audio and crisp). `test_pw play --align
  480` starts the file on the grid after 1 s of silence (it reads the
  driver's `spa_io_position`; `pw_time.ticks` is not the graph position);
  both test_pw modes print the graph position of their first frame.

Results in Arch WSL2 (as M3; quantum 256, the stand-in headphones drive):

| Test | Result |
|---|---|
| L1 (S1 kit, M1 set) with the setup thread, preload, 1 ms polling | 7/7, 78/78 byte-identical |
| L2 (quanta 128, 256, 333, 480, 1024, 2048) | 72/72 with the kit's device and comm settings. run_l2.sh now copies them: the Windows engine had rewritten profiles/device.pb and comm.pb since the dumps, which made the 8-channel spatial session differ |
| L3 | 27/27. Fixed: the two-apps check counts pipes in the engine log (PipeWire reuses node ids, so dumps got overwritten); the Windows-engine comparison picks the Stereo session, the mode Game71.exe plays in. One of two runs after a WSL2 restart lost a quantum in an app's input (the skipped quantum below) |
| L4: 6 signals in THX Spatial Audio, 2 in crisp, vs the native Windows render | 8/8 bit-identical for the whole render. The earlier silence_reset spatial and loud_noise crisp failures were intermittent (passing in 3-4 of 6 reruns; loud_noise crisp alone 4/4). In a failing loud_noise crisp run THX's input equalled the source and THX's output the Windows render exactly, and the recording missed 512 frames (two quanta) mid-stream with 0 engine underruns: a drop between the engine's output port and the recorder in the WSL2 graph |
| Latency, app buffer to headphones (graph frames, L4) | 38-59 ms (1824-2848 frames); the graph alone (stream straight to the headphones) 5.3 ms (one quantum) |
| Engine output queue (OPENTHX_STATS) | 12.7-29 ms; worker p99.9 0.5-2.8 ms, max 2.84 ms |
| Underruns / glitches through app start, stop, two apps | 0 / 0 (before: one underrun per app start and per app stop) |
| THX START seen by an app | 9-31 ms, 1-3 blocks waited |

The latency is above section 2.2's 25-35 ms: the output queue keeps one
primed block plus up to a block of grid (12-25 ms), the app's re-block
waits up to 10 ms, and an app is a further 10-30 ms late after its THX
start. Lowering the priming is possible once a real RT machine shows the
worker's margins (p99.9 is under 3 ms of a 5.3 ms quantum here).

Latency levers measured: the output queue is at its minimum for 480-frame
blocks on a 256-frame quantum (a block plus a quantum, 736 frames, against
704 needed with an instant worker), so it is no lever without underruns.
The clear lever is the 10-30 ms an app waits for its THX start: starting
THX early (2 channels, 480 frames, once the app's settings arrive) and
idling until its first block is bit-identical offline (spatial and crisp,
0.3 s and 1.5 s idle, SHA-256 equal to the Windows render), and a host with
that pre-start passed L1 7/7 and 78/78. Not kept: an 8-channel app needs a
fresh instance after the early 2-channel one, and that path was not
verified in time. Follow-up: add it back, checked with L2 and L4 (8 ch).

Corrections to M3's notes: an app not in apps.txt plays in Stereo
(`effective_mode`), not THX Spatial Audio; run_l3.sh's Game71.exe was in
Stereo, run_l4.sh sets the modes it tests.

Open, to check on a real Arch machine:
- **Skipped quantum at app start.** In WSL2, about once per engine run
  (seen in 4 of 4 instrumented L3 runs, at the first app's pipe open, and
  once at a later app's), a tap misses exactly one quantum (256 frames)
  right after its pipe opens: the stream's node is reported not running for
  that cycle (7 such cycles counted in one run, mostly at stream ends), and
  once all 8 of its port buffers were missing. In the leading silence it
  is harmless; when it fell inside the audio (before the re-pad fix the
  re-pad also used `position % 480` instead of `(position - next) mod 480`)
  THX's input was shifted. The fix keeps the grid; the lost quantum
  remains. Suspected cause: WSL2's virtual timing and node state updates
  reaching the engine a cycle late. On real hardware: count it (log the
  taps' gaps), and if it stays, gate on the port buffers instead of the
  node state.
- Mid-stream drops in WSL2: besides the skipped tap quantum, the graph
  sometimes loses quanta between the engine's output and a recorder (L4,
  above). Neither shows as an engine underrun. On real hardware L3 and L4
  should pass every run.
- L6 (2 h multi-app endurance, 0 underruns at idle): not run (timeboxed).
- RT for the Wine thread without root (realtime group or RTKit), worker
  margins and xruns with a real driver, at the hardware's quantum; latency
  with a real device (ALSA period adds 1-2 quanta); pipewire-pulse apps.

## Result of milestone M5 (2026-10-16): Mode B done, L5 8/8 in WSL2

Mode B as THX's MFX does it on Windows: THX and the 480-frame block grid
stay on the 48 kHz side, and only the mix is resampled, toward the
headphones.

- `engine/linux/pw_backend.*`: the engine reads the headphones' rate from
  their `Format` param (else their `audio.rate` property; `--out-rate` sets
  it by hand). Not 48000: Mode B. The engine's filter then has no output
  ports and stays in openTHX's graph, which the null sink drives at 48 kHz
  (taps and grid unchanged from M4). A second filter, `openthx-output`
  ("openTHX output", 2 DSP output ports, `node.latency = 441/44100`,
  `node.rate = 1/44100`, `node.force-rate = 44100`), is linked only to the
  headphones, so it runs in their graph at their rate. **Finding:** with the
  default `default.clock.allowed-rates = [ 48000 ]` a 44.1 kHz sink's graph
  runs at 48 kHz and the sink's adapter resamples (PipeWire's resampler, not
  THX's); `node.force-rate` on a node in that graph makes it run at
  44.1 kHz (checked with pw-top: quantum 512 at 44100). `node.rate` alone
  does not. The output filter's data thread plays the mix ring with the
  same priming, trim and underrun rules as Mode A, in 441-frame blocks.
  The two graphs' clocks are not matched: as with THX's MFX, the mix runs
  short (silence, re-prime) or is trimmed when they part; nothing adjusts
  the rate.
- `engine/linux/main.cpp`: one `ThxMfxResampler` per ear, fresh at engine
  start, 480 frames in and `(int)(rate / 100.0 + 0.5)` out per mixed block,
  exactly as `engine/windows/main.cpp`; openTHX's sink volume after the
  resampler (on Windows the device volume applies after THX's MFX). Logs
  `output at 44100 Hz through THX's resampler (DLL table)`, and the
  headphones' graph rate if it is not theirs.
- The coefficient table comes from the DLL in the Wine host: new IPC
  request `MFX_TABLE` (`core/thx_ipc.h`, `wine/thxhost.cpp`, via
  `thx_mfx_table_from_dll`), `ThxHost::mfx_table`. Without it (another DLL
  build) the formula table is used (1 ulp off in places).
  `thx_mfx_resampler.h`'s Windows-only helper is now under `#ifdef _WIN32`.
- Tests: `tools/linux_m5/make_l5_refs.cpp` (Windows; build line in the
  file): THX's own MFX functions in the DLL (init, push, pull at the RVAs of
  research/MFX_RESAMPLER.md) on the 12 L4 renders as the engine mixes them
  (`0 + x * 1`), after 0..300 silent blocks, SHA-256 of each output to
  `captures/reference/l5/refs.txt`; it also runs `thx_mfx_resampler.h` with
  the DLL's table on every block and stops at any difference (none in
  12 x 301 runs). `engine/linux/test_mfx` (resample, or match a recording:
  finds the lead of silent blocks and compares frame for frame).
  `tools/linux_m5/run_l5.sh`: the 8 L4 cases, a fresh engine each (a fresh
  resampler), stand-in headphones `test-hp44` (a 44.1 kHz null sink).

The lead: the engine feeds the resampler from its first mixed block, which
is the app's pipe opening (test_pw's 1 s+ lead-in) plus THX's start wait.
The resampler's read position depends on how many blocks it has had, so the
output for the signal depends on the lead (94-101 blocks here); the match
tries every lead and the Windows hash must exist for that lead.

Results in Arch WSL2 (as M4):

| Test | Result |
|---|---|
| L5a: test_mfx with the Wine host's table vs the DLL's own MFX on Windows (SHA-256, leads 0, 42, 107, 299) | 4/4 equal |
| L5: live Mode B, 6 signals in THX Spatial Audio, 2 in crisp | 8/8 in two of three full runs: the 44.1 kHz recording holds the resampled Windows render frame for frame (whole render, 396,828-595,350 frames), and its hash is THX MFX's on Windows for that lead; 0 underruns. Third run 7/8: loud_noise crisp had 1 engine underrun (WSL2 timing) and no lead matched; alone it passed 3/3. It is the case M4 saw drop audio in WSL2 too |
| Headphones' graph | 44100 Hz in every run (no rate warning); data thread 83, worker 82, host 82 |
| L1 (M1 set) | 78/78 |
| L2, L3, L4 (Mode A regression) | L2 72/72; L3 28/28 and 27/27; L4 8/8 in the first full run, 7/8 in the second (loud_noise crisp, the intermittent M4 case; alone 3/3) |
| Windows | `engine/build.cmd` builds and `test_presets.exe` passes with the committed `engine/windows/main.cpp` (no Windows source changed) |

Not done / open:
- Real devices (headphones away), to check on Arch: a Bluetooth A2DP sink
  at 44.1 kHz (SBC/AAC) gets Mode B (its `Format` rate, read at engine
  start, while it may be suspended: if it reads 0 or 48000, `--out-rate
  44100`); a USB or analog device at 48 kHz stays Mode A; the BT graph at
  44.1 kHz with `node.force-rate` (pw-top); latency and xruns of the two
  graphs (Bluetooth adds its own buffering); drift between the null sink's
  timer and the BT clock over an hour (how often the mix trims or runs
  short; THX's MFX drops a block about every 2 h on Windows from its 16.16
  step alone); a codec switch while running (the rate is read once; the
  engine needs a restart); L7 listening against the Windows BT recordings
  (FINDINGS.md: the Px7 S3 over Bluetooth runs at 44.1 kHz).
- The trim when the clocks part drops the oldest queued audio down to two
  blocks (as the Windows engine does), not whole incoming blocks as THX's
  MFX does; neither is content, only matters for a timing-exact capture.
- L6 (endurance) still not run.
