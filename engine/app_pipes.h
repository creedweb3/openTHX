// Per-app capture. Windows gives every app's stream its own THX effect
// instance; openTHX does the same: each app playing into the cable is
// captured on its own with Windows' process loopback (float, bit-exact,
// after the app's own volume) and gets its own ThxApo.
#pragma once

#include "thx_apo.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace openthx {

// From audioclientactivationparams.h (Windows SDK 10.0.20348+), which
// llvm-mingw does not ship.
enum AUDIOCLIENT_ACTIVATION_TYPE { AUDIOCLIENT_ACTIVATION_TYPE_DEFAULT = 0, AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1 };
enum PROCESS_LOOPBACK_MODE {
    PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0,
    PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE = 1
};
struct AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS {
    DWORD TargetProcessId;
    PROCESS_LOOPBACK_MODE ProcessLoopbackMode;
};
struct AUDIOCLIENT_ACTIVATION_PARAMS {
    AUDIOCLIENT_ACTIVATION_TYPE ActivationType;
    union {
        AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS ProcessLoopbackParams;
    };
};

inline const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

struct ActivateHandler : IActivateAudioInterfaceCompletionHandler {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    IAudioClient *client = nullptr;
    ~ActivateHandler() { CloseHandle(done); }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IActivateAudioInterfaceCompletionHandler) || iid == __uuidof(IAgileObject)) {
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation *op) override {
        IUnknown *unk = nullptr;
        HRESULT hr = E_FAIL;
        op->GetActivateResult(&hr, &unk);
        if (SUCCEEDED(hr) && unk) {
            unk->QueryInterface(__uuidof(IAudioClient), (void **)&client);
            unk->Release();
        }
        SetEvent(done);
        return S_OK;
    }
};

// Event-driven process loopback of `pid` and its child processes, float at
// 48 kHz with `channels` channels (the cable's channel count, so Windows does
// not downmix).
inline IAudioClient *open_process_loopback(DWORD pid, int channels, HANDLE event) {
    AUDIOCLIENT_ACTIVATION_PARAMS params = {};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv = {};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(params);
    pv.blob.pBlobData = (BYTE *)&params;
    ActivateHandler h;
    IActivateAudioInterfaceAsyncOperation *op = nullptr;
    if (FAILED(ActivateAudioInterfaceAsync(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &pv, &h, &op))) return nullptr;
    WaitForSingleObject(h.done, 3000);
    if (op) op->Release();
    if (!h.client) return nullptr;
    WAVEFORMATEXTENSIBLE f = {};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = (WORD)channels;
    f.Format.nSamplesPerSec = 48000;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = (WORD)(channels * 4);
    f.Format.nAvgBytesPerSec = 48000 * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(f) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = channels == 8 ? 0x63F : channels == 6 ? 0x60F : 0x3;
    f.SubFormat = kSubtypeFloat;
    if (FAILED(h.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    20000000, 0, (WAVEFORMATEX *)&f, nullptr)) ||  // 2 s: holds audio while THX starts
        FAILED(h.client->SetEventHandle(event))) {
        h.client->Release();
        return nullptr;
    }
    return h.client;
}

// An app with audio sessions on the cable.
struct AppSession {
    DWORD pid = 0;
    std::string exe, title;  // title: the program's own description, as Razer's list shows
    float volume = 1;        // the app's own volume (0 when muted)
    float capture_gain = 1;  // what Windows applies before capture: volume times the channel volumes
    bool active = false;
};

// Windows applies an app's volume as fl32(x * gain), and limits the cable's
// mix above about 0.985 of full scale; real THX sees the app's audio before
// both. Setting the session's channel volumes (hidden from the app's own
// slider) to exactly 0.5 keeps the capture below the limiter and makes the
// scaling exact (powers of two), so the engine can undo it bit for bit.
constexpr float kChannelHeadroom = 0.5f;

inline std::string narrow_utf8(const wchar_t *w) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? len - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len, nullptr, nullptr);
    return out;
}

// The FileDescription of a process's executable ("Brave Browser", "TIDAL").
inline std::string process_title(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return "";
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    std::string out;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        DWORD ignored = 0, size = GetFileVersionInfoSizeW(path, &ignored);
        std::vector<BYTE> info(size);
        struct Translation {
            WORD language, codepage;
        } *tr = nullptr;
        UINT len = 0;
        if (size && GetFileVersionInfoW(path, 0, size, info.data()) &&
            VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", (void **)&tr, &len) && len >= sizeof(Translation)) {
            wchar_t key[64];
            swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->language, tr->codepage);
            wchar_t *desc = nullptr;
            if (VerQueryValueW(info.data(), key, (void **)&desc, &len) && desc && len > 1) out = narrow_utf8(desc);
        }
    }
    CloseHandle(h);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline std::string process_exe(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return "";
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    std::string out;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        const wchar_t *base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        int len = WideCharToMultiByte(CP_UTF8, 0, base, -1, nullptr, 0, nullptr, nullptr);
        out.resize(len > 0 ? len - 1 : 0);
        WideCharToMultiByte(CP_UTF8, 0, base, -1, out.data(), len, nullptr, nullptr);
    }
    CloseHandle(h);
    return out;
}

