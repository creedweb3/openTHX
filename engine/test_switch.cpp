// Offline check of switch smoothing (engine/core/engine.cpp: queue_settings,
// switch_envelope, the spatial-off crossfade): music through the engine and
// real THX, switching spatial off and back, a profile and back, and a
// settings edit and back, block by block as the live loop does.
//
//   test_switch.exe <stereo music.f32> <profiles dir> [out.f32]
//
// The profiles dir needs spatial.pb, device.pb, comm.pb and rdr2_imm.pb
// (the reference kit's). For each switch it prints the sharpest sample step
// in the 150 ms after it, relative to the sharpest step the music itself has
// elsewhere: a click or chirp stands out far above 1. Set OPENTHX_NO_FADE=1
// to see the old hard cuts.
#include "core/engine.h"
#include "core/razer_presets.h"
#include "core/util.h"
#include "thx_apo.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace openthx;

namespace {

struct LocalThx : ThxBackend {
    ThxApo apo;
    bool load() override { return apo.load(L"C:\\Windows\\System32\\RZTHXHPAPO.dll"); }
    void set_settings(const Blob &s, const Blob &d, const Blob &c) override { apo.set_settings(s, d, c); }
    bool start(int ch, int frames) override { return apo.start(ch, frames); }
    void process(const float *in, float *out) override { apo.process(in, out); }
    void stop() override { apo.stop(); }
    void set_enabled(bool on) override { apo.set_enabled(on); }
};

struct FakeAudio : AudioBackend {
    std::unique_ptr<ThxBackend> make_thx() override { return std::make_unique<LocalThx>(); }
    std::unique_ptr<AppPipe> open_capture(const AppSession &, int) override { return std::make_unique<AppPipe>(); }
    std::map<uint32_t, uint32_t> parent_pids() override { return {}; }
    void set_output(bool) override {}
    bool captures_can_go_silent() const override { return true; }  // as macOS: WATCHDOG=1 tests it
};

struct NoRazer : RazerSource {
    Blob blob(const std::string &, const std::string &) override { return {}; }
    std::vector<std::string> apps() override { return {}; }
};

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: test_switch <stereo music.f32> <profiles dir> [out.f32]\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // THX's settings object is COM, as in the engine
    Blob raw = read_file(argv[1]);
    std::vector<float> music(raw.size() / 4);
    memcpy(music.data(), raw.data(), music.size() * 4);
    if (const char *g = getenv("MUSIC_GAIN")) for (float &v : music) v *= (float)atof(g);  // e.g. 30: quiet test music at a normal level
    const size_t blocks = music.size() / 2 / kBlock;

    FakeAudio audio;
    NoRazer razer;
    Engine eng(audio, razer, argv[2]);
    if (!eng.init("", false)) { fprintf(stderr, "init failed\n"); return 1; }
    eng.channels = 2;
    eng.lockstep = true;
    auto set_mode = [&](const char *m) {
        std::lock_guard<std::mutex> g(eng.st.lock);
        eng.st.mode = m;
    };
    set_mode("openthx");
    eng.on_output_mode();
    AppSession app;
    app.pid = 1;
    app.exe = "music.exe";
    app.active = true;
    eng.follow_apps({app});
    if (eng.pipes.empty()) { fprintf(stderr, "no pipe for the app (THX did not load?)\n"); return 1; }

    // Switches: block -> what happens.
    struct Switch { size_t block; const char *what; };
    const Switch switches[] = {{200, "spatial off"}, {350, "spatial on"}, {500, "profile rdr2_imm"}, {650, "profile per app"},
                               {800, "edit (stereo settings)"}, {950, "edit (spatial settings)"}};
    Blob stereo = read_file(join(argv[2], "device.pb")), spatial = read_file(join(argv[2], "spatial.pb"));

