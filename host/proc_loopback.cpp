// Capture one process tree's audio with Windows' process loopback (float),
// to measure whether it is bit-exact to what the app rendered.
// Usage: proc_loopback <include|exclude> <pid> <seconds> <channels> <out.f32>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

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
#define VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK L"VAD\\Process_Loopback"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <vector>

static const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

struct Handler : IActivateAudioInterfaceCompletionHandler {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    IAudioClient *client = nullptr;
    HRESULT hr = E_FAIL;
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IActivateAudioInterfaceCompletionHandler) ||
            iid == __uuidof(IAgileObject)) {
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation *op) override {
        IUnknown *unk = nullptr;
        HRESULT activate = E_FAIL;
        op->GetActivateResult(&activate, &unk);
        hr = activate;
        if (SUCCEEDED(activate)) unk->QueryInterface(__uuidof(IAudioClient), (void **)&client);
        SetEvent(done);
        return S_OK;
    }
};

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr, "usage: proc_loopback include|exclude <pid> <seconds> <channels> <out.f32>\n");
        return 2;
    }
    bool include = strcmp(argv[1], "include") == 0;
    DWORD pid = (DWORD)atoi(argv[2]);
    double seconds = atof(argv[3]);
    int ch = atoi(argv[4]);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    AUDIOCLIENT_ACTIVATION_PARAMS params = {};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode =
        include ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT pv = {};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(params);
    pv.blob.pBlobData = (BYTE *)&params;
    Handler h;
    IActivateAudioInterfaceAsyncOperation *op = nullptr;
    HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, &h, &op);
    if (FAILED(hr)) {
        fprintf(stderr, "activate failed 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    WaitForSingleObject(h.done, 5000);
    if (!h.client) {
        fprintf(stderr, "activation result 0x%08lX\n", (unsigned long)h.hr);
        return 1;
    }
    WAVEFORMATEXTENSIBLE f = {};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = (WORD)ch;
    f.Format.nSamplesPerSec = 48000;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = (WORD)(ch * 4);
    f.Format.nAvgBytesPerSec = 48000 * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(f) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = ch == 8 ? 0x63F : 0x3;
    f.SubFormat = kSubFloat;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hr = h.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                              200000, 0, (WAVEFORMATEX *)&f, nullptr);
    if (FAILED(hr)) {
        fprintf(stderr, "Initialize failed 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    h.client->SetEventHandle(ev);
    IAudioCaptureClient *cap = nullptr;
    h.client->GetService(__uuidof(IAudioCaptureClient), (void **)&cap);
    std::vector<float> out;
    size_t want = (size_t)(seconds * 48000) * ch;
    h.client->Start();
    ULONGLONG end = GetTickCount64() + (ULONGLONG)(seconds * 1000) + 3000;
    while (out.size() < want && GetTickCount64() < end) {
        WaitForSingleObject(ev, 100);
        UINT32 n = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&n)) && n) {
            BYTE *data = nullptr;
            DWORD flags = 0;
            UINT64 devpos = 0, qpc = 0;
            cap->GetBuffer(&data, &n, &flags, &devpos, &qpc);
            if (getenv("PL_LOG")) fprintf(stderr, "%u %lu %llu %llu\n", n, (unsigned long)flags, (unsigned long long)devpos, (unsigned long long)qpc);
            size_t old = out.size();
            out.resize(old + (size_t)n * ch);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(out.begin() + old, out.end(), 0.0f);
            else memcpy(&out[old], data, (size_t)n * ch * sizeof(float));
            cap->ReleaseBuffer(n);
        }
    }
    h.client->Stop();
    FILE *fo = fopen(argv[5], "wb");
    fwrite(out.data(), sizeof(float), out.size(), fo);
    fclose(fo);
    printf("captured %zu frames\n", out.size() / ch);
    return 0;
}
