// Offline host for the THX Spatial APO (RZTHXHPAPO.dll).
//
// Loads the DLL without the Windows audio engine, initialises the stream
// effect (SFX) like audiodg would, and runs a raw float32 file through it.
// Every property the APO asks for and every format it negotiates is logged,
// so we can see what it needs from its environment.
//
// Usage: thx_host <apo.dll> <in.f32> <in_channels> <out.f32> [sfx|mfx]
//   in.f32 / out.f32: interleaved float32 at 48 kHz, no header.

#include <windows.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <propsys.h>
#include <mmdeviceapi.h>
#include <evntprov.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

// ---- APO interfaces (audioenginebaseapo.h is not in mingw) ------------------
// IIDs verified present in RZTHXHPAPO.dll.

static const IID IID_IAudioProcessingObject = {0xFD7F2B29, 0x24D0, 0x4B5C, {0xB1, 0x77, 0x59, 0x2C, 0x39, 0xF9, 0xCA, 0x10}};
static const IID IID_IAudioProcessingObjectRT = {0x9E1D6A6D, 0xDDBC, 0x4E95, {0xA4, 0xC7, 0xAD, 0x64, 0xBA, 0x37, 0x84, 0x6C}};
static const IID IID_IAudioProcessingObjectConfiguration = {0x0E5ED805, 0xABA6, 0x49C3, {0x8F, 0x9A, 0x2B, 0x8C, 0x88, 0x9C, 0x4F, 0xA8}};
static const IID IID_IAudioMediaType = {0x4E997F73, 0xB71F, 0x4798, {0x87, 0x3B, 0xED, 0x7D, 0xFC, 0xF1, 0x5B, 0x4D}};
static const CLSID CLSID_THX_SFX = {0x9F114604, 0x4D13, 0x490D, {0x9E, 0x94, 0xB0, 0xD4, 0x38, 0x04, 0x45, 0x1D}};
static const CLSID CLSID_THX_MFX = {0xAD965E99, 0xC6C3, 0x473E, {0xA4, 0x21, 0x07, 0x22, 0x6B, 0x25, 0x82, 0xD0}};
static const GUID PKEY_DYS_APO_ID_FMTID = {0xDA29E02B, 0xE54B, 0x46F2, {0xA1, 0x5D, 0x27, 0xA5, 0xD2, 0x56, 0x16, 0xD6}};
static const GUID SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID AUDIO_SIGNALPROCESSINGMODE_DEFAULT = {0xC18E2F7E, 0x933D, 0x4965, {0xB7, 0xD1, 0x1E, 0xEF, 0x22, 0x8D, 0x2A, 0xF3}};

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

enum APO_CONNECTION_BUFFER_TYPE { APO_CONNECTION_BUFFER_TYPE_ALLOCATED = 0, APO_CONNECTION_BUFFER_TYPE_EXTERNAL = 1 };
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

struct APOInitBaseStruct {
    UINT32 cbSize;
    CLSID clsid;
};

