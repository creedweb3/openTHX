# RZTHXHelper.exe: what it does

Static analysis of `C:\Windows\System32\RZTHXHelper.exe`
(SHA-256 `7a13f8aa9032a8543a478b6498f1fe693a3312f2fa87c8086b21040641e6c5d4`,
x64, image base `0x140000000`, so RVA = address - `0x140000000`).
Tools: Ghidra 12.1.4 headless (own project; the shared REA session was
switched to RZTHXService.exe by another agent), llvm-objdump, the service's
type library (read with `LoadTypeLibEx(REGKIND_NONE)`), registry reads, and
the three crash minidumps in `%LOCALAPPDATA%\CrashDumps`.
No process was started, stopped or changed.

The PDB name is `RZTHXHelper.pdb`; RTTI names the classes
`CDysSessionManager`, `CDysDeviceListener`, `CDysSessionEvents` and
`DeviceVolumeListener`. All function names below are Ghidra's `FUN_<addr>`.

## 0. Summary

- The helper watches **only endpoints whose THX-id property is `VAD`**
  (THX Spatial). It reports sessions on them to `RZTHXService.exe` through
  the COM interface `IRzThxSrvAudSes`.
- **It does enumerate and report sessions that already exist**, at
  start-up and on every re-init (`0x140007b00`, call at `0x140007d54`).
  The claim in FINDINGS.md that it reports only new sessions is not what the
  code does. Most likely the service drops these reports when it clears its
  list after a default-device change (see section 3).
- Re-init happens on every change of the default render/console device,
  and when the service signals `Global\RazerTHXAudSesNotifyEvent`.
- The crash at `+0x44ef` is a NULL `IAudioSessionControl*` that was pushed
  onto the release queue by a second "final" `Release` of a
  `CDysSessionEvents` object. All three dumps show this: `rbx = 0`, read of
  address 0. The cause is a non-atomic reference count that treats a count of 0
  as final, plus a race with audiosrv's notification threads.
- It changes Windows' default output by itself in one case only: the Razer
  headset (`HP_22AD`) that THX renders to goes inactive while THX Spatial
  is the default. It then picks another device (eConsole role only).
- openTHX can make the same calls as the helper: a normal user may activate
  `CRzThxSrvAudSes` and call `AudSessionCreated(pid, friendlyName, "VAD")`.

## 1. Start-up, endpoints, single instance

### Process start (`WinMain` = `FUN_140001cb0`)

| Step | Address | What |
|---|---|---|
| static init | `0x1400013d0` | Builds the global `CDysSessionManager` at `0x14005a3f0` and starts the release thread `FUN_140004430` (std::thread). |
| 1 | `0x140001cb0` (start) | `CoInitializeEx(NULL, COINIT_MULTITHREADED)`. |
| 2 | `0x140001cb0`+ | Reads `HKLM\Software\RAZER\THX Spatial\Settings\EnableLogging` (DWORD). If set, `FUN_140007950` logs through `OutputDebugStringW` as `THXHelper22AD: <msg>`. Nothing is written to a file. |
| 3 | `0x140001db7`, `0x140001df0` | `GetUserNameW`, then `swprintf("%s-%s-%s", L"Global\\RazerTHXMutex", L"22AD", user)`, so the name is **`Global\RazerTHXMutex-22AD-<username>`**. `CreateMutexW(NULL, FALSE, name)`: on `ERROR_ALREADY_EXISTS` (0xB7) the process exits with 0. This gives one helper per user name. If `GetUserNameW` fails, no mutex is made. |
| 4 | `0x1400020b0`, `0x140002690` | Registers a window class (resource strings 0x67/0x6D, each with `22AD` appended). |
| 5 | `0x1400017a0` | Logging only: `EnumAudioEndpoints(eRender, ACTIVE)` (`0x14000182b`) logs each endpoint with its THX id. No side effects. |
| 6 | `0x140002150` | Creates a hidden window and three auto-reset events: `0x14005a1a0` = shutdown, `0x14005a190` = device re-init, `0x14005a198` = unused. Starts the session thread (`0x140001720` jumps to `FUN_140005f90`). |
| 7 | `0x140001cb0` | Message loop. On exit `FUN_140001c30` sets the shutdown event and joins the thread. |

### Session thread (`FUN_140005f90`)

