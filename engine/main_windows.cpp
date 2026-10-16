// openthx-engine for Windows: capture what apps play into a virtual cable,
// run it through THX Spatial, and play the result on the headphones.
//
//   openthx-engine [--profiles dir] [--profile name] [--in "CABLE Output"]
//                  [--out "Px7 S3"] [--volume "CABLE Input"] [--thx "THX Spatial"]
//                  [--port 47800] [--dll path] [--verbose]
//
// Profiles are Settings protobufs in --profiles: device.pb and comm.pb hold the
// device-wide and voice-chat settings, every other *.pb is an app profile.
//
// Volume: like RZTHXService, the engine plays full-level audio and mirrors the
// volume of the --volume playback device (the cable apps play into) onto the
// headphones' own volume, so the slider means the same as with real THX. In
// compare mode real THX drives the headphone volume itself.
//
// Compare mode (Windows only): the unprocessed input is sent to the real THX
// Spatial endpoint instead, so the user can switch between openTHX and THX.
//
// Control: line-delimited JSON on 127.0.0.1:<port> (see control.md). Typing
// "quit" on stdin also stops the engine.

#include "thx_apo.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <ksmedia.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app_pipes.h"
#include "razer_presets.h"
#include "thx_mfx_resampler.h"

namespace {

const GUID SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr int kRate = 48000;
constexpr int kBlock = 480;  // 10 ms, the block size the audio engine gives the APO

openthx::Blob read_file(const std::string &path) {
    openthx::Blob data;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(data.data(), 1, data.size(), f);
    fclose(f);
    return data;
}

std::wstring widen(const std::string &s) { return std::wstring(s.begin(), s.end()); }

std::string narrow(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string json_escape(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

// Value of a top-level "key" in a flat JSON object: string contents or the raw
// token (number, true, false). Enough for the engine's own control messages.
std::string json_get(const std::string &msg, const std::string &key) {
    size_t k = msg.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t c = msg.find(':', k);
    if (c == std::string::npos) return "";
    size_t v = msg.find_first_not_of(" \t", c + 1);
    if (v == std::string::npos) return "";
    if (msg[v] == '"') {
        size_t e = msg.find('"', v + 1);
        return e == std::string::npos ? "" : msg.substr(v + 1, e - v - 1);
    }
    size_t e = msg.find_first_of(",} \t\r\n", v);
    return msg.substr(v, e - v);
}

// First active endpoint of `flow` whose friendly name contains `name`.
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
        if (pv.vt == VT_LPWSTR && wcsstr(pv.pwszVal, name.c_str())) {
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

// Move queued stereo frames into a render stream. Returns false on underrun.
bool feed(Stream &s) {
    UINT32 pad = 0;
    if (FAILED(s.client->GetCurrentPadding(&pad))) {
        s.lost = true;
        return true;
    }
    UINT32 room = s.buffer_frames - pad;
    UINT32 have = (UINT32)(s.fifo.size() / 2);
    // Start (and restart after running dry) with 20 ms queued, so one late
    // capture packet does not starve the device.
    if (!s.primed && have >= (UINT32)kBlock * 2) s.primed = true;
    if (!s.primed) return true;
    bool ok = true;
    if (pad < (UINT32)kBlock / 2 && have < room) {
        ok = false;
        s.primed = false;
    }
    UINT32 n = std::min(room, have);
    if (!n) return ok;
    BYTE *buf = nullptr;
    if (FAILED(s.render->GetBuffer(n, &buf))) {
        s.lost = true;
        return true;
    }
    auto *out = (float *)buf;
    for (UINT32 f = 0; f < n; f++)  // stereo source; extra output channels stay silent
        for (int c = 0; c < s.channels; c++) out[f * s.channels + c] = c < 2 ? s.fifo[f * 2 + c] : 0.0f;
    s.render->ReleaseBuffer(n, 0);
    s.fifo.erase(s.fifo.begin(), s.fifo.begin() + (size_t)n * 2);
    return ok;
}

std::string base64_encode(const openthx::Blob &in) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        uint32_t v = in[i] << 16 | (i + 1 < in.size() ? in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return out;
}

openthx::Blob base64_decode(const std::string &in) {
    openthx::Blob out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (d < 0) continue;
        v = v << 6 | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)(v >> bits));
        }
    }
    return out;
}

// Shared state between the audio loop and the control server.
struct State {
    std::mutex lock;
    std::string profiles_dir, profile, input_name, output_name, thx_name;
    std::vector<std::string> profiles;
    std::vector<std::string> outputs;  // devices openTHX can play to (not the cable or THX's own)
    int cable_channels = 0;            // the cable's channel count (8 = 7.1, so games send surround)
    // Derived from Windows' default output: "openthx" or "bypass" when it is the
    // cable, "thx" when it is THX Spatial, "other" for anything else.
    std::string mode = "openthx";
    bool bypass = false;  // cable output without THX processing
    bool thx_available = false;
    std::wstring cable_id, thx_id;
    std::string default_output;
    float in_peak = 0, out_peak = 0, gain = 1;
    // What actually reaches the headphones in any mode (loopback), and the
    // headphones' own volume, so openTHX and real THX can be compared.
    float hp_peak = 0, hp_rms_db = -120, hp_volume = 0, hp_volume_db = 0;
    // Per-app volume of the app playing into the cable (see AppVolume).
    float app_volume = 1;
    std::string app_name;
    unsigned underruns = 0, glitches = 0;
    // Settings in use, mirrored for get_settings.
    openthx::Blob stream, device, comm;
    // Set by the control server, applied by the audio loop.
    std::string pending_profile;
    bool pending_blobs = false, pending_import = false;
    std::vector<std::pair<std::string, std::string>> mode_changes;  // app, its mode before set_app_mode
    int pending_test = -2;   // speaker test asked for: channel, -1 all speakers, -3 stop
    int test_channel = -1;   // speaker playing a test sound now, -1 none
    openthx::Blob next_stream, next_device, next_comm;
    std::string next_name;
    // Per-app sound modes, as in Razer's app list: "stereo", "spatial", or a
    // game's "IMM" (Environmental) / "COM" (Competitive). Apps without one use
    // "spatial", Razer's default. Saved in <profiles>/apps.txt.
    std::map<std::string, std::string> app_modes;
    struct Game {
        std::string name, imm, com;  // preset names; empty when the game lacks that mode
    };
    std::map<std::string, Game> games;    // Razer's table, by exact executable name
    std::vector<std::string> known_apps;  // Razer's app list plus apps seen on the cable
    std::map<std::string, std::string> app_titles;  // program descriptions of apps seen
    std::vector<std::string> active_apps;           // apps with a capture now
    std::string auto_app;                 // app whose mode was last applied
    bool auto_dirty = true;               // re-apply after a mode changes
    unsigned settings_version = 0;        // bumped when the settings in use are replaced
};

std::vector<std::string> read_lines(const std::string &path) {
    std::vector<std::string> lines;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return lines;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (!l.empty()) lines.push_back(l);
    }
    fclose(f);
    return lines;
}

// apps.txt: one "app.exe=mode" per line.
void load_app_modes(State &st) {
    for (auto &l : read_lines(st.profiles_dir + "\\apps.txt")) {
        size_t eq = l.find('=');
        if (eq != std::string::npos) st.app_modes[l.substr(0, eq)] = l.substr(eq + 1);
    }
}

void save_app_modes(const State &st) {
    FILE *f = fopen((st.profiles_dir + "\\apps.txt").c_str(), "w");
    if (!f) return;
    for (auto &[app, mode] : st.app_modes) fprintf(f, "%s=%s\n", app.c_str(), mode.c_str());
    fclose(f);
}

