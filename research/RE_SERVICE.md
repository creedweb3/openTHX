# RZTHXService.exe: full behaviour specification

Analysed 2026-10-16, static only. Target:
`C:\Windows\System32\RZTHXService.exe`, SHA-256
`b4ef487363d32fa8085aff077084f0bde6be8cd6974b2ab638db4f04224eaa00`
(357,104 bytes, image base `0x140000000`). Tools: a private Ghidra 12.1.4
headless run on a copy (all 1,042 functions decompiled), raw PE reads for the
vtables and constants, and a decompile of the APO's parameter thread
`RZTHXHPAPO.dll!FUN_1803b7d50` for the client side. Registry read with
PowerShell (no writes).

"Observed" claims cite a function or an address. "Inferred" is marked.

Corrections to earlier notes are collected in [section 7](#7-corrections-to-earlier-notes).

## 0. Summary of what matters for openTHX

1. **The registry blobs are twice as long as the message.** Both writers
   pass `(end - begin) * 2` as the byte count to `RegSetValueExW`
   (`FUN_140010430` for `Apps\<exe>`, `FUN_140010810` for `Devices\*`). The
   value is the n-byte message plus n bytes of adjacent heap memory. All 27
   values on this machine are exactly 2n long, with the protobuf ending at
   exactly n. At service start the loaders read the whole 2n bytes
   (`FUN_14000fd40`, `FUN_14000f8d0`), so the APO gets the garbage too until
   the blob is set again live. The APO parses with `ParseFromArray` and ignores
   the result (`FUN_18022d260` -> `FUN_18022cf40`), so every field before the
   first parse error applies. Today the garbage holds only unknown field
   numbers, so this is not audible.
2. **Association is triggered by `AudSessionStateChanged(pid, 1)`, not by
   `AudSessionCreated`.** It pairs the session with the **last** unmapped APO
   in the APO list (`FUN_14000f700`, called only from `FUN_140005a00`).
3. **A default-device change wipes the session map and nothing else**
   (`FUN_140004840` -> `FUN_14000dd80`). APOs keep their pids, session objects
   leak, and later `AudSessionStateChanged` calls for those pids are rejected
   with E_INVALIDARG. A stream that does not get a fresh
   `AudSessionCreated` + `StateChanged(1)` after the APO exists stays unmapped
   for good, and it gets device settings.
4. **openTHX can repair this as a normal user.** The service calls
   `CoInitializeSecurity` with a NULL security descriptor, so it does no
   access check (`FUN_140012380`, end). Interactive users may launch and
   activate it (AppID LaunchPermission `(A;;CCDCLCSWRP;;;IU)`). Call
   `IRzThxSrvAudSes::AudSessionCreated(pid, …)` and then
   `AudSessionStateChanged(pid, 1)`. See [4.5](#45-proposed-fix-for-openthx).
5. **`SetHPCommSettings` overwrites every session's stream blob with the comm
   bytes** (`FUN_1400031b0`). A stream that fetches afterwards parses
   `08 01 …` as `Settings` (virtualizer on, all else absent). Whether the
   Razer UI reaches this state depends on THXServiceApi's send order. That was
   not checked.
6. `GetLastParamUpdate` is only read in polling mode, and the real APO runs in
   event mode (`Needs polling = 0` in `research/traces/thx_real.xml`). For a
   mapped stream it always returns 0, because nothing writes the per-session
   tick.

---

## 1. COM surface

All five classes live in one ATL service exe. AppID
`{91B61698-B12D-483E-BE71-DF0AFC1F65BD}` has `LocalService = RzThxSrv`.
LaunchPermission is
`O:BAG:BAD:(A;;CCDCLCSWRP;;;SY)(A;;CCDCLCSWRP;;;BA)(A;;CCDCSW;;;WD)(A;;CCDCLCSWRP;;;IU)`.
It is written by `FUN_140012380`, which then calls
`CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_PKT_INTEGRITY,
RPC_C_IMP_LEVEL_IMPERSONATE, NULL, 0, NULL)`. With a NULL descriptor, COM
checks no caller access, so any local caller that can activate may call any
method. The service's own thread is MTA (`CoInitializeEx(NULL, 0)` in
`FUN_14000c7e0`).

**Locking: none.** No method takes a lock around the global containers. The
only `EnterCriticalSection` calls are in ATL and CRT code. Calls arrive on RPC
worker threads (MTA), so concurrent calls race on the maps and the deque.

| Class | CLSID | Interface | IID | vtable |
|---|---|---|---|---|
| CRzThxSrvHPStreamAPO | `{107B6B1C-F65D-4DAD-A794-6D276DEABD6E}` | IRzThxSrvHPStreamAPO | `{F9956117-ED1F-4007-BCDD-C04E4696410E}` | `0x140033d80` (second copy `0x140033e40`) |
| CRzThxSrvApp | `{E141EF06-406E-429A-940F-F4F9A398BE6F}` | IRzThxSrvApp | `{6A5234CC-0FF7-4F42-83E0-FBF0E7D3D3F4}` | `0x140034000` (copy `0x1400341a8`) |
| CRzThxSrvAudSes | `{66608BF2-EB56-45F1-A552-7CE34CDF2D2E}` | IRzThxSrvAudSes | `{3C6F02EC-7E20-4972-B45B-392976AC37ED}` | `0x140033ee0` (copy `0x140033fa8`) |
| CRzThxSrvMicModeAPO | `{95B5833E-4BC3-42F3-A89B-DBE22FBFC36F}` | IRzThxSrvMicModeAPO | `{D75C33C0-3BC9-413C-9567-D50774A18B4C}` | `0x140033a50` |
| CRzThxSrvHPModeAPO | `{AA1D1BE1-20A7-4D8A-832C-CBC936E4288B}` | IRzThxSrvHPModeAPO | `{8B1D7BC8-1BF3-4B3E-B08A-A84FC4358989}` | `0x140033c38` |
| (internal) CDeviceMonitor | — | IMMNotificationClient | — | `0x140033c68` |

Every method returns S_OK (0) unless stated otherwise.

### 1.1 IRzThxSrvHPStreamAPO (one object per APO instance; CoCreated by the SFX)

Object layout: `+0x40` app pid (`0xFFFFFFFF` = unmapped). `+0x48` session
pointer cached at the first `WaitForAppMixer`. `+0x50` QPC stamp of the first
`WaitForAppMixer` (0 = never called). `+0x58` `wchar[260]` APO id.
FinalConstruct (`FUN_1400063c0`) sets pid -1, `+0x48 = 0`, `+0x50 = 0`.

| vt | Method | Impl | Exact behaviour |
|---|---|---|---|
| +0x18 | SetAPOId(wchar[260]) | `0x1400067d0` | `wcscpy_s(this+0x58, 260, id)`. No parsing. The SFX passes its endpoint's PKEY_DYS_APO_ID, `VAD` on the THX endpoint. |
| +0x20 | WaitForAppMixer(long*) | `0x1400067f0` | **First call only** (`+0x50 == 0`): QPC into `+0x50`, logs "HP APO created and waiting for app.", **pushes `this` onto the APO deque `DAT_14004fa58`** (`FUN_1400101b0`), sets `+0x48 = DAT_14004fa10` (the most recently created session), and logs the count of APOs and of unmapped ones. Every call: `*wait = (DAT_14004fa08 != 0 && pid == -1)`. `DAT_14004fa08` is set to 1 by `CRzThxSrvAudSes` FinalConstruct (`0x140005140`, "created helper") and is never cleared. So before any helper has connected since service start the answer is always 0. |
| +0x28 | GetDSPEnabled(long*) | `0x140006950` | `*v = DAT_14004e000` (`HP\Enabled`). The `.data` default is 1. |
| +0x30 | GetRenderMode(ulong*) | `0x140002120` | `*v = DAT_14004fa0c` (set only by IRzThxSrvApp::SetRenderMode, not persisted, default 0). The SFX never calls it. |
| +0x38 | GetLastParamUpdate(uint64*) | `0x140006960` | If pid is in the session map: `*t = session+0x4a8`, which is **always 0** (zeroed in the session constructor `FUN_14000a800`, never written). Otherwise `*t = DAT_14004fa40`, the tick of the last SetHPDSPEnabled, SetRenderMode or SignalHPEvent. |
| +0x40 | NeedsUpdate(long*) | `0x140006a60` | pid == -1: 1. pid not in map: 0. Else `session+0x4b1`. **Does not clear it.** |
| +0x48 | GetStreamSettings(byte[4096], uint*) | `0x140006b60` | See [2.2](#22-stream-settings-getstreamsettings-0x140006b60). |
| +0x50 | GetDeviceSettings(byte[4096], uint*) | `0x140007000` | key = APO id. If the id is exactly 3 chars and equals `VAD` (`DAT_140036620`) and `HPVirtAudDeviceTag` (`DAT_14004fab0`) is non-empty, key = tag (`HP_22AD`). Looks the key up in the device map `DAT_14004fa80` (case-sensitive). Missing: `*n = 0`, nothing copied. Found: copies the **whole stored vector** (`*n = size`), with no 4096 check. |
| +0x58 | GetCommSettings(byte[4096], uint*) | `0x1400074e0` | Same key start (`VAD` -> tag). If the key does not contain `COM_` (searched with `FUN_140009d60`, which uses std::locale), key = `COM_` + the text after the last `_` (`_` at `DAT_140036628`). With no `_` the whole key is used. `HP_22AD` -> `COM_22AD`. Then the same map lookup and copy as above. Missing: `*n = 0`. |
| +0x60 | GetListenerOrientation(float*×3) | `0x140007a50` | yaw, pitch, roll = `DAT_14004fa18/1c/20`. These are 0 at start and set only by IRzThxSrvApp::SetListenerOrientation. |
| +0x68 | SetStreamInfo(byte[4096], uint n) | `0x140007ac0` | If pid is in the map: logs "Setting stream info for app %d", resizes `session+0x490` to n and copies. No size check, no parsing. Unmapped: ignored. |
| +0x70 | ShouldProcessStream(long*) | `0x140007ce0` | pid == 0: 0. pid not in map (including -1): 1. Else `session+0x4b0`. |
| +0x78 | SignalStreamInfoEvent() | `0x140007de0` | `PulseEvent(Global\RazerTHXAppNotifyEvent)`. |
| (final release) | — | `0x1400063e0` | "HP APO deleted." Erases `this` from the deque. If pid is in the map: `--session+0x4b8`; if the result is <= 0, `session+0x4b3 = 0` (re-associable). Then sets pid = -1. **`+0x4b8` is never initialised or incremented** (the only references are the `dec`, `cmp` and log read at `0x14000660b`, `0x140006611`, `0x1400067a4`), so the reset depends on leftover heap contents. |

### 1.2 IRzThxSrvApp (Razer UI via THXServiceApi)

Connection object: `+0x40` std::wstring device id from SetDeviceId (e.g.
`22AD`). The full table with addresses is in `research/FEATURES.md` §3. The
following details are new or corrected:

| vt | Method | Impl | Detail |
|---|---|---|---|
| +0x18/+0x20 | Set/GetDeviceId | `0x140001f00`/`0x140001ff0` | std::wstring at `+0x40`. Used as the suffix for `HP_`, `COM_` and `MIC_` keys. |
| +0x28 | SetHPDSPEnabled(long) | `0x140002020` | Stores the raw value (not normalised), sets `DAT_14004fa40 = GetTickCount64()`, `PulseEvent(stream event)`, writes `HP\Enabled` (REG_DWORD). |
| +0x38 | SetRenderMode(ulong) | `0x1400020f0` | Global, tick, pulse. Not persisted. |
| +0x48 | SetHPStreamSettings(pid, byte[4096], n) | `0x140002140` | `n > 0x1000`: logs "HP stream settings too big, %d", returns E_INVALIDARG. **pid 0**: for every session, `blob = data`, `+0x4b1 = 1`, and saves `Apps\<exe>` (`FUN_140010430`). Else, for that pid only, with the same three steps ("%s: found stream"). Unknown pid: no-op, S_OK. **No tick, no event pulse.** |
| +0x50 | GetHPStreamSettings(pid, …) | `0x140002a20` | The session blob, or n = 0. |
| +0x58 | SetHPStreamSettingsWithPath(path, data, n) | `0x1400024d0` | Lowercases the path (towlower). `n > 0x1000`: E_INVALIDARG. n == 0: deletes the saved-by-path entry. Else applies to the **first** session whose lowercased full image path equals it (blob plus dirty flag, **not saved to the registry**). With no match it stores the blob in the in-memory saved-by-path map `DAT_14004faa0`, which is consumed once by the next AudSessionCreated with that path. |
| +0x60 | SetHPDeviceSettings(data, n) | `0x140002b50` | `n > 0x1000`: "HP settings too big". Key `HP_` + device id. Map plus registry (`FUN_140010810`, 2n bytes). Marks every session dirty. No pulse. |
| +0x70 | SetHPCommSettings(data, n) | `0x1400031b0` | `n > 0x1000`: "COMM settings too big". Key `COM_` + device id, map plus registry. Then **for every session: `session blob (+0x478) = comm bytes`, `+0x4b1 = 1`**. No pulse. |
| +0x80 | SignalHPEvent() | `0x140003a60` | `DAT_14004fa40 = tick; PulseEvent(Global\RazerTHXHPStreamAPOEvent)`. This is the only generic "apply now" for the stream APOs. |
| +0x88 | GetVisualizationData(pid, …) | `0x1400038a0` | Reads the map `DAT_14004faf0`, which nothing writes, so it always returns the empty fallback `DAT_14004fad0`. |
| +0x90 | SetListenerOrientation | `0x140003a90` | Three floats. No tick, no pulse. |
| +0xb8 | SetVirtAudDeviceId(wchar[260]) | `0x140004150` | Writes `HP\HPVirtAudDeviceId`, then pulses `RazerTHXAudSesNotifyEvent` and `RazerTHXHPModeAPOEvent`. |
| +0xc8 | GetApplicationList(num, ulong[20]) | `0x1400045d0` | Needs a caller with Windows session != 0 (`I_RpcBindingInqLocalClientPID` -> `ProcessIdToSessionId`), else E_UNEXPECTED. Lists pids whose `session+0 ==` that Windows session and whose `+0x4b0 != 0`. **No bound at 20** (it overflows with more than 20 sessions). |
| +0xd0/+0x130 | GetApplicationName/Path | `0x1400046f0`/`0x1400047c0` | `+0x28` (FileDescription) / `+0x230` (image path). Unknown pid: E_INVALIDARG. |
| +0xd8 | GetApplicationDevice | `0x140004900` | `+0x438` deviceId and `+0x458` apoId as the helper reported them. |
| +0xe0 | GetApplicationState | `0x1400049f0` | `+0x4b2` (1 = active). |
| +0xe8 | GetApplicationData | `0x140004a70` | `+0x490` StreamInfo bytes. |
| +0x110 | GetLastUpdate | `0x140004b70` | `DAT_14004fa50`, the tick of the last session add/remove/state change. |
| +0x118 | SetVirtAudDeviceTag | `0x140004270` | Replaces the in-memory tag `DAT_14004fab0` at once (it re-keys GetDeviceSettings and GetCommSettings for `VAD` APOs) and writes `HP\HPVirtAudDeviceTag`. No pulse, no dirty flag. |
| +0x120/+0x128 | Set/GetVirtAudDeviceVolume | `0x140004470`/`0x140004510` | Only `HP\HPVirtVolume` (REG_DWORD). No other effect anywhere in the service. |

### 1.3 IRzThxSrvAudSes (RZTHXHelper.exe)

| vt | Method | Impl | Behaviour |
|---|---|---|---|
| +0x18 | AudSessionCreated(ulong pid, wchar* deviceId, wchar* apoId) | `0x140005170` | pid already in the map: **E_INVALIDARG**, nothing changes. Records the **caller's** Windows session id in `session+0`. `OpenProcess(0x410, pid)` and `QueryFullProcessImageNameW`; either failing gives E_FAIL. New 0x4c8-byte session (`FUN_14000a800`): `+0x4b0 = 1` (process), `+0x4b1 = 1` (dirty), deviceId into `+0x438`, apoId into `+0x458`, path into `+0x230`. The lowercased path is looked up in the saved-by-path map; a hit is adopted into `+0x478` and erased. Name into `+0x28`: FileDescription of the first translation, else the SHGetFileInfo display name, else "Unknown". If the lowercased name contains `device graph` (list `DAT_14004e040`), `+0x4b4 = 1` (never associated). Inserts `map[pid]`, **sets `DAT_14004fa10 = session`**, sets `DAT_14004fa50 = tick`, pulses AppNotify. **Does not associate.** |
| +0x20 | AudSessionStateChanged(ulong pid, ulong state) | `0x140005a00` | pid not in the map: logs "couldn't find session for PID", returns **E_INVALIDARG**. state 1 (Active): `+0x4b2 = 1`, `+0x4b0 = (pid != 0)`, and if `+0x4b3 == 0 && +0x4b4 == 0`, **`FUN_14000f700` associates**. state 2 (Expired): erases the session from the map, frees it, and clears `DAT_14004fa10` if it pointed there. Any other state: `+0x4b2 = 0`. Always: tick and AppNotify pulse. |
| +0x28 | AudSessionTerminated(ulong pid) | `0x140005c20` | Erases and frees the session (and clears `DAT_14004fa10` if it matches), tick, pulse. APOs mapped to the pid keep the pid. |
| +0x30 | GetVirtAudDeviceId(wchar[260]) | `0x140005d10` | Reads `HP\HPVirtAudDeviceId` from the registry on every call. |
| +0x38 | AudSessionUpdated(ulong pid, wchar* name, wchar* groupGuid) | `0x140005d20` | Unknown pid: no-op. A non-empty name goes into `session+8`. If the group GUID equals `{3E6FE3E4-CF14-4129-8CCD-D1E325B42B31}` (`0x1400339b0`; these bytes also occur in RZTHXHPAPO.dll, so this is inferred to be THX's own stream): `+0x4b0 = 0` (ShouldProcessStream 0), `+0x4b1 = 1`, **`PulseEvent(stream event)`**. |
| FinalConstruct | — | `0x140005140` | `DAT_14004fa08 = 1`, "created helper". |

### 1.4 IRzThxSrvMicModeAPO and IRzThxSrvHPModeAPO

- Mic (`0x140033a50`): SetAPOId `0x140001800` (`+0x48`). GetMicDSPEnabled
  `0x140003b70` (`DAT_14004e004`). GetDeviceSettings `0x140001820`, keyed by
  the **raw APO id** (no `MIC_` prefix, no `VAD` mapping). The App-side
  `SetMicDeviceSettings` (`0x140003b80`) writes `MIC_` + device id, so these
  keys only meet if the mic APO's id already is `MIC_…`. Preview enable
  `0x140004b30` (`DAT_14004fa24`), preview volume `0x140001ca0`
  (`DAT_14004e008`), last update `0x140001cc0` (`DAT_14004fa48`). No mic APO
  is installed here (COMM_AND_MIC.md §4).
- HPModeAPO (MFX, `0x140033c38`): GetVirtAudioDeviceId `0x1400016a0` reads
  `HP\HPVirtAudDeviceId` from the registry on every call.

### 1.5 Endpoint notifications (CDeviceMonitor, vtable `0x140033c68`)

Registered in `FUN_14000c7e0` through
`IMMDeviceEnumerator::RegisterEndpointNotificationCallback` (vt +0x30).
OnDeviceStateChanged, OnDeviceAdded, OnDeviceRemoved and
OnPropertyValueChanged are `0x140013860` (E_NOTIMPL, no action).
OnDefaultDeviceChanged is `0x140004840`; see [4.3](#43-default-device-change).

---

## 2. How the settings for an APO stream are chosen

### 2.1 Stores

| Container | Type | Filled from | Key |
|---|---|---|---|
| `DAT_14004fa80` device map | `map<wstring, vector<byte>>` | `Settings\Devices` at start (`FUN_14000fd40`); SetHPDeviceSettings/SetHPCommSettings/SetMicDeviceSettings (`FUN_140010810`) | value name, case-sensitive ordinal compare (`FUN_14000d820`) |
| `DAT_14004fb00` app map | same | `Settings\Apps` at start (`FUN_14000f8d0`); every save (`FUN_140010430`) | exe **file name** as written by the service (e.g. `Spotify.exe`), case-sensitive |
| `DAT_14004faa0` saved-by-path | same | SetHPStreamSettingsWithPath with no running match | lowercased full path, consumed once |
| session `+0x478` | `vector<byte>` | SetHPStreamSettings, WithPath, SetHPCommSettings (!), adoption | per session |

Loading: `RegQueryInfoKeyW` gives the longest value. Each value is read with
its exact stored size and copied whole (`FUN_140010290` + memcpy). **No
trimming, no valid-prefix, no field rewriting, no global_settings merge.** The
service never parses a protobuf; all bytes are opaque.

Saving: `RegSetValueExW(key, name, 0, REG_BINARY, data, (end-begin)*2)` in
`FUN_140010430` and `FUN_140010810`. This is the size doubling from
[section 0](#0-summary-of-what-matters-for-openthx). Measured now:

| value | stored | protobuf ends at | a field walker stops at |
|---|---|---|---|
| `Devices\HP_22AD` | 958 | 479 | 479 |
| `Devices\COM_22AD` | 4 | 2 | 2 |
| `Apps\Spotify.exe`, `TIDALPlayer.exe`, … | 1488 | 744 | 744 |
| `Apps\Discord.exe` | 1488 | 744 | 748 |
| `Apps\steamwebhelper.exe` | 1488 | 744 | 755 |
| `Apps\Cursor.exe` | 1488 | 744 | 751 |
| `Apps\WDC.exe` | 1488 | 744 | 750 |
| `Apps\ArmouryCrate.Service.exe` | 948 | 474 | 479 |

(The walker is `valid_prefix` in the engine and in `tools/dump_thx_settings.py`.)
Parsing up to the walker's end gives the same known fields as parsing exactly
n bytes for all five overrunning values; the extra fields are unknown numbers.
The garbage is service heap memory: `rundll32.exe`'s tail contains the ASCII
text `operty Name`.

Size limit: `n > 0x1000` (4096) is rejected by every setter. A stored value can
therefore be up to 8192 bytes, and the getters copy the whole stored length
into the APO's `byte[4096]`. For any blob above 2048 bytes, a service restart
then overruns the 4096-byte buffer. Not reached here: the largest message is
777 bytes.

### 2.2 Stream settings (GetStreamSettings, `0x140006b60`)

```
session = this->+0x48                    // set at the first WaitForAppMixer
if (map contains this->pid) session = map[pid]
if (!session)            return GetDeviceSettings()        // dirty flag untouched
if (session->blob nonempty) { copy blob; session->+0x4b1 = 0; return }
name = filename(session->path)           // FUN_14000f840: text after the last '\'; "" if none
if (appmap contains name)                // case-sensitive
    { copy appmap[name] (all stored bytes); session->blob = appmap[name]; return }   // dirty NOT cleared
session->+0x4b1 = 0; return GetDeviceSettings()
```

- An unknown app, or one with no `Apps\<exe>` value, gets the **device
  settings** (`HP_<tag>`).
- The pid-to-blob mapping is exact, case-sensitive file-name equality.
  `QueryFullProcessImageNameW` returns the on-disk case, and the saver uses
  that same name.
- An **unmapped** APO (pid -1) uses `+0x48`. On its first `WaitForAppMixer`
  that is `DAT_14004fa10`, the session most recently created by
  AudSessionCreated. So an unmapped APO that fetches stream settings later
  (any update pass, see 3.2) gets *that* session's blob, which can belong to
  another app. It also clears that session's dirty flag, so the other app's
  own APO can miss one update. The `+0x48` copy is not cleared when that
  session is freed (`0x140005a00`, `0x140005c20` clear only `DAT_14004fa10`),
  so it can dangle (use-after-free in the service).
- The APO's initial fetch happens **before** its first `WaitForAppMixer`
  (APO `0x1803b7d50`: SetAPOId, GetDSPEnabled, GetDeviceSettings,
  GetStreamSettings, GetCommSettings, then the loop). At that point `+0x48`
  is 0 and pid is -1, so **round 1 is always the device blob**. That is the
  observed "device round".

### 2.3 Device and comm settings

The rules are in the table in 1.1. On this machine the APO id is `VAD` and the
tag is `HP_22AD`, so the keys are `HP_22AD` and `COM_22AD`. The bytes served
are the whole stored vector: 958 and 4 bytes after a service start, n bytes
after a live Set.

### 2.4 How the stream info and APO id from the APO are handled

`SetAPOId` stores the string verbatim. The only interpretation is the `VAD`
mapping and the `COM_` derivation above. `SetStreamInfo` stores raw bytes for
the UI (StreamInfo protobuf: visualizer, num_input_channels, channel map). The
service never decodes them and they do not affect audio.

---

## 3. Timing and notification

### 3.1 Events (`FUN_14000bd30`)

All are manual-reset, initially unsignalled, `Global\`. The DACL gives
Everyone `SYNCHRONIZE|READ_CONTROL` (0x120000) and Administrators
`EVENT_ALL_ACCESS`. **A normal user can wait on the events but cannot signal
them.** Signalling goes through COM (`SignalHPEvent`).

| Event | Pulsed by |
|---|---|
| RazerTHXHPStreamAPOEvent (`DAT_14004f9f8`) | SetHPDSPEnabled `0x140002020`, SetRenderMode `0x1400020f0`, SignalHPEvent `0x140003a60`, AudSessionUpdated with the THX group GUID `0x140005d20` |
| RazerTHXHPModeAPOEvent (`DAT_14004fa00`) | SetVirtAudDeviceId |
| RazerTHXMicModeAPOEvent (`DAT_14004fa28`) | SetMicDSPEnabled, SetMicDeviceSettings, mic preview setters |
| RazerTHXAppNotifyEvent (`DAT_14004fa30`) | session create, state change and terminate, default-device clear, SignalStreamInfoEvent |
| RazerTHXAudSesNotifyEvent (`DAT_14004fa38`) | SetVirtAudDeviceId (the helper re-reads the route device) |

`PulseEvent` wakes only threads that are waiting at that instant. An APO
worker that is busy in an update pass misses the pulse until the next one.

### 3.2 The APO side (RZTHXHPAPO.dll `FUN_1803b7d50`)

- It opens the stream event with `OpenEventW(0x120000)`. If that fails,
  "Needs polling = 1": a 100 ms timeout and **GetLastParamUpdate** change
  detection. Otherwise event mode with **NeedsUpdate** (`== 1`). The real
  audiodg runs in event mode.
- Loop: while the last `WaitForAppMixer` answer was non-zero, it calls
  `WaitForAppMixer` every pass, with a 100 ms wait timeout. When the answer
  turns 0 it logs "found stream process, sending stream information",
  calls SetStreamInfo and SignalStreamInfoEvent, and sets **force**. The
  timeout returns to INFINITE in event mode.
- An update pass runs on a stream-event pulse, on a timeout in polling mode,
  or once right after start or "found":
  - GetDSPEnabled; a change sets the APO's `+0x186`.
  - ShouldProcessStream.
  - Changed = NeedsUpdate == 1, or in polling mode the tick differs.
  - If changed or forced: fetch device, then comm, then stream. Stream is
    fetched only when the renderer exists (`this+0x378`, created in
    LockForProcess) or when forced.
  - Each blob is `ParseFromArray`'d (Clear + merge, result ignored) and
    compared with the last applied copy with `MessageDifferencer::Equals`
    (`FUN_180294360`). A difference sets "changed" (`+0x184`). A changed
    field at stream `+0x3c` (inferred: the preset), or force, sets `+0x186`
    (full apply).
- So in event mode a value change reaches the APO only when (a) somebody
  pulses the stream event, and (b) NeedsUpdate is 1 or the APO is in its
  forced "found" pass. The App setters only set the dirty flags. The client
  (THXServiceApi, inferred: its SendChanges) must call `SignalHPEvent`.

### 3.3 Rounds for a new stream (helper connected)

1. The APO is created; LockForProcess starts the worker.
2. Initial fetch (round 1): stream = device (pid -1, `+0x48 = 0`), device,
   comm.
3. First `WaitForAppMixer`: the APO joins the deque, `+0x48 =` the latest
   session, answer 1. If the renderer exists, the first pass refetches with
   NeedsUpdate = 1 (unmapped). The stream then comes through `+0x48`,
   possibly the app's blob already (inferred to depend on order).
4. The helper sends `AudSessionStateChanged(pid, 1)` on stream start. The
   service maps the last unmapped APO to that pid.
5. Within 100 ms the APO sees `WaitForAppMixer == 0`: "found stream
   process" and a forced refetch (round 2) with `map[pid]`. That is the app
   blob, or device if none.

If no helper has connected since the service started, `WaitForAppMixer` is 0
at once. Round 2 is then forced immediately with stream settings from `+0x48`
(null with no sessions, so device again).

---

## 4. Session bookkeeping

### 4.1 Containers

- `DAT_14004fa58`: `std::deque<CRzThxSrvHPStreamAPO*>` of APOs that have
  called `WaitForAppMixer` at least once. Removed on final release
  (`0x1400063e0`).
- `DAT_14004fa90`: `std::map<ulong pid, Session*>` (RB-tree node: key at
  `+0x20`, value at `+0x28`).
- `DAT_14004fa10`: the last created session (raw pointer).

Session (0x4c8 bytes, constructor `FUN_14000a800`):

| off | field |
|---|---|
| +0x0 | Windows session id of the **caller** of AudSessionCreated |
| +0x8 | wstring display name (AudSessionUpdated) |
| +0x28 | wchar[260] name (FileDescription) |
| +0x230 | wchar[260] full image path |
| +0x438 / +0x458 | wstring deviceId / apoId from the helper |
| +0x478 | vector stream blob |
| +0x490 | vector StreamInfo |
| +0x4a8 | u64 "last update", always 0 |
| +0x4b0 | process flag (ShouldProcessStream) |
| +0x4b1 | dirty (NeedsUpdate) |
| +0x4b2 | active |
| +0x4b3 | associated |
| +0x4b4 | excluded ("device graph") |
| +0x4b8 | int APO count (uninitialised, only decremented) |

### 4.2 Association (`FUN_14000f700`)

```
if (session->excluded) return 0
apo = last element of deque with apo->pid == -1      // the loop does not break: LAST match wins
if (apo) { log "Associating APO with stream: %s, %d"; apo->pid = pid; session->associated = 1 }
else      session->associated = 0
```

Consequences:
- One association per Active transition, and only while `associated == 0`.
  An app with two streams gets only one of them mapped.
- With several unmapped APOs (two apps starting together, or a stream whose
  session is excluded and so stays unmapped forever), the newest APO is
  taken. That can be the wrong stream.
- An Active report that arrives before the APO's first `WaitForAppMixer`
  finds no unmapped APO and is lost. The next chance is the next Active
  transition.

### 4.3 Default device change

`OnDefaultDeviceChanged(flow, role, id)`, `0x140004840`: if `flow == eRender
&& role == eConsole` (multimedia and communications changes are ignored, and
the new device is not checked): log "default device change
detected...clearing audio sessions", `FUN_14000dd80` (erase all map nodes;
**the Session objects are leaked, not freed**), pulse AppNotify. It does
**not** reset any APO's pid or `+0x48`, and does not clear `DAT_14004fa10`.

### 4.4 Why an app that is already playing never gets associated

After the clear:
- Its session is gone from the map. AudSessionStateChanged for its pid
  returns E_INVALIDARG ("couldn't find session") and does nothing.
  SetHPStreamSettings(pid) is a silent no-op, so Razer's "re-apply apps after
  a device change" cannot reach it either.
- The service learns of it again only through a new AudSessionCreated. The
  helper sends that only from `IAudioSessionNotification::OnSessionCreated`
  (helper strings "OnSessionCreated called, PID=%d", "added session event
  listener"). An app whose session on the THX endpoint already exists, or
  was reported before the clear, produces no new OnSessionCreated.
- Even when a create does arrive, association needs a later Active
  transition while the stream's APO is already in the deque. An app that
  keeps playing makes no further transition.
- The stream's APO therefore stays unmapped. `WaitForAppMixer` stays 1
  (helper connected), there is no forced round, and the stream keeps the
  round-1 device settings. This matches the measured "-67.5 dB against
  device live" (FINDINGS.md).

Which of the two orders happens (the clear wiping a just-created session, or
the Active report arriving before the APO exists) cannot be settled from the
service alone. Both end in the same state. With `EnableLogging = 1` (HKLM,
admin, the user must set it) DebugView shows which: either "couldn't find
session for PID" or "There are N APOs active, M are unmapped" with no
"Associating".

### 4.5 Proposed fix for openTHX

Run this as the normal user, with no admin and no service restart. It uses
only the helper's own interface.

```cpp
// CLSID_CRzThxSrvAudSes {66608BF2-EB56-45F1-A552-7CE34CDF2D2E}
// IID_IRzThxSrvAudSes   {3C6F02EC-7E20-4972-B45B-392976AC37ED}
struct IRzThxSrvAudSes : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AudSessionCreated(ULONG pid, LPCWSTR deviceId, LPCWSTR apoId) = 0; // +0x18
    virtual HRESULT STDMETHODCALLTYPE AudSessionStateChanged(ULONG pid, ULONG state) = 0;              // +0x20
    virtual HRESULT STDMETHODCALLTYPE AudSessionTerminated(ULONG pid) = 0;                              // +0x28
    virtual HRESULT STDMETHODCALLTYPE GetVirtAudDeviceId(WCHAR id[260]) = 0;                            // +0x30
    virtual HRESULT STDMETHODCALLTYPE AudSessionUpdated(ULONG pid, LPCWSTR name, LPCWSTR group) = 0;    // +0x38
};
// After openTHX switches the default output to THX Spatial, wait for the
// streams to move (≈0.5 s), then for each pid with an Active session on the
// THX endpoint:
HRESULT hr = ses->AudSessionStateChanged(pid, 1);   // session still known but unassociated: associates now
if (hr == E_INVALIDARG) {                           // session wiped by the default-device clear
    ses->AudSessionCreated(pid, thxEndpointId, L"VAD");
    ses->AudSessionStateChanged(pid, 1);
}
```

Evidence and preconditions:
- Access: NULL-descriptor `CoInitializeSecurity` means no call check; IU
  has launch and activate rights. The service runs already (auto-start).
  The Razer UI makes the same kind of calls from a user process.
- `AudSessionCreated` opens the target process as SYSTEM, so any user
  process works. It records the caller's Windows session, which is the same
  as the helper's (session 1), so GetApplicationList still shows the app.
- The association lands on the **last unmapped APO**. Do it one pid at a
  time, soon after the switch, when the moved stream's APO is the newest.
  It can mispair if other unmapped APOs are newer.
- Only do this while RZTHXHelper.exe runs (or has run since service start).
  Creating the AudSes object sets `DAT_14004fa08 = 1` for good. From then on
  `WaitForAppMixer` returns 1 for every unmapped stream, which makes
  unassociated streams wait instead of using `+0x48`.
- Do not CoCreate `CRzThxSrvHPStreamAPO` and call `WaitForAppMixer` from
  openTHX. That pushes a fake unmapped APO into the deque, and it would take
  the next association. Reading `GetDeviceSettings` (after `SetAPOId(L"VAD")`)
  without `WaitForAppMixer` is safe.
- Expected effect: within 100 ms the APO sees `WaitForAppMixer == 0`, runs
  "found stream process" and refetches with force. It gets `Apps\<exe>`
  (2n raw bytes) or the session blob.
- Verify by ear or with the existing A/B (left-only sweep reaching the right
  ear), since the logs need admin.

---

## 5. Everything else that affects audio

- **DSP enable**: `HP\Enabled` is read at start (`FUN_14000c7e0`), default 1.
  SetHPDSPEnabled stores the raw value, pulses, and persists.
  `GetDSPEnabled = 0` makes the SFX use its bypass/downmix (FINDINGS.md).
- **Render mode**: stored only (`DAT_14004fa0c`), not persisted. The SFX
  worker never reads it.
- **Listener orientation**: three floats, not persisted, no pulse. Read by
  the APO only if it calls +0x60; the SFX worker does not.
- **HPVirtAudDeviceId**: the MFX output route. Persisted, read from the
  registry on each get. Setting it pulses ModeAPO (the MFX reconnects) and
  AudSesNotify (the helper re-inits).
- **HPVirtAudDeviceTag**: selects which `Devices\*` blob the `VAD` APOs get.
  In-memory change at once, read at start (`FUN_14000c630`). It takes effect
  on the next device or comm fetch, which needs a pulse plus dirty or force.
- **Headphone volume**: `HPVirtVolume` is store-only. The service has no
  volume logic; mirroring lives in RZTHXHelper (DeviceVolumeListener).
- **Mic**: `Mic\Enabled` and the preview values are only served to a mic APO,
  and none is installed here.
- **Logging**: `Settings\EnableLogging` is read once at service start
  (`FUN_140015ca0`). Lines go to `OutputDebugStringW("THXService: …")`
  (`FUN_140015dc0`).
- Start-up order (`FUN_14000c7e0`): create events, load Devices, load Apps,
  read the tag, COM, register the endpoint callback, read HP and Mic
  Enabled.

---

## 6. Differences between openTHX and the real service

Sources: `engine/thx_apo.cpp` (StreamService stand-in) and
`engine/main_windows.cpp` (`valid_prefix`, `read_razer_blob`,
`razer_settings`, `settings_for`, `mode_settings`, `import_razer`,
`spatial_off_device`).

| # | Difference | Audible? | Fix |
|---|---|---|---|
| 1 | **WaitForAppMixer** (`thx_apo.cpp:223`) always returns 0. Real returns 1 until associated. So openTHX's "found stream process" forced pass happens at once with the device blob, and the app blob arrives later as a *non-forced* NeedsUpdate pass. Real: the app blob arrives in the *forced* pass. A non-forced pass skips the COMM block when comm is unchanged and the stream field at `+0x3c` is unchanged, which would leave an app blob's `vocal_clarity` applied. | Not audible in practice (preset differs between device and app blobs, so `+0x186` is set; measured bit-identical). | Mirror the handshake: return 1 until `start()` installs the app blob, then 0. The APO then does the forced round itself within 100 ms. |
| 2 | **When the app blob takes effect**: openTHX before any real audio (20 silent blocks in `start()`). Real: after the session goes Active plus ≤100 ms, so the first ~0.1 s or more of a new stream uses device settings. | Maybe (start transient only). | Intentional; keep. Add an option to emulate it for A/B. |
| 3 | **Unassociated streams**: real gives device settings forever to apps that were already playing when THX became the default (4.4). openTHX "Razer THX live" gives them their app blob; "device live" gives device. | Audible (virtualizer on vs off). | Expected; use 4.5 to make real THX match "live". |
| 4 | **Blob bytes**: openTHX `read_razer_blob` (`main_windows.cpp:478`) trims with `valid_prefix`. That keeps n bytes for most values but n+4..n+11 bytes for Discord, steamwebhelper, Cursor, WDC and ArmouryCrate.Service (the walk runs into the heap garbage). Real serves all 2n bytes after a service start, or n bytes after a live Set. | Not audible today (garbage parses only as unknown fields, so the APO's partial parse gives the same known fields). Would become audible if the garbage ever formed a known tag. | Trim to exactly `size/2`: the doubling bug makes the message length exact. For byte-exactness with the live service, read `GetDeviceSettings`/`GetCommSettings` from the service (SetAPOId "VAD", **no** WaitForAppMixer). |
| 5 | **Comm bytes**: openTHX serves `08 01` (trimmed). Real serves the stored `08 01 00 00` (4 bytes). The trailing tag 0 stops the parse. | Not audible. | Serve `size/2` bytes, or the raw value. |
| 6 | **Device key**: openTHX hard-codes `HP_22AD` and `COM_22AD`. Real uses `HPVirtAudDeviceTag` (live) for `VAD` APOs and derives `COM_` from it. | Not audible here (tag = HP_22AD); wrong on other Razer devices. | Read `HP\HPVirtAudDeviceTag` and derive `COM_<suffix after last '_'>`. |
| 7 | **App lookup**: openTHX `RegGetValueW(Apps, exe)` is case-insensitive. Real is case-sensitive on the image file name. Real also prefers a live session blob and the in-memory saved-by-path blob (WithPath; used for the AppEngine stream), which the registry does not hold. | Not audible for normal apps. | Exact-case compare against `RegEnumValueW` names, if parity in odd cases matters. |
| 8 | **NeedsUpdate**: the stand-in clears on read (`InterlockedExchange`). Real keeps it until GetStreamSettings clears it (and not on the app-map adoption path), and returns 1 forever while unmapped. | Not audible (the APO applies by diff). | None needed. |
| 9 | **GetLastParamUpdate**: the stand-in returns an increasing tick. Real returns 0 for mapped streams. Only used in polling mode, and both run in event mode. | Not audible. | None. |
| 10 | **Event**: the stand-in uses an auto-reset private event with SetEvent, so no wakeup is lost. Real uses PulseEvent on a manual-reset event, which a busy worker misses. | Maybe (real THX can apply a change late or only on the next pulse; openTHX is more reliable). | Keep; document as a known real-THX variance. |
| 11 | **SetHPCommSettings side effect**: real writes the comm bytes into every session's stream blob (`0x1400031b0`). A refetching stream then parses them as `Settings{virtualizer_enabled=1}`. openTHX has nothing similar. | Maybe (if THXServiceApi sends comm after stream settings and then signals; not checked). | Do not copy. Before A/B runs after a Voice Clarity edit in Razer's UI, re-select each app's mode in Razer's UI. |
| 12 | **ShouldProcessStream**: the stand-in returns 1. Real returns 0 for pid 0 and for sessions grouped with `{3E6FE3E4-CF14-4129-8CCD-D1E325B42B31}`. | Not audible for normal apps. | None. |
| 13 | **Unmapped-stream cross-talk**: real unmapped APOs fetch stream settings through `+0x48` (the latest-created session, possibly another app's) and clear that session's dirty flag. openTHX has no shared state. | Maybe (real THX only; rare). | None; explains some run-to-run variance. |
| 14 | `settings_for` (`main_windows.cpp:1278`): the Razer branch declares local `d, c` that shadow the outer ones, so `razer_settings` fills locals and the pipe keeps openTHX's `device`/`comm`. These are refreshed from the registry every 500 ms (`:1564`), so they match within 0.5 s. | Not audible (≤0.5 s after a Razer device edit). | Drop the inner declaration, or pass the outer `d`/`c`. |
| 15 | `spatial_off_device` and `mode_settings` build blobs Razer's *UI* would send (THXServiceApi). The service only stores and forwards them, so it adds no difference. | — | — |

Unrelated, found while reading: in the uncommitted diff,
`main_windows.cpp:1394` ends with `// switched to openTHX
prev_mode = st.mode;`. The assignment is inside the comment, so `prev_mode`
stays empty and the fade on a switch to openTHX never triggers.

---

## 7. Corrections to earlier notes

- "Pairs an APO with the first session entry whose +0x40 == -1": it pairs
  the *session* with the *last unmapped APO* in the APO deque, and only from
  `AudSessionStateChanged(pid, 1)`.
- FINDINGS.md "fixed-size buffer leftover": it is the `*2` size bug. The
  message is exactly half of the stored value, and the walker over-reads on
  5 values.
- FEATURES.md "SetHPCommSettings … pushes to every stream": it replaces
  every session's **stream** blob with the comm bytes.
- FEATURES.md "GetStreamSettings: session blob, else saved-by-path blob,
  else device": the saved-by-path blob is adopted in AudSessionCreated. The
  fallback inside GetStreamSettings is the `Settings\Apps` map by image file
  name.
- COMM_AND_MIC.md "GetMicDeviceSettings (blob MIC_<tag>)": the mic interface
  uses the raw APO id as the key.
- The per-session last-update tick is never written. GetLastParamUpdate is
  only meaningful for unmapped streams, and only in polling mode.
