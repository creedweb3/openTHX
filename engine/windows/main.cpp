// openthx-engine for Windows: capture what apps play into a virtual cable,
// run it through THX Spatial, and play the result on the headphones. The
// platform-neutral part (settings, app modes, mixing, control) is in core/;
// this file is the Windows backend: WASAPI, process loopback, the default
// device, and Razer THX's registry and helper.
//
//   openthx-engine [--profiles dir] [--profile name] [--in "CABLE Output"]
//                  [--out "Px7 S3"] [--volume "openTHX"] [--thx "THX Spatial"]
//                  [--port 47800] [--dll path] [--verbose]
//   openthx-engine --export-razer dir
//
// Profiles are Settings protobufs in --profiles: device.pb and comm.pb hold the
// device-wide and voice-chat settings, every other *.pb is an app profile.
//
// Volume, as RZTHXService does it: the engine plays full-level audio, and a
// change of the --volume playback device's slider (the cable apps play into)
// is passed on to the headphones' own volume; in between the headphones keep
// whatever is set on them. In compare mode real THX drives the headphones.
//
// Compare mode (Windows only): the unprocessed input is sent to the real THX
// Spatial endpoint instead, so the user can switch between openTHX and THX.
//
// --export-razer writes Razer THX's stored settings (device, comm and per-app
// blobs) to a folder, for openTHX on Linux (core/razer.h).
//
// Control: line-delimited JSON on 127.0.0.1:<port> (see core/control.cpp).
// Typing "quit" on stdin also stops the engine.

#include "../thx_apo.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../core/control.h"
#include "../core/engine.h"
#include "../core/razer.h"
#include "../core/settings.h"
#include "../core/util.h"
#include "../thx_mfx_resampler.h"
#include "app_pipes.h"

using namespace openthx;

namespace {

const GUID SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

std::wstring widen(const std::string &s) { return std::wstring(s.begin(), s.end()); }

std::string narrow(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// VB-Cable's input, whatever it is called ("CABLE Input", or "openTHX" once
// setup renamed it): the cable's render endpoint that is not its 16-channel one.
bool is_cable_input(const wchar_t *name) { return wcsstr(name, L"(VB-Audio Virtual Cable)") && !wcsstr(name, L"CABLE In 16ch"); }

// First active endpoint of `flow` whose friendly name contains `name`
// (empty: VB-Cable's input).
IMMDevice *find_device(IMMDeviceEnumerator *en, EDataFlow flow, const std::wstring &name, std::string *found_name = nullptr) {
    IMMDeviceCollection *all = nullptr;
    en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &all);
    UINT count = 0;
    all->GetCount(&count);
    IMMDevice *found = nullptr;
    for (UINT i = 0; i < count && !found; i++) {
        IMMDevice *dev = nullptr;
        IPropertyStore *props = nullptr;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        all->Item(i, &dev);
        dev->OpenPropertyStore(STGM_READ, &props);
        props->GetValue(PKEY_Device_FriendlyName, &pv);
        if (pv.vt == VT_LPWSTR && (name.empty() ? is_cable_input(pv.pwszVal) : wcsstr(pv.pwszVal, name.c_str()) != nullptr)) {
            found = dev;
            if (found_name) *found_name = narrow(pv.pwszVal);
        } else {
            dev->Release();
        }
        PropVariantClear(&pv);
        props->Release();
    }
    all->Release();
    return found;
}

struct Stream {
    IAudioClient *client = nullptr;
    HANDLE event = nullptr;
    UINT32 buffer_frames = 0;
    int channels = 0;
    int rate = kRate;  // render streams at the device rate get THX's resampler
    IAudioRenderClient *render = nullptr;
    IAudioCaptureClient *capture = nullptr;
    std::vector<float> fifo;  // interleaved, 2 channels for render streams
    bool primed = false;
    bool ran_dry = false;  // the last write before an underrun: the next start fades in
    // Blocks queued before playing (re)starts: 8 (80 ms, the user's choice),
    // so audio arriving unevenly (as while apps' streams move to the cable
    // after a mode switch) builds a cushion instead of chopping 20 ms on, a
    // gap, 20 ms on ("chi chi chi").
    int prime_blocks = 8;
    bool lost = false;  // device gone (sleep, Bluetooth reconnect, audio restart)
};

// Event-driven shared-mode stream. Capture must run at 48 kHz float. A float
// render device at another rate (44.1 kHz Bluetooth) is opened at its own
// rate and fed through THX's resampler, as THX's MFX does; any other format
// gets 48 kHz float converted by Windows.
bool open_stream(IMMDevice *dev, Stream &s, const char *what, bool render) {
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&s.client);
    WAVEFORMATEX *mix = nullptr;
    s.client->GetMixFormat(&mix);
    auto *ext = (WAVEFORMATEXTENSIBLE *)mix;
    bool is_float = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                    (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ext->SubFormat == SUBTYPE_IEEE_FLOAT);
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (render && is_float && (int)mix->nSamplesPerSec != kRate) {
        s.rate = (int)mix->nSamplesPerSec;
    } else if (!is_float || (int)mix->nSamplesPerSec != kRate) {
        if (!render) {
            fprintf(stderr, "openthx: %s runs at %lu Hz; set it to 48000 Hz in Sound settings\n", what, mix->nSamplesPerSec);
            return false;
        }
        WORD ch = mix->nChannels;
        auto *wf = (WAVEFORMATEXTENSIBLE *)mix;
        memset(wf, 0, sizeof(*wf));
        wf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf->Format.nChannels = ch;
        wf->Format.nSamplesPerSec = kRate;
        wf->Format.wBitsPerSample = 32;
        wf->Format.nBlockAlign = (WORD)(ch * 4);
        wf->Format.nAvgBytesPerSec = kRate * wf->Format.nBlockAlign;
        wf->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wf->Samples.wValidBitsPerSample = 32;
        wf->dwChannelMask = ch == 2 ? KSAUDIO_SPEAKER_STEREO : 0;
        wf->SubFormat = SUBTYPE_IEEE_FLOAT;
        flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    }
    s.channels = mix->nChannels;
    // 40 ms buffers: the cable and the headphones run on separate clocks and
    // wake us at different times, so leave room for that jitter.
    HRESULT hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 400000, 0, mix, nullptr);
    CoTaskMemFree(mix);
    if (FAILED(hr)) {
        fprintf(stderr, "openthx: cannot open %s (0x%08lX)\n", what, (unsigned long)hr);
        return false;
    }
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    s.client->SetEventHandle(s.event);
    s.client->GetBufferSize(&s.buffer_frames);
    if (render) {
        s.client->GetService(__uuidof(IAudioRenderClient), (void **)&s.render);
        BYTE *buf = nullptr;  // start with a full buffer of silence
        s.render->GetBuffer(s.buffer_frames, &buf);
        s.render->ReleaseBuffer(s.buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
    } else {
        s.client->GetService(__uuidof(IAudioCaptureClient), (void **)&s.capture);
    }
    return true;
}