struct APOInitSystemEffects2 {
    APOInitBaseStruct APOInit;
    IPropertyStore *pAPOEndpointProperties;
    IPropertyStore *pAPOSystemEffectsProperties;
    void *pReserved;
    IMMDeviceCollection *pDeviceCollection;
    UINT nSoftwareIoDeviceInCollection;
    UINT nSoftwareIoConnectorIndex;
    GUID AudioProcessingMode;
    BOOL InitializeForDiscoveryOnly;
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

// ---- Helpers -----------------------------------------------------------------

static void print_guid(const GUID &g) {
    printf("{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1],
           g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

static void print_format(const char *label, const WAVEFORMATEX *wf) {
    if (!wf) {
        printf("%s: (null)\n", label);
        return;
    }
    printf("%s: tag=0x%04X ch=%u rate=%lu bits=%u", label, wf->wFormatTag, wf->nChannels, wf->nSamplesPerSec, wf->wBitsPerSample);
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto *ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(wf);
        printf(" mask=0x%lX sub=", ext->dwChannelMask);
        print_guid(ext->SubFormat);
    }
    printf("\n");
}

static DWORD channel_mask(int ch) {
    switch (ch) {
    case 1: return KSAUDIO_SPEAKER_MONO;
    case 2: return KSAUDIO_SPEAKER_STEREO;
    case 6: return KSAUDIO_SPEAKER_5POINT1;
    case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    default: return 0;
    }
}

// Float32 WAVEFORMATEXTENSIBLE wrapped in IAudioMediaType.
class MediaType : public IAudioMediaType {
    LONG refs_ = 1;
    WAVEFORMATEXTENSIBLE wf_{};

public:
    explicit MediaType(int channels, DWORD rate = 48000) {
        wf_.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf_.Format.nChannels = (WORD)channels;
        wf_.Format.nSamplesPerSec = rate;
        wf_.Format.wBitsPerSample = 32;
        wf_.Format.nBlockAlign = (WORD)(channels * 4);
        wf_.Format.nAvgBytesPerSec = rate * wf_.Format.nBlockAlign;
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
        *flags = same ? 0xF : 0x1;  // AUDIOMEDIATYPE_EQUAL_* bits
        return same ? S_OK : S_FALSE;
    }
    const WAVEFORMATEX *STDMETHODCALLTYPE GetAudioFormat() override { return &wf_.Format; }
    HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT *u) override {
        u->guidFormatType = wf_.SubFormat;
        u->dwSamplesPerFrame = wf_.Format.nChannels;
        u->dwBytesPerSampleContainer = 4;
        u->dwValidBitsPerSample = 32;
        u->fFramesPerSecond = (FLOAT)wf_.Format.nSamplesPerSec;
        u->dwChannelMask = wf_.dwChannelMask;
        return S_OK;
    }
};

// Property store that logs every key the APO reads and returns nothing.
class LoggingPropertyStore : public IPropertyStore {
    LONG refs_ = 1;
    const char *name_;

public:
    explicit LoggingPropertyStore(const char *name) : name_(name) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IPropertyStore) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        printf("[%s] QueryInterface ", name_);
        print_guid(riid);
        printf(" -> E_NOINTERFACE\n");
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { return InterlockedDecrement(&refs_); }
    HRESULT STDMETHODCALLTYPE GetCount(DWORD *n) override {
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAt(DWORD, PROPERTYKEY *) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT *pv) override {
        PropVariantInit(pv);
        printf("[%s] GetValue ", name_);
        print_guid(key.fmtid);
        if (key.fmtid == PKEY_DYS_APO_ID_FMTID && key.pid == 0) {
            // Set by RZTHXSpatial.inf on the THX virtual endpoint.
            static const wchar_t id[] = L"VAD";
            pv->vt = VT_LPWSTR;
            pv->pwszVal = (LPWSTR)CoTaskMemAlloc(sizeof(id));
            memcpy(pv->pwszVal, id, sizeof(id));
            printf(",%lu -> \"VAD\"\n", key.pid);
            return S_OK;
        }
        printf(",%lu -> empty\n", key.pid);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY, REFPROPVARIANT) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Commit() override { return S_OK; }
};

static std::vector<float> read_f32(const char *path) {
    std::vector<float> data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    data.resize(bytes / sizeof(float));
    fread(data.data(), sizeof(float), data.size(), f);
    fclose(f);
    return data;
}

static std::vector<BYTE> read_file(const char *path) {
    std::vector<BYTE> data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(data.data(), 1, data.size(), f);
    fclose(f);
    return data;
}

// ---- Stand-in for RZTHXService's per-stream settings object ----------------
// The APO's worker thread CoCreates CRzThxSrvHPStreamAPO (out-of-process, in
// RZTHXService.exe) and pulls its Settings protobufs from it. Signatures come
// from the type library embedded in RZTHXService.exe.

static const CLSID CLSID_RzThxSrvHPStreamAPO = {0x107B6B1C, 0xF65D, 0x4DAD, {0xA7, 0x94, 0x6D, 0x27, 0x6D, 0xEA, 0xBD, 0x6E}};
static const IID IID_IRzThxSrvHPStreamAPO = {0xF9956117, 0xED1F, 0x4007, {0xBC, 0xDD, 0xC0, 0x4E, 0x46, 0x96, 0x41, 0x0E}};

