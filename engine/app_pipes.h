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
                                    400000, 0, (WAVEFORMATEX *)&f, nullptr)) ||
        FAILED(h.client->SetEventHandle(event))) {
        h.client->Release();
        return nullptr;
    }
    return h.client;
}

// An app with audio sessions on the cable.
struct AppSession {
    DWORD pid = 0;
    std::string exe;
    float volume = 1;  // the app's own volume (0 when muted)
    bool active = false;
};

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
        AudioSessionState state = AudioSessionStateInactive;
        DWORD pid = 0;
        if (SUCCEEDED(ctl->QueryInterface(__uuidof(IAudioSessionControl2), (void **)&ctl2)) && ctl2->IsSystemSoundsSession() != S_OK &&
            SUCCEEDED(ctl2->GetProcessId(&pid)) && pid && SUCCEEDED(ctl->QueryInterface(__uuidof(ISimpleAudioVolume), (void **)&vol))) {
            ctl->GetState(&state);
            float v = 1;
            BOOL mute = FALSE;
            vol->GetMasterVolume(&v);
            vol->GetMute(&mute);
            AppSession &s = by_pid[pid];
            s.pid = pid;
            s.volume = mute ? 0.0f : v;
            s.active = s.active || state == AudioSessionStateActive;
        }
        if (vol) vol->Release();
        if (ctl2) ctl2->Release();
        ctl->Release();
    }
    list->Release();
    std::vector<AppSession> out;
    for (auto &[pid, s] : by_pid) {
        s.exe = process_exe(pid);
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
    std::string stream_path;  // file holding this app's stream settings ("" for stereo)
    float volume = 1, gain = 1;  // app volume now, and as applied to the previous block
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