void close_stream(Stream &s) {
    if (s.client) s.client->Stop();
    if (s.render) s.render->Release();
    if (s.capture) s.capture->Release();
    if (s.client) s.client->Release();
    if (s.event) CloseHandle(s.event);
    s = Stream();
}

// Move queued stereo frames into a render stream. Returns false on underrun.
bool feed(Stream &s) {
    UINT32 pad = 0;
    if (FAILED(s.client->GetCurrentPadding(&pad))) {
        s.lost = true;
        return true;
    }
    UINT32 room = s.buffer_frames - pad;
    UINT32 have = (UINT32)(s.fifo.size() / 2);
    // Start (and restart after running dry) with prime_blocks queued, so late
    // capture packets do not starve the device.
    bool resumed = false;
    if (!s.primed && have >= (UINT32)kBlock * s.prime_blocks) {
        s.primed = true;
        resumed = s.ran_dry;
        s.ran_dry = false;
    }
    if (!s.primed) return true;
    bool ok = true;
    if (pad < (UINT32)kBlock / 2 && have < room) {
        ok = false;
        s.primed = false;
        s.ran_dry = true;
    }
    UINT32 n = std::min(room, have);
    if (!n) return ok;
    // Soft edges (5 ms): the last frames before running dry fade out, the
    // first after priming again fade in, so an underrun is a gap, not a click.
    const UINT32 edge = std::min<UINT32>(240, n);
    if (!ok) {
        for (UINT32 f = 0; f < edge; f++) {
            float g = 1.0f - (float)f / edge;
            s.fifo[(size_t)(n - edge + f) * 2] *= g;
            s.fifo[(size_t)(n - edge + f) * 2 + 1] *= g;
        }
    } else if (resumed) {
        for (UINT32 f = 0; f < edge; f++) {
            float g = (float)(f + 1) / edge;
            s.fifo[(size_t)f * 2] *= g;
            s.fifo[(size_t)f * 2 + 1] *= g;
        }
    }
    BYTE *buf = nullptr;
    if (FAILED(s.render->GetBuffer(n, &buf))) {
        s.lost = true;
        return true;
    }
    auto *out = (float *)buf;
    for (UINT32 f = 0; f < n; f++) {  // stereo source; extra output channels stay silent
        if (s.channels == 1) {  // a mono device (a headset in its call mode) gets both ears
            out[f] = 0.5f * (s.fifo[f * 2] + s.fifo[f * 2 + 1]);
            continue;
        }
        for (int c = 0; c < s.channels; c++) out[f * s.channels + c] = c < 2 ? s.fifo[f * 2 + c] : 0.0f;
    }
    s.render->ReleaseBuffer(n, 0);
    s.fifo.erase(s.fifo.begin(), s.fifo.begin() + (size_t)n * 2);
    return ok;
}

// ---- Windows' default output device ----------------------------------------------
// IPolicyConfig is undocumented but stable since Windows 7; it is what the
// Sound control panel and tools like SoundSwitch use to change the default.

const CLSID CLSID_PolicyConfigClient = {0x870AF99C, 0x171D, 0x4F9E, {0xAF, 0x0D, 0xE6, 0x3D, 0xF4, 0x0C, 0x2B, 0xC9}};
const IID IID_IPolicyConfig = {0xF8679F50, 0x850A, 0x41CF, {0x9C, 0x72, 0x43, 0x0F, 0x29, 0x02, 0x90, 0xC8}};

struct IPolicyConfig : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

std::wstring device_id(IMMDevice *dev) {
    LPWSTR id = nullptr;
    std::wstring s;
    if (SUCCEEDED(dev->GetId(&id))) {
        s = id;
        CoTaskMemFree(id);
    }
    return s;
}

bool set_default_output(const std::wstring &id) {
    if (id.empty()) return false;
    // Already the default for both roles: nothing to do. Setting it again
    // makes Windows re-route every app's stream (a gap, an audible "chi" on
    // each click of a mode that is already on).
    {
        IMMDeviceEnumerator *en = nullptr;
        bool same = false;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en))) {
            same = true;
            for (ERole role : {eConsole, eMultimedia}) {
                IMMDevice *d = nullptr;
                LPWSTR cur = nullptr;
                if (FAILED(en->GetDefaultAudioEndpoint(eRender, role, &d)) || FAILED(d->GetId(&cur)) || id != cur) same = false;
                if (cur) CoTaskMemFree(cur);
                if (d) d->Release();
            }
            en->Release();
        }
        if (same) return true;
    }
    IPolicyConfig *pc = nullptr;
    if (FAILED(CoCreateInstance(CLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, IID_IPolicyConfig, (void **)&pc))) return false;
    bool ok = SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eConsole)) && SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eMultimedia));
    pc->Release();
    return ok;
}

// Razer THX's settings as its service stores them in the registry.
const wchar_t *const kRazerKey = L"Software\\RAZER\\THX Spatial\\Settings";

