#include "thx_apo.h"

#include <windows.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <propsys.h>
#include <evntprov.h>
#include <bcrypt.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace openthx {
namespace {

// ---- APO interfaces (audioenginebaseapo.h is not in mingw) ------------------
// IIDs verified present in RZTHXHPAPO.dll.

const IID IID_IAudioProcessingObject = {0xFD7F2B29, 0x24D0, 0x4B5C, {0xB1, 0x77, 0x59, 0x2C, 0x39, 0xF9, 0xCA, 0x10}};
const IID IID_IAudioProcessingObjectRT = {0x9E1D6A6D, 0xDDBC, 0x4E95, {0xA4, 0xC7, 0xAD, 0x64, 0xBA, 0x37, 0x84, 0x6C}};
const IID IID_IAudioProcessingObjectConfiguration = {0x0E5ED805, 0xABA6, 0x49C3, {0x8F, 0x9A, 0x2B, 0x8C, 0x88, 0x9C, 0x4F, 0xA8}};
const IID IID_IAudioMediaType = {0x4E997F73, 0xB71F, 0x4798, {0x87, 0x3B, 0xED, 0x7D, 0xFC, 0xF1, 0x5B, 0x4D}};
const CLSID CLSID_THX_SFX = {0x9F114604, 0x4D13, 0x490D, {0x9E, 0x94, 0xB0, 0xD4, 0x38, 0x04, 0x45, 0x1D}};
const GUID PKEY_DYS_APO_ID_FMTID = {0xDA29E02B, 0xE54B, 0x46F2, {0xA1, 0x5D, 0x27, 0xA5, 0xD2, 0x56, 0x16, 0xD6}};
const GUID SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
// RZTHXService's per-stream settings object (type library in RZTHXService.exe).
const CLSID CLSID_RzThxSrvHPStreamAPO = {0x107B6B1C, 0xF65D, 0x4DAD, {0xA7, 0x94, 0x6D, 0x27, 0x6D, 0xEA, 0xBD, 0x6E}};
const IID IID_IRzThxSrvHPStreamAPO = {0xF9956117, 0xED1F, 0x4007, {0xBC, 0xDD, 0xC0, 0x4E, 0x46, 0x96, 0x41, 0x0E}};

struct UNCOMPRESSEDAUDIOFORMAT {
    GUID guidFormatType;
    DWORD dwSamplesPerFrame;
    DWORD dwBytesPerSampleContainer;
    DWORD dwValidBitsPerSample;
    FLOAT fFramesPerSecond;
    DWORD dwChannelMask;
};

struct IAudioMediaType : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL *compressed) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsEqual(IAudioMediaType *other, DWORD *flags) = 0;
    virtual const WAVEFORMATEX *STDMETHODCALLTYPE GetAudioFormat() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT *fmt) = 0;
};

enum APO_CONNECTION_BUFFER_TYPE { APO_CONNECTION_BUFFER_TYPE_ALLOCATED = 0 };
enum APO_BUFFER_FLAGS { BUFFER_INVALID = 0, BUFFER_VALID = 1, BUFFER_SILENT = 2 };
constexpr UINT32 APO_CONNECTION_DESCRIPTOR_SIGNATURE = 'ACDS';
constexpr UINT32 APO_CONNECTION_PROPERTY_SIGNATURE = 'ACPS';

struct APO_CONNECTION_DESCRIPTOR {
    APO_CONNECTION_BUFFER_TYPE Type;
    UINT_PTR pBuffer;
    UINT32 u32MaxFrameCount;
    IAudioMediaType *pFormat;
    UINT32 u32Signature;
};

struct APO_CONNECTION_PROPERTY {
    UINT_PTR pBuffer;
    UINT32 u32ValidFrameCount;
    APO_BUFFER_FLAGS u32BufferFlags;
    UINT32 u32Signature;
};

