// Regression check: run a raw float32 file through openthx::ThxApo offline.
// Usage: test_offline <in.f32> <channels> <out.f32> <stream.pb> [device.pb [comm.pb]]

#include "thx_apo.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static openthx::Blob read_file(const char *path) {
    openthx::Blob data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(data.data(), 1, data.size(), f);
    fclose(f);
    return data;
}

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    int ch = atoi(argv[2]);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (getenv("OPENTHX_SECOND")) {  // a full instance run and destroyed first, as for an app that stopped
        openthx::ThxApo first;
        if (!first.load(L"C:\\Windows\\System32\\RZTHXHPAPO.dll")) return 1;
        first.set_settings(read_file(argv[4]), argc > 5 ? read_file(argv[5]) : openthx::Blob(), argc > 6 ? read_file(argv[6]) : openthx::Blob());
        if (!first.start(ch, 480)) return 1;
        std::vector<float> zin(480 * ch, 0.1f), zout(480 * 2);
        for (int i = 0; i < 200; i++) first.process(zin.data(), zout.data());
    }
    if (getenv("OPENTHX_PROBE")) {  // an instance loaded and dropped first, as the engine does at start-up
        openthx::ThxApo probe;
        if (!probe.load(L"C:\\Windows\\System32\\RZTHXHPAPO.dll")) return 1;
    }
    openthx::ThxApo thx;
    if (!thx.load(L"C:\\Windows\\System32\\RZTHXHPAPO.dll")) return 1;
    thx.set_settings(read_file(argv[4]), argc > 5 ? read_file(argv[5]) : openthx::Blob(), argc > 6 ? read_file(argv[6]) : openthx::Blob());
    if (getenv("OPENTHX_DSP_OFF")) thx.set_enabled(false);
    if (!thx.start(ch, 480)) return 1;

    openthx::Blob raw = read_file(argv[1]);
    const float *in = (const float *)raw.data();
    size_t frames = raw.size() / sizeof(float) / ch;
    std::vector<float> block_in(480 * ch), block_out(480 * 2);
    FILE *out = fopen(argv[3], "wb");
    for (size_t pos = 0; pos < frames; pos += 480) {
        size_t n = frames - pos < 480 ? frames - pos : 480;
        std::fill(block_in.begin(), block_in.end(), 0.0f);
        memcpy(block_in.data(), in + pos * ch, n * ch * sizeof(float));
        if (getenv("OPENTHX_REALTIME")) Sleep(10);  // paced like live audio
        thx.process(block_in.data(), block_out.data());
        fwrite(block_out.data(), sizeof(float), block_out.size(), out);
    }
    fclose(out);
    thx.stop();
    return 0;
}