openthx::Blob read_razer_blob(const std::wstring &sub, const std::wstring &value) {
    std::wstring key = std::wstring(kRazerKey) + L"\\" + sub;
    DWORD size = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), value.c_str(), RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS || !size)
        return {};
    openthx::Blob b(size);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), value.c_str(), RRF_RT_REG_BINARY, nullptr, b.data(), &size) != ERROR_SUCCESS)
        return {};
    // The service saves each value with twice its length: the message, then
    // as many bytes of its heap memory (RE_SERVICE.md). Keep the message.
    size_t half = b.size() / 2;
    b.resize(b.size() % 2 == 0 && valid_prefix(openthx::Blob(b.begin(), b.begin() + half)) == half ? half : valid_prefix(b));
    return b;
}

// Apps Razer THX keeps per-app settings for (its app list).
std::vector<std::string> list_razer_apps() {
    std::vector<std::string> apps;
    HKEY k;
    std::wstring key = std::wstring(kRazerKey) + L"\\Apps";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return apps;
    wchar_t name[260];
    for (DWORD i = 0;; i++) {
        DWORD n = 260;
        if (RegEnumValueW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        std::string app = narrow(name);
        if (!openthx::safe_name(app).empty()) apps.push_back(app);  // names become file names: never a path
    }
    RegCloseKey(k);
    return apps;
}

struct RazerRegistry : RazerSource {
    Blob blob(const std::string &group, const std::string &name) override { return read_razer_blob(widen(group), widen(name)); }
    std::vector<std::string> apps() override { return list_razer_apps(); }
};

// Point Razer's THX Spatial device at the headphone endpoint `id`, the
// "output device" in Razer's app: IRzThxSrvApp::SetVirtAudDeviceId on its
// service (no admin needed). Only when it differs: a change makes Razer's
// helper re-initialise.
// The route last set or seen, so a change made in Razer's app is told apart.
std::wstring g_razer_route;

IUnknown *razer_app_service() {
    static const CLSID clsid = {0xE141EF06, 0x406E, 0x429A, {0x94, 0x0F, 0xF4, 0xF9, 0xA3, 0x98, 0xBE, 0x6F}};
    static const IID iid = {0x6A5234CC, 0x0FF7, 0x4F42, {0x83, 0xE0, 0xFB, 0xF0, 0xE7, 0xD3, 0xD3, 0xF4}};
    IUnknown *app = nullptr;
    return SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, iid, (void **)&app)) ? app : nullptr;
}
using RazerRouteCall = HRESULT(STDMETHODCALLTYPE *)(IUnknown *, wchar_t *);  // vtable 24 get, 23 set

// Razer's route now, "" when the service does not answer.
std::wstring razer_route() {
    IUnknown *app = razer_app_service();
    if (!app) return L"";
    wchar_t now[260] = {};
    bool ok = SUCCEEDED(((RazerRouteCall)(*(void ***)app)[24])(app, now));
    app->Release();
    return ok ? now : L"";
}

void sync_razer_route(const std::wstring &id) {
    if (id.empty() || id.size() >= 260) return;
    if (_wcsicmp(razer_route().c_str(), id.c_str()) != 0) {
        IUnknown *app = razer_app_service();
        if (!app) return;
        wchar_t want[260] = {};
        wcscpy_s(want, id.c_str());
        HRESULT hr = ((RazerRouteCall)(*(void ***)app)[23])(app, want);
        app->Release();
        fprintf(stderr, "openthx: Razer THX now plays to the same device (0x%08lx)\n", (unsigned long)hr);
    }
    g_razer_route = id;
}

// RZTHXHelper.exe watches the audio sessions on the THX device and reports
// them to Razer's service, which pairs each THX stream with its app and serves
// the app's settings. It crashes now and then (access violation at +0x44ef,
// releasing a session listener twice). Without it real THX never finds the
// stream's app and applies only the device settings: no virtual speakers.
// Started again here when it is not running; apps already playing keep their
// old sessions until they restart playback.
void keep_razer_helper_running() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W e = {};
    e.dwSize = sizeof(e);
    bool running = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !running; ok = Process32NextW(snap, &e))
        running = _wcsicmp(e.szExeFile, L"RZTHXHelper.exe") == 0;
    CloseHandle(snap);
    if (running) return;
    wchar_t path[MAX_PATH];
    GetSystemDirectoryW(path, MAX_PATH);
    wcscat_s(path, L"\\RZTHXHelper.exe");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        fprintf(stderr, "openthx: RZTHXHelper.exe was not running (real THX had no virtual speakers); started it\n");
    }
}

// Render devices openTHX can play to: everything except the cable and the
// THX Spatial virtual device.
std::vector<std::string> list_outputs(IMMDeviceEnumerator *en, const std::string &cable, const std::string &thx) {
    std::vector<std::string> names;
    IMMDeviceCollection *all = nullptr;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all))) return names;
    UINT count = 0;
    all->GetCount(&count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice *dev = nullptr;
        IPropertyStore *props = nullptr;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(all->Item(i, &dev)) && SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) &&
            SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
            std::string n = narrow(pv.pwszVal);
            if ((cable.empty() || n.find(cable) == std::string::npos) && n.find(thx) == std::string::npos && n.find("VB-Audio") == std::string::npos)
                names.push_back(n);
        }
        PropVariantClear(&pv);
        if (props) props->Release();
        if (dev) dev->Release();
    }
    all->Release();
    return names;
}

// Report which output apps are using now, wherever it was changed.
void update_mode_from_default(IMMDeviceEnumerator *en, State &st, const std::wstring &cable_id, const std::wstring &thx_id) {
    IMMDevice *dev = nullptr;
    std::wstring id;
    std::string name;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
        id = device_id(dev);
        IPropertyStore *props = nullptr;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = narrow(pv.pwszVal);
            PropVariantClear(&pv);
            props->Release();
        }
        dev->Release();
    }
    std::lock_guard<std::mutex> g(st.lock);
    st.default_output = name;
    if (!id.empty() && id == cable_id) st.mode = st.bypass ? "bypass" : "openthx";
    else if (!id.empty() && id == thx_id) st.mode = "thx";
    else st.mode = "other";
}