class FakeStreamService : public IUnknown {
public:
    std::vector<BYTE> stream, device, comm;
    volatile LONG settings_fetched = 0;
    volatile LONG device_fetches = 0;
    ULONGLONG param_tick = 1;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IRzThxSrvHPStreamAPO) {
            *ppv = this;
            return S_OK;
        }
        printf("[service] QueryInterface ");
        print_guid(riid);
        printf(" -> E_NOINTERFACE\n");
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    virtual HRESULT STDMETHODCALLTYPE SetAPOId(const wchar_t *id) {
        printf("[service] SetAPOId(\"%ls\")\n", id);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE WaitForAppMixer(LONG *wait) {
        *wait = 0;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE GetDSPEnabled(LONG *enabled) {
        *enabled = 1;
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
    volatile LONG pending_update = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStreamSettings(BYTE *data, UINT *n) { return copy(stream, "stream", data, n); }
    virtual HRESULT STDMETHODCALLTYPE GetDeviceSettings(BYTE *data, UINT *n) { return copy(device, "device", data, n); }
    virtual HRESULT STDMETHODCALLTYPE GetCommSettings(BYTE *data, UINT *n) { return copy(comm, "comm", data, n); }
    virtual HRESULT STDMETHODCALLTYPE GetListenerOrientation(float *yaw, float *pitch, float *roll) {
        *yaw = *pitch = *roll = 0.0f;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE SetStreamInfo(const BYTE *, UINT n) {
        printf("[service] SetStreamInfo(%u bytes)\n", n);
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE ShouldProcessStream(LONG *process) {
        *process = 1;
        return S_OK;
    }
    virtual HRESULT STDMETHODCALLTYPE SignalStreamInfoEvent() { return S_OK; }

private:
    HRESULT copy(const std::vector<BYTE> &src, const char *what, BYTE *data, UINT *n) {
        memcpy(data, src.data(), src.size());  // buffer is 4096 bytes per the type library
        *n = (UINT)src.size();
        printf("[service] Get%sSettings -> %zu bytes\n", what, src.size());
        if (!strcmp(what, "stream")) InterlockedIncrement(&settings_fetched);
        if (!strcmp(what, "device")) InterlockedIncrement(&device_fetches);
        return S_OK;
    }
};

static FakeStreamService g_service;
static HRESULT(WINAPI *real_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);

static HRESULT WINAPI hook_CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID *ppv) {
    if (clsid == CLSID_RzThxSrvHPStreamAPO) {
        printf("[hook] CoCreateInstance(CRzThxSrvHPStreamAPO) -> stand-in service\n");
        return g_service.QueryInterface(iid, ppv);
    }
    return real_CoCreateInstance(clsid, outer, ctx, iid, ppv);
}

// The APO logs through OutputDebugString only when HKLM\...\Settings\EnableLogging
// is set. Answer that value as 1 in this process and route its log to stderr.
static LSTATUS(WINAPI *real_RegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);

static LSTATUS WINAPI hook_RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (name && !wcscmp(name, L"EnableLogging") && data && size && *size >= sizeof(DWORD)) {
        if (type) *type = REG_DWORD;
        *(DWORD *)data = 1;
        *size = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    return real_RegQueryValueExW(key, name, reserved, type, data, size);
}

// Its log lines go out as TraceLogging events (FUN_180181f60): descriptor 2
// holds the UTF-16 text. Print them instead of sending them to ETW.
static ULONG WINAPI hook_EventWriteTransfer(REGHANDLE, PCEVENT_DESCRIPTOR, LPCGUID, LPCGUID, ULONG count, PEVENT_DATA_DESCRIPTOR data) {
    if (count >= 3 && data[2].Ptr) fwprintf(stderr, L"[apo] %ls", (const wchar_t *)(UINT_PTR)data[2].Ptr);
    return ERROR_SUCCESS;
}

// The worker thread waits on Global\RazerTHXHPStreamAPOEvent, which the real
// service owns. Give the APO a private event instead so we can signal settings
// changes without touching the system-wide one.
static HANDLE g_stream_event;
static HANDLE(WINAPI *real_OpenEventW)(DWORD, BOOL, LPCWSTR);
static HANDLE(WINAPI *real_CreateEventW)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);

static HANDLE private_event(LPCWSTR name) {
    if (!name || !wcsstr(name, L"RazerTHXHPStreamAPOEvent")) return nullptr;
    HANDLE dup = nullptr;
    DuplicateHandle(GetCurrentProcess(), g_stream_event, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    return dup;
}

static HANDLE WINAPI hook_OpenEventW(DWORD access, BOOL inherit, LPCWSTR name) {
    HANDLE h = private_event(name);
    return h ? h : real_OpenEventW(access, inherit, name);
}

static HANDLE WINAPI hook_CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCWSTR name) {
    HANDLE h = private_event(name);
    return h ? h : real_CreateEventW(sa, manual, initial, name);
}

// Point one imported function of `mod` at `hook`; returns the original.
static void *patch_import(HMODULE mod, const char *dll, const char *func, void *hook) {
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

#define CHECK(expr)                                                         \
    do {                                                                    \
        HRESULT hr_ = (expr);                                               \
        printf("%-60s hr=0x%08lX\n", #expr, (unsigned long)hr_);            \
        if (FAILED(hr_)) return 1;                                          \
    } while (0)

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s <apo.dll> <in.f32> <in_channels> <out.f32> [stream.pb [device.pb [comm.pb]]]\n", argv[0]);
        return 2;
    }
    const char *dll = argv[1];
    int in_ch = atoi(argv[3]);
    const CLSID &clsid = CLSID_THX_SFX;
    setvbuf(stdout, nullptr, _IONBF, 0);

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE mod = LoadLibraryA(dll);
    if (!mod) {
        printf("LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
    auto get_class = (HRESULT(WINAPI *)(REFCLSID, REFIID, void **))GetProcAddress(mod, "DllGetClassObject");

    real_RegQueryValueExW = (decltype(real_RegQueryValueExW))patch_import(mod, "advapi32.dll", "RegQueryValueExW", (void *)hook_RegQueryValueExW);
    patch_import(mod, "advapi32.dll", "EventWriteTransfer", (void *)hook_EventWriteTransfer);
    *(volatile UINT *)((BYTE *)mod + 0x604000) = 6;  // TraceLogging provider LevelPlus1 (DAT_180604000): enable verbose
    g_stream_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    real_OpenEventW = (decltype(real_OpenEventW))patch_import(mod, "kernel32.dll", "OpenEventW", (void *)hook_OpenEventW);
    real_CreateEventW = (decltype(real_CreateEventW))patch_import(mod, "kernel32.dll", "CreateEventW", (void *)hook_CreateEventW);

    bool use_service = argc > 5;
    std::vector<BYTE> device_settings, stream_settings;
    if (use_service) {
        stream_settings = read_file(argv[5]);
        // Device settings carry global_settings: the 10-band EQ, boosts and
        // channel layout. The APO applies them when it creates its renderer.
        if (argc > 6) device_settings = g_service.device = read_file(argv[6]);
        if (argc > 7) g_service.comm = read_file(argv[7]);
        // Like RZTHXService: until the stream's process is identified, the
        // stream gets the device settings; the app's own settings follow as
        // an update. THX applies only changed fields, so the order matters.
        g_service.stream = device_settings.empty() ? stream_settings : device_settings;
        printf("Stand-in service: stream %zu bytes, device %zu bytes\n", stream_settings.size(), device_settings.size());
        real_CoCreateInstance = (decltype(real_CoCreateInstance))patch_import(mod, "ole32.dll", "CoCreateInstance", (void *)hook_CoCreateInstance);
        if (!real_CoCreateInstance) {
            printf("could not hook CoCreateInstance\n");
            return 1;
        }
    }

    IClassFactory *factory = nullptr;
    CHECK(get_class(clsid, IID_IClassFactory, (void **)&factory));
    IAudioProcessingObject *apo = nullptr;
    CHECK(factory->CreateInstance(nullptr, IID_IAudioProcessingObject, (void **)&apo));
    IAudioProcessingObjectRT *rt = nullptr;
    IAudioProcessingObjectConfiguration *cfg = nullptr;
    CHECK(apo->QueryInterface(IID_IAudioProcessingObjectRT, (void **)&rt));
    CHECK(apo->QueryInterface(IID_IAudioProcessingObjectConfiguration, (void **)&cfg));

    LoggingPropertyStore endpoint_props("endpoint"), fx_props("fx");
    // The APO accepts APOInitSystemEffects (0x38 bytes) or APOInitSystemEffects2
    // (0x58). Version 2 requires a real IMMDeviceCollection to look up the
    // device topology, so use version 1; the APO then assumes DEFAULT mode.
    APOInitSystemEffects2 init{};
    init.APOInit.cbSize = 0x38;
    init.APOInit.clsid = clsid;
    init.pAPOEndpointProperties = &endpoint_props;
    init.pAPOSystemEffectsProperties = &fx_props;
    CHECK(apo->Initialize(0x38, (BYTE *)&init));

    // Negotiate: offer in_ch float32 in, ask which outputs it accepts.
    MediaType *in_fmt = new MediaType(in_ch);
    IAudioMediaType *supported = nullptr;
    MediaType *opposite = new MediaType(in_ch);  // the APO dereferences the opposite format
    HRESULT hr = apo->IsInputFormatSupported(opposite, in_fmt, &supported);
    printf("IsInputFormatSupported(%dch) hr=0x%08lX\n", in_ch, (unsigned long)hr);
    if (supported) print_format("  suggested input", supported->GetAudioFormat());

    int out_ch = 0;
    for (int ch : {2, in_ch}) {
        MediaType *try_fmt = new MediaType(ch);
        IAudioMediaType *sugg = nullptr;
        hr = apo->IsOutputFormatSupported(in_fmt, try_fmt, &sugg);
        printf("IsOutputFormatSupported(%dch) hr=0x%08lX\n", ch, (unsigned long)hr);
        if (sugg) print_format("  suggested output", sugg->GetAudioFormat());
        if (hr == S_OK && !out_ch) out_ch = ch;
        try_fmt->Release();
    }
    if (!out_ch) out_ch = in_ch;
    printf("Using %d -> %d channels\n", in_ch, out_ch);

    // 10 ms blocks like the audio engine; OPENTHX_FRAMES overrides for testing.
    const char *frames_env = getenv("OPENTHX_FRAMES");
    const UINT32 frames = frames_env ? (UINT32)atoi(frames_env) : 480;
    std::vector<float> in_buf(frames * in_ch), out_buf(frames * out_ch);
    MediaType *out_fmt = new MediaType(out_ch);
    APO_CONNECTION_DESCRIPTOR in_desc{APO_CONNECTION_BUFFER_TYPE_ALLOCATED, (UINT_PTR)in_buf.data(), frames, in_fmt, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR out_desc{APO_CONNECTION_BUFFER_TYPE_ALLOCATED, (UINT_PTR)out_buf.data(), frames, out_fmt, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR *in_descs[] = {&in_desc}, *out_descs[] = {&out_desc};
    CHECK(cfg->LockForProcess(1, in_descs, 1, out_descs));

    if (use_service) {  // the APO's worker thread fetches settings asynchronously
        for (int i = 0; i < 300 && !g_service.settings_fetched; i++) Sleep(10);
        printf("Settings fetched: %s\n", g_service.settings_fetched ? "yes" : "NO (timed out)");

        if (!device_settings.empty()) {
            // Let the renderer come up on the device settings, then switch.
            APO_CONNECTION_PROPERTY ip{(UINT_PTR)in_buf.data(), frames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY op{(UINT_PTR)out_buf.data(), 0, BUFFER_INVALID, APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY *ips[] = {&ip}, *ops[] = {&op};
            std::fill(in_buf.begin(), in_buf.end(), 0.0f);
            for (int i = 0; i < 20; i++) rt->APOProcess(1, ips, 1, ops);
            LONG before = g_service.settings_fetched;
            g_service.stream = stream_settings;
            g_service.param_tick++;
            InterlockedExchange(&g_service.pending_update, 1);
            SetEvent(g_stream_event);
            for (int i = 0; i < 300 && g_service.settings_fetched == before; i++) Sleep(10);
            printf("App settings applied as update: %s\n", g_service.settings_fetched != before ? "yes" : "NO (not re-fetched)");
            for (int i = 0; i < 20; i++) rt->APOProcess(1, ips, 1, ops);
        }
    }

    LONGLONG latency = 0;
    apo->GetLatency(&latency);
    printf("Latency: %lld x100ns\n", latency);

    std::vector<float> input = read_f32(argv[2]);
    size_t total = input.size() / in_ch;
    FILE *out = fopen(argv[4], "wb");
    APO_CONNECTION_PROPERTY in_prop{(UINT_PTR)in_buf.data(), frames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
    APO_CONNECTION_PROPERTY out_prop{(UINT_PTR)out_buf.data(), 0, BUFFER_INVALID, APO_CONNECTION_PROPERTY_SIGNATURE};
    APO_CONNECTION_PROPERTY *in_props[] = {&in_prop}, *out_props[] = {&out_prop};
    double peak = 0;
    for (size_t pos = 0; pos < total; pos += frames) {
        size_t n = total - pos < frames ? total - pos : frames;
        std::fill(in_buf.begin(), in_buf.end(), 0.0f);
        memcpy(in_buf.data(), &input[pos * in_ch], n * in_ch * sizeof(float));
        in_prop.u32ValidFrameCount = frames;
        in_prop.u32BufferFlags = BUFFER_VALID;
        out_prop.u32ValidFrameCount = 0;
        rt->APOProcess(1, in_props, 1, out_props);
        for (float v : out_buf) peak = v > peak ? v : (-v > peak ? -v : peak);
        fwrite(out_buf.data(), sizeof(float), out_buf.size(), out);
    }
    fclose(out);
    printf("Processed %zu frames, last out flags=%d valid=%u, output peak=%.6f\n", total, out_prop.u32BufferFlags,
           out_prop.u32ValidFrameCount, peak);

    cfg->UnlockForProcess();
    cfg->Release();
    rt->Release();
    apo->Release();
    factory->Release();
    return 0;
}
