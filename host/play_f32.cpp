// Play a raw interleaved float32 file on the default render endpoint (shared mode).
// Used to push a test signal through the real THX Spatial chain; the exe is
// copied under an app name (e.g. Spotify.exe) so THX applies that app's profile.
//
// Usage: play_f32 <file.f32> <channels> <rate>
// A file whose format differs from the mix format is opened in its own
// format (Windows converts it if the endpoint cannot take it).

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static const GUID SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <file.f32> <channels> <rate>\n", argv[0]);
        return 2;
    }
    int ch = atoi(argv[2]), rate = atoi(argv[3]);
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    std::vector<float> data(ftell(f) / sizeof(float));
    fseek(f, 0, SEEK_SET);
    fread(data.data(), sizeof(float), data.size(), f);
    fclose(f);
    size_t frames = data.size() / ch;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = nullptr;
    IMMDevice *dev = nullptr;
    IAudioClient *client = nullptr;
    IAudioRenderClient *render = nullptr;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en);
    en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client);

    WAVEFORMATEX *mix = nullptr;
    client->GetMixFormat(&mix);
    auto *ext = (WAVEFORMATEXTENSIBLE *)mix;
    bool is_float = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                    (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ext->SubFormat == SUBTYPE_IEEE_FLOAT);
    printf("mix format: ch=%u rate=%lu bits=%u float=%d\n", mix->nChannels, mix->nSamplesPerSec, mix->wBitsPerSample, is_float);
    DWORD flags = 0;
    WAVEFORMATEXTENSIBLE own = {};
    if (!is_float || mix->nChannels != ch || (int)mix->nSamplesPerSec != rate) {
        // Open the file's own format, as a game opening 7.1 does: THX's
        // effect accepts multichannel input; otherwise Windows converts.
        own.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        own.Format.nChannels = (WORD)ch;
        own.Format.nSamplesPerSec = rate;
        own.Format.wBitsPerSample = 32;
        own.Format.nBlockAlign = (WORD)(ch * 4);
        own.Format.nAvgBytesPerSec = rate * own.Format.nBlockAlign;
        own.Format.cbSize = sizeof(own) - sizeof(WAVEFORMATEX);
        own.Samples.wValidBitsPerSample = 32;
        own.dwChannelMask = ch == 8 ? 0x63F : ch == 6 ? 0x60F : ch == 2 ? 0x3 : 0;
        own.SubFormat = SUBTYPE_IEEE_FLOAT;
        WAVEFORMATEX *closest = nullptr;
        HRESULT ok = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, (WAVEFORMATEX *)&own, &closest);
        if (closest) CoTaskMemFree(closest);
        if (ok != S_OK) flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        printf("opening %d ch directly: %s\n", ch, ok == S_OK ? "supported" : "converted by Windows");
        mix = (WAVEFORMATEX *)&own;
    }

    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 2000000 /* 200 ms */, 0, mix, nullptr);
    if (FAILED(hr)) {
        printf("Initialize failed 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    UINT32 buf_frames = 0;
    client->GetBufferSize(&buf_frames);
    client->GetService(__uuidof(IAudioRenderClient), (void **)&render);

    size_t pos = 0;
    auto fill = [&]() {
        UINT32 pad = 0;
        client->GetCurrentPadding(&pad);
        UINT32 n = buf_frames - pad;
        if (!n) return;
        BYTE *out = nullptr;
        render->GetBuffer(n, &out);
        size_t avail = frames - pos;
        size_t take = avail < n ? avail : n;
        memcpy(out, &data[pos * ch], take * ch * sizeof(float));
        memset(out + take * ch * sizeof(float), 0, (n - take) * ch * sizeof(float));
        render->ReleaseBuffer(n, 0);
        pos += take;
    };
    fill();
    client->Start();
    while (pos < frames) {
        Sleep(20);
        fill();
    }
    Sleep(500);  // let the tail play out
    client->Stop();
    printf("played %zu frames\n", frames);
    return 0;
}
