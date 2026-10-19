# openTHX on macOS: design and work plan

Branch `macos`, started 2026-10-18 from `milestone-2` (Windows and Linux
done). Everything here reuses the Linux port (docs/LINUX_PORT.md): the
engine core, the Wine THX host and its pipe IPC, the Flutter app. What is
new is the audio backend (CoreAudio instead of PipeWire) and the packaging.

## 1. What carries over unchanged

| Part | Linux | macOS |
|---|---|---|
| THX DLL | RZTHXHPAPO.dll under Wine | same DLL, same host (engine/wine/thxhost.cpp built with mingw), Wine for macOS |
| Engine <-> host IPC | pipes, `ThxRemote` (engine/linux/thx_remote.cpp) | same, no change (POSIX) |
| Engine core | engine/core | same |
| Control port and token | 127.0.0.1:47800, profiles/control.token | same |
| Flutter app | GTK runner | macOS runner (Flutter's own); window chrome and a menu-bar item to add |
| Settings, presets, A/B tools | all | all (tools run on the Windows PC against the recorded references) |

## 2. The audio backend (the real work)

macOS has no per-process loopback like Windows' and no PipeWire graph. The
Linux shape applies: apps play into a virtual output device; the engine
reads it, runs THX per app, and plays to the headphones.

- **Virtual device.** A CoreAudio HAL plug-in (AudioServerPlugIn) named
  "openTHX", 8 channels, 48 kHz, as the VB-Cable and the PipeWire null sink
  are. Options: ship our own (Apple's sample code "SimpleAudioDriver",
  about 1500 lines of C; signed, installed under
  /Library/Audio/Plug-Ins/HAL with admin rights), or depend on BlackHole
  (MIT, 2ch/16ch builds) for the first milestones and write ours later.
  Start with BlackHole 16ch to get audio flowing; our own driver is M4.
- **Per-app identification.** CoreAudio does not tell who is playing into
  a device. Two sources: (a) macOS 14.2+ `CATap` / `AudioHardwareCreateProcessTap`
  gives per-process capture of any app's output, no virtual device needed
  at all, with the process' pid; this is the Windows-like path and the
  preferred one when the Mac runs Sonoma 14.2 or later. (b) Older macOS:
  the virtual device plus `AudioObjectPropertyProcessIsRunningOutput`
  per process gives "who is playing" but not separate streams, so all
  apps share one THX instance, as a plain Stereo device. Decision: build
  (a); support (b) only as a fallback with one instance.
- **Output.** An `AudioUnit` (kAudioUnitSubType_HALOutput) on the headphones
  at the device's rate; THX's MFX resampler path from Linux Mode B covers
  44.1 kHz devices (Bluetooth Px7).
- **Following the default device, device changes.** `kAudioHardwarePropertyDefaultOutputDevice`
  listeners, as the Windows backend polls and the Linux one subscribes.
- **Real time.** The engine's worker thread gets a time-constraint policy
  (`thread_policy_set` THREAD_TIME_CONSTRAINT_POLICY), the CoreAudio IO
  thread already is.

Files: `engine/macos/ca_backend.{h,cpp}` (AudioBackend, like
pw_backend), `engine/macos/main.cpp` (like linux/main.cpp), `engine/macos/build.sh`
(clang++, frameworks CoreAudio AudioToolbox AudioUnit CoreFoundation).

## 3. Wine on macOS

- Apple Silicon: Wine 10 (Homebrew `wine-stable`, or Gcenx's wine-crossover)
  runs x86-64 Windows programs through Rosetta 2. The host and the DLL are
  x86-64; the THX DLL needs SSE4.1/AVX? (checked on Linux: MXCSR 1F80,
  XCR0 7; Rosetta supports SSE4.2 and AVX as of macOS 15). Verify first:
  spike S1-mac = run captures/reference under Wine on the Mac and compare
  hashes, exactly as tools/wine_m2/run_l0_l1.sh does on Linux.
- Intel Mac: native, no Rosetta.
- Bit-exactness caveat: the DLL's math (Intel IPP) picks its code path by
  cpuid (docs/LINUX_PORT.md section 3). A different CPU, or Rosetta's
  feature set, can pick another path and change the last bits. Linux was
  exact because it ran on the same PC. On a Mac the honest bar is: equal
  to a Windows render made with the same IPP path, else "within the
  rounding floor" measured by the A/B tools, with the reason recorded.
- The prefix lives in ~/Library/Application Support/openthx/wine, with the
  Wine audio drivers off (the host never opens audio), as setup.sh does.

## 4. App and packaging

- Flutter macOS build (`flutter build macos`), the existing rice UI. Menu
  bar item (tray) via a small Swift addition to the runner, like the
  Windows tray. Window chrome: macOS' own traffic lights; the custom
  header stays for the tabs.
- `packaging/macos/setup.sh`: Homebrew wine, the Wine prefix with the DLL
  (SHA-256 checked), the HAL plug-in or BlackHole, a LaunchAgent
  (`~/Library/LaunchAgents/com.openthx.engine.plist`) for "start at login".
- The app bundle: openTHX.app with the engine, the host exe and the DLL
  inside Contents/Resources; unsigned, personal use ("open anyway").

## 5. Verification (same bar as Linux)

| Test | Pass |
|---|---|
| S1-mac: DLL under Wine on the Mac, the reference kit | hashes equal to Windows |
| C1: offline engine render through the Wine host (test_offline_remote built for macOS) | byte-identical |
| C2: live, music clip played by a test app into the tap, recorded off the output unit | bit-identical to the Windows render after alignment (L4's compare) |
| C3: Bluetooth Px7 at 44.1 kHz | bit-identical content (L5) |
| C4: two apps, one in Stereo one in THX Spatial Audio | each its own instance |
| C5: default-device follow, device unplug/replug | no silence beyond a switch, as the Windows test |
| C6: setup.sh on a clean user, app from the bundle | runs |

## 6. Milestones

| | What | Needs |
|---|---|---|
| M0 | Spike: Wine on the Mac runs the DLL byte-exact; CATap captures an app per pid | a Mac (any), 1 day |
| M1 | Engine builds on macOS with a stub backend; host talks over pipes; C1 | 1-2 days |
| M2 | CoreAudio backend Mode A (48 kHz): tap per app, output unit; C2, C4 | 4-6 days |
| M3 | Mode B (44.1 kHz devices), default follow; C3, C5 | 2 days |
| M4 | Own HAL plug-in only if the tap path cannot cover a case; else skip | 3 days |
| M5 | App: macOS runner, menu bar item, setup.sh, LaunchAgent, bundle; C6 | 2-3 days |

## 7. How to work without a Mac on the desk

GitHub Actions macOS runners (Apple Silicon, macOS 14/15) can build the
engine, the host (mingw via Homebrew) and the Flutter app, install Wine
with Homebrew, and run S1-mac, C1 and even C2 headless with a virtual
device. Listening tests and Bluetooth need a real Mac in hand. The plan
is: develop here, build and run the offline tests in Actions on each push
to `macos`, and do the live tests on the user's Mac when there is one.

## Result of spike M0 (2026-10-18): the DLL is byte-exact on Apple Silicon

GitHub's macOS runners (macos-14 = 14.8, macos-15 = 15.7, "Apple M2 Pro
(Virtual)"), Wine 11.18 from Gcenx's macOS_Wine_builds under Rosetta 2
(Homebrew's wine-stable cask is disabled by Gatekeeper since 2026-09), the
reference kit as the private release asset `kit-mac`, run by
.github/workflows/macos-spike.yml and tools/macos/spike_wine.sh:

| | macOS 14 | macOS 15 |
|---|---|---|
| L0: Windows test_offline.exe under Wine, 8 cases (2 signals x crisp, stereo, spatial, IMM) | 8/8 equal to Windows | 8/8 |
| L1: native test_offline_remote (clang on macOS) + openthx-thxhost.exe under Wine | 8/8 equal | 8/8 |
| Host start | 470-620 ms | same |
| What the DLL sees | SHA-256 64eebc3c, MXCSR 1f80, cpuid1.ecx 0298220f, cpuid7.ebx 0, XCR0 0 (no AVX under Rosetta) | same |

So the CPU-path worry of section 3 does not bite: with no AVX the DLL's
IPP takes its SSE path and still renders the same bits as the Windows
reference on this PC. The engine core and the Wine client compile on
macOS with two small fallbacks (pipe2, MSG_NOSIGNAL).

The per-process capture spike (tools/macos/tap_spike.swift) cannot pass on
a runner: a process tap needs the user's one-time "audio capture" consent
and there is no one to click. afplay plays to BlackHole there and the tap
reports its process as "playing to a device", so the API works; the
capture itself gets checked on the first real Mac. Plan: build M1 and M2
against the tap API, with the virtual-device fallback (BlackHole) as the
path that runners can exercise end to end.

## Result of M1/M2 so far (2026-10-19): engine live on the runners, spatial grid fixed, VM audio dead

- engine/macos (CoreAudio backend, `--capture tap|mix`) builds on macOS 14
  and 15 and ran live on GitHub's runners end to end (BlackHole 16ch as the
  virtual device, BlackHole 2ch as the headphones, ca_play / ca_record /
  c2.sh). Stereo: bit-identical to the Windows render, both runners,
  with START waited for or not. THX's own input equalled the source and
  its output the render.
- Spatial differed from the second block on. Cause: the capture's
  480-frame grid began at an arbitrary point of the device clock, 228 or
  324 frames off the offline render's blocks; Stereo is block-agnostic,
  THX Spatial Audio is not. Fixed (1ce7bb6): an app's blocks start at its
  first non-silent sample, as the Windows capture sees it. Not yet
  verified live: GitHub's macOS minutes ran out that day.
- Not the cause, each ruled out by a run: blocks queued while the host
  starts (0, 2 or 18 queued render identically offline), the async START,
  10 ms pacing (the paced offline render is exact), settings re-applied
  (none logged).
- OSX-KVM VM (macOS 14.8.9, QEMU Skylake with AVX, nested KVM under
  Hyper-V): engine and tools build; the DLL under Wine is byte-exact there
  too (L0 8/8, L1 passing, XCR0 7 so with AVX), which closes the CPU-path
  question for Intel as well. But its virtual audio never runs: BlackHole
  loops silence even for afplay, afplay never reaches "playing to a
  device", AudioQueueStart fails at times; no consent prompt ever appears.
  So no live test is possible in that VM. Homebrew refuses Intel Macs now;
  setup.sh's Wine and prefix steps work by hand (Gcenx tarball).
- Still to do: verify the grid fix live (runners once minutes allow, or a
  real Mac), the per-app tap on a real Mac with the consent click, a
  macOS branch in setup_check.dart, the engine exiting 0 on quit for the
  LaunchAgent, installers (.dmg from make_dmg.sh).
