// Check of the capture speed check (core/engine.cpp: Engine::check_speed):
// fake captures deliver audio in real time at several rates, as a device
// whose rate the backend missed would, and each must be flagged (or not).
// No THX and no audio devices; builds on every platform.
//
//   test_speed
#include "core/engine.h"
#include "core/util.h"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace openthx;

namespace {

struct NoAudio : AudioBackend {
    std::unique_ptr<ThxBackend> make_thx() override { return nullptr; }
    std::unique_ptr<AppPipe> open_capture(const AppSession &, int) override { return nullptr; }
    std::map<uint32_t, uint32_t> parent_pids() override { return {}; }
    void set_output(bool) override {}
};

struct NoRazer : RazerSource {
    Blob blob(const std::string &, const std::string &) override { return {}; }
    std::vector<std::string> apps() override { return {}; }
};

// Delivers `rate` frames per second of wall time, after `backlog` frames at
// once (audio queued before the pipe opened); silent for a second from
// gap_at when it is set.
struct FakePipe : AppPipe {
    int rate = kRate;
    size_t backlog = 0;
    uint64_t start = 0, gap_at = 0;
    double sent = 0;
    void drain(int channels) override {
        uint64_t now = now_ms();
        if (!start) start = now, sent = -(double)backlog;
        if (gap_at && now - start >= gap_at && now - start < gap_at + 1000) return;
        double due = (now - start) * rate / 1000.0 - sent;
        if (due < 1) return;
        size_t n = (size_t)due;
        fifo.resize(fifo.size() + n * channels, 0.0f);
        sent += n;
    }
};

struct Case {
    const char *what;
    int rate;
    size_t backlog;
    uint64_t gap_at;
    bool wrong;
};

}  // namespace

int main() {
    const Case cases[] = {
        {"48 kHz", 48000, 0, 0, false},
        {"48 kHz with 2 s queued at the start", 48000, 96000, 0, false},
        {"48 kHz with a 1 s pause", 48000, 0, 3000, false},
        {"48 kHz, clock 0.1% fast", 48048, 0, 0, false},
        {"44.1 kHz device", 44100, 0, 0, true},
        {"16 kHz call mode", 16000, 0, 0, true},
        {"96 kHz device", 96000, 0, 0, true},
    };
    NoAudio audio;
    NoRazer razer;
    Engine eng(audio, razer, ".");
    eng.channels = 2;
    for (auto &c : cases) {
        auto p = std::make_unique<FakePipe>();
        p->exe = c.what;
        p->rate = c.rate;
        p->backlog = c.backlog;
        p->gap_at = c.gap_at;
        eng.pipes.push_back(std::move(p));
    }
    for (uint64_t t0 = now_ms(); now_ms() - t0 < 16500;) {  // the first window is skipped; a pause restarts it
        eng.drain();
        for (auto &p : eng.pipes) p->fifo.clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    int failed = 0;
    for (size_t i = 0; i < eng.pipes.size(); i++) {
        bool ok = eng.pipes[i]->speed_wrong == cases[i].wrong && eng.pipes[i]->speed_windows >= 2;
        printf("%s  %s: %s (%d windows)\n", ok ? "ok  " : "FAIL", cases[i].what, eng.pipes[i]->speed_wrong ? "flagged" : "not flagged",
               eng.pipes[i]->speed_windows);
        failed += !ok;
    }
    printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
