// Regression check for several THX instances in one process: each instance
// processes the same input with its own settings, interleaved block by block,
// as the engine does with one instance per app.
// Usage: test_multi <in.f32> <channels> <device.pb> <comm.pb> <out_prefix> <stream1.pb> [stream2.pb ...]
// Writes <out_prefix><n>.f32 for each stream settings file.

#include "thx_apo.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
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
    if (argc < 7) return 2;
    int ch = atoi(argv[2]);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    openthx::Blob device = read_file(argv[3]), comm = read_file(argv[4]);
    int n = argc - 6;
    std::vector<openthx::ThxApo> thx(n);
    std::vector<FILE *> outs(n);
    for (int i = 0; i < n; i++) {
        if (!thx[i].load(L"C:\\Windows\\System32\\RZTHXHPAPO.dll")) return 1;
        thx[i].set_settings(read_file(argv[6 + i]), device, comm);
        if (!thx[i].start(ch, 480)) return 1;
        outs[i] = fopen((std::string(argv[5]) + std::to_string(i + 1) + ".f32").c_str(), "wb");
    }
    openthx::Blob raw = read_file(argv[1]);
    const float *in = (const float *)raw.data();
    size_t frames = raw.size() / sizeof(float) / ch;
    std::vector<float> block_in(480 * ch), block_out(480 * 2);
    for (size_t pos = 0; pos < frames; pos += 480) {
        size_t len = frames - pos < 480 ? frames - pos : 480;
        std::fill(block_in.begin(), block_in.end(), 0.0f);
        memcpy(block_in.data(), in + pos * ch, len * ch * sizeof(float));
        for (int i = 0; i < n; i++) {
            thx[i].process(block_in.data(), block_out.data());
            fwrite(block_out.data(), sizeof(float), block_out.size(), outs[i]);
        }
    }
    for (int i = 0; i < n; i++) {
        fclose(outs[i]);
        thx[i].stop();
    }
    return 0;
}