// Sessions of real processes (not the system sounds session), one per pid;
// a process with several sessions counts as active if any is.
inline std::vector<AppSession> list_sessions(IAudioSessionManager2 *manager) {
    std::map<DWORD, AppSession> by_pid;
    IAudioSessionEnumerator *list = nullptr;
    if (!manager || FAILED(manager->GetSessionEnumerator(&list))) return {};
    int count = 0;
    list->GetCount(&count);
    for (int i = 0; i < count; i++) {
        IAudioSessionControl *ctl = nullptr;
        if (FAILED(list->GetSession(i, &ctl))) continue;
        IAudioSessionControl2 *ctl2 = nullptr;
        ISimpleAudioVolume *vol = nullptr;
        IChannelAudioVolume *chan = nullptr;
        AudioSessionState state = AudioSessionStateInactive;
        DWORD pid = 0;
        if (SUCCEEDED(ctl->QueryInterface(__uuidof(IAudioSessionControl2), (void **)&ctl2)) && ctl2->IsSystemSoundsSession() != S_OK &&
            SUCCEEDED(ctl2->GetProcessId(&pid)) && pid && SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), (void **)&vol))) {
            ctl->GetState(&state);
            float v = 1;
            BOOL mute = FALSE;
            vol->GetMasterVolume(&v);
            vol->GetMute(&mute);
            float channel = 1;
            if (SUCCEEDED(ctl->QueryInterface(__uuidof(IChannelAudioVolume), (void **)&chan))) {
                UINT32 n = 0;
                chan->GetChannelCount(&n);
                bool all = n > 0;
                for (UINT32 c = 0; c < n && all; c++) {
                    float cv = 1;
                    chan->GetChannelVolume(c, &cv);
                    all = cv == kChannelHeadroom;
                }
                if (!all && n > 0 && n <= 16) {
                    float levels[16];
                    std::fill(levels, levels + n, kChannelHeadroom);
                    HRESULT hr = chan->SetAllVolumes(n, levels, nullptr);
                    float back = -1;
                    chan->GetChannelVolume(0, &back);
                    if (getenv("OPENTHX_DEBUG"))
                        fprintf(stderr, "openthx: pid %lu: %u channels set to 0.5: hr 0x%08lx, reads back %.9g\n", (unsigned long)pid, n,
                                (unsigned long)hr, back);
                    all = SUCCEEDED(hr);
                }
                if (all) channel = kChannelHeadroom;
            }
            AppSession &s = by_pid[pid];
            s.pid = pid;
            s.volume = mute ? 0.0f : v;
            // Measured: process loopback applies the channel volumes twice
            // (0.5 gives x0.25) and the master volume once.
            s.capture_gain = s.volume * channel * channel;
            s.active = s.active || state == AudioSessionStateActive;
        }
        if (chan) chan->Release();
        if (vol) vol->Release();
        if (ctl2) ctl2->Release();
        ctl->Release();
    }
    list->Release();
    std::vector<AppSession> out;
    for (auto &[pid, s] : by_pid) {
        s.exe = process_exe(pid);
        s.title = process_title(pid);
        out.push_back(s);
    }
    return out;
}

// Parent of each running process, to skip a session whose ancestor is already
// captured (process loopback includes child processes).
inline std::map<DWORD, DWORD> parent_pids() {
    std::map<DWORD, DWORD> parents;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return parents;
    PROCESSENTRY32W e = {};
    e.dwSize = sizeof(e);
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) parents[e.th32ProcessID] = e.th32ParentProcessID;
    CloseHandle(snap);
    return parents;
}

// One app's capture and THX instance.
struct AppPipe {
    DWORD pid = 0;
    std::string exe, settings_key;  // settings_key: which settings the THX instance has
    IAudioClient *client = nullptr;
    IAudioCaptureClient *capture = nullptr;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::vector<float> fifo;  // captured frames, interleaved
    ThxApo thx;
    // Channels THX was started with, 0 until the first audible block. Windows
    // gives THX the app's own format (2 channels for a stereo app), and THX
    // builds one virtual source, with its own reverb, per input channel.
    int thx_channels = 0;
    std::string stream_path;  // file holding this app's stream settings ("" for stereo)
    float volume = 1, gain = 1;  // app volume now, and as applied to the previous block
    float capture_gain = 1;      // gain Windows applied before capture, undone before THX
    ULONGLONG last_data = 0;
    bool failed = false;
    FILE *dump_in = nullptr, *dump_out = nullptr;  // OPENTHX_DUMP debugging

    AppPipe() = default;
    AppPipe(const AppPipe &) = delete;
    ~AppPipe() {
        if (client) client->Stop();
        if (dump_in) fclose(dump_in);
        if (dump_out) fclose(dump_out);
        if (capture) capture->Release();
        if (client) client->Release();
        CloseHandle(event);
    }

    // Move captured frames into fifo.
    void drain(int channels) {
        if (!capture) return;  // the test sound pipe is fed by the engine
        UINT32 n = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = capture->GetNextPacketSize(&n)) && n) {
            BYTE *data = nullptr;
            DWORD flags = 0;
            if (FAILED(hr = capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
            size_t old = fifo.size();
            fifo.resize(old + (size_t)n * channels);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(fifo.begin() + old, fifo.end(), 0.0f);
            else memcpy(&fifo[old], data, (size_t)n * channels * sizeof(float));
            capture->ReleaseBuffer(n);
            last_data = GetTickCount64();
        }
        if (FAILED(hr)) failed = true;
    }
};

}  // namespace openthx