// games.txt (from tools/extract_thx_presets.py): "exe|game|IMM preset|COM preset".
void load_games(State &st) {
    for (auto &l : read_lines(st.profiles_dir + "\\games.txt")) {
        size_t a = l.find('|'), b = l.find('|', a + 1), c = l.find('|', b + 1);
        if (c == std::string::npos) continue;
        st.games[l.substr(0, a)] = {l.substr(a + 1, b - a - 1), l.substr(b + 1, c - b - 1), l.substr(c + 1)};
    }
}

// Razer offers a game's modes only for its exact executable name.
std::string effective_mode(const State &st, const std::string &app) {
    // Razer applies VALORANT's choice to its Riot client stream as well.
    if (app == "RiotClientServices.exe" && st.app_modes.count("VALORANT-Win64-Shipping.exe"))
        return effective_mode(st, "VALORANT-Win64-Shipping.exe");
    // An app Razer has never seen is in Stereo (its settings are a copy of
    // the device settings), in Razer's app as in its service.
    auto it = st.app_modes.find(app);
    std::string mode = it == st.app_modes.end() ? "stereo" : it->second;
    auto g = st.games.find(app);
    if ((mode == "IMM" || mode == "COM") &&
        (g == st.games.end() || (mode == "IMM" ? g->second.imm : g->second.com).empty()))
        mode = "spatial";
    return mode;
}

std::string mode_title(const State &st, const std::string &app, const std::string &mode) {
    if (mode == "stereo") return "Stereo";
    if (mode == "crisp") return "THX Crisp (no room)";
    if (mode == "spatial") return "THX Spatial Audio";
    auto g = st.games.find(app);
    std::string game = g == st.games.end() ? app : g->second.name;
    return game + (mode == "IMM" ? " - THX Environmental Mode" : " - THX Competitive Mode");
}

void add_known_app(State &st, const std::string &app) {
    if (!app.empty() && std::find(st.known_apps.begin(), st.known_apps.end(), app) == st.known_apps.end()) {
        st.known_apps.push_back(app);
        std::sort(st.known_apps.begin(), st.known_apps.end(),
                  [](const std::string &a, const std::string &b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
    }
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
    IPolicyConfig *pc = nullptr;
    if (id.empty() || FAILED(CoCreateInstance(CLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, IID_IPolicyConfig, (void **)&pc))) return false;
    bool ok = SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eConsole)) && SUCCEEDED(pc->SetDefaultEndpoint(id.c_str(), eMultimedia));
    pc->Release();
    return ok;
}

// Report which output apps are using now, wherever it was changed.
void update_mode_from_default(IMMDeviceEnumerator *en, struct State &st);

std::vector<std::string> list_profiles(const std::string &dir) {
    std::vector<std::string> names;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*.pb").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return names;
    do {
        std::string n = fd.cFileName;
        n = n.substr(0, n.size() - 3);
        if (n != "device" && n != "comm" && n != "spatial") names.push_back(n);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end());
    return names;
}

// Profiles that follow Razer THX's own current settings, as stored by its
// service. kRazerLive uses the per-app blob of the app playing (what THX is
// meant to apply); kRazerDevice uses only the device blob, which is what real
// THX was measured to apply to every app when its per-app lookup does not
// happen (virtualizer off: EQ, effects and normalization only).
const char *const kRazerLive = "Razer THX live";
const char *const kRazerDevice = "Razer THX device live";
const wchar_t *const kRazerKey = L"Software\\RAZER\\THX Spatial\\Settings";

// The service stores fixed-size buffers, so the message is followed by
// leftover memory; keep only the leading whole protobuf fields.
size_t valid_prefix(const openthx::Blob &b) {
    auto varint = [&](size_t &i, uint64_t &v) {
        v = 0;
        for (int shift = 0; i < b.size() && shift < 64; shift += 7) {
            uint8_t c = b[i++];
            v |= (uint64_t)(c & 0x7F) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    };
    size_t i = 0;
    while (i < b.size()) {
        size_t j = i;
        uint64_t key, v;
        if (!varint(j, key) || (key >> 3) == 0) break;
        switch (key & 7) {
        case 0: if (!varint(j, v)) return i; break;
        case 1: j += 8; break;
        case 2: if (!varint(j, v)) return i; j += v; break;
        case 5: j += 4; break;
        default: return i;
        }
        if (j > b.size()) break;
        i = j;
    }
    return i;
}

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
        apps.push_back(narrow(name));
    }
    RegCloseKey(k);
    return apps;
}

// Raw bytes of each top-level protobuf field, keyed by field number.
std::map<int, std::string> top_fields(const openthx::Blob &b) {
    std::map<int, std::string> out;
    size_t i = 0, n = valid_prefix(b);
    while (i < n) {
        size_t start = i;
        uint64_t key = 0;
        for (int shift = 0; i < n; shift += 7) {
            key |= (uint64_t)(b[i] & 0x7F) << shift;
            if (!(b[i++] & 0x80)) break;
        }
        size_t j = i;
        uint64_t len = 0;
        switch (key & 7) {
        case 0: while (j < n && (b[j++] & 0x80)) {} break;
        case 1: j += 8; break;
        case 2:
            for (int shift = 0; j < n; shift += 7) {
                len |= (uint64_t)(b[j] & 0x7F) << shift;
                if (!(b[j++] & 0x80)) break;
            }
            j += len;
            break;
        case 5: j += 4; break;
        }
        out[(int)(key >> 3)] += std::string(b.begin() + start, b.begin() + std::min(j, n));
        i = j;
    }
    return out;
}

// What a Razer per-app blob sounds like, ignoring global_settings (field 8),
// which the APO takes from the device settings.
std::string sound_key(const openthx::Blob &b) {
    auto f = top_fields(b);
    return f[1] + "|" + f[2] + "|" + f[3] + "|" + f[4] + "|" + f[5];
}

// Test sound for one speaker: 1.5 s of rotor-like pulsed pink noise (our own
// signal, in place of Razer's helicopter clips) in that channel only.
std::vector<float> test_sound(int channel, int channels, uint32_t &seed) {
    const int n = 72000;  // 1.5 s at 48 kHz
    std::vector<float> out((size_t)n * channels, 0.0f);
    float b0 = 0, b1 = 0, b2 = 0;
    for (int i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        float white = (float)((seed >> 8) & 0xFFFF) / 32768.0f - 1.0f;
        b0 = 0.99765f * b0 + white * 0.0990460f;  // Paul Kellet's economy pink filter
        b1 = 0.96300f * b1 + white * 0.2965164f;
        b2 = 0.57000f * b2 + white * 1.0526913f;
        float pink = (b0 + b1 + b2 + white * 0.1848f) * 0.11f;
        float t = (float)i / 48000.0f;
        float chop = 0.5f + 0.5f * sinf(2.0f * 3.14159265f * 11.0f * t);
        float env = std::min(1.0f, std::min(t, 1.5f - t) / 0.05f);  // 50 ms fades
        out[(size_t)i * channels + channel] = pink * chop * chop * env * 0.5f;
    }
    return out;
}

// Razer's SPATIAL OFF (research/RE_RAZER_APP.md 2.3, 4.4): the device's
// global EQ, bass boost and normalization switches go off (treble, vocal
// clarity and the levels are left alone), comm voice clarity goes off, and
// every app gets PRESET 0 of its own settings.
openthx::Blob spatial_off_device(const openthx::Blob &device) {
    openthx::pb::Msg d = openthx::pb::Msg::parse(device);
    if (d.find(8)) {
        openthx::pb::Msg &g = d.sub(8);
        for (int k : {1, 4, 8}) g.set_varint(k, 0);
    }
    return d.blob();
}