1. `CoInitializeEx(MTA)`.
2. `CoCreateInstance` calls (`0x140006473` .. `0x1400064f9`):
   - `MMDeviceEnumerator` {BCDE0395-...}, CLSCTX 3, stored at `this+0x20`.
   - `CRzThxSrvAudSes` {66608BF2-EB56-45F1-A552-7CE34CDF2D2E} /
     `IRzThxSrvAudSes` {3C6F02EC-7E20-4972-B45B-392976AC37ED},
     `CLSCTX_LOCAL_SERVER`, stored at `this+0x10`.
   - `CRzThxSrvApp` {E141EF06-406E-429A-940F-F4F9A398BE6F} /
     `IRzThxSrvApp` {6A5234CC-0FF7-4F42-83E0-FBF0E7D3D3F4},
     `CLSCTX_LOCAL_SERVER`, stored at `this+0x18`.
   - `CPolicyConfigVistaClient` {294935CE-F637-4E7C-A41B-AB255460B862} /
     `IPolicyConfigVista` {568B9108-44BF-40B4-9006-86AFE5B5A620}, CLSCTX
     0x17, stored at `this+0x28`.

   If any of these fails, the thread logs and **returns**. The helper process
   stays alive but does nothing, so a helper started before the service
   never works.
3. Init: `FUN_140006610` (below).
4. `IMMDeviceEnumerator::RegisterEndpointNotificationCallback(this)`
   (`0x140006128`).
5. `OpenEventW(SYNCHRONIZE|READ_CONTROL, FALSE, L"Global\\RazerTHXAudSesNotifyEvent")`.
   If this fails, the NULL handle stays in the wait array.
   `WaitForMultipleObjects` then returns `WAIT_FAILED` every time and the loop
   spins. This is a latent bug: shutdown and re-init are ignored too.
6. Loop: `WaitForMultipleObjects({shutdown, reinit, serviceEvent}, 1000 ms)`:
   - 0, shutdown: teardown (`FUN_1400070c0`), then
     `UnregisterEndpointNotificationCallback` (`0x140006353`), then exit.
   - 1, re-init: see section 3.
   - 2, service event: teardown, then init. Init is retried until it succeeds.

### Init (`FUN_140006610`): which endpoints

- `EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE)` (`0x140006708`).
- For each endpoint it reads `PKEY_Device_FriendlyName` {A45C254E-...},14
  and the Razer key **{DA29E02B-E54B-46F2-A15D-27A5D25616D6},0** ("THX id",
  VT_LPWSTR) (`0x140006890`).
  - If the THX id equals `"HP_22AD"`, the endpoint is a physical Razer
    headset. The helper keeps its id. The `"HP_"` string is at
    `0x14004a1d8`; `FUN_140002690` appends `"22AD"`; `FUN_140003b80` is a
    plain wstring compare.
  - The text after the first `_` (or the whole string if there is no `_`)
    is compared with **`"VAD"`** (`0x14004a1e0`). The `_` search is in
    `FUN_1400074a0`, the substring in `FUN_140007460`. A match means a THX
    virtual device, and the helper creates a `CDysDeviceListener` for it
    (`0x140006ad6`..`0x140007060`).
  - On this PC only `{ea1861cc-a3c7-46c7-a6bf-10fb574bd6ba}` (THX Spatial)
    has a THX id, and that id is `VAD`. The Px7 has none.
- The helper listens on all active VAD endpoints, even when THX Spatial is
  not the default device. It ignores every other endpoint.
- If no listener was made, it logs "Could not find any devices for 22AD".
- `IRzThxSrvApp::GetVirtAudDeviceId` (+0xC0, `0x140006cfb`) is called next.
  If the service returns an empty id and an `HP_22AD` headset exists, the
  helper calls `SetVirtAudDeviceTag(L"HP_22AD")` (+0x118, `0x140006d78`)
  and `SetVirtAudDeviceId(<headset id>)` (+0xB8, `0x140006d93`). On this PC
  the Px7 has no `HP_22AD` tag, so these calls never happen.