// Loopback on the headphones: the mix Windows sends them, whichever path made it
// (openTHX or real THX). Polled; levels are digital, before the headphones' volume.
struct HeadphoneMeter {
    IAudioClient *client = nullptr;
    IAudioCaptureClient *capture = nullptr;
    int channels = 0;
    double rate = 48000, mean_square = 0;
    float peak = 0;

    bool open(IMMDevice *dev) {
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client))) return false;
        WAVEFORMATEX *mix = nullptr;
        client->GetMixFormat(&mix);
        auto *ext = (WAVEFORMATEXTENSIBLE *)mix;
        bool is_float = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                        (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ext->SubFormat == SUBTYPE_IEEE_FLOAT);
        channels = mix->nChannels;
        rate = mix->nSamplesPerSec;
        HRESULT hr = is_float ? client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, mix, nullptr) : E_FAIL;
        CoTaskMemFree(mix);
        if (FAILED(hr) || FAILED(client->GetService(__uuidof(IAudioCaptureClient), (void **)&capture))) return false;
        client->Start();
        return true;
    }

    void close() {
        if (client) client->Stop();
        if (capture) capture->Release();
        if (client) client->Release();
        client = nullptr;
        capture = nullptr;
        mean_square = 0;
        peak = 0;
    }

    // Peak decays over ~0.3 s; loudness is a 3 s running mean square.
    void poll(State &st) {
        if (!capture) return;
        UINT32 n = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&n)) && n) {
            BYTE *data = nullptr;
            DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) {
                capture = nullptr;  // device gone; the main loop notices on its own streams
                return;
            }
            const float *x = (const float *)data;
            const double a = 1.0 / (3.0 * rate);
            for (UINT32 f = 0; f < n; f++) {
                double sq = 0;
                for (int c = 0; c < channels; c++) {
                    float v = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : x[f * channels + c];
                    sq += (double)v * v;
                    peak = std::max(peak, fabsf(v));
                }
                mean_square += (sq / channels - mean_square) * a;
            }
            peak *= (float)pow(0.001, n / (0.3 * rate));
            capture->ReleaseBuffer(n);
        }
        std::lock_guard<std::mutex> g(st.lock);
        st.hp_peak = peak;
        st.hp_rms_db = (float)(10 * log10(mean_square + 1e-12));
    }
};

// The headphones: render stream, loopback meter and volume of one device.
// Replaced as a whole when the user picks another device or this one goes
// away; the apps' captures and THX instances are not touched.
struct Output {
    Stream ren;
    HeadphoneMeter meter;
    IAudioEndpointVolume *volume = nullptr;
    std::string name;
    ThxMfxResampler resample[2];  // THX's MFX resampler, one per ear, when the device is not at 48 kHz
    int block = kBlock;           // frames per 10 ms block at the device rate, as the MFX computes it

    bool open(IMMDevice *dev, const std::string &device_name, HMODULE dll) {
        if (!open_stream(dev, ren, "output", true)) {
            close();
            return false;
        }
        name = device_name;
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&volume);
        if (!meter.open(dev)) fprintf(stderr, "openthx: headphone level meter unavailable\n");
        block = (int)((float)ren.rate / 100.0 + 0.5);
        if (ren.rate != kRate) {
            std::vector<float> table(ThxMfxResampler::kTable);
            bool exact = thx_mfx_table_from_dll(dll, kRate, table.data());
            for (auto &r : resample) r.init(kRate, exact ? table.data() : nullptr);
            fprintf(stderr, "openthx: output at %d Hz through THX's resampler (%s table)\n", ren.rate, exact ? "DLL" : "formula");
        }
        ren.client->Start();
        return true;
    }

    void close() {
        close_stream(ren);
        meter.close();
        if (volume) volume->Release();
        volume = nullptr;
        name.clear();
    }
};

// Per-app volume ordering. With real THX, Windows applies an app's own volume
// (e.g. TIDAL's slider) after the THX effect, so THX always sees full-level
// audio. On the cable the volume is applied before openTHX gets the audio, so
// THX's normalization would boost quiet audio back up. The engine therefore
// undoes the playing app's volume on input and applies it after THX. Exact for
// one app; with several apps mixed on the cable the loudest app's volume is used.
struct AppVolume {
    IAudioSessionManager2 *manager = nullptr;

    void open(IMMDevice *cable) {
        if (cable) cable->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void **)&manager);
    }

    void update(State &st) {
        float best = -1;
        std::string name;
        IAudioSessionEnumerator *list = nullptr;
        if (!manager || FAILED(manager->GetSessionEnumerator(&list))) return;
        int count = 0;
        list->GetCount(&count);
        for (int i = 0; i < count; i++) {
            IAudioSessionControl *ctl = nullptr;
            if (FAILED(list->GetSession(i, &ctl))) continue;
            AudioSessionState state;
            IAudioSessionControl2 *ctl2 = nullptr;
            ISimpleAudioVolume *vol = nullptr;
            if (SUCCEEDED(ctl->GetState(&state)) && state == AudioSessionStateActive &&
                SUCCEEDED(ctl->QueryInterface(__uuidof(IAudioSessionControl2), (void **)&ctl2)) &&
                ctl2->IsSystemSoundsSession() != S_OK &&
                SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), (void **)&vol))) {
                float v = 1;
                BOOL mute = FALSE;
                vol->GetMasterVolume(&v);
                vol->GetMute(&mute);
                if (mute) v = 0;
                if (v > best) {
                    best = v;
                    DWORD pid = 0;
                    ctl2->GetProcessId(&pid);
                    name = process_name(pid);
                }
            }
            if (vol) vol->Release();
            if (ctl2) ctl2->Release();
            ctl->Release();
        }
        list->Release();
        if (best < 0) return;  // nothing playing: keep the last known volume
        std::lock_guard<std::mutex> g(st.lock);
        st.app_volume = best;
        st.app_name = name;
    }

    static std::string process_name(DWORD pid) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) return "";
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        std::string out;
        if (QueryFullProcessImageNameW(h, 0, path, &n)) {
            const wchar_t *base = wcsrchr(path, L'\\');
            out = narrow(base ? base + 1 : path);
        }
        CloseHandle(h);
        return out;
    }
};