openthx::Blob spatial_off_comm(const openthx::Blob &comm) {
    openthx::pb::Msg c = openthx::pb::Msg::parse(comm);
    c.set_varint(2, 0);
    return c.blob();
}

bool write_file(const std::string &path, const openthx::Blob &b) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fwrite(b.data(), 1, b.size(), f);
    fclose(f);
    return true;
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

// Copy Razer THX's settings into openTHX's own files, so openTHX no longer
// reads them from Razer: device and comm settings, the "THX Spatial Audio"
// settings (the blob most apps in that mode share), each game's stored
// settings for the mode Razer has it in (apps\<exe>.<IMM|COM>.pb), and the
// per-app modes for apps not yet set in openTHX.
bool import_razer(State &st) {
    openthx::Blob device = read_razer_blob(L"Devices", L"HP_22AD");
    if (device.empty()) return false;
    const std::string dir = st.profiles_dir;
    write_file(dir + "\\device.pb", device);
    openthx::Blob comm = read_razer_blob(L"Devices", L"COM_22AD");
    if (!comm.empty()) write_file(dir + "\\comm.pb", comm);

    std::map<std::string, openthx::Blob> blobs;
    std::map<std::string, int> votes;
    for (auto &app : list_razer_apps()) {
        openthx::Blob b = read_razer_blob(L"Apps", widen(app));
        if (b.empty()) continue;
        blobs[app] = b;
        if (top_fields(b)[1] == std::string("\x08\x01", 2)) votes[sound_key(b)]++;
    }
    std::string spatial_key;
    int best = 0;
    for (auto &[k, n] : votes)
        if (n > best) best = n, spatial_key = k;
    for (auto &[app, b] : blobs)
        if (!spatial_key.empty() && sound_key(b) == spatial_key) {
            write_file(dir + "\\spatial.pb", b);
            break;
        }

    CreateDirectoryA((dir + "\\apps").c_str(), nullptr);
    for (auto &[app, b] : blobs) {
        std::string mode;
        auto g = st.games.find(app);
        if (top_fields(b)[1] != std::string("\x08\x01", 2)) {
            mode = "stereo";
            write_file(dir + "\\apps\\" + app + ".stereo.pb", b);
        } else if (sound_key(b) == spatial_key || g == st.games.end()) {
            mode = "spatial";
        } else {
            // A game in one of its modes; with both available, the one whose
            // room (environment, field 3) matches the preset.
            const auto &game = g->second;
            mode = game.com.empty() ? "IMM" : game.imm.empty() ? "COM" : "";
            if (mode.empty()) {
                std::string env = top_fields(b)[3];
                mode = top_fields(read_file(dir + "\\" + game.com + ".pb"))[3] == env ? "COM" : "IMM";
            }
            write_file(dir + "\\apps\\" + app + "." + mode + ".pb", b);
        }
        if (!st.app_modes.count(app)) st.app_modes[app] = mode;
    }
    save_app_modes(st);
    return true;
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
            if (n.find(cable) == std::string::npos && n.find(thx) == std::string::npos && n.find("VB-Audio") == std::string::npos)
                names.push_back(n);
        }
        PropVariantClear(&pv);
        if (props) props->Release();
        if (dev) dev->Release();
    }
    all->Release();
    return names;
}

void update_mode_from_default(IMMDeviceEnumerator *en, State &st) {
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
    if (!id.empty() && id == st.cable_id) st.mode = st.bypass ? "bypass" : "openthx";
    else if (!id.empty() && id == st.thx_id) st.mode = "thx";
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

std::string status_json(State &st) {
    std::lock_guard<std::mutex> g(st.lock);
    char nums[512];
    snprintf(nums, sizeof(nums),
             "\"in_peak\":%.4f,\"out_peak\":%.4f,\"gain\":%.4f,\"underruns\":%u,\"glitches\":%u,"
             "\"hp_peak\":%.4f,\"hp_rms_db\":%.2f,\"hp_volume\":%.4f,\"hp_volume_db\":%.2f,\"app_volume\":%.4f",
             st.in_peak, st.out_peak, st.gain, st.underruns, st.glitches, st.hp_peak, st.hp_rms_db, st.hp_volume, st.hp_volume_db,
             st.app_volume);
    std::string profiles, apps, outputs;
    for (auto &o : st.outputs) outputs += (outputs.empty() ? "\"" : ",\"") + json_escape(o) + "\"";
    for (auto &p : st.profiles) profiles += (profiles.empty() ? "\"" : ",\"") + json_escape(p) + "\"";
    // Razer's list: system streams hidden, display-name overrides, active
    // apps first then by name, at most 50.
    static const char *const hidden[] = {"Shell", "Bootstrapper", "Service", "Razer Synapse 3", "Razer AppEngine",
                                         "Windows Audio Device Graph Isolation", "ChromaVisualizer", "Riot Client"};
    static const std::map<std::string, std::string> renamed = {
        {"DOOMEternalx64vk.exe", "DOOM Eternal"}, {"re3.exe", "Resident Evil 3"}, {"ShooterGame.exe", "Ark: Survival Evolved"}};
    struct Row {
        std::string exe, title;
        bool active;
    };
    std::vector<Row> rows;
    for (auto &a : st.known_apps) {
        auto t = st.app_titles.find(a);
        std::string title = t != st.app_titles.end() && !t->second.empty() ? t->second : a.substr(0, a.rfind(".exe") == a.size() - 4 ? a.size() - 4 : a.size());
        if (renamed.count(a)) title = renamed.at(a);
        bool skip = false;
        for (const char *h : hidden) skip = skip || title.find(h) != std::string::npos || a.find(h) != std::string::npos;
        if (!skip) rows.push_back({a, title, std::find(st.active_apps.begin(), st.active_apps.end(), a) != st.active_apps.end()});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) {
        if (x.active != y.active) return x.active;
        return _stricmp(x.title.c_str(), y.title.c_str()) < 0;
    });
    if (rows.size() > 50) rows.resize(50);
    for (auto &row : rows) {
        const std::string &a = row.exe;
        auto g = st.games.find(a);
        std::string modes = "\"stereo\",\"spatial\",\"crisp\"";
        if (g != st.games.end() && !g->second.imm.empty()) modes += ",\"IMM\"";
        if (g != st.games.end() && !g->second.com.empty()) modes += ",\"COM\"";
        apps += std::string(apps.empty() ? "" : ",") + "{\"name\":\"" + json_escape(a) + "\",\"title\":\"" +
                json_escape(row.title) + "\",\"active\":" + (row.active ? "true" : "false") + ",\"mode\":\"" +
                effective_mode(st, a) + "\",\"game\":\"" + json_escape(g == st.games.end() ? "" : g->second.name) +
                "\",\"modes\":[" + modes + "]}";
    }
    return "{\"type\":\"status\",\"profile\":\"" + json_escape(st.profile) + "\",\"mode\":\"" + st.mode +
           "\",\"thx_available\":" + (st.thx_available ? "true" : "false") + ",\"input\":\"" + json_escape(st.input_name) +
           "\",\"output\":\"" + json_escape(st.output_name) + "\",\"cable_channels\":" + std::to_string(st.cable_channels) +
           ",\"outputs\":[" + outputs +
           "],\"default_output\":\"" + json_escape(st.default_output) +
           "\",\"app_name\":\"" + json_escape(st.app_name) +
           "\",\"settings_version\":" + std::to_string(st.settings_version) + ",\"test_channel\":" + std::to_string(st.test_channel) + ",\"apps\":[" + apps +
           "],\"profiles\":[" + profiles + "]," + nums + "}\n";
}