- `GetDefaultAudioEndpoint(eRender, eConsole)` (`0x140006db2`): the id is
  stored at `+0x98`. If its THX id is `VAD`, it sets `+0x50 = 1`, activates
  `IAudioEndpointVolume` on THX Spatial, registers its own volume callback
  (`0x140006ffa`, `0x140007019`) and calls `FUN_1400063a0`. That function
  does this:
  - It gets the physical route from `IRzThxSrvAudSes::GetVirtAudDeviceId`
    (+0x30, `0x1400063f1`) and activates `IAudioEndpointVolume` on that
    device.
  - It mirrors volume and mute in both directions: the physical master
    volume is copied to THX Spatial, and THX Spatial's mute is copied to the
    physical device (`0x140006509`..`0x140006542`).
  - The callbacks are `FUN_140005f00` (THX Spatial to physical) and
    `FUN_140004f50` (physical to THX Spatial). Each uses an event-context
    GUID ({32ADC8C8-...} / {0D11C69F-...}) to avoid feedback loops.

### Per-endpoint listener (`FUN_140007b00`, called at `0x140007060`)

1. `IMMDevice::Activate(IID_IAudioSessionManager2, CLSCTX_INPROC (3))`
   (`0x140007cd9`).
2. `RegisterSessionNotification(this)` (`0x140007cef`).
3. `GetSessionEnumerator` (`0x140007d06`) and `GetCount` (`0x140007d1a`).
   For each session, `GetSession(i)` and then **`this->OnSessionCreated(session)`**
   (`0x140007d54`, vtable slot 3 of `CDysDeviceListener` at `0x14004abf0`).

So every session that already exists on THX Spatial is reported exactly as
a new one would be.

## 2. Calls into the service

The interfaces come from the type library `RzThxSrvLib`
{697A33BA-3ACC-44B1-9C3C-32C5388F3771}, which is embedded in
RZTHXService.exe. Marshalling uses the type library (proxy/stub
{00020424-...}). AppID {91B61698-B12D-483E-BE71-DF0AFC1F65BD} runs as the
service `RzThxSrv`. Its LaunchPermission is
`O:BAG:BAD:(A;;CCDCLCSWRP;;;SY)(A;;CCDCLCSWRP;;;BA)(A;;CCDCSW;;;WD)(A;;CCDCLCSWRP;;;IU)`,
so interactive users have local launch and activation rights. The helper
itself runs as the user.

### IRzThxSrvAudSes {3C6F02EC-7E20-4972-B45B-392976AC37ED} : IUnknown

| vtbl | Method | Called by the helper |
|---|---|---|
| 0x18 | `AudSessionCreated(DWORD dwPID, WCHAR strDeviceId[260], WCHAR apoid[260])` | yes, `0x140007efd` |
| 0x20 | `AudSessionStateChanged(DWORD dwPID, DWORD dwState)` | yes, `0x140004a60` |
| 0x28 | `AudSessionTerminated(DWORD dwPID)` | yes, `0x140004711` |
| 0x30 | `GetVirtAudDeviceId([out] WCHAR strDeviceId[260])` | yes, `0x1400063f1` (gets the physical route) |
| 0x38 | `AudSessionUpdated(DWORD dwPID, WCHAR strDisplayName[260], WCHAR strGroupGuid[260])` | **never** |

When each call happens:

- **`AudSessionCreated`**: `CDysDeviceListener::OnSessionCreated`
  (`FUN_140007dc0`). This runs for live `IAudioSessionNotification`
  events and for each session found by the enumeration in `0x140007b00`.
  - The helper calls `QI(IID_IAudioSessionControl2)` and `GetProcessId`.
  - It logs `GetSessionIdentifier`, `GetSessionInstanceIdentifier` and
    `GetDisplayName`, but passes NULL out pointers to them
    (`0x140007e3a`/`0x140007e5d`/`0x140007eb8`), so those values are never
    read.
  - It reads `GetGroupingParam` for the log only.
  - It then calls
    `AudSessionCreated(pid, listener->friendlyName (+0x28), listener->thxId (+0x48))`.
    The arguments are `rdx = pid`, `r8 = +0x28`, `r9 = +0x48`
    (`0x140007eda`..`0x140007efd`).
  - On this PC the values are `"Speakers (THX Spatial)"` and `"VAD"`.
    These are the endpoint's PKEY_Device_FriendlyName and its THX id, not
    the endpoint id string.
  - **No exe name, session id or create time is sent.** The service only
    gets the pid.
  - Next the helper creates a `CDysSessionEvents` (0x28 bytes, `0x140007f05`):
    - `+0x08` pid
    - `+0x0c` flag = 1
    - `+0x10` **refcount = 0**
    - `+0x18` IAudioSessionControl
    - `+0x20` IRzThxSrvAudSes (AddRef'd)
  - `FUN_1400045e0` stores the control (AddRef), calls
    `RegisterAudioSessionNotification(this)` (`0x140004626`) and appends the
    object to the listener list at `0x14005a500` (CS `0x14005a3c8`).
- **`AudSessionStateChanged(pid, state)`**: called from
  `CDysSessionEvents::OnStateChanged` (`FUN_140004a00`) on every change.
  The state is 0 Inactive, 1 Active or 2 Expired.
- **`AudSessionTerminated(pid)`**: called from `FUN_1400046f0`. This runs
  on `Expired`, after the state call, and for each listener during teardown.
  The function removes the object from the list and calls
  `UnregisterAudioSessionNotification(this)` (`0x140004802`).
- `OnSessionDisconnected` (`0x140004a80`) only logs. Display-name changes
  only log. `AudSessionUpdated` is never called.

### IRzThxSrvApp {6A5234CC-0FF7-4F42-83E0-FBF0E7D3D3F4}

The helper uses only `GetVirtAudDeviceId` (+0xC0, `0x140006cfb` and in
`OnDeviceStateChanged`), `SetVirtAudDeviceId` (+0xB8) and
`SetVirtAudDeviceTag` (+0x118). The full interface (41 methods:
stream/device settings blobs, `GetApplicationList`, `GetApplicationName`,
`GetApplicationState` and more) is in the type library. Use
`powershell -File tl.ps1` in the scratchpad, or rerun `LoadTypeLibEx` on
RZTHXService.exe.

## 3. Existing sessions, re-init and what triggers it

Existing sessions **are** reported. This happens at start-up (`FUN_140006610`
calls `FUN_140007b00`, which calls `OnSessionCreated` for each session) and
on every re-init.

Re-init (teardown `FUN_1400070c0`, then init `FUN_140006610`) is triggered by:

1. **Any default render/console device change.**
   `IMMNotificationClient::OnDefaultDeviceChanged` = `FUN_140005bc0`
   (vtable `0x140049e50`, slot 6) runs when `flow == eRender && role ==
   eConsole && id != NULL`. It clears the pending-default string at `+0x58`
   and calls `SetEvent(re-init)` (`0x140005de5`). The thread sees `+0x51 == 0` and does a teardown plus
   init at once, with no delay.
2. **The service signals `Global\RazerTHXAudSesNotifyEvent`**: teardown
   plus init, retried until init succeeds. A normal user cannot set this
   event: `OpenEvent(EVENT_MODIFY_STATE)` returns error 5. Only the service
   can.
3. **The "virtual route inactive" case** (section 5). Here the event first
   leads to `SetDefaultEndpoint`. The default change that follows then
   causes case 1.

`OnDeviceAdded` and `OnDeviceRemoved` (`0x140005b80`, `0x140005ba0`) only
log. `OnPropertyValueChanged` is a stub (`0x1400049b0`).

Teardown (`FUN_1400070c0`) does this:

- It clears the stored ids and drops the volume callbacks.
- It destroys the `CDysDeviceListener` objects. Their destructor
  `FUN_140007a10` calls `UnregisterSessionNotification` (`0x140007a45`).
- Under CS `0x14005a3c8`, it calls `FUN_1400046f0` (Terminated plus
  Unregister) for each listener.

**Bug:** this loop indexes `i++` while `FUN_1400046f0` erases element `i`
from the same vector. It therefore handles listeners 0, 2, 4, ... The other
half stay registered with audiosrv and are never terminated to the service.
Init then creates a second `CDysSessionEvents` for the same sessions.

Why an app that was already playing still gets no per-app processing:

- On a switch of the default device to THX Spatial, the helper sends
  `AudSessionTerminated` for its listeners and then `AudSessionCreated` for
  every session on THX Spatial. It sends these at once, on its own
  `OnDefaultDeviceChanged`.
- The service reacts to the same Windows notification by "clearing audio
  sessions" (FINDINGS.md).
- These are two separate processes with no ordering between them. If the
  service clears after the helper has re-reported, the existing app's pid is
  lost. Nothing reports it again until the next re-init.
- A new app's session is created later, so it survives the clear.
- This explains the observed behaviour, but the service side has not been
  checked here. The pairing also needs a *new* APO stream: if the app's
  stream on THX Spatial was created before the report arrived, the service
  may never pair it either. Check this in the service.

## 4. Crash at RVA 0x44EF

Code (`FUN_140004430`, the release thread):

```
1400044c0  EnterCriticalSection(0x14005a530)
1400044cd  rax = vecEnd(0x14005a520) - 8 ; rbx = *rax ; vecEnd = rax
1400044e9  LeaveCriticalSection
1400044ef  mov rax,[rbx]        <-- AV, rbx == NULL
1400044f5  call [rax+0x10]      ; IAudioSessionControl::Release
```

All three dumps (`RZTHXHelper.exe.5924/17920/17500.dmp`) show
`c0000005` with a read of address `0x0` and `rbx = 0`. So the popped
pointer is NULL. It is neither garbage nor a dangling pointer.

Producer: `CDysSessionEvents::Release` (`FUN_140004830`, vtable
`0x14004a188` slot 2):

```c
if (refcnt != 0) refcnt--;          // plain int at +0x10, NOT interlocked
if (refcnt == 0) {
    EnterCriticalSection(0x14005a530);
    p = this->ctrl; this->ctrl = NULL;   // +0x18
    queue.push_back(p);                   // 0x14005a518..528
    LeaveCriticalSection;
    PulseEvent(0x14005a348);              // wake release thread
    delete this;                          // FUN_140004580: releases +0x20, frees
}
```

`AddRef` (`FUN_140004820`) is also a plain `++`. The object starts at
refcount 0 and nothing in the helper holds a reference. Its lifetime belongs
entirely to the references audiosrv's client (AudioSes) holds.

A NULL can only be pushed when `Release` runs again on an object that
already went through the final path. That first pass set `ctrl = NULL`
before the free. Because `refcnt` is never below 0 and 0 counts as final,
every surplus `Release` on the freed block repeats the destroy. It pushes
NULL and frees the block a second time. The release thread then crashes
first.

A surplus `Release` comes from a lost update on the non-atomic count.
AudioSes calls `IAudioSessionEvents` on its own notification threads (and
AddRef/Releases around them) at the same time as the helper's session
thread calls `UnregisterAudioSessionNotification` in `FUN_1400046f0`
(teardown). Example:

- `refcnt = 1`.
- The notification thread AddRefs (reads 1, writes 2) while teardown's
  Unregister Releases (reads 1, writes 0).
- The final path runs: the valid ctrl is queued and the object is deleted.
- The callback runs on freed memory. Its closing `Release` finds 0 and runs
  the final path again with ctrl NULL. This causes the crash.

Other things in the code that widen the window:

- `OnStateChanged(Expired)` can call `FUN_1400046f0` on a notification
  thread while teardown runs it for the same object. The CS covers the list
  but not the Unregister.
- The duplicate listeners left by the teardown bug mean more objects and
  more callbacks.
- `PulseEvent` can lose wake-ups. This leaks queue entries but does not crash.

Events that trigger the crash are bursts of session notifications at the
same moment as a helper teardown:

- The default output changes while apps are playing. A switch to or from
  THX Spatial makes sessions go inactive or expired or disconnect, and the
  same change fires `OnDefaultDeviceChanged`, which triggers teardown.
- A device is removed or disabled, or its format changes. Sessions get
  `OnSessionDisconnected` and `Expired` while a re-init runs.
- The service signals its notify event while sessions are changing state.

## 5. Default-device logic

`IMMNotificationClient::OnDeviceStateChanged` = `FUN_1400050e0`:

1. It returns at once if `newState == DEVICE_STATE_ACTIVE`, or if the device
   id is NULL.
2. It continues only if the device whose state changed has THX id
   `"HP_22AD"` (a Razer headset).
3. It continues only if the current default render/console device
   (`GetDefaultAudioEndpoint(0,0)` at `0x14000532e`) has THX id `"VAD"`, and
   `IRzThxSrvApp::GetVirtAudDeviceId()` equals the id of the device that
   went inactive.
4. It runs `EnumAudioEndpoints(eRender, ACTIVE)` (`0x140005575`) and takes
   the **first** endpoint that is not the current default and has an
   **empty** THX id. It logs `virtual route device state is inactive,
   setting default device = <friendly name>`, stores the id at `+0x58`,
   sets `+0x51 = 1` and calls `SetEvent(re-init)` (`0x140005966`).
5. The session thread sees `+0x51` set and a non-empty id. It sleeps
   1000 ms and calls `IPolicyConfigVista::SetDefaultEndpoint(id, eConsole)`
   (`0x1400061ea`, `r8d = 0`). It sets the **console role only**; the
   multimedia and communications roles are not changed. Then it clears
   `+0x51`.

So yes, the helper does change Windows' default output by itself, but only
when the Razer `HP_22AD` headset that THX renders to goes inactive while THX
Spatial is the default. With the Px7 (no THX id) this never fires.

## 6. Recommendation: let openTHX report an existing session

A normal user can do exactly what the helper does. The interface is in the
type library and marshalled by oleaut32, so it needs no admin rights and no
proxy DLL.

```cpp
MIDL_INTERFACE("3C6F02EC-7E20-4972-B45B-392976AC37ED")
IRzThxSrvAudSes : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE AudSessionCreated(DWORD dwPID, WCHAR strDeviceId[260], WCHAR apoid[260]) = 0; // 0x18
  virtual HRESULT STDMETHODCALLTYPE AudSessionStateChanged(DWORD dwPID, DWORD dwState) = 0;                    // 0x20
  virtual HRESULT STDMETHODCALLTYPE AudSessionTerminated(DWORD dwPID) = 0;                                     // 0x28
  virtual HRESULT STDMETHODCALLTYPE GetVirtAudDeviceId(WCHAR strDeviceId[260]) = 0;                            // 0x30
  virtual HRESULT STDMETHODCALLTYPE AudSessionUpdated(DWORD dwPID, WCHAR name[260], WCHAR group[260]) = 0;     // 0x38
};
static const CLSID CLSID_RzThxSrvAudSes =
  {0x66608BF2,0xEB56,0x45F1,{0xA5,0x52,0x7C,0xE3,0x4C,0xDF,0x2D,0x2E}};
```

Sequence, the same as `FUN_140007dc0`:

1. `CoInitializeEx(NULL, COINIT_MULTITHREADED)`, then
   `CoCreateInstance(CLSID_RzThxSrvAudSes, NULL, CLSCTX_LOCAL_SERVER,
   __uuidof(IRzThxSrvAudSes), &p)`.
2. Find the THX Spatial endpoint: it has THX id
   {DA29E02B-E54B-46F2-A15D-27A5D25616D6},0 = `"VAD"`. Read its
   `PKEY_Device_FriendlyName` ({A45C254E-...},14, currently
   `"Speakers (THX Spatial)"`).
3. Fill two zeroed `WCHAR[260]` buffers. The marshaller copies all 520
   bytes, so do not pass shorter strings. Put the friendly name in the
   first and `"VAD"` in the second.
4. `p->AudSessionCreated(pid, name, L"VAD")`, then
   `p->AudSessionStateChanged(pid, state)` with the session's current
   `AudioSessionState` (1 = Active). The helper sends a state call on every
   `OnStateChanged`.
5. When that session ends, call `AudSessionStateChanged(pid, 2)` and then
   `AudSessionTerminated(pid)`, as the helper does at `0x140004a60` and
   `0x140004711`.

Get the pid the same way the helper does: `IAudioSessionManager2` on the
THX Spatial endpoint, `GetSessionEnumerator`, then
`IAudioSessionControl2::GetProcessId`. The exe name and session ids are not
sent.

Timing: on `OnDefaultDeviceChanged` to THX Spatial, wait until the service
has cleared its list (for example 1-2 s, or until a check shows the pid
missing), then report. To check whether the service took the report, use
`IRzThxSrvApp` (CLSID {E141EF06-406E-429A-940F-F4F9A398BE6F}):
`GetApplicationList` (+0xC8, `UINT numApps, UINT app[20]`),
`GetApplicationName` (+0xD0), `GetApplicationState` (+0xE0).

Open questions for the RZTHXService.exe analysis:

- Does the service pair a session reported *after* the app's APO stream was
  created? FINDINGS.md suggests a waiting APO picks up a late report.
- Does an unpaired report that the service never consumes get paired with
  the next new stream of a different app? If so, call
  `AudSessionTerminated(pid)` to withdraw it when it stays unpaired.
- Does the service accept duplicate `AudSessionCreated` calls for the same
  pid? The helper sends duplicates because of the teardown bug, so they are
  probably tolerated.