// THX hosted in this process.
struct ThxLocal : ThxBackend {
    ThxApo apo;
    std::wstring dll;
    explicit ThxLocal(std::wstring path) : dll(std::move(path)) {}
    bool load() override {
        apo.verbose = verbose;
        return apo.load(dll.c_str());
    }
    void set_settings(const Blob &stream, const Blob &device, const Blob &comm) override { apo.set_settings(stream, device, comm); }
    bool start(int in_channels, int frames) override { return apo.start(in_channels, frames); }
    void process(const float *in, float *out) override { apo.process(in, out); }
    void stop() override { apo.stop(); }
    void set_enabled(bool on) override { apo.set_enabled(on); }
};

struct WindowsAudio : AudioBackend {
    std::wstring dll;
    std::wstring cable_id, thx_id;  // Windows' outputs for openTHX and for real THX

    std::unique_ptr<ThxBackend> make_thx() override { return std::make_unique<ThxLocal>(dll); }

    std::unique_ptr<AppPipe> open_capture(const AppSession &a, int channels) override {
        auto p = std::make_unique<CapturePipe>();
        p->client = open_process_loopback(a.pid, channels, p->event);
        if (!p->client || FAILED(p->client->GetService(__uuidof(IAudioCaptureClient), (void **)&p->capture))) {
            fprintf(stderr, "openthx: cannot capture %s (pid %lu)\n", a.exe.c_str(), (unsigned long)a.pid);
            return nullptr;
        }
        p->client->Start();
        return p;
    }

    std::map<uint32_t, uint32_t> parent_pids() override { return openthx::parent_pids(); }

    // Compare = switching Windows' output between the cable (openTHX) and the
    // real THX Spatial device, so apps go through one or the other. Called on
    // the control server's thread.
    void set_output(bool thx) override {
        static thread_local HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)com;
        set_default_output(thx ? thx_id : cable_id);
    }
};

}  // namespace

// Started at logon (not by the app): when the devices are missing or go
// away, start a fresh engine a few seconds later instead of stopping, since
// no app is there to do it.
int relaunch_later(bool managed, int code) {
    if (managed) return code;
    fprintf(stderr, "openthx: starting again in 5 s\n");
    Sleep(5000);
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(nullptr, GetCommandLineW(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return code;
}

// The program file of a running process, else empty.
std::wstring process_image(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t image[MAX_PATH];
    DWORD n = MAX_PATH;
    bool ok = QueryFullProcessImageNameW(h, 0, image, &n);
    CloseHandle(h);
    return ok ? std::wstring(image, n) : L"";
}

// The program file of an app known only by name (an idle entry of the
// list): a process of that name when one runs, else Windows' App Paths.
std::wstring find_program(const std::string &exe) {
    std::wstring name = widen(exe), found;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{};
        e.dwSize = sizeof(e);
        for (BOOL more = Process32FirstW(snap, &e); more && found.empty(); more = Process32NextW(snap, &e))
            if (_wcsicmp(e.szExeFile, name.c_str()) == 0) found = process_image(e.th32ProcessID);
        CloseHandle(snap);
    }
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        if (!found.empty()) break;
        std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + name;
        wchar_t path[MAX_PATH];
        DWORD size = sizeof(path);
        if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS && size > 2) {
            wchar_t full[MAX_PATH];
            found = ExpandEnvironmentStringsW(path, full, MAX_PATH) ? full : path;
        }
    }
    return found;
}

