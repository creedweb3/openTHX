// Test L1 (docs/LINUX_PORT.md section 6): test_offline.exe and test_multi.exe
// on the native side, with THX in the Wine host. Same arguments and
// environment switches as those, so the outputs compare with the Windows
// references byte for byte:
//   test_offline_remote <in.f32> <channels> <out.f32> <stream.pb> [device.pb [comm.pb]]
//   test_offline_remote --multi <in.f32> <channels> <device.pb> <comm.pb> <out_prefix> <stream1.pb> [...]
// The host runs as `wine $OPENTHX_THXHOST` (default ./openthx-thxhost.exe).
// Timing goes to stderr: host start, THX start per instance, and the round
// trip of each batch (all instances' blocks of one 10 ms period).

#include "thx_remote.h"

#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace openthx;

static const char *kDll = "C:\\Windows\\System32\\RZTHXHPAPO.dll";

static Blob read_file(const char *path) {
    Blob data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    if (fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    fclose(f);
    return data;
}

static double now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static void report(std::vector<double> &rt) {
    if (rt.empty()) return;
    std::sort(rt.begin(), rt.end());
    auto q = [&](double p) { return rt[std::min(rt.size() - 1, (size_t)(p * rt.size()))]; };
    fprintf(stderr, "round trip: %zu batches, p50 %.0f us, p99 %.0f us, p99.9 %.0f us, max %.0f us\n", rt.size(), q(0.5), q(0.99), q(0.999),
            rt.back());
}

int main(int argc, char **argv) {
    bool multi = argc > 1 && !strcmp(argv[1], "--multi");
    if (multi) argv++, argc--;
    if (argc < (multi ? 7 : 5)) return 2;
    int ch = atoi(argv[2]);

    const char *exe = getenv("OPENTHX_THXHOST");
    ThxHost host;
    host.async = getenv("OPENTHX_ASYNC") != nullptr;  // tests: the engine's way (START not waited for)
    double t0 = now_us();
    if (!host.spawn({"wine", exe ? exe : "./openthx-thxhost.exe"}, kDll, false)) return 1;
    fprintf(stderr, "host: up in %.0f ms, DLL sha256 %02x%02x%02x%02x..., MXCSR %04x, cpuid1.ecx %08x, cpuid7.ebx %08x, XCR0 %x\n",
            (now_us() - t0) / 1e3, host.dll_sha256[0], host.dll_sha256[1], host.dll_sha256[2], host.dll_sha256[3], host.mxcsr,
            host.cpuid1_ecx, host.cpuid7_ebx, host.xcr0);

    // The instances whose output is written, and what they write to.
    std::vector<std::unique_ptr<ThxRemote>> thx;
    std::vector<FILE *> outs;
    auto open = [&](const Blob &stream, const Blob &device, const Blob &comm, bool dsp_off) {
        auto t = std::make_unique<ThxRemote>(host);
        if (!t->load()) return false;
        t->set_settings(stream, device, comm);
        if (dsp_off) t->set_enabled(false);
        if (!t->start(ch, 480)) return false;
        fprintf(stderr, "THX start: %u ms\n", t->start_ms);
        thx.push_back(std::move(t));
        return true;
    };
    if (multi) {
        Blob device = read_file(argv[3]), comm = read_file(argv[4]);
        for (int i = 6; i < argc; i++) {
            if (!open(read_file(argv[i]), device, comm, false)) return 1;
            outs.push_back(fopen((std::string(argv[5]) + std::to_string(i - 5) + ".f32").c_str(), "wb"));
        }
    } else {
        Blob stream = read_file(argv[4]), device = argc > 5 ? read_file(argv[5]) : Blob(), comm = argc > 6 ? read_file(argv[6]) : Blob();
        if (getenv("OPENTHX_SECOND")) {  // a full instance run and destroyed first, as for an app that stopped
            ThxRemote first(host);
            if (!first.load()) return 1;
            first.set_settings(stream, device, comm);
            if (!first.start(ch, 480)) return 1;
            std::vector<float> zin(480 * ch, 0.1f), zout(480 * 2);
            for (int i = 0; i < 200; i++) first.process(zin.data(), zout.data());
        }
        if (getenv("OPENTHX_PROBE")) {  // an instance loaded and dropped first, as the engine does at start-up
            ThxRemote probe(host);
            if (!probe.load()) return 1;
        }
        if (!open(stream, device, comm, getenv("OPENTHX_DSP_OFF") != nullptr)) return 1;
        outs.push_back(fopen(argv[3], "wb"));
    }

    Blob raw = read_file(argv[1]);
    const float *in = (const float *)raw.data();
    size_t frames = raw.size() / sizeof(float) / ch, n = thx.size();
    std::vector<float> block_in(480 * ch), block_out(n * 480 * 2);
    std::vector<ThxRemote *> batch;
    std::vector<const float *> ins(n, block_in.data());
    std::vector<float *> outp;
    for (size_t i = 0; i < n; i++) {
        batch.push_back(thx[i].get());
        outp.push_back(&block_out[i * 480 * 2]);
    }
    std::vector<double> rt;
    bool paced = getenv("OPENTHX_REALTIME") != nullptr;
    for (size_t pos = 0; pos < frames; pos += 480) {
        size_t len = std::min<size_t>(frames - pos, 480);
        std::fill(block_in.begin(), block_in.end(), 0.0f);
        memcpy(block_in.data(), in + pos * ch, len * ch * sizeof(float));
        if (paced) usleep(10000);  // paced like live audio
        double t = now_us();
        if (!host.process_batch(batch.data(), ins.data(), outp.data(), (int)n)) return 1;
        rt.push_back(now_us() - t);
        for (size_t i = 0; i < n; i++) fwrite(outp[i], sizeof(float), 480 * 2, outs[i]);
    }
    for (size_t i = 0; i < n; i++) {
        fclose(outs[i]);
        thx[i]->stop();
    }
    report(rt);
    return 0;
}