// APOInitSystemEffects (0x38 bytes). Version 2 (0x58) needs a real
// IMMDeviceCollection, so the APO is initialised with version 1.
struct APOInitSystemEffects {
    UINT32 cbSize;
    CLSID clsid;
    IPropertyStore *pAPOEndpointProperties;
    IPropertyStore *pAPOSystemEffectsProperties;
    void *pReserved;
    void *pDeviceCollection;
};

struct IAudioProcessingObject : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Reset() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLatency(LONGLONG *time) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRegistrationProperties(void **props) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 cbDataSize, BYTE *pbyData) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsInputFormatSupported(IAudioMediaType *opposite, IAudioMediaType *requested, IAudioMediaType **supported) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(IAudioMediaType *opposite, IAudioMediaType *requested, IAudioMediaType **supported) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32 *count) = 0;
};

struct IAudioProcessingObjectRT : IUnknown {
    virtual void STDMETHODCALLTYPE APOProcess(UINT32 numIn, APO_CONNECTION_PROPERTY **in, UINT32 numOut, APO_CONNECTION_PROPERTY **out) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 outputFrames) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 inputFrames) = 0;
};

struct IAudioProcessingObjectConfiguration : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE LockForProcess(UINT32 numIn, APO_CONNECTION_DESCRIPTOR **in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR **out) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockForProcess() = 0;
};

DWORD channel_mask(int ch) {
    switch (ch) {
    case 1: return KSAUDIO_SPEAKER_MONO;
    case 2: return KSAUDIO_SPEAKER_STEREO;
    case 6: return KSAUDIO_SPEAKER_5POINT1;
    case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    default: return 0;
    }
}

// Float32 48 kHz WAVEFORMATEXTENSIBLE wrapped in IAudioMediaType.
class MediaType : public IAudioMediaType {
    LONG refs_ = 1;
    WAVEFORMATEXTENSIBLE wf_{};

public:
    explicit MediaType(int channels) {
        wf_.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf_.Format.nChannels = (WORD)channels;
        wf_.Format.nSamplesPerSec = 48000;
        wf_.Format.wBitsPerSample = 32;
        wf_.Format.nBlockAlign = (WORD)(channels * 4);
        wf_.Format.nAvgBytesPerSec = 48000 * wf_.Format.nBlockAlign;
        wf_.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wf_.Samples.wValidBitsPerSample = 32;
        wf_.dwChannelMask = channel_mask(channels);
        wf_.SubFormat = SUBTYPE_IEEE_FLOAT;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IAudioMediaType) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refs_);
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL *c) override {
        *c = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEqual(IAudioMediaType *other, DWORD *flags) override {
        const WAVEFORMATEX *o = other->GetAudioFormat();
        bool same = o && o->cbSize == wf_.Format.cbSize && !memcmp(o, &wf_, sizeof(WAVEFORMATEX) + o->cbSize);
        *flags = same ? 0xF : 0x1;
        return same ? S_OK : S_FALSE;
    }
    const WAVEFORMATEX *STDMETHODCALLTYPE GetAudioFormat() override { return &wf_.Format; }
    HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT *u) override {
        u->guidFormatType = wf_.SubFormat;
        u->dwSamplesPerFrame = wf_.Format.nChannels;
        u->dwBytesPerSampleContainer = 4;
        u->dwValidBitsPerSample = 32;
        u->fFramesPerSecond = 48000.0f;
        u->dwChannelMask = wf_.dwChannelMask;
        return S_OK;
    }
};

// Endpoint property store: answers PKEY_DYS_APO_ID with "VAD", the value
// RZTHXSpatial.inf sets on the THX virtual endpoint.
class EndpointProperties : public IPropertyStore {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IPropertyStore) {
            *ppv = this;
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD *n) override {
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAt(DWORD, PROPERTYKEY *) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT *pv) override {
        PropVariantInit(pv);
        if (key.fmtid == PKEY_DYS_APO_ID_FMTID && key.pid == 0) {
            static const wchar_t id[] = L"VAD";
            pv->vt = VT_LPWSTR;
            pv->pwszVal = (LPWSTR)CoTaskMemAlloc(sizeof(id));
            memcpy(pv->pwszVal, id, sizeof(id));
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY, REFPROPVARIANT) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit() override { return S_OK; }
};