// The program's own icon as profiles\icons\<exe>.png, for the app list.
// Written once; the app shows the letter until it exists.
void save_app_icon(const std::wstring &image, const std::string &exe, const std::string &profiles_dir) {
    std::string dir = join(profiles_dir, "icons");
    CreateDirectoryA(dir.c_str(), nullptr);
    std::string file = join(dir, exe + ".png");
    if (image.empty() || GetFileAttributesA(file.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    SHFILEINFOW info{};
    if (!SHGetFileInfoW(image.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) || !info.hIcon) {
        fprintf(stderr, "openthx: no icon for %s\n", exe.c_str());
        return;
    }
    ICONINFO ii{};
    if (!GetIconInfo(info.hIcon, &ii)) fprintf(stderr, "openthx: icon of %s unreadable\n", exe.c_str());
    else {
        BITMAP bm{};
        GetObjectW(ii.hbmColor, sizeof(bm), &bm);
        const int w = bm.bmWidth, hgt = bm.bmHeight;
        std::vector<uint8_t> bits((size_t)w * hgt * 4), mask(bits.size());
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -hgt;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC dc = GetDC(nullptr);
        if (GetDIBits(dc, ii.hbmColor, 0, hgt, bits.data(), &bi, DIB_RGB_COLORS) == hgt) {
            bool has_alpha = false;
            for (size_t i = 3; i < bits.size() && !has_alpha; i += 4) has_alpha = bits[i] != 0;
            if (!has_alpha && ii.hbmMask && GetDIBits(dc, ii.hbmMask, 0, hgt, mask.data(), &bi, DIB_RGB_COLORS) == hgt)
                for (size_t i = 0; i < bits.size(); i += 4) bits[i + 3] = mask[i] ? 0 : 255;  // mask white = transparent
            Gdiplus::Bitmap bmp(w, hgt, w * 4, PixelFormat32bppARGB, bits.data());
            CLSID png;
            CLSIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &png);  // PNG encoder
            Gdiplus::Status s = bmp.Save(widen(file).c_str(), &png, nullptr);
            fprintf(stderr, "openthx: icon of %s %s (%dx%d)\n", exe.c_str(), s == Gdiplus::Ok ? "saved" : "not saved", w, hgt);
        } else {
            fprintf(stderr, "openthx: icon bits of %s unreadable\n", exe.c_str());
        }
        ReleaseDC(nullptr, dc);
        DeleteObject(ii.hbmColor);
        DeleteObject(ii.hbmMask);
    }
    DestroyIcon(info.hIcon);
}

int main(int argc, char **argv) {
    std::string in_name = "CABLE Output", out_name, vol_name, thx_name = "THX Spatial";
    std::string profiles_dir = "profiles", profile = kRazerDevice, export_dir;
    // THX's DLL: openTHX's own copy (thx\ next to engine\), so it keeps
    // working without Razer THX installed; else the one Razer installed.
    std::wstring dll = L"C:\\Windows\\System32\\RZTHXHPAPO.dll";
    {
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe, n);
        dir = dir.substr(0, dir.find_last_of(L'\\'));
        for (std::wstring candidate : {dir + L"\\..\\thx\\RZTHXHPAPO.dll", dir + L"\\RZTHXHPAPO.dll"})
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                dll = candidate;
                break;
            }
    }
    int port = 47800;
    bool verbose = false, profile_given = false, managed = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--in") in_name = next();
        else if (a == "--out") out_name = next();
        else if (a == "--volume") vol_name = next();
        else if (a == "--thx") thx_name = next();
        else if (a == "--profiles") profiles_dir = next();
        else if (a == "--profile") profile = next(), profile_given = true;
        else if (a == "--port") port = atoi(next().c_str());
        else if (a == "--dll") dll = widen(next());
        else if (a == "--verbose") verbose = true;
        else if (a == "--managed") managed = true;  // started by the app, which restarts it
        else if (a == "--export-razer") export_dir = next();
        else {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }

    RazerRegistry razer;
    if (!export_dir.empty()) return export_razer(razer, export_dir) ? 0 : 1;

    fprintf(stderr, "openthx: THX DLL %s\n", narrow(dll.c_str()).c_str());

    // One engine per user session: a second one would play everything twice.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\openTHXEngine");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        fprintf(stderr, "openthx: another engine is already running\n");
        return 4;
    }

    WindowsAudio audio;
    audio.dll = dll;
    Engine eng(audio, razer, profiles_dir);
    State &st = eng.st;
    eng.verbose = verbose;
    eng.own_pid = GetCurrentProcessId();
    eng.max_pipes = MAXIMUM_WAIT_OBJECTS - 1;
    if (!eng.init(profile, profile_given)) return 1;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ULONG_PTR gdiplus_token = 0;
    Gdiplus::GdiplusStartupInput gdiplus_input;
    Gdiplus::GdiplusStartup(&gdiplus_token, &gdiplus_input, nullptr);  // for the app icons
    IMMDeviceEnumerator *en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en);
    IMMDevice *cable_dev = find_device(en, eRender, widen(vol_name), &st.input_name);
    st.outputs = list_outputs(en, vol_name, thx_name);
    // Started without --out (e.g. at logon): the headphones picked in the app.
    if (out_name.empty()) {
        auto saved = read_lines(join(profiles_dir, "output.txt"));
        if (!saved.empty()) out_name = saved.front();
    }
    if (!cable_dev) {
        fprintf(stderr, "openthx: output device '%s' not found\n", vol_name.empty() ? "VB-Cable's input" : vol_name.c_str());
        return relaunch_later(managed, 1);
    }
    IAudioEndpointVolume *volume = nullptr;
    cable_dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&volume);
    AppVolume app_volume;  // the app shown in the UI: the loudest one playing
    app_volume.open(cable_dev);
    IAudioSessionManager2 *sessions = app_volume.manager;
    // Apps are captured with the cable's channel count, so Windows does not
    // downmix them (games see 7.1 speakers on the cable).
    int channels = 2;
    {
        IAudioClient *probe = nullptr;
        WAVEFORMATEX *mix = nullptr;
        if (SUCCEEDED(cable_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&probe)) && SUCCEEDED(probe->GetMixFormat(&mix))) {
            channels = std::min<int>(mix->nChannels, 8);
            CoTaskMemFree(mix);
        }
        if (probe) probe->Release();
        st.cable_channels = channels;
    }
    eng.channels = channels;

    audio.cable_id = device_id(cable_dev);
    if (IMMDevice *d = find_device(en, eRender, widen(thx_name))) audio.thx_id = device_id(d);
    {
        std::lock_guard<std::mutex> g(st.lock);
        st.thx_available = !audio.thx_id.empty();
    }
    update_mode_from_default(en, st, audio.cable_id, audio.thx_id);

    // Load the DLL once up front, so a missing or different DLL is reported now.
    {
        ThxApo probe;
        probe.verbose = verbose;
        if (!probe.load(dll.c_str())) return 1;
    }
    HMODULE dll_module = GetModuleHandleW(dll.c_str());  // stays loaded: its resampler table is read on every switch

    // The headphones: the device picked (--out or output.txt) when it is
    // there, else fallback_output. Switched live: by set_output from the app,
    // to the fallback when the device goes away, and back when it returns.
    std::string preferred = out_name;
    auto hp = std::make_unique<Output>();
    std::vector<float> ear_in(kBlock), ear_out;
    // The cable's slider as last seen (-1: not yet): a change is passed on to
    // the headphones once, then they are left alone.
    float cable_level = -1.0f;
    BOOL cable_mute = -1;
    std::string failed;  // a device that would not open; tried again after 3 s
    ULONGLONG failed_at = 0;
    // Open `name`, then close the device playing now, so the gap is only the
    // new device's start. A failed open keeps the old device unless it is
    // gone; "" closes it. Returns false when the open failed.
    auto switch_output = [&](const std::string &name) {
        auto next = std::make_unique<Output>();
        IMMDevice *dev = name.empty() ? nullptr : find_device(en, eRender, widen(name));
        bool ok = dev && next->open(dev, name, dll_module);
        // Real THX follows too, so the REAL THX button plays where openTHX plays.
        if (ok && !audio.thx_id.empty()) sync_razer_route(device_id(dev));
        if (dev) dev->Release();
        if (!ok && !name.empty()) {
            fprintf(stderr, "openthx: cannot play to %s\n", name.c_str());
            failed = name;
            failed_at = GetTickCount64();
            if (hp->ren.client && !hp->ren.lost) return false;
        }
        if (!hp->name.empty()) fprintf(stderr, "openthx: leaving %s\n", hp->name.c_str());
        if (ok && next->ren.rate == hp->ren.rate && hp->ren.rate == kRate) next->ren.fifo.swap(hp->ren.fifo);  // keep what is queued
        hp->close();
        hp = std::move(next);
        ear_out.resize(hp->block);
        std::lock_guard<std::mutex> g(st.lock);
        st.output_name = hp->name;
        if (ok) fprintf(stderr, "openthx: apps on %s -> THX -> %s at %d Hz\n", st.input_name.c_str(), name.c_str(), hp->ren.rate);
        return ok;
    };
    std::string first = find_output(st.outputs, preferred);
    if (first.empty() && !preferred.empty()) fprintf(stderr, "openthx: output '%s' not found\n", preferred.c_str());
    if (first.empty()) first = fallback_output(st.outputs, preferred, st.default_output);
    if (!switch_output(first)) {
        fprintf(stderr, "openthx: output device '%s' not found\n", out_name.c_str());
        return relaunch_later(managed, 1);
    }
    fprintf(stderr, "openthx: running, %d -> 2 channels per app, control on 127.0.0.1:%d%s. Type 'quit' to stop.\n", channels, port,
            st.thx_available ? " (compare with real THX available)" : "");

    std::atomic<bool> quit{false};
    std::thread server([&]() { control_server(st, audio, port, quit); });
    std::thread console([&]() {  // stdin may be closed when started without a console
        std::string line;
        while (!quit && std::getline(std::cin, line))
            if (line == "quit") quit = true;
    });

    const size_t max_queue = (size_t)kBlock * 2 * 20;  // > 200 ms queued (the cushion is 80): the clocks drifted apart
    HANDLE no_output = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // waited on while no device is open
    // Razer's service pulses this on every output-device change (SetVirtAudDeviceId),
    // so a pick in Razer's app wakes the loop at once instead of at the next poll.
    HANDLE razer_change = audio.thx_id.empty() ? nullptr : OpenEventW(SYNCHRONIZE, FALSE, L"Global\\RazerTHXHPModeAPOEvent");
    ULONGLONG last_default_check = 0, last_app_check = 0, last_helper_check = 0;
    std::set<std::string> icons_done, icons_tried;  // apps whose icon was looked for this run: with a process, by name
    while (!quit) {
        std::string picked;
        {
            std::lock_guard<std::mutex> g(st.lock);
            picked.swap(st.pending_output);
        }
        if (!picked.empty()) {  // set_output from the app: play there now, and next time
            preferred = picked;
            write_file(join(profiles_dir, "output.txt"), Blob(picked.begin(), picked.end()));
            std::string now = find_output(st.outputs, picked);
            if (!now.empty() && now != hp->name) switch_output(now);
        }
        std::vector<std::pair<std::string, float>> volumes;
        {
            std::lock_guard<std::mutex> g(st.lock);
            volumes.swap(st.volume_requests);
        }
        for (auto &[target, v] : volumes) {  // the volume bars: the system's own sliders
            if (target == "device" && hp->volume) {
                hp->volume->SetMasterVolumeLevelScalar(v, nullptr);
                if (v > 0) hp->volume->SetMute(FALSE, nullptr);
            } else if (target == "openthx" && volume) {  // passed on to the headphones as any change of it
                volume->SetMasterVolumeLevelScalar(v, nullptr);
                if (v > 0) volume->SetMute(FALSE, nullptr);
            } else if (target.rfind("app:", 0) == 0) {
                set_session_volume(sessions, target.substr(4), v);
                last_app_check = 0;  // the bar reads it back at once
            }
        }
        if (hp->ren.lost) {
            // Streams on a vanished device never recover; the next check
            // picks where to play now.
            fprintf(stderr, "openthx: audio device lost (%s)\n", hp->name.c_str());
            switch_output("");
            last_default_check = 0;
        }
        std::vector<HANDLE> events = {hp->ren.event ? hp->ren.event : no_output};
        if (razer_change) events.push_back(razer_change);
        for (auto &p : eng.pipes)
            if (auto *c = dynamic_cast<CapturePipe *>(p.get())) events.push_back(c->event);
        DWORD w = WaitForMultipleObjects((DWORD)std::min<size_t>(events.size(), MAXIMUM_WAIT_OBJECTS), events.data(), FALSE, 200);
        if (razer_change && w == WAIT_OBJECT_0 + 1) last_default_check = 0;  // Razer changed its output: check now
        hp->meter.poll(st);
        if (GetTickCount64() - last_app_check > 50) {
            last_app_check = GetTickCount64();
            app_volume.update(st);
            update_mode_from_default(en, st, audio.cable_id, audio.thx_id);
            eng.on_output_mode();
            eng.handle_import();
            auto apps_now = list_sessions(sessions);
            {   // Icons are read off the audio thread, once per app: a playing
                // app from its process, an idle one by its name.
                std::vector<std::pair<std::string, DWORD>> want;
                for (auto &a : apps_now)
                    if (a.pid && a.pid != GetCurrentProcessId() && !a.exe.empty() && icons_done.insert(a.exe).second) want.push_back({a.exe, a.pid});
                {
                    std::lock_guard<std::mutex> g(st.lock);
                    for (auto &a : st.known_apps)
                        if (icons_tried.insert(a).second && !icons_done.count(a)) want.push_back({a, 0});
                }
                if (!want.empty())
                    std::thread([want, dir = profiles_dir]() {
                        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                        for (auto &[exe, pid] : want) save_app_icon(pid ? process_image(pid) : find_program(exe), exe, dir);
                        CoUninitialize();
                    }).detach();
            }
            eng.follow_apps(apps_now);
        }
        if (GetTickCount64() - last_default_check > 100) {
            // Follow the devices: when the one playing went away, play on the
            // fallback; when the one picked is back, return to it.
            auto outs = list_outputs(en, vol_name, thx_name);
            std::string def;
            {
                std::lock_guard<std::mutex> g(st.lock);
                st.outputs = outs;
                def = st.default_output;
            }
            // One device for both apps, picked in either. Razer's service holds
            // the truth: a pick in openTHX is sent there (switch_output), and a
            // change there, from Razer's app or anything else, is followed here.
            if (!audio.thx_id.empty() && !g_razer_route.empty()) {
                std::wstring route = razer_route();
                if (!route.empty() && _wcsicmp(route.c_str(), g_razer_route.c_str()) != 0) {
                    g_razer_route = route;
                    std::string name;
                    IMMDevice *dev = nullptr;
                    if (SUCCEEDED(en->GetDevice(route.c_str(), &dev))) {
                        IPropertyStore *props = nullptr;
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
                            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = narrow(pv.pwszVal);
                            PropVariantClear(&pv);
                            props->Release();
                        }
                        dev->Release();
                    }
                    if (std::find(outs.begin(), outs.end(), name) != outs.end()) {
                        fprintf(stderr, "openthx: output changed in Razer THX: %s\n", name.c_str());
                        preferred = name;
                        write_file(join(profiles_dir, "output.txt"), Blob(name.begin(), name.end()));
                    }
                }
            }
            auto usable = outs;
            if (GetTickCount64() - failed_at < 3000) usable.erase(std::remove(usable.begin(), usable.end(), failed), usable.end());
            std::string want = find_output(usable, preferred);
            if (!want.empty() && want != hp->name) {
                switch_output(want);
            } else if (std::find(outs.begin(), outs.end(), hp->name) == outs.end()) {
                std::string other = fallback_output(usable, preferred, def);
                if (!other.empty()) switch_output(other);
            }
            // Headphone volume, for the level display.
            float scalar = 0, db = 0;
            BOOL mute = FALSE;
            if (hp->volume) {
                hp->volume->GetMasterVolumeLevelScalar(&scalar);
                hp->volume->GetMasterVolumeLevel(&db);
                hp->volume->GetMute(&mute);
            }
            float cable = 1;  // openTHX's volume bar: the cable's slider
            BOOL cable_muted = FALSE;
            if (volume) {
                volume->GetMasterVolumeLevelScalar(&cable);
                volume->GetMute(&cable_muted);
            }
            {
                std::lock_guard<std::mutex> g(st.lock);
                st.hp_volume = mute ? 0 : scalar;
                st.hp_volume_db = mute ? -120 : db;
                st.out_volume = cable_muted ? 0 : cable;
            }
            last_default_check = GetTickCount64();
        }
        if (st.thx_available && GetTickCount64() - last_helper_check > 2000) {
            last_helper_check = GetTickCount64();
            keep_razer_helper_running();
        }
        if (w == WAIT_OBJECT_0 && hp->ren.client) {
            if (!feed(hp->ren)) {
                if (getenv("OPENTHX_DUMP")) fprintf(stderr, "openthx: %llu ms: underrun\n", (unsigned long long)now_ms());
                std::lock_guard<std::mutex> g(st.lock);
                st.underruns++;
            }
            // Only the test sound runs on the output's clock; apps wake the
            // loop with their own capture events.
            if (!eng.test_busy()) continue;
        }
        eng.drain();
        eng.apply_control();
        eng.speaker_test();
        eng.mix([&](const std::vector<float> &mixed) {
            if (!hp->ren.client) return;  // no device to play to right now
            // Volume, as Razer's service does it (measured: THX Spatial set to
            // 30% sets the headphones to 30% within a moment): the mix plays at
            // full level, and when the cable's slider (openTHX's: the volume
            // keys and the sound flyout move it) changes, the headphones' own
            // volume is set to the same. In between the headphones keep any
            // volume set on them directly, as with real THX.
            if (volume && hp->volume && (eng.mode == "openthx" || eng.mode == "bypass")) {
                float level = 0.0f;
                BOOL mute = FALSE;
                volume->GetMasterVolumeLevelScalar(&level);
                volume->GetMute(&mute);
                if (cable_level < 0.0f) {  // first look: nothing has changed yet
                    cable_level = level;
                    cable_mute = mute;
                } else if (fabsf(level - cable_level) > 0.001f || mute != cable_mute) {
                    if (fabsf(level - cable_level) > 0.001f) hp->volume->SetMasterVolumeLevelScalar(level, nullptr);
                    if (mute != cable_mute) hp->volume->SetMute(mute, nullptr);
                    cable_level = level;
                    cable_mute = mute;
                }
                std::lock_guard<std::mutex> g(st.lock);
                st.gain = mute ? 0.0f : level;
            }
            const std::vector<float> &out = mixed;
            Stream &ren = hp->ren;
            if (ren.rate == kRate) {
                ren.fifo.insert(ren.fifo.end(), out.begin(), out.end());
            } else {
                size_t at = ren.fifo.size();
                ren.fifo.resize(at + (size_t)hp->block * 2);
                for (int c = 0; c < 2; c++) {
                    for (int f = 0; f < kBlock; f++) ear_in[f] = out[f * 2 + c];
                    hp->resample[c].push(ear_in.data(), kBlock);
                    hp->resample[c].pull(ear_out.data(), hp->block, kRate, ren.rate);
                    for (int f = 0; f < hp->block; f++) ren.fifo[at + f * 2 + c] = ear_out[f];
                }
            }
        });
        if (hp->ren.fifo.size() > max_queue) {
            hp->ren.fifo.erase(hp->ren.fifo.begin(), hp->ren.fifo.end() - (size_t)kBlock * 2 * hp->ren.prime_blocks);  // back to the cushion
            std::lock_guard<std::mutex> g(st.lock);
            st.glitches++;  // audio dropped: the clocks drifted apart
        }
    }
    quit = true;
    hp->close();
    eng.pipes.clear();
    server.join();
    console.detach();
    return 0;
}
