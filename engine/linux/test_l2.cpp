// Test L2 (docs/LINUX_PORT.md section 6): one app's audio from a Windows
// OPENTHX_DUMP session through the Linux engine path - the tap ring in
// PipeWire-sized quanta, the core's app following, settings and mixer, THX
// in the Wine host, the output ring - and the mix written out. With one app
// at full volume and no fade (OPENTHX_NO_FADE=1 on Windows) the Windows
// engine's mix is its dumped THX output x as the mixer sums it, 0 + x * 1
// (which turns THX's -0.0 into +0.0), so the two compare byte for byte.
//
//   test_l2 <profiles> <app.exe> <mode> <dump.in.f32> <dump channels> <out.f32> [quantum [dump.out.f32]]
//
// With the Windows THX output given, exits 0 when the mix equals it.
//
// <profiles>: a copy of the profiles the Windows session used (the engine
// may write files there). <mode>: the app's mode then (stereo, spatial,
// crisp, IMM, COM). The dump holds THX's input (2 or 8 channels, from the
// first audible block); it is fed as openTHX's 8-channel input. The host
// runs as `wine $OPENTHX_THXHOST` (default ./openthx-thxhost.exe).

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../core/engine.h"
#include "../core/util.h"
#include "tap.h"
#include "thx_remote.h"

using namespace openthx;

namespace {

struct DumpAudio : AudioBackend {
    ThxHost &host;
    std::shared_ptr<Tap> tap = std::make_shared<Tap>();
    explicit DumpAudio(ThxHost &h) : host(h) {}
    std::unique_ptr<ThxBackend> make_thx() override { return std::make_unique<ThxRemote>(host); }
    std::unique_ptr<AppPipe> open_capture(const AppSession &, int) override {
        auto p = std::make_unique<TapPipe>();
        p->tap = tap;
        return p;
    }
    std::map<uint32_t, uint32_t> parent_pids() override { return {}; }
    void set_output(bool) override {}
};

struct NoRazer : RazerSource {
    Blob blob(const std::string &, const std::string &) override { return {}; }
    std::vector<std::string> apps() override { return {}; }
};

}  // namespace

int main(int argc, char **argv) {
    if (argc < 7) return 2;
    std::string profiles = argv[1], exe = argv[2], mode = argv[3];
    int dump_ch = atoi(argv[5]);
    size_t quantum = argc > 7 ? (size_t)atoi(argv[7]) : 1024;
    Blob raw = read_file(argv[4]);
    FILE *out = fopen(argv[6], "wb");
    if (raw.empty() || !out || dump_ch < 1 || dump_ch > kChannels) return 2;

    const char *hostexe = getenv("OPENTHX_THXHOST");
    ThxHost host;
    if (!host.spawn({"wine", hostexe ? hostexe : "./openthx-thxhost.exe"}, "C:\\Windows\\System32\\RZTHXHPAPO.dll", false)) return 1;

    DumpAudio audio(host);
    NoRazer razer;
    Engine eng(audio, razer, profiles);
    eng.channels = kChannels;
    eng.lockstep = true;  // as linux/main.cpp
    if (!eng.init(kRazerDevice, false)) return 1;
    {
        std::lock_guard<std::mutex> g(eng.st.lock);
        eng.st.mode = "openthx";
        eng.st.app_modes[exe] = mode;
    }
    AppSession app;
    app.pid = 1;
    app.exe = exe;
    app.active = true;
    eng.follow_apps({app});
    if (eng.pipes.size() != 1) return 1;

    // The dump as openTHX's 8-channel input, zeros on the channels THX did not get.
    const float *in = (const float *)raw.data();
    size_t frames = raw.size() / sizeof(float) / dump_ch;
    std::vector<float> q(quantum * kChannels), o(quantum * 2);
    Ring mixed((size_t)kRate * 2);
    size_t written = 0;
    for (size_t pos = 0; pos < frames; pos += quantum) {
        size_t n = std::min(quantum, frames - pos);
        std::fill(q.begin(), q.end(), 0.0f);
        for (size_t f = 0; f < n; f++)
            for (int c = 0; c < dump_ch; c++) q[f * kChannels + c] = in[(pos + f) * dump_ch + c];
        if (!audio.tap->ring.push(q.data(), n * kChannels)) return 1;
        eng.drain();
        eng.apply_control();
        eng.mix([&](const std::vector<float> &block) { mixed.push(block.data(), block.size()); });
        // The data thread's side: whole quanta of the mix.
        while (mixed.size() >= quantum * 2) written += fwrite(o.data(), sizeof(float), mixed.pop(o.data(), quantum * 2), out);
    }
    while (size_t n = mixed.pop(o.data(), o.size())) written += fwrite(o.data(), sizeof(float), n, out);
    fclose(out);
    fprintf(stderr, "%s %s: %zu frames in, %zu out\n", exe.c_str(), mode.c_str(), frames, written / 2);
    eng.pipes.clear();
    if (argc < 9) return 0;
    Blob got = read_file(argv[6]), want = read_file(argv[8]);
    float *w = (float *)want.data();
    for (size_t i = 0; i < want.size() / sizeof(float); i++) w[i] = 0.0f + w[i] * 1.0f;  // the Windows mixer, one app at volume 1
    if (got == want) return 0;
    size_t i = 0;
    while (i < std::min(got.size(), want.size()) && got[i] == want[i]) i++;
    fprintf(stderr, "differs from the Windows mix at byte %zu (sizes %zu, %zu)\n", i, got.size(), want.size());
    return 3;
}