// One client at a time; status is pushed every 200 ms. Commands (one JSON
// object per line):
//   {"cmd":"set_profile","name":"Valorant_COM"}
//   {"cmd":"set_mode","mode":"openthx"|"thx"|"bypass"}
//   {"cmd":"get_settings"}  -> {"type":"settings","profile":..,"stream":b64,"device":b64,"comm":b64}
//   {"cmd":"set_settings","stream":b64,"device":b64[,"comm":b64][,"name":..]}  edited settings
//   {"cmd":"set_app_mode","app":"RDR2.exe","mode":"stereo"|"spatial"|"IMM"|"COM"}
//   {"cmd":"import_razer"}  copy Razer THX's settings and app modes into openTHX
//   {"cmd":"test"[,"channel":n]}  test sound on speaker n, or all speakers in Razer's order
//   {"cmd":"test_stop"}
//   {"cmd":"remove_app","app":"x.exe"}  forget an app that is not playing
void control_server(State &st, int port, std::atomic<bool> &quit) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // for set_default_output
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (bind(srv, (sockaddr *)&addr, sizeof(addr)) || listen(srv, 1)) {
        fprintf(stderr, "openthx: control port %d unavailable\n", port);
        return;
    }
    while (!quit) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(srv, &rs);
        timeval tv{0, 200000};
        if (select(0, &rs, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET c = accept(srv, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        std::string buf;
        ULONGLONG last = 0;
        while (!quit) {
            if (GetTickCount64() - last >= 200) {
                std::string s = status_json(st);
                if (send(c, s.data(), (int)s.size(), 0) <= 0) break;
                last = GetTickCount64();
            }
            fd_set cs;
            FD_ZERO(&cs);
            FD_SET(c, &cs);
            timeval t2{0, 50000};
            if (select(0, &cs, nullptr, nullptr, &t2) <= 0) continue;
            char tmp[1024];
            int n = recv(c, tmp, sizeof(tmp), 0);
            if (n <= 0) break;
            buf.append(tmp, n);
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string msg = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                std::string cmd = json_get(msg, "cmd"), reply;
                {
                    std::lock_guard<std::mutex> g(st.lock);
                    if (cmd == "set_profile") st.pending_profile = json_get(msg, "name");
                    else if (cmd == "set_mode") {
                        // Switch Windows' output: the cable for openTHX/stereo,
                        // THX Spatial for real THX. The mode follows on the next check.
                        std::string m = json_get(msg, "mode");
                        if (m == "openthx" || m == "bypass") {
                            st.bypass = m == "bypass";
                            if (st.mode == "openthx" || st.mode == "bypass") st.mode = m;
                            set_default_output(st.cable_id);
                        } else if (m == "thx" && st.thx_available) {
                            set_default_output(st.thx_id);
                        }
                    } else if (cmd == "get_settings") {
                        reply = "{\"type\":\"settings\",\"profile\":\"" + json_escape(st.profile) + "\",\"stream\":\"" +
                                base64_encode(st.stream) + "\",\"device\":\"" + base64_encode(st.device) + "\",\"comm\":\"" +
                                base64_encode(st.comm) + "\"}\n";
                    } else if (cmd == "set_settings") {
                        st.next_stream = base64_decode(json_get(msg, "stream"));
                        st.next_device = base64_decode(json_get(msg, "device"));
                        // Comm settings hold Vocal Clarity, which THX applies to every stream.
                        st.next_comm = base64_decode(json_get(msg, "comm"));
                        if (st.next_comm.empty()) st.next_comm = st.comm;
                        std::string name = json_get(msg, "name");
                        st.next_name = name.empty() ? st.profile : name;
                        st.pending_blobs = !st.next_stream.empty();
                    } else if (cmd == "set_app_mode") {
                        std::string app = json_get(msg, "app");
                        st.mode_changes.push_back({app, effective_mode(st, app)});
                        st.app_modes[app] = json_get(msg, "mode");
                        add_known_app(st, app);
                        save_app_modes(st);
                        st.auto_dirty = true;
                    } else if (cmd == "remove_app") {  // forget an app (Razer's close icon on inactive apps)
                        std::string app = json_get(msg, "app");
                        if (std::find(st.active_apps.begin(), st.active_apps.end(), app) == st.active_apps.end()) {
                            st.app_modes.erase(app);
                            st.known_apps.erase(std::remove(st.known_apps.begin(), st.known_apps.end(), app), st.known_apps.end());
                            save_app_modes(st);
                        }
                    } else if (cmd == "import_razer") {
                        st.pending_import = true;
                    } else if (cmd == "test") {
                        std::string ch = json_get(msg, "channel");
                        st.pending_test = ch.empty() ? -1 : atoi(ch.c_str());
                    } else if (cmd == "test_stop") {
                        st.pending_test = -3;
                    } else if (cmd == "quit") quit = true;
                }
                if (!reply.empty() && send(c, reply.data(), (int)reply.size(), 0) <= 0) break;
            }
        }
        closesocket(c);
    }
    closesocket(srv);
}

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

