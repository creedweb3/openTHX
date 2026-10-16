// Test L5 (docs/LINUX_PORT.md section 6): Mode B's resampler on Linux.
//
//   test_mfx resample <render.f32> <out.f32> <lead> [rate]
//   test_mfx match <recorded.f32> <render.f32> <out.f32> [max_lead=300] [rate]
//
// Both take THX's MFX coefficients from the Wine host (as the engine does;
// `wine $OPENTHX_THXHOST`, default engine/openthx-thxhost.exe, with
// $WINEPREFIX) and run engine/thx_mfx_resampler.h on a 48 kHz stereo render
// as the engine mixes one app at volume 1 (0 + x * 1), after `lead` silent
// blocks: 480 frames in, rate / 100 out, from a fresh resampler.
//
// resample: writes the output, for its SHA-256 against the Windows
// references of tools/linux_m5/make_l5_refs.cpp (same input, the DLL's own
// resampler). match: finds the lead for which the recording of the
// headphones holds that output frame for frame (leading silence trimmed on
// both, the whole output compared), writes that output and prints the lead.
// Exit 0 when found.
#include "../thx_mfx_resampler.h"
#include "thx_remote.h"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace openthx;

namespace {

constexpr int kBlock = 480, kIn = 48000;

std::vector<float> load(const char *path) {
    std::vector<float> v;
    if (FILE *f = fopen(path, "rb")) {
        fseek(f, 0, SEEK_END);
        v.resize(ftell(f) / sizeof(float));
        fseek(f, 0, SEEK_SET);
        if (fread(v.data(), sizeof(float), v.size(), f) != v.size()) v.clear();
        fclose(f);
    }
    return v;
}

struct Run {
    ThxMfxResampler r[2];
    std::vector<float> ear = std::vector<float>(kBlock), got;
    int out_block;
    Run(const std::vector<float> &table, int rate) : got((int)((float)rate / 100.0 + 0.5)), out_block((int)got.size()) {
        for (auto &x : r) x.init(kIn, table.data());
    }
    // Block k of the input (silent before `lead`) into out (out_block x 2).
    void block(const std::vector<float> &x, int lead, int k, int rate, float *out) {
        for (int c = 0; c < 2; c++) {
            for (int i = 0; i < kBlock; i++) ear[i] = k < lead ? 0.0f : 0.0f + x[((size_t)(k - lead) * kBlock + i) * 2 + c] * 1.0f;
            r[c].push(ear.data(), kBlock);
            r[c].pull(got.data(), out_block, kIn, rate);
            for (int i = 0; i < out_block; i++) out[i * 2 + c] = got[i];
        }
    }
};

bool save(const char *path, const std::vector<float> &v) {
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(v.data(), sizeof(float), v.size(), f) == v.size();
    if (f) fclose(f);
    return ok;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: test_mfx resample <render> <out> <lead> [rate] | match <recorded> <render> <out> [max_lead] [rate]\n");
        return 2;
    }
    bool match = !strcmp(argv[1], "match");
    std::string exe = getenv("OPENTHX_THXHOST") ? getenv("OPENTHX_THXHOST") : "";
    if (exe.empty()) {
        char self[4096];
        ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
        std::string dir = n > 0 ? std::string(self, n) : std::string("./x");
        exe = dir.substr(0, dir.rfind('/')) + "/../openthx-thxhost.exe";
    }
    std::vector<float> table;
    {
        ThxHost host;
        if (!host.spawn({"wine", exe}, "C:\\Windows\\System32\\RZTHXHPAPO.dll", false) || !host.mfx_table(kIn, table)) {
            fprintf(stderr, "test_mfx: no MFX table from the THX host\n");
            return 1;
        }
    }
    std::vector<float> rec, x = load(argv[match ? 3 : 2]);
    if (match) rec = load(argv[2]);
    const char *out_path = argv[match ? 4 : 3];
    int lead0 = match ? 0 : atoi(argv[4]), lead1 = match ? (argc > 5 ? atoi(argv[5]) : 300) : lead0;
    int rate = argc > (match ? 6 : 5) ? atoi(argv[match ? 6 : 5]) : 44100;
    const int blocks = (int)(x.size() / 2 / kBlock);
    if (!blocks) return 2;

    auto bits = [](const float *p) {
        uint32_t u;
        memcpy(&u, p, 4);
        return u;
    };
    size_t r0 = 0;  // the recording's first sound, in samples (stereo frames x 2)
    while (r0 < rec.size() && !bits(&rec[r0])) r0++;
    r0 -= r0 % 2;
    for (int lead = lead0; lead <= lead1; lead++) {
        Run run(table, rate);
        std::vector<float> out((size_t)(lead + blocks) * run.out_block * 2);
        size_t c0 = SIZE_MAX;  // the output's first sound
        bool same = true;
        for (int k = 0; k < lead + blocks && same; k++) {
            float *o = &out[(size_t)k * run.out_block * 2];
            run.block(x, lead, k, rate, o);
            if (!match) continue;
            for (size_t i = (size_t)k * run.out_block * 2; i < (size_t)(k + 1) * run.out_block * 2 && same; i++) {
                if (c0 == SIZE_MAX && bits(&out[i])) c0 = i - i % 2;
                if (c0 == SIZE_MAX) continue;
                size_t j = r0 + (i - c0);
                same = j < rec.size() && bits(&rec[j]) == bits(&out[i]);
            }
        }
        if (!match || (same && c0 != SIZE_MAX)) {
            if (!save(out_path, out)) return 2;
            if (match)
                printf("lead %d: the recording holds the resampled render, %zu frames from recorded frame %zu\n", lead,
                       (out.size() - c0) / 2, r0 / 2);
            return 0;
        }
    }
    printf("no lead in %d..%d matches the recording\n", lead0, lead1);
    return 1;
}