// Stand-in for RZTHXService's CRzThxSrvHPStreamAPO. The APO's worker thread
// pulls its settings from here; signatures from RZTHXService.exe's type library.
class StreamService : public IUnknown {
public:
    std::mutex lock;
    Blob stream, device, comm;
    volatile LONG stream_fetches = 0;
    volatile LONG pending_update = 0;
    volatile ULONGLONG param_tick = 1;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // stands in for the service's settings event
    volatile LONG dsp_enabled = 1;  // 0: THX's own bypass, as when Razer's app turns THX off
    volatile LONG dsp_queries = 0;  // how often THX has read it

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IRzThxSrvHPStreamAPO) {
            *ppv = this;
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    virtual HRESULT STDMETHODCALLTYPE SetAPOId(const wchar_t *) { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE WaitForAppMixer(LONG *wait) {
        *wait = 0;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE GetDSPEnabled(LONG *enabled) {
        *enabled = dsp_enabled;
        InterlockedIncrement(&dsp_queries);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE GetRenderMode(ULONG *mode) {
        *mode = 0;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE GetLastParamUpdate(ULONGLONG *tick) {
        *tick = param_tick;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE NeedsUpdate(LONG *update) {
        *update = InterlockedExchange(&pending_update, 0);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE GetStreamSettings(BYTE *data, UINT *n) {
        HRESULT hr = copy(stream, data, n);
        InterlockedIncrement(&stream_fetches);
        return hr;
    }
    virtual HRESULT STDMETHODCALLTYPE GetDeviceSettings(BYTE *data, UINT *n) { return copy(device, data, n); }
    virtual HRESULT STDMETHODCALLTYPE GetCommSettings(BYTE *data, UINT *n) { return copy(comm, data, n); }
    virtual HRESULT STDMETHODCALLTYPE GetListenerOrientation(float *yaw, float *pitch, float *roll) {
        *yaw = *pitch = *roll = 0.0f;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE SetStreamInfo(const BYTE *, UINT) { return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE ShouldProcessStream(LONG *process) {
        *process = 1;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE SignalStreamInfoEvent() { return S_OK; }

private:
    HRESULT copy(const Blob &src, BYTE *data, UINT *n) {
        std::lock_guard<std::mutex> g(lock);
        size_t len = src.size() < 4096 ? src.size() : 4096;  // buffer is byte[4096]
        memcpy(data, src.data(), len);
        *n = (UINT)len;
        return S_OK;
    }
};

// ---- Import hooks inside RZTHXHPAPO.dll ----------------------------------------

// Each THX instance gets its own stand-in service. The APO's worker thread
// asks for the service right after the instance is created or locked, so the
// instance being set up is published in g_creating and each worker thread
// keeps the one it got.
StreamService *g_creating;
thread_local StreamService *t_service;
StreamService *current_service() {
    if (!t_service) t_service = g_creating;
    return t_service;
}
std::mutex g_create;  // one instance is set up at a time
HMODULE g_mod;
bool g_verbose;

// THX's reverb shuffles its reflection directions with its own (static) C
// runtime's rand(), whose state is per thread. Each instance gets its own
// state, swapped in around the calls that draw from it, so every instance
// behaves like the first stream in a fresh process however many came before
// (research/THX_GLOBAL_STATE.md).
BYTE *(*thx_getptd)();          // the DLL's _getptd()
void **thx_engine_singleton;    // DAT_180701bc0, built by the first renderer

template <class F> void with_rand_state(unsigned &state, F f) {
    if (!thx_getptd) {
        f();
        return;
    }
    unsigned *slot = (unsigned *)(thx_getptd() + 0x28);  // _rand_state
    unsigned saved = *slot;
    *slot = state;
    f();
    state = *slot;
    *slot = saved;
}
HRESULT(WINAPI *real_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
LSTATUS(WINAPI *real_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
HANDLE(WINAPI *real_OpenEventW)(DWORD, BOOL, LPCWSTR);
HANDLE(WINAPI *real_CreateEventW)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);

HRESULT WINAPI hook_CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID *ppv) {
    if (clsid == CLSID_RzThxSrvHPStreamAPO) {
        StreamService *service = current_service();
        return service ? service->QueryInterface(iid, ppv) : E_FAIL;
    }
    return real_CoCreateInstance(clsid, outer, ctx, iid, ppv);
}

// The APO logs only when HKLM\...\Settings\EnableLogging is set.
LSTATUS WINAPI hook_RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (g_verbose && name && !wcscmp(name, L"EnableLogging") && data && size && *size >= sizeof(DWORD)) {
        if (type) *type = REG_DWORD;
        *(DWORD *)data = 1;
        *size = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    return real_RegQueryValueExW(key, name, reserved, type, data, size);
}

// Its log lines are TraceLogging events; descriptor 2 holds the UTF-16 text.
ULONG WINAPI hook_EventWriteTransfer(REGHANDLE, PCEVENT_DESCRIPTOR, LPCGUID, LPCGUID, ULONG count, PEVENT_DATA_DESCRIPTOR data) {
    if (g_verbose && count >= 3 && data[2].Ptr) fwprintf(stderr, L"[apo] %ls", (const wchar_t *)(UINT_PTR)data[2].Ptr);
    return ERROR_SUCCESS;
}

// Global\RazerTHXHPStreamAPOEvent belongs to the real service; hand the APO a
// private event so settings changes stay inside this process.
HANDLE private_event(LPCWSTR name) {
    StreamService *service = current_service();
    if (!name || !wcsstr(name, L"RazerTHXHPStreamAPOEvent") || !service) return nullptr;
    HANDLE dup = nullptr;
    DuplicateHandle(GetCurrentProcess(), service->event, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    return dup;
}

HANDLE WINAPI hook_OpenEventW(DWORD access, BOOL inherit, LPCWSTR name) {
    HANDLE h = private_event(name);
    return h ? h : real_OpenEventW(access, inherit, name);
}

HANDLE WINAPI hook_CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name) {
    HANDLE h = private_event(name);
    return h ? h : real_CreateEventW(sa, manual, initial, name);
}

// Point one imported function of `mod` at `hook`; returns the original.
void *patch_import(HMODULE mod, const char *dll, const char *func, void *hook) {
    auto base = (BYTE *)mod;
    auto nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); imp->Name; imp++) {
        if (_stricmp((char *)(base + imp->Name), dll)) continue;
        auto names = (IMAGE_THUNK_DATA *)(base + imp->OriginalFirstThunk);
        auto slots = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, func)) continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
            void *orig = (void *)slots->u1.Function;
            slots->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&slots->u1.Function, sizeof(void *), old, &old);
            return orig;
        }
    }
    return nullptr;
}

}  // namespace

struct ThxApo::Impl {
    HMODULE mod = nullptr;
    IAudioProcessingObject *apo = nullptr;
    IAudioProcessingObjectRT *rt = nullptr;
    IAudioProcessingObjectConfiguration *cfg = nullptr;
    EndpointProperties endpoint, fx;
    MediaType *in_fmt = nullptr, *out_fmt = nullptr;
    std::vector<float> in_buf, out_buf;
    int in_ch = 0, frames = 0;
    bool running = false;
    Blob stream, device, comm;
    StreamService service;
    unsigned rand_state = 1;  // THX's rand() state for this instance (see with_rand_state)
};

bool ThxApo::load(const wchar_t *dll_path) {
    impl_ = new Impl;
    std::lock_guard<std::mutex> g(g_create);
    g_creating = &impl_->service;
    if (!g_mod) {  // load and patch the DLL once; later instances share it
        g_verbose = verbose;
        // Only the analysed DLL (as the Linux/macOS engines require): the file
        // is held open against changes while it is hashed and loaded, so it
        // cannot be swapped in between. OPENTHX_ANY_DLL=1 skips the check.
        HANDLE held = CreateFileW(dll_path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (!getenv("OPENTHX_ANY_DLL")) {
            static const uint8_t kDllSha[32] = {0x64, 0xee, 0xbc, 0x3c, 0xe3, 0x2c, 0x59, 0x27, 0x20, 0xdf, 0xe7,
                                                0x95, 0xf1, 0x30, 0x99, 0xd5, 0x19, 0x1e, 0x64, 0xb4, 0x35, 0xf8,
                                                0x40, 0x9f, 0x30, 0xcc, 0x26, 0x8e, 0x8b, 0x0e, 0xa8, 0x6c};
            uint8_t sha[32] = {};
            if (held != INVALID_HANDLE_VALUE) {
                BCRYPT_ALG_HANDLE alg = nullptr;
                BCRYPT_HASH_HANDLE h = nullptr;
                if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
                    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
                    std::vector<uint8_t> buf(1 << 20);
                    DWORD got = 0;
                    while (ReadFile(held, buf.data(), (DWORD)buf.size(), &got, nullptr) && got) BCryptHashData(h, buf.data(), got, 0);
                    BCryptFinishHash(h, sha, sizeof(sha), 0);
                }
                if (h) BCryptDestroyHash(h);
                if (alg) BCryptCloseAlgorithmProvider(alg, 0);
            }
            if (held == INVALID_HANDLE_VALUE) {
                // Not a wrong DLL: there is none yet (setup has not made the prefix).
                fprintf(stderr, "openthx: no RZTHXHPAPO.dll in the Wine prefix (error %lu): run openthx-setup\n", GetLastError());
                return false;
            }
            if (memcmp(sha, kDllSha, 32) != 0) {
                fprintf(stderr, "openthx: this is not the analysed RZTHXHPAPO.dll (it has SHA-256 %02x%02x%02x%02x..., needs 64eebc3c...); "
                                "OPENTHX_ANY_DLL=1 runs it anyway\n", sha[0], sha[1], sha[2], sha[3]);
                if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
                return false;
            }
        }
        // Its own imports from its folder or System32, never from PATH or the current folder.
        g_mod = LoadLibraryExW(dll_path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        if (!g_mod) {
            fprintf(stderr, "openthx: cannot load THX DLL (error %lu)\n", GetLastError());
            return false;
        }
        real_CoCreateInstance = (decltype(real_CoCreateInstance))patch_import(g_mod, "ole32.dll", "CoCreateInstance", (void *)hook_CoCreateInstance);
        real_RegQueryValueExW = (decltype(real_RegQueryValueExW))patch_import(g_mod, "advapi32.dll", "RegQueryValueExW", (void *)hook_RegQueryValueExW);
        real_OpenEventW = (decltype(real_OpenEventW))patch_import(g_mod, "kernel32.dll", "OpenEventW", (void *)hook_OpenEventW);
        real_CreateEventW = (decltype(real_CreateEventW))patch_import(g_mod, "kernel32.dll", "CreateEventW", (void *)hook_CreateEventW);
        patch_import(g_mod, "advapi32.dll", "EventWriteTransfer", (void *)hook_EventWriteTransfer);
        if (verbose) *(volatile UINT *)((BYTE *)g_mod + 0x604000) = 6;  // TraceLogging LevelPlus1 (DAT_180604000)
        // Find _getptd through the call in rand(), so a different DLL build
        // is left alone instead of corrupted.
        BYTE *r = (BYTE *)g_mod + 0x36848c;
        static const BYTE sig[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
        static const BYTE tail[] = {0x69, 0x48, 0x28, 0xFD, 0x43, 0x03, 0x00};
        if (!memcmp(r, sig, sizeof(sig)) && !memcmp(r + 9, tail, sizeof(tail))) {
            thx_getptd = (BYTE * (*)())(r + 9 + *(INT32 *)(r + 5));
            thx_engine_singleton = (void **)((BYTE *)g_mod + 0x701bc0);
        }
        if (!real_CoCreateInstance) {
            fprintf(stderr, "openthx: unexpected THX DLL (no CoCreateInstance import)\n");
            return false;
        }
    }
    HMODULE mod = impl_->mod = g_mod;

    auto get_class = (HRESULT(WINAPI *)(REFCLSID, REFIID, void **))GetProcAddress(mod, "DllGetClassObject");
    IClassFactory *factory = nullptr;
    if (!get_class || FAILED(get_class(CLSID_THX_SFX, IID_IClassFactory, (void **)&factory))) return false;
    HRESULT hr = factory->CreateInstance(nullptr, IID_IAudioProcessingObject, (void **)&impl_->apo);
    factory->Release();
    if (FAILED(hr)) return false;
    impl_->apo->QueryInterface(IID_IAudioProcessingObjectRT, (void **)&impl_->rt);
    impl_->apo->QueryInterface(IID_IAudioProcessingObjectConfiguration, (void **)&impl_->cfg);

    APOInitSystemEffects init{};
    init.cbSize = sizeof(init);
    init.clsid = CLSID_THX_SFX;
    init.pAPOEndpointProperties = &impl_->endpoint;
    init.pAPOSystemEffectsProperties = &impl_->fx;
    return SUCCEEDED(impl_->apo->Initialize(sizeof(init), (BYTE *)&init));
}

void ThxApo::set_settings(const Blob &stream, const Blob &device, const Blob &comm) {
    impl_->stream = stream;
    impl_->device = device;
    impl_->comm = comm;
    if (impl_->running) {
        std::lock_guard<std::mutex> g(impl_->service.lock);
        impl_->service.stream = stream;
        impl_->service.device = device;
        impl_->service.comm = comm;
    }
    if (impl_->running) apply_update();
}

void ThxApo::apply_update() {
    StreamService &svc = impl_->service;
    svc.param_tick = svc.param_tick + 1;
    InterlockedExchange(&svc.pending_update, 1);
    SetEvent(svc.event);
}

bool ThxApo::start(int in_channels, int frames) {
    Impl &m = *impl_;
    StreamService &svc = m.service;
    std::lock_guard<std::mutex> creating(g_create);
    g_creating = &svc;
    m.in_ch = in_channels;
    m.frames = frames;
    m.in_buf.assign((size_t)frames * in_channels, 0.0f);
    m.out_buf.assign((size_t)frames * 2, 0.0f);
    m.in_fmt = new MediaType(in_channels);
    m.out_fmt = new MediaType(2);

    MediaType *opposite = new MediaType(in_channels);  // the APO dereferences it
    IAudioMediaType *sugg = nullptr;
    if (m.apo->IsInputFormatSupported(opposite, m.in_fmt, &sugg) != S_OK ||
        m.apo->IsOutputFormatSupported(m.in_fmt, m.out_fmt, &sugg) != S_OK) {
        fprintf(stderr, "openthx: THX rejects %d -> 2 channels at 48 kHz\n", in_channels);
        return false;
    }

    // RZTHXService first serves the device settings as the stream settings and
    // sends the app's own settings once it has identified the stream. THX only
    // applies changed fields, so follow the same order.
    {
        std::lock_guard<std::mutex> g(svc.lock);
        svc.device = m.device;
        svc.comm = m.comm;
        svc.stream = m.device.empty() ? m.stream : m.device;
    }
    APO_CONNECTION_DESCRIPTOR in_desc{APO_CONNECTION_BUFFER_TYPE_ALLOCATED, (UINT_PTR)m.in_buf.data(), (UINT32)frames, m.in_fmt, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR out_desc{APO_CONNECTION_BUFFER_TYPE_ALLOCATED, (UINT_PTR)m.out_buf.data(), (UINT32)frames, m.out_fmt, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR *ins[] = {&in_desc}, *outs[] = {&out_desc};
    // The first renderer in a process draws 48 values for THX's engine
    // singleton before its own; later ones start where it stood then.
    m.rand_state = 1;
    if (thx_engine_singleton && *thx_engine_singleton)
        for (int i = 0; i < 48; i++) m.rand_state = m.rand_state * 0x343fd + 0x269ec3;
    // Investigation: start from a thread that had already made this many
    // rand() draws (a long-running audiodg thread, as for real THX).
    if (const char *draws = getenv("OPENTHX_RAND_DRAWS")) {
        m.rand_state = 1;
        for (long i = atol(draws); i > 0; i--) m.rand_state = m.rand_state * 0x343fd + 0x269ec3;
    }
    HRESULT locked = E_FAIL;
    with_rand_state(m.rand_state, [&] { locked = m.cfg->LockForProcess(1, ins, 1, outs); });
    // Investigation: processing on another thread than LockForProcess, which
    // had made this many rand() draws (as audiodg's processing thread may).
    if (const char *draws = getenv("OPENTHX_RAND_DRAWS2")) {
        m.rand_state = 1;
        for (long i = atol(draws); i > 0; i--) m.rand_state = m.rand_state * 0x343fd + 0x269ec3;
    }
    if (FAILED(locked)) return false;
    m.running = true;

    const int polls = 3000 / poll_ms;
    for (int i = 0; i < polls && !svc.stream_fetches; i++) Sleep(poll_ms);
    if (!svc.stream_fetches) {
        fprintf(stderr, "openthx: THX never asked for its settings\n");
        return false;
    }
    std::vector<float> silence((size_t)frames * in_channels, 0.0f), scratch((size_t)frames * 2);
    for (int i = 0; i < 20; i++) process(silence.data(), scratch.data());
    if (!m.device.empty()) {
        LONG before = svc.stream_fetches;
        {
            std::lock_guard<std::mutex> g(svc.lock);
            svc.stream = m.stream;
        }
        apply_update();
        for (int i = 0; i < polls && svc.stream_fetches == before; i++) Sleep(poll_ms);
        for (int i = 0; i < 20; i++) process(silence.data(), scratch.data());
    }
    // Switched off: make sure THX has read that before real audio arrives.
    if (!svc.dsp_enabled) {
        LONG before = svc.dsp_queries;
        apply_update();
        for (int i = 0; i < 300 && svc.dsp_queries == before; i++) {
            process(silence.data(), scratch.data());
            Sleep(10);
        }
    }
    return true;
}

void ThxApo::process(const float *in, float *out) {
    Impl &m = *impl_;
    memcpy(m.in_buf.data(), in, m.in_buf.size() * sizeof(float));
    APO_CONNECTION_PROPERTY ip{(UINT_PTR)m.in_buf.data(), (UINT32)m.frames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
    APO_CONNECTION_PROPERTY op{(UINT_PTR)m.out_buf.data(), 0, BUFFER_INVALID, APO_CONNECTION_PROPERTY_SIGNATURE};
    APO_CONNECTION_PROPERTY *ips[] = {&ip}, *ops[] = {&op};
    with_rand_state(m.rand_state, [&] { m.rt->APOProcess(1, ips, 1, ops); });
    memcpy(out, m.out_buf.data(), m.out_buf.size() * sizeof(float));
}

ThxApo::~ThxApo() {
    if (!impl_) return;
    stop();
    if (impl_->rt) impl_->rt->Release();
    if (impl_->cfg) impl_->cfg->Release();
    if (impl_->apo) impl_->apo->Release();
    impl_->rt = nullptr;
    impl_->cfg = nullptr;
    impl_->apo = nullptr;
    // impl_ (with the stand-in service) is kept: the APO's worker thread may
    // still be finishing a call into it.
}

void ThxApo::set_enabled(bool on) {
    if (!impl_) return;
    InterlockedExchange(&impl_->service.dsp_enabled, on ? 1 : 0);
    if (impl_->running) apply_update();
}

void ThxApo::stop() {
    if (!impl_ || !impl_->running) return;
    impl_->cfg->UnlockForProcess();
    impl_->running = false;
}

}  // namespace openthx