    std::vector<float> out;
    // WATCHDOG=1: the capture brings music, then only zeros for 9 s while the
    // app still counts as playing (a broken tap), then music again. Prints
    // each change of the app's capture state and of its pipe.
    if (getenv("WATCHDOG")) {
        std::string last = "ok";
        AppPipe *pipe = eng.pipes[0].get();
        for (size_t b = 0; b < 1600; b++) {
            bool sound = b < 300 || b >= 1200;
            size_t m = (b % blocks) * kBlock * 2;
            for (auto &p : eng.pipes) {
                if (sound) p->fifo.insert(p->fifo.end(), music.begin() + m, music.begin() + m + kBlock * 2);
                else p->fifo.insert(p->fifo.end(), (size_t)kBlock * 2, 0.0f);
                p->last_data = now_ms();
            }
            eng.drain();
            eng.apply_control();
            if (b % 5 == 0) eng.follow_apps({app});
            eng.mix([&](const std::vector<float> &) {});
            std::string state;
            {
                std::lock_guard<std::mutex> g(eng.st.lock);
                auto it = eng.st.capture_state.find("music.exe");
                state = it == eng.st.capture_state.end() ? "ok" : it->second;
            }
            AppPipe *now = eng.pipes.empty() ? nullptr : eng.pipes[0].get();
            if (state != last || now != pipe)
                printf("%5.2f s  %s  capture %s%s\n", b / 100.0, sound ? "music" : "zeros", state.c_str(), now != pipe ? "  (new capture)" : "");
            last = state;
            pipe = now;
            Sleep(10);
        }
        return 0;
    }
    // DRAG=1: instead, the calibration distance slider dragged 53 -> 18 from
    // block 200 (an edit every 120 ms, as the app sends), then the level of
    // every following half second.
    if (getenv("DRAG")) {
        auto with_range = [](const Blob &b, float r) {
            pb::Msg m = pb::Msg::parse(std::string(b.begin(), b.end()));
            for (pb::Msg *ch : m.sub(8).sub(3).all(1)) ch->sub(2).set_float(3, r);
            return m.blob();
        };
        Blob dev = read_file(join(argv[2], "device.pb")), comm = read_file(join(argv[2], "comm.pb"));
        int r = 53, to = getenv("DRAG_TO") ? atoi(getenv("DRAG_TO")) : 18;  // DRAG_TO=0: the slider to its end
        for (size_t b = 0; b < blocks; b++) {
            if (b >= 200 && (b - 200) % 12 == 0 && r >= to) {
                std::lock_guard<std::mutex> g(eng.st.lock);
                eng.st.next_stream = with_range(spatial, r / 100.0f);
                eng.st.next_device = with_range(dev, r / 100.0f);
                eng.st.next_comm = comm;
                eng.st.next_name = "THX Spatial Audio";
                eng.st.app_name = getenv("FOCUS") ? getenv("FOCUS") : "music.exe";  // "": Linux/macOS (no pick); another exe: a wrong pick
                eng.st.pending_blobs = true;
                r = r - 3 < to && r > to ? to : r - 3;
            }
            auto &fifo = eng.pipes[0]->fifo;
            fifo.insert(fifo.end(), music.begin() + b * kBlock * 2, music.begin() + (b + 1) * kBlock * 2);
            eng.pipes[0]->last_data = now_ms();
            eng.drain();
            eng.apply_control();
            eng.follow_apps({app});
            size_t before = out.size();
            eng.mix([&](const std::vector<float> &m) { out.insert(out.end(), m.begin(), m.end()); });
            Sleep(10);
            if (b % 50 == 49) {
                double sum = 0;
                size_t from = out.size() >= 50 * kBlock * 2 ? out.size() - 50 * kBlock * 2 : 0;
                for (size_t i = from; i < out.size(); i++) sum += out[i] * out[i];
                size_t bad = 0; float pk = 0; for (size_t i = from; i < out.size(); i++) { if (!std::isfinite(out[i])) bad++; else pk = std::max(pk, fabsf(out[i])); }
                printf("%5.1f s  rms %6.1f dB  peak %6.2f  non-finite %zu  in %6.1f dB%s\n", (b + 1) / 100.0, 10 * log10(sum / (out.size() - from + 1) + 1e-12), pk, bad,
                       [&] {
                           double s2 = 0;
                           for (size_t i = (b - 49) * kBlock * 2; i < (b + 1) * kBlock * 2; i++) s2 += music[i] * music[i];
                           return 10 * log10(s2 / (100 * kBlock) + 1e-12);
                       }(),
                       b >= 200 && r >= to ? "  (dragging)" : "");
            }
            (void)before;
        }
        return 0;
    }
    for (size_t b = 0; b < blocks; b++) {
        for (auto &s : switches) {
            if (s.block != b) continue;
            std::string w = s.what;
            if (w == "spatial off") set_mode("bypass"), eng.on_output_mode();
            else if (w == "spatial on") set_mode("openthx"), eng.on_output_mode();
            else if (w == "profile rdr2_imm") eng.st.pending_profile = "rdr2_imm";
            else if (w == "profile per app") eng.st.pending_profile = "mode:";
            else {
                std::lock_guard<std::mutex> g(eng.st.lock);
                eng.st.next_stream = w.find("stereo") != std::string::npos ? stereo : spatial;
                eng.st.next_device = read_file(join(argv[2], "device.pb"));
                eng.st.next_comm = read_file(join(argv[2], "comm.pb"));
                eng.st.next_name = "edit";
                eng.st.app_name = "music.exe";
                eng.st.pending_blobs = true;
            }
        }
        auto &fifo = eng.pipes[0]->fifo;
        fifo.insert(fifo.end(), music.begin() + b * kBlock * 2, music.begin() + (b + 1) * kBlock * 2);
        eng.pipes[0]->last_data = now_ms();
        eng.drain();
        eng.apply_control();
        eng.mix([&](const std::vector<float> &m) { out.insert(out.end(), m.begin(), m.end()); });
        // Live, a block takes 10 ms; the engine's fades and the edit's wait
        // count milliseconds, so pace the same way.
        Sleep(10);
    }
    if (argc > 3) {
        FILE *f = fopen(argv[3], "wb");
        fwrite(out.data(), 4, out.size(), f);
        fclose(f);
    }

