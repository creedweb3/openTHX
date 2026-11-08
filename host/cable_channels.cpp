// Switch VB-Cable between stereo and 7.1, so games see 7.1 speakers on
// the cable's input (as they do on Razer's THX Spatial device) and openTHX
// captures all 8 channels. Also names the cable's input "openTHX" and its
// output "openTHX Loopback", and turns off "CABLE In 16ch". The cable is
// found by its driver's name, so it is found again after the rename.
// Usage: cable_channels 8|2 [-32|24|2432|16]   (prints the formats before and after)
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <cstdio>
#include <string>
#include <vector>

static const GUID CLSID_PolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
static const GUID IID_IPolicyConfig = {0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};
static const GUID kSubPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
// PKEY_AudioEndpoint_PhysicalSpeakers: the speaker setup games read.
static const PROPERTYKEY kPhysicalSpeakers = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 3};
// Every VB-Cable endpoint's name ends with its driver's.
static const std::wstring kDriver = L"(VB-Audio Virtual Cable)";

struct IPolicyConfig : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, INT fx_store, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, INT fx_store, const PROPERTYKEY &, PROPVARIANT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

static WAVEFORMATEXTENSIBLE format(int ch, int bits, bool is_float) {
    WAVEFORMATEXTENSIBLE f = {};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = (WORD)ch;
    f.Format.nSamplesPerSec = 48000;
    f.Format.wBitsPerSample = (WORD)(bits == 2432 ? 32 : bits);  // 2432: 24-bit in 32-bit containers
    f.Format.nBlockAlign = (WORD)(ch * f.Format.wBitsPerSample / 8);
    f.Format.nAvgBytesPerSec = 48000 * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(f) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = (WORD)(bits == 2432 ? 24 : bits);
    f.dwChannelMask = ch == 8 ? KSAUDIO_SPEAKER_7POINT1_SURROUND : KSAUDIO_SPEAKER_STEREO;
    f.SubFormat = is_float ? kSubFloat : kSubPcm;
    return f;
}

static void show(IPolicyConfig *pc, const wchar_t *id, const wchar_t *name) {
    WAVEFORMATEX *dev = nullptr;
    pc->GetDeviceFormat(id, 0, &dev);
    PROPVARIANT spk;
    PropVariantInit(&spk);
    pc->GetPropertyValue(id, FALSE, kPhysicalSpeakers, &spk);
    if (dev) {
        auto *x = (WAVEFORMATEXTENSIBLE *)dev;
        wprintf(L"  %-45ls %u ch, %lu Hz, %u bit, mask 0x%lX, speakers 0x%lX\n", name, dev->nChannels, dev->nSamplesPerSec,
                dev->wBitsPerSample, dev->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? x->dwChannelMask : 0,
                spk.vt == VT_UI4 ? spk.ulVal : 0);
        CoTaskMemFree(dev);
    }
}

int wmain(int argc, wchar_t **argv) {
    int ch = argc > 1 ? _wtoi(argv[1]) : 0;
    if (ch != 8 && ch != 2) {
        fwprintf(stderr, L"usage: cable_channels 8|2\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en);
    IPolicyConfig *pc = nullptr;
    CoCreateInstance(CLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, IID_IPolicyConfig, (void **)&pc);
    int failures = 0;
    for (EDataFlow flow : {eRender, eCapture}) {
        IMMDeviceCollection *list = nullptr;
        en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &list);
        UINT n = 0;
        list->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            IMMDevice *dev = nullptr;
            IPropertyStore *props = nullptr;
            PROPVARIANT name;
            PropVariantInit(&name);
            list->Item(i, &dev);
            dev->OpenPropertyStore(STGM_READ, &props);
            props->GetValue(PKEY_Device_FriendlyName, &name);
            std::wstring nm = name.pwszVal ? name.pwszVal : L"";
            if (nm.find(kDriver) == std::wstring::npos) continue;
            if (flow == eRender && nm.rfind(L"CABLE In 16ch (", 0) == 0) {
                // VB-Cable's second input (newer drivers, up to 16 channels).
                // openTHX does not use it; turned off so it is not picked by
                // mistake, as "Don't allow" does in Windows' sound settings.
                LPWSTR id = nullptr;
                dev->GetId(&id);
                HRESULT hr = pc->SetEndpointVisibility(id, FALSE);
                wprintf(L"%ls: %ls\n", nm.c_str(), SUCCEEDED(hr) ? L"turned off" : L"could not be turned off");
                if (FAILED(hr)) failures++;
                CoTaskMemFree(id);
                continue;
            }
            LPWSTR id = nullptr;
            dev->GetId(&id);
            // The names openTHX gives the cable's two ends (Windows keeps the
            // driver's name after them: "openTHX (VB-Audio Virtual Cable)").
            const wchar_t *want = flow == eRender ? L"openTHX" : L"openTHX Loopback";
            if (nm.rfind(std::wstring(want) + L" (", 0) != 0) {
                PROPVARIANT desc;
                PropVariantInit(&desc);
                desc.vt = VT_LPWSTR;
                desc.pwszVal = const_cast<wchar_t *>(want);
                HRESULT hr = pc->SetPropertyValue(id, FALSE, PKEY_Device_DeviceDesc, &desc);
                wprintf(L"%ls: %ls %ls\n", nm.c_str(), SUCCEEDED(hr) ? L"renamed to" : L"could not be renamed to", want);
                if (FAILED(hr)) failures++;
            }
            wprintf(L"before:\n");
            show(pc, id, nm.c_str());
            // The device format stays integer (what VB-Cable exposes); the
            // shared-mode mix format is float.
            HRESULT hr = E_FAIL;
            // The best VB-Cable accepts: float keeps the audio exact (integer
            // device formats quantize; 24-bit measured as 20-bit effective).
            std::vector<int> order = {-32, 24, 2432, 16};
            if (argc > 2) order = {_wtoi(argv[2])};  // one format only: -32 (float), 24, 2432 or 16
            for (int bits : order) {
                WAVEFORMATEXTENSIBLE dfmt = format(ch, bits < 0 ? 32 : bits, bits < 0), mfmt = format(ch, 32, true);
                hr = pc->SetDeviceFormat(id, (WAVEFORMATEX *)&dfmt, (WAVEFORMATEX *)&mfmt);
                if (SUCCEEDED(hr)) break;
            }
            if (FAILED(hr)) {
                wprintf(L"  SetDeviceFormat failed 0x%08lX\n", (unsigned long)hr);
                failures++;
            }
            if (flow == eRender) {
                PROPVARIANT spk;
                PropVariantInit(&spk);
                spk.vt = VT_UI4;
                spk.ulVal = ch == 8 ? KSAUDIO_SPEAKER_7POINT1_SURROUND : KSAUDIO_SPEAKER_STEREO;
                hr = pc->SetPropertyValue(id, FALSE, kPhysicalSpeakers, &spk);
                if (FAILED(hr)) {
                    wprintf(L"  setting speakers failed 0x%08lX\n", (unsigned long)hr);
                    failures++;
                }
            }
            wprintf(L"after:\n");
            show(pc, id, nm.c_str());
            CoTaskMemFree(id);
        }
    }
    return failures ? 1 : 0;
}