int main(int argc, char **argv) {
    std::string in_name = "CABLE Output", out_name, vol_name = "CABLE Input", thx_name = "THX Spatial";
    std::string profiles_dir = "profiles", profile = kRazerDevice;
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
        else {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }

    fprintf(stderr, "openthx: THX DLL %s\n", narrow(dll.c_str()).c_str());

    // One engine per user session: a second one would play everything twice.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\openTHXEngine");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        fprintf(stderr, "openthx: another engine is already running\n");
        return 4;
    }

    State st;
    st.profiles_dir = profiles_dir;
    st.profiles = list_profiles(profiles_dir);
    st.profiles.insert(st.profiles.begin(), {kRazerDevice, kRazerLive});
    load_games(st);
    load_app_modes(st);
    // First run: take over Razer THX's settings once; afterwards openTHX uses
    // only its own files.
    if (read_file(profiles_dir + "\\spatial.pb").empty() && import_razer(st))
        fprintf(stderr, "openthx: imported Razer THX settings\n");
    for (auto &[a, m] : st.app_modes) add_known_app(st, a);
    auto profile_path = [&](const std::string &name) { return profiles_dir + "\\" + name + ".pb"; };
    // The stream settings for an app in a mode, and the file they are kept in
    // (empty for an app in Stereo that has only ever been in Stereo: it uses
    // the device settings). Missing files are built as Razer's app builds them
    // (razer_presets.h): THX Spatial Audio from the device settings, a game
    // mode from the app's THX Spatial Audio settings.
    auto app_path = [&](const std::string &app, const std::string &mode) {
        return profiles_dir + "\\apps\\" + app + "." + mode + ".pb";
    };
    std::function<openthx::Blob(const std::string &, const std::string &, const openthx::Blob &, std::string &)> mode_settings =
        [&](const std::string &app, const std::string &mode, const openthx::Blob &device, std::string &path) {
            path.clear();
            // openTHX's own mode: the device settings as the app's settings,
            // which is what real THX plays when its service has not matched
            // the stream to its app (EQ, bass, normalization; no virtual
            // speakers or room).
            if (mode == "crisp") return device;
            if (mode == "stereo") {
                path = app_path(app, "stereo");
                openthx::Blob b = app.empty() ? openthx::Blob() : read_file(path);
                if (b.empty()) path.clear();
                return b.empty() ? device : b;
            }
            if (mode == "spatial") {
                path = profile_path("spatial");
                openthx::Blob b = read_file(path);
                if (b.empty() && !device.empty()) write_file(path, b = openthx::razer_gaming(device));
                return b;
            }
            path = app_path(app, mode);
            openthx::Blob b = read_file(path);
            if (b.empty()) {
                const auto &g = st.games[app];
                openthx::Blob preset = read_file(profile_path(mode == "IMM" ? g.imm : g.com)), previous;
                std::string ignored;
                previous = mode_settings(app, "spatial", device, ignored);
                if (!preset.empty() && !previous.empty()) {
                    CreateDirectoryA((profiles_dir + "\\apps").c_str(), nullptr);
                    write_file(path, b = openthx::razer_custom(previous, preset));
                }
            }
            return b;
        };
    std::string stream_path;  // where edits to the stream settings are saved
    openthx::Blob device = read_file(profile_path("device")), comm = read_file(profile_path("comm")), stream;
    // Razer rebuilds an app's settings from its previous ones when its mode
    // changes: Stereo is PRESET 0 of them, a game mode the game's preset
    // applied to them.
    auto mode_changed = [&](const std::string &app, const std::string &old_mode, const std::string &new_mode) {
        if (old_mode == new_mode) return;
        std::string ignored;
        openthx::Blob previous = mode_settings(app, old_mode, device, ignored);
        if (previous.empty()) return;
        CreateDirectoryA((profiles_dir + "\\apps").c_str(), nullptr);
        if (new_mode == "stereo") {
            write_file(app_path(app, "stereo"), openthx::razer_preset0(previous));
        } else if (new_mode == "IMM" || new_mode == "COM") {
            const auto &g = st.games[app];
            openthx::Blob preset = read_file(profile_path(new_mode == "IMM" ? g.imm : g.com));
            if (!preset.empty()) write_file(app_path(app, new_mode), openthx::razer_custom(previous, preset));
        }
    };
    if (!profile_given) {
        stream = mode_settings("", "spatial", device, stream_path);
        profile = mode_title(st, "", "spatial");
    } else {
        stream = read_file(profile_path(profile));
    }
    st.profile = profile;
    // Razer THX's current settings for `app` (its per-app blob; an app without
    // one gets the device settings, which is what the renderer starts with).
    // Returns false when THX's settings cannot be read.
    auto razer_settings = [&](const std::string &app, openthx::Blob &s, openthx::Blob &d, openthx::Blob &c) {
        d = read_razer_blob(L"Devices", L"HP_22AD");
        if (d.empty()) return false;
        openthx::Blob cm = read_razer_blob(L"Devices", L"COM_22AD");
        c = cm.empty() ? comm : cm;
        s = app.empty() ? openthx::Blob() : read_razer_blob(L"Apps", widen(app));
        if (s.empty()) s = d;
        return true;
    };
    if (profile == kRazerLive || profile == kRazerDevice) {
        if (!razer_settings("", stream, device, comm)) {
            fprintf(stderr, "openthx: Razer THX settings not found; using profile spotify\n");
            st.profile = profile = "spotify";
            stream = read_file(profile_path(profile));
        }
    }
    if (stream.empty()) {
        fprintf(stderr, "openthx: profile %s not found in %s\n", profile.c_str(), profiles_dir.c_str());
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en);
    IMMDevice *cable_dev = find_device(en, eRender, widen(vol_name), &st.input_name);
    st.outputs = list_outputs(en, vol_name, thx_name);
    // Started without --out (e.g. at logon): the headphones picked in the app.
    if (out_name.empty()) {
        auto saved = read_lines(profiles_dir + "\\output.txt");
        if (!saved.empty()) out_name = saved.front();
    }
    // The headphones: as asked, else Windows' default output if it is a real
    // device, else the first real device.
    IMMDevice *out_dev = out_name.empty() ? nullptr : find_device(en, eRender, widen(out_name), &st.output_name);
    if (!out_dev && !out_name.empty()) fprintf(stderr, "openthx: output '%s' not found\n", out_name.c_str());
    if (!out_dev) {
        IMMDevice *def = nullptr;
        std::string def_name;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &def))) {
            IPropertyStore *props = nullptr;
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(def->OpenPropertyStore(STGM_READ, &props)) && SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) &&
                pv.vt == VT_LPWSTR)
                def_name = narrow(pv.pwszVal);
            PropVariantClear(&pv);
            if (props) props->Release();
            def->Release();
        }
        std::string pick = std::find(st.outputs.begin(), st.outputs.end(), def_name) != st.outputs.end() ? def_name
                           : st.outputs.empty()                                                       ? ""
                                                                                                     : st.outputs.front();
        if (!pick.empty()) out_dev = find_device(en, eRender, widen(pick), &st.output_name);
    }
    if (!cable_dev || !out_dev) {
        fprintf(stderr, "openthx: output device '%s' not found\n", !cable_dev ? vol_name.c_str() : out_name.c_str());
        return relaunch_later(managed, 1);
    }
    IAudioEndpointVolume *volume = nullptr, *out_volume = nullptr;
    cable_dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&volume);
    out_dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&out_volume);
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

    Stream ren;
    if (!open_stream(out_dev, ren, "output", true)) return relaunch_later(managed, 1);
    // Compare = switching Windows' output between the cable (openTHX) and the
    // real THX Spatial device, so apps go through one or the other.
    {
        std::lock_guard<std::mutex> g(st.lock);
        st.cable_id = device_id(cable_dev);
        if (IMMDevice *d = find_device(en, eRender, widen(thx_name))) st.thx_id = device_id(d);
        st.thx_available = !st.thx_id.empty();
    }
    fprintf(stderr, "openthx: apps on %s -> THX -> %s%s\n", st.input_name.c_str(), st.output_name.c_str(),
            st.thx_available ? " (compare with real THX available)" : "");

    // Load the DLL once up front, so a missing or different DLL is reported now.
    {
        openthx::ThxApo probe;
        probe.verbose = verbose;
        if (!probe.load(dll.c_str())) return 1;
    }
    // THX's MFX resampler, one per ear, when the headphones run at another rate.
    ThxMfxResampler resample[2];
    const int out_block = (int)((float)ren.rate / 100.0 + 0.5);  // frames per 10 ms block, as the MFX computes it
    std::vector<float> ear_in(kBlock), ear_out(out_block);
    if (ren.rate != kRate) {
        std::vector<float> table(ThxMfxResampler::kTable);
        bool exact = thx_mfx_table_from_dll(GetModuleHandleW(dll.c_str()), kRate, table.data());
        for (auto &r : resample) r.init(kRate, exact ? table.data() : nullptr);
        fprintf(stderr, "openthx: output at %d Hz through THX's resampler (%s table)\n", ren.rate, exact ? "DLL" : "formula");
    }
    fprintf(stderr, "openthx: running, %d -> 2 channels per app, output %d Hz, control on 127.0.0.1:%d. Type 'quit' to stop.\n",
            channels, ren.rate, port);

    st.stream = stream;
    st.device = device;
    st.comm = comm;
    std::atomic<bool> quit{false};
    std::thread server([&]() { control_server(st, port, quit); });
    std::thread console([&]() {  // stdin may be closed when started without a console
        std::string line;
        while (!quit && std::getline(std::cin, line))
            if (line == "quit") quit = true;
    });

    // Settings for one app: a profile picked by hand (`override`) applies to
    // every app; otherwise each app uses its own mode. The key says which
    // settings a pipe has, so it is only updated when they change.
    std::string override_profile = profile_given ? profile : "";
    bool spatial_off = false;  // Stereo mode: Razer's SPATIAL OFF for every app
    auto settings_for = [&](const std::string &exe, openthx::Blob &s, std::string &path, std::string &key, openthx::Blob &d,
                            openthx::Blob &c) {
        path.clear();
        d = device;
        c = comm;
        if (spatial_off) {
            std::string ignored;
            s = openthx::razer_preset0(mode_settings(exe, effective_mode(st, exe), device, ignored));
            d = spatial_off_device(device);
            c = spatial_off_comm(comm);
            key = "off";
        } else if (override_profile == kRazerDevice || override_profile == kRazerLive) {
            openthx::Blob d, c;
            razer_settings(override_profile == kRazerLive ? exe : "", s, d, c);
            key = override_profile + ":" + std::string(s.begin(), s.end());
        } else if (!override_profile.empty()) {
            path = profile_path(override_profile);
            s = read_file(path);
            key = "profile:" + override_profile;
        } else {
            std::string m = effective_mode(st, exe);
            s = mode_settings(exe, m, device, path);
            key = "mode:" + m + ":" + path;
        }
        key += "|" + std::string(d.begin(), d.end()) + "|" + std::string(c.begin(), c.end()) + "|" + std::string(s.begin(), s.end());
    };
    std::vector<std::unique_ptr<openthx::AppPipe>> pipes;
    auto apply_settings = [&](openthx::AppPipe &p) {
        openthx::Blob s, d, c;
        std::string path, key;
        settings_for(p.exe, s, path, key, d, c);
        if (s.empty() || key == p.settings_key) return;
        p.settings_key = key;
        p.stream_path = path;
        p.thx.set_settings(s, d, c);
    };
    auto start_pipe = [&](const openthx::AppSession &a) -> bool {
        auto p = std::make_unique<openthx::AppPipe>();
        p->pid = a.pid;
        p->exe = a.exe;
        p->volume = p->gain = a.volume;
        p->capture_gain = a.capture_gain;
        p->client = openthx::open_process_loopback(a.pid, channels, p->event);
        if (!p->client || FAILED(p->client->GetService(__uuidof(IAudioCaptureClient), (void **)&p->capture))) {
            fprintf(stderr, "openthx: cannot capture %s (pid %lu)\n", a.exe.c_str(), (unsigned long)a.pid);
            return false;
        }
        // Capture from now on, while THX starts (the capture buffer holds 2 s),
        // so the start of the app's audio is not lost.
        p->client->Start();
        ULONGLONG t0 = GetTickCount64();
        openthx::Blob s, d, c;
        std::string key;
        settings_for(a.exe, s, p->stream_path, key, d, c);
        p->settings_key = key;
        p->thx.verbose = verbose;
        if (!p->thx.load(dll.c_str())) return false;
        p->thx.set_settings(s, d, c);
        p->last_data = GetTickCount64();
        fprintf(stderr, "openthx: %s (pid %lu) playing (THX loaded in %llu ms)\n", a.exe.c_str(), (unsigned long)a.pid,
                (unsigned long long)(GetTickCount64() - t0));
        pipes.push_back(std::move(p));
        return true;
    };
    std::map<DWORD, ULONGLONG> failed_pids;  // do not retry a failing app every 50 ms
    std::set<DWORD> surround_pids;           // apps that sent surround: THX gets every channel
    // Speaker test: a pipe without capture, fed in real time with test sounds
    // and processed like an app in THX Spatial Audio mode (Razer plays its
    // test clips through a spatial stream too).
    openthx::AppPipe *test_pipe = nullptr;
    std::vector<int> test_queue;   // channels still to play
    std::vector<float> test_signal;
    size_t test_pos = 0;
    ULONGLONG test_start = 0;
    uint32_t test_seed = 12345;
    auto start_test_pipe = [&]() -> bool {
        if (test_pipe) return true;
        auto p = std::make_unique<openthx::AppPipe>();
        p->exe = "openTHX test";
        std::string path;
        openthx::Blob s = mode_settings("", "spatial", device, path);
        p->settings_key = "test";
        if (!p->thx.load(dll.c_str())) return false;
        p->thx.set_settings(s, device, comm);
        if (!p->thx.start(channels, kBlock)) return false;
        p->last_data = GetTickCount64();
        test_pipe = p.get();
        pipes.push_back(std::move(p));
        return true;
    };
    const char *dump_dir = getenv("OPENTHX_DUMP");

    std::vector<float> block_in((size_t)kBlock * channels), block_out((size_t)kBlock * 2), mix((size_t)kBlock * 2);
    const size_t max_queue = (size_t)kBlock * 2 * 10;  // > 100 ms queued: the clocks drifted apart
    int exit_code = 0;
    HeadphoneMeter meter;
    if (!meter.open(out_dev)) fprintf(stderr, "openthx: headphone level meter unavailable\n");
    ren.client->Start();
    ULONGLONG last_default_check = 0, last_app_check = 0, last_razer_check = 0, last_helper_check = 0;
    // Fade in after a switch to openTHX, so audio arriving before the app's
    // volume is known is not heard. Real THX has no fade; within a mode the
    // output is left untouched.
    const float fade_step = (float)kBlock / (0.3f * 48000.0f);
    float fade = 1.0f;
    const bool fade_on_switch = !getenv("OPENTHX_NO_FADE");  // A/B tests compare the audio without it
    std::string prev_mode;  // Windows' output at the last check; a switch to the cable fades in
    while (!quit) {
        if (ren.lost) {
            // Streams on a vanished device never recover; exit so the app (or
            // relaunch_later) starts a fresh engine on the devices there now.
            fprintf(stderr, "openthx: audio device lost (output); exiting\n");
            exit_code = 3;
            break;
        }
        std::vector<HANDLE> events = {ren.event};
        for (auto &p : pipes) events.push_back(p->event);
        DWORD w = WaitForMultipleObjects((DWORD)std::min<size_t>(events.size(), MAXIMUM_WAIT_OBJECTS), events.data(), FALSE, 200);
        meter.poll(st);
        if (GetTickCount64() - last_app_check > 50) {
            last_app_check = GetTickCount64();
            app_volume.update(st);
            update_mode_from_default(en, st);
            {
                std::lock_guard<std::mutex> g(st.lock);
                if (fade_on_switch && !prev_mode.empty() && st.mode != prev_mode && st.mode == "openthx") fade = 0.0f;  // switched to openTHX
                prev_mode = st.mode;
                if ((st.mode == "bypass") != spatial_off) {
                    spatial_off = st.mode == "bypass";
                    for (auto &p : pipes) apply_settings(*p);
                }
            }
            // Import from Razer now, even with nothing playing.
            {
                std::lock_guard<std::mutex> g(st.lock);
                if (st.pending_import) {
                    st.pending_import = false;
                    if (import_razer(st)) {
                        for (auto &[a, m] : st.app_modes) add_known_app(st, a);
                        st.auto_dirty = true;
                        st.settings_version++;
                        fprintf(stderr, "openthx: imported Razer THX settings\n");
                    }
                    device = read_file(profile_path("device"));
                    comm = read_file(profile_path("comm"));
                }
            }
            // Follow the apps on the cable: a pipe per app playing, closed when
            // its session goes away or it has been silent for 10 s.
            auto list = openthx::list_sessions(sessions);
            // Process loopback records an app on every device, not only the
            // cable. When Windows' output is not the cable (real THX or another
            // device), the app is already heard there: capture nothing, or the
            // headphones get the app twice.
            bool on_cable;
            {
                std::lock_guard<std::mutex> g(st.lock);
                on_cable = st.mode == "openthx" || st.mode == "bypass";
            }
            std::map<DWORD, DWORD> parents;
            for (auto &a : list) {
                if (!on_cable) break;
                auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->pid == a.pid; });
                if (it != pipes.end()) {
                    (*it)->volume = a.volume;
                    (*it)->capture_gain = a.capture_gain;
                    continue;
                }
                // Never capture ourselves: that is openTHX's own output.
                if (!a.active || a.exe.empty() || a.pid == GetCurrentProcessId() || pipes.size() + 1 >= MAXIMUM_WAIT_OBJECTS) continue;
                if (failed_pids.count(a.pid) && GetTickCount64() - failed_pids[a.pid] < 10000) continue;
                if (parents.empty()) parents = openthx::parent_pids();
                bool covered = false;  // an ancestor's capture already includes it
                for (DWORD q = parents[a.pid], hops = 0; q && hops < 16 && !covered; q = parents[q], hops++)
                    covered = std::any_of(pipes.begin(), pipes.end(), [&](auto &p) { return p->pid == q; });
                if (covered) continue;
                if (!start_pipe(a)) failed_pids[a.pid] = GetTickCount64();
                std::lock_guard<std::mutex> g(st.lock);
                add_known_app(st, a.exe);
                if (!a.title.empty()) st.app_titles[a.exe] = a.title;
            }
            pipes.erase(std::remove_if(pipes.begin(), pipes.end(),
                                       [&](auto &p) {
                                           if (p.get() == test_pipe) {
                                               bool done = test_queue.empty() && p->fifo.empty();
                                               if (done) test_pipe = nullptr;
                                               return done;
                                           }
                                           bool listed = std::any_of(list.begin(), list.end(), [&](auto &a) { return a.pid == p->pid; });
                                           bool idle = GetTickCount64() - p->last_data > 10000;
                                           bool stop = !listed || idle || p->failed || !on_cable;
                                           if (stop)
                                               fprintf(stderr, "openthx: %s (pid %lu) stopped\n", p->exe.c_str(), (unsigned long)p->pid);
                                           return stop;
                                       }),
                        pipes.end());
            bool dirty;
            std::vector<std::pair<std::string, std::string>> changes;  // app, old mode, new mode
            std::vector<std::string> new_modes;
            {
                std::lock_guard<std::mutex> g(st.lock);
                st.active_apps.clear();
                for (auto &p : pipes)
                    if (p.get() != test_pipe) st.active_apps.push_back(p->exe);
                dirty = st.auto_dirty;
                st.auto_dirty = false;
                changes.swap(st.mode_changes);
                for (auto &[app, old_mode] : changes) new_modes.push_back(effective_mode(st, app));
            }
            for (size_t i = 0; i < changes.size(); i++) mode_changed(changes[i].first, changes[i].second, new_modes[i]);
            if (dirty) {
                override_profile.clear();  // an app's mode was set: back to per-app modes
                for (auto &p : pipes) apply_settings(*p);
            }
        }
        if (GetTickCount64() - last_default_check > 500) {  // headphone volume, for the level display
            float scalar = 0, db = 0;
            BOOL mute = FALSE;
            if (out_volume) {
                out_volume->GetMasterVolumeLevelScalar(&scalar);
                out_volume->GetMasterVolumeLevel(&db);
                out_volume->GetMute(&mute);
            }
            {
                std::lock_guard<std::mutex> g(st.lock);
                st.hp_volume = mute ? 0 : scalar;
                st.hp_volume_db = mute ? -120 : db;
            }
            last_default_check = GetTickCount64();
        }
        if (st.thx_available && GetTickCount64() - last_helper_check > 2000) {
            last_helper_check = GetTickCount64();
            keep_razer_helper_running();
        }
        if (w == WAIT_OBJECT_0) {
            if (!feed(ren)) {
                std::lock_guard<std::mutex> g(st.lock);
                st.underruns++;
            }
            // Only the test sound runs on the output's clock; apps wake the
            // loop with their own capture events.
            bool test_busy;
            {
                std::lock_guard<std::mutex> g(st.lock);
                test_busy = test_pipe || st.pending_test != -2;
            }
            if (!test_busy) continue;
        }
        for (auto &p : pipes) p->drain(channels);

        std::string mode, change, blob_name, focus;
        bool blobs = false;
        openthx::Blob next_stream, next_device, next_comm;
        {
            std::lock_guard<std::mutex> g(st.lock);
            mode = st.mode;
            focus = st.app_name;
            change.swap(st.pending_profile);
            if (st.pending_blobs) {
                blobs = true;
                st.pending_blobs = false;
                next_stream.swap(st.next_stream);
                next_device.swap(st.next_device);
                next_comm.swap(st.next_comm);
                blob_name = st.next_name;
            }
        }
        if (!change.empty()) {  // a profile picked by hand, for every app
            override_profile = change.rfind("mode:", 0) == 0 ? "" : change;
            for (auto &p : pipes) apply_settings(*p);
            fprintf(stderr, "openthx: profile %s\n", override_profile.empty() ? "(per app)" : override_profile.c_str());
        }
        if (blobs) {
            // Edits from the app: the device settings apply to every app; the
            // stream settings to the app shown and every app sharing its file.
            if (!next_device.empty()) {
                device = next_device;
                write_file(profile_path("device"), device);
            }
            if (!next_comm.empty() && next_comm != comm) {
                comm = next_comm;
                write_file(profile_path("comm"), comm);
            }
            auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->exe == focus; });
            std::string path = it != pipes.end() ? (*it)->stream_path : "";
            if (!path.empty() && next_stream != device) write_file(path, next_stream);
            for (auto &p : pipes) {
                if (path.empty() ? p->exe == focus : p->stream_path == path) {
                    p->thx.set_settings(next_stream, device, comm);
                    p->settings_key = "edited";
                } else {
                    apply_settings(*p);
                }
            }
            std::lock_guard<std::mutex> g(st.lock);
            st.stream = next_stream;
            st.device = device;
            st.comm = comm;
            fprintf(stderr, "openthx: settings updated (%s)\n", blob_name.c_str());
        }
        // Follow Razer THX's own settings when a live Razer profile is picked.
        if ((override_profile == kRazerDevice || override_profile == kRazerLive) && GetTickCount64() - last_razer_check > 500) {
            last_razer_check = GetTickCount64();
            openthx::Blob s, d, c;
            if (razer_settings("", s, d, c) && (d != device || c != comm)) {
                device = d;
                comm = c;
            }
            for (auto &p : pipes) apply_settings(*p);
        }
        // What the UI shows: the settings of the app in focus.
        {
            auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->exe == focus; });
            if (it != pipes.end()) {
                openthx::Blob s, d, c;
                std::string path, key;
                settings_for(focus, s, path, key, d, c);
                std::string title = !override_profile.empty() ? override_profile : mode_title(st, focus, effective_mode(st, focus));
                std::lock_guard<std::mutex> g(st.lock);
                if (st.profile != title || ((*it)->settings_key != "edited" && st.stream != s)) {
                    st.profile = title;
                    st.stream = s;
                    st.device = device;
                    st.comm = comm;
                    st.settings_version++;
                }
            }
        }

        // Speaker test: queue the speakers asked for and feed their sounds in
        // real time.
        {
            int ask;
            {
                std::lock_guard<std::mutex> g(st.lock);
                ask = st.pending_test;
                st.pending_test = -2;
            }
            if (ask == -3) {
                test_queue.clear();
                test_signal.clear();
                if (test_pipe) test_pipe->fifo.clear();
            } else if (ask >= -1 && ask < channels && channels >= 2) {
                // Razer's order: centre, front right, front left, rear right,
                // rear left, side right, side left (no subwoofer).
                test_queue = ask == -1 ? std::vector<int>{2, 1, 0, 7, 6, 5, 4} : std::vector<int>{ask};
                test_queue.erase(std::remove_if(test_queue.begin(), test_queue.end(), [&](int c) { return c >= channels; }),
                                 test_queue.end());
                test_signal.clear();
                if (test_pipe) test_pipe->fifo.clear();
                if (!start_test_pipe()) test_queue.clear();
            }
            if (test_pipe) {
                if (test_pos >= test_signal.size() && !test_queue.empty()) {
                    test_signal = test_sound(test_queue.front(), channels, test_seed);
                    test_pos = 0;
                    test_start = GetTickCount64();
                    std::lock_guard<std::mutex> g(st.lock);
                    st.test_channel = test_queue.front();
                    test_queue.erase(test_queue.begin());
                }
                size_t due = std::min(test_signal.size(), (size_t)((GetTickCount64() - test_start + 30) * 48) * channels);
                if (due > test_pos) {
                    test_pipe->fifo.insert(test_pipe->fifo.end(), test_signal.begin() + test_pos, test_signal.begin() + due);
                    test_pos = due;
                    test_pipe->last_data = GetTickCount64();
                }
                if (test_pos >= test_signal.size() && test_queue.empty() && test_pipe->fifo.empty()) {
                    std::lock_guard<std::mutex> g(st.lock);
                    st.test_channel = -1;
                }
            }
        }

        // Mix one 10 ms block whenever every app that is delivering audio has
        // one; an app that has fallen 30 ms behind the others counts as silent.
        float in_peak = 0, out_peak = 0;
        bool produced = false;
        for (;;) {
            size_t need = block_in.size(), most = 0;
            bool waiting = false;
            for (auto &p : pipes) {
                most = std::max(most, p->fifo.size());
                if (p->fifo.size() < need && GetTickCount64() - p->last_data < 60) waiting = true;
            }
            if (most < need || (waiting && most < need * 3)) break;
            produced = true;
            std::fill(mix.begin(), mix.end(), 0.0f);
            float block_peak = 0;
            for (auto &p : pipes) {
                if (p->fifo.size() < need) continue;
                memcpy(block_in.data(), p->fifo.data(), need * sizeof(float));
                p->fifo.erase(p->fifo.begin(), p->fifo.begin() + need);
                // Windows applies an app's volume after THX: undo it on the
                // capture (which has it), run THX, apply it again.
                float app = p->volume;
                if (p->capture_gain > 1e-6f)
                    for (float &v : block_in) v /= p->capture_gain;
                float pipe_peak = 0, surround_peak = 0;
                for (size_t i = 0; i < block_in.size(); i++) {
                    pipe_peak = std::max(pipe_peak, fabsf(block_in[i]));
                    if ((int)(i % channels) >= 2) surround_peak = std::max(surround_peak, fabsf(block_in[i]));
                }
                block_peak = std::max(block_peak, pipe_peak);
                if (p.get() != test_pipe && p->thx_channels == 0) {
                    if (pipe_peak == 0) continue;  // nothing heard yet: THX starts on the app's first sound
                    p->thx_channels = surround_peak > 0 || surround_pids.count(p->pid) ? channels : 2;
                    if (!p->thx.start(p->thx_channels, kBlock)) {
                        fprintf(stderr, "openthx: THX failed to start for %s\n", p->exe.c_str());
                        p->failed = true;
                        continue;
                    }
                    fprintf(stderr, "openthx: %s: THX started with %d input channels\n", p->exe.c_str(), p->thx_channels);
                }
                if (p->thx_channels == 2 && channels != 2) {
                    if (surround_peak > 0) {  // surround after all: restart this app's pipe with every channel
                        surround_pids.insert(p->pid);
                        p->failed = true;
                        continue;
                    }
                    for (int f = 0; f < kBlock; f++) {
                        block_in[f * 2] = block_in[f * channels];
                        block_in[f * 2 + 1] = block_in[f * channels + 1];
                    }
                }
                p->thx.process(block_in.data(), block_out.data());
                if (dump_dir) {  // debugging: each app's THX input and output, block by block
                    if (!p->dump_in) {
                        std::string base = std::string(dump_dir) + "\\" + p->exe + "." + std::to_string(p->pid);
                        p->dump_in = fopen((base + ".in.f32").c_str(), "wb");
                        p->dump_out = fopen((base + ".out.f32").c_str(), "wb");
                    }
                    fwrite(block_in.data(), sizeof(float), (size_t)kBlock * (p->thx_channels ? p->thx_channels : channels), p->dump_in);
                    fwrite(block_out.data(), sizeof(float), block_out.size(), p->dump_out);
                    fflush(p->dump_in);
                    fflush(p->dump_out);
                }
                for (int f = 0; f < kBlock; f++) {  // ramped across the block to avoid zipper noise
                    float g = p->gain + (app - p->gain) * (f + 1) / kBlock;
                    mix[f * 2] += block_out[f * 2] * g;
                    mix[f * 2 + 1] += block_out[f * 2 + 1] * g;
                }
                p->gain = app;
            }
            in_peak = std::max(in_peak, block_peak);
            float next_fade = std::min(1.0f, fade + fade_step);
            for (int f = 0; f < kBlock; f++) {
                float g = fade + (next_fade - fade) * (f + 1) / kBlock;
                mix[f * 2] *= g;
                mix[f * 2 + 1] *= g;
            }
            if (block_peak >= 1e-5f) fade = next_fade;  // hold at the start until audio arrives

            // Mirror the cable slider onto the headphones while the cable is the
            // output (with real THX, its service sets the headphone volume).
            if (volume && out_volume && (mode == "openthx" || mode == "bypass")) {
                float level = 0.0f, current = -1.0f;
                BOOL mute = FALSE, current_mute = FALSE;
                volume->GetMasterVolumeLevelScalar(&level);
                volume->GetMute(&mute);
                out_volume->GetMasterVolumeLevelScalar(&current);
                out_volume->GetMute(&current_mute);
                if (fabsf(level - current) > 0.001f) out_volume->SetMasterVolumeLevelScalar(level, nullptr);
                if (mute != current_mute) out_volume->SetMute(mute, nullptr);
                std::lock_guard<std::mutex> g(st.lock);
                st.gain = mute ? 0.0f : level;
            }
            const std::vector<float> &out = mix;
            for (float v : out) out_peak = std::max(out_peak, fabsf(v));
            if (ren.rate == kRate) {
                ren.fifo.insert(ren.fifo.end(), out.begin(), out.end());
            } else {
                size_t at = ren.fifo.size();
                ren.fifo.resize(at + (size_t)out_block * 2);
                for (int c = 0; c < 2; c++) {
                    for (int f = 0; f < kBlock; f++) ear_in[f] = out[f * 2 + c];
                    resample[c].push(ear_in.data(), kBlock);
                    resample[c].pull(ear_out.data(), out_block, kRate, ren.rate);
                    for (int f = 0; f < out_block; f++) ren.fifo[at + f * 2 + c] = ear_out[f];
                }
            }
        }
        if (ren.fifo.size() > max_queue) {
            ren.fifo.erase(ren.fifo.begin(), ren.fifo.end() - (size_t)kBlock * 2 * 2);
            std::lock_guard<std::mutex> g(st.lock);
            st.glitches++;  // audio dropped: the clocks drifted apart
        }
        if (produced) {
            std::lock_guard<std::mutex> g(st.lock);
            st.in_peak = in_peak;
            st.out_peak = out_peak;
        }
    }
    quit = true;
    ren.client->Stop();
    pipes.clear();
    server.join();
    console.detach();
    return exit_code == 3 ? relaunch_later(managed, exit_code) : exit_code;
}