    // Sharpest step per frame, and where the switches are in the output
    // (THX started at the first sound: the output has fewer blocks).
    const size_t frames = out.size() / 2, lead = blocks * kBlock - frames;
    std::vector<float> step(frames, 0.0f);
    for (size_t i = 1; i < frames; i++)
        step[i] = std::max(fabsf(out[i * 2] - out[i * 2 - 2]), fabsf(out[i * 2 + 1] - out[i * 2 - 1]));
    auto window = [&](size_t block, size_t &a, size_t &e) {
        size_t at = block * kBlock > lead ? block * kBlock - lead : 0;
        a = at > 240 ? at - 240 : 0;
        e = std::min(frames, at + 7200);  // 150 ms after
    };
    std::vector<char> by_switch(frames, 0);
    for (auto &s : switches) {
        size_t a, e;
        window(s.block, a, e);
        std::fill(by_switch.begin() + a, by_switch.begin() + e, 1);
    }
    float music_max = 0;
    for (size_t i = 1; i < frames; i++)
        if (!by_switch[i]) music_max = std::max(music_max, step[i]);
    printf("%s: %zu of %zu blocks out, music's sharpest step %.5f\n", getenv("OPENTHX_NO_FADE") ? "hard cuts" : "smoothed",
           frames / kBlock, blocks, music_max);
    float worst = 0;
    for (auto &s : switches) {
        size_t a, e;
        window(s.block, a, e);
        float m = 0, lo = 1e9f;
        for (size_t i = a; i < e; i++) m = std::max(m, step[i]);
        for (size_t i = a; i + kBlock <= e; i += kBlock) {  // quietest 10 ms (the fade's dip)
            double sum = 0;
            for (size_t j = i; j < i + kBlock; j++) sum += out[j * 2] * out[j * 2] + out[j * 2 + 1] * out[j * 2 + 1];
            lo = std::min(lo, (float)(10 * log10(sum / (2 * kBlock) + 1e-12)));
        }
        worst = std::max(worst, m / music_max);
        printf("  %-24s sharpest step x%.2f of the music's, quietest 10 ms %.1f dBFS\n", s.what, m / music_max, lo);
    }
    printf("worst x%.2f\n", worst);
    return 0;
}
