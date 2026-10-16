// Windows references for test L5 (tools/linux_m5/run_l5.sh): THX's own MFX
// resampler (RZTHXHPAPO.dll's push and pull, research/MFX_RESAMPLER.md) run
// on the Windows offline renders of test L4 (captures/reference/l4/out), as
// the engine mixes one app at volume 1 (0 + x * 1), 480 frames in and 441
// out per block, from a fresh resampler.
//
// The live engine feeds the resampler from its first mixed block, so a
// signal follows some silent blocks (the app's lead-in and THX's start);
// the resampler's position, and so its output, depends on how many. For
// every render and every lead of 0..max_lead silent blocks this writes the
// SHA-256 of the 44.1 kHz output (interleaved stereo f32, lead + render
// blocks) to refs.txt: "<render> <lead> <sha256>". It also runs
// engine/thx_mfx_resampler.h with the DLL's table on the same input and
// stops if any block differs.
//
//   make_l5_refs.exe <RZTHXHPAPO.dll> <l4 out dir> <refs.txt> [max_lead=300] [rate=44100]
//
// Build: clang++ -O2 -std=c++17 -static -o make_l5_refs.exe make_l5_refs.cpp -lbcrypt
#include "../../engine/thx_mfx_resampler.h"

#include <bcrypt.h>
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int kBlock = 480, kIn = 48000;

std::string sha256(const void *p, size_t n) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    uint8_t d[32];
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
    BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0);
    BCryptFinishHash(h, d, 32, 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    char s[65];
    for (int i = 0; i < 32; i++) sprintf(s + i * 2, "%02x", d[i]);
    return s;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: make_l5_refs.exe <dll> <l4 out dir> <refs.txt> [max_lead] [rate]\n");
        return 2;
    }
    int max_lead = argc > 4 ? atoi(argv[4]) : 300, rate = argc > 5 ? atoi(argv[5]) : 44100;
    const int out_block = (int)((float)rate / 100.0 + 0.5);
    HMODULE mod = LoadLibraryA(argv[1]);
    std::vector<float> table(ThxMfxResampler::kTable);
    if (!thx_mfx_table_from_dll(mod, kIn, table.data())) {
        fprintf(stderr, "make_l5_refs: not the analysed DLL build\n");
        return 1;
    }
    auto init = (void (*)(void *, int))((BYTE *)mod + 0x187fa0);
    auto destroy = (void (*)(void *))((BYTE *)mod + 0x187920);
    auto push = (void (*)(void *, const float *, int))((BYTE *)mod + 0x187e80);
    auto pull = (void (*)(void *, float *, int, int, int))((BYTE *)mod + 0x1880b0);

    FILE *refs = fopen(argv[3], "wb");  // LF only: read on Linux
    if (!refs) return 2;
    WIN32_FIND_DATAA fd;
    HANDLE find = FindFirstFileA((std::string(argv[2]) + "\\*.f32").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return 2;
    do {
        std::string name = fd.cFileName;
        FILE *f = fopen((std::string(argv[2]) + "\\" + name).c_str(), "rb");
        if (!f) return 2;
        std::vector<float> x(fd.nFileSizeLow / sizeof(float));
        if (fread(x.data(), sizeof(float), x.size(), f) != x.size()) return 2;
        fclose(f);
        for (float &v : x) v = 0.0f + v * 1.0f;  // the engine's mix of one app at volume 1
        const int blocks = (int)(x.size() / 2 / kBlock);
        std::vector<float> ear(kBlock), a(out_block), b(out_block);
        for (int lead = 0; lead <= max_lead; lead++) {
            alignas(16) BYTE obj[2][0x48] = {};
            ThxMfxResampler ours[2];
            for (int c = 0; c < 2; c++) {
                init(obj[c], kIn);
                ours[c].init(kIn, table.data());
            }
            std::vector<float> out((size_t)(lead + blocks) * out_block * 2);
            for (int k = 0; k < lead + blocks; k++)
                for (int c = 0; c < 2; c++) {
                    for (int i = 0; i < kBlock; i++) ear[i] = k < lead ? 0.0f : x[((size_t)(k - lead) * kBlock + i) * 2 + c];
                    push(obj[c], ear.data(), kBlock);
                    pull(obj[c], a.data(), out_block, kIn, rate);
                    ours[c].push(ear.data(), kBlock);
                    ours[c].pull(b.data(), out_block, kIn, rate);
                    if (memcmp(a.data(), b.data(), sizeof(float) * out_block)) {
                        fprintf(stderr, "make_l5_refs: %s lead %d block %d: thx_mfx_resampler.h differs from the DLL\n", name.c_str(),
                                lead, k);
                        return 1;
                    }
                    for (int i = 0; i < out_block; i++) out[((size_t)k * out_block + i) * 2 + c] = a[i];
                }
            for (auto &o : obj) destroy(o);
            fprintf(refs, "%s %d %s\n", name.c_str(), lead, sha256(out.data(), out.size() * sizeof(float)).c_str());
        }
        printf("%s: %d blocks, leads 0..%d\n", name.c_str(), blocks, max_lead);
        fflush(stdout);
    } while (FindNextFileA(find, &fd));
    FindClose(find);
    fclose(refs);
    return 0;
}
