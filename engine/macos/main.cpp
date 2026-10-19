// openthx-engine for macOS (docs/MACOS_PORT.md): apps play into a virtual
// output device, each app's audio is tapped and gets its own THX instance in
// the Wine host, and the mix plays on the headphones (ca_backend.h). The
// loop is the Linux worker's (linux/main.cpp), without PipeWire.
//
//   openthx-engine [--profiles dir] [--profile name] [--out device] [--sink device]
//                  [--capture tap|mix] [--port 47800] [--thxhost path.exe]
//                  [--dll "C:\\Windows\\System32\\RZTHXHPAPO.dll"] [--razer snapshot_dir]
//                  [--out-rate hz] [--verbose] [--managed]
//
// --out: the headphones (part of the device name; default profiles/output.txt,
// else the default output). --sink: the virtual device apps play into
// (default "openTHX" if there is one, else "same": the apps are tapped on
// the headphones themselves; "BlackHole 16ch" only when named). --capture mix reads the
// virtual device's input side as one app (no per-app THX, no consent needed).
// OPENTHX_STATS=<seconds> logs the worker's timing that often.

#include <mach-o/dyld.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../core/control.h"
#include "../core/util.h"
#include "../core/volume_link.h"
#include "../thx_mfx_resampler.h"
#include "../linux/thx_remote.h"
#include "ca_backend.h"

using namespace openthx;

static std::atomic<bool> quit{false};

static double now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

int main(int argc, char **argv) {
    std::string profiles_dir = "profiles", profile = kRazerDevice, out_name, sink_name, razer_dir;
    std::string dll = "C:\\Windows\\System32\\RZTHXHPAPO.dll", thxhost;
    {   // engine/macos/openthx-engine -> engine/openthx-thxhost.exe
        char exe[4096];
        uint32_t n = sizeof(exe);
        std::string dir = _NSGetExecutablePath(exe, &n) == 0 ? std::string(exe) : std::string(".");
        thxhost = dir.substr(0, dir.rfind('/')) + "/../openthx-thxhost.exe";
    }
    int port = 47800, out_rate = 0;
    bool verbose = false, profile_given = false;
    CaAudio::Capture capture = CaAudio::Capture::tap;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--out") out_name = next();
        else if (a == "--sink") sink_name = next();
        else if (a == "--capture") capture = next() == "mix" ? CaAudio::Capture::mix : CaAudio::Capture::tap;
        else if (a == "--profiles") profiles_dir = next();
        else if (a == "--profile") profile = next(), profile_given = true;
        else if (a == "--port") port = atoi(next().c_str());
        else if (a == "--dll") dll = next();
        else if (a == "--thxhost") thxhost = next();
        else if (a == "--razer") razer_dir = next();
        else if (a == "--out-rate") out_rate = atoi(next().c_str());
        else if (a == "--verbose") verbose = true;
        else if (a == "--managed") {
        } else {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (razer_dir.empty()) razer_dir = join(profiles_dir, "razer");
    if (out_name.empty()) {
        auto saved = read_lines(join(profiles_dir, "output.txt"));
        if (!saved.empty()) out_name = saved.front();
    }
    const char *stats_env = getenv("OPENTHX_STATS");
    double stats_every = stats_env ? atof(stats_env) * 1000 : 0;

    setenv("WINEDEBUG", "-all", 0);
    ThxHost host;
    if (!host.spawn({"wine", thxhost}, dll, verbose)) {
        fprintf(stderr, "openthx: THX host did not start (%s)\n", thxhost.c_str());
        return 1;
    }
    host.async = !getenv("OPENTHX_SYNC_HOST");  // tests: wait for each START instead of queueing blocks
    fprintf(stderr, "openthx: THX host up, DLL sha256 %02x%02x%02x%02x..., MXCSR %04x\n", host.dll_sha256[0], host.dll_sha256[1],
            host.dll_sha256[2], host.dll_sha256[3], host.mxcsr);
    {
        static const uint8_t kDllSha[32] = {0x64, 0xee, 0xbc, 0x3c, 0xe3, 0x2c, 0x59, 0x27, 0x20, 0xdf, 0xe7, 0x95, 0xf1, 0x30, 0x99, 0xd5,
                                            0x19, 0x1e, 0x64, 0xb4, 0x35, 0xf8, 0x40, 0x9f, 0x30, 0xcc, 0x26, 0x8e, 0x8b, 0x0e, 0xa8, 0x6c};
        if (memcmp(host.dll_sha256, kDllSha, 32) != 0 && !getenv("OPENTHX_ANY_DLL")) {
            fprintf(stderr, "openthx: this is not the analysed RZTHXHPAPO.dll (SHA-256 64eebc3c...); OPENTHX_ANY_DLL=1 runs it anyway\n");
            return 1;
        }
    }

    RazerSnapshot razer(razer_dir);
    CaAudio audio(host, profiles_dir);
    Engine eng(audio, razer, profiles_dir);
    State &st = eng.st;
    eng.verbose = verbose;
    eng.channels = kChannels;
    eng.lockstep = true;
    if (!eng.init(profile, profile_given)) return 1;
    if (!audio.start(out_name, sink_name, capture, out_rate)) return 1;
    ThxMfxResampler resample[2];
    std::vector<float> ear_in(kBlock), ear_out, resampled;
    int resample_rate = 0;
    auto follow_rate = [&]() {
        if (audio.out_rate == resample_rate) return;
        resample_rate = audio.out_rate;
        ear_out.resize(audio.out_block);
        resampled.resize((size_t)audio.out_block * 2);
        if (audio.out_rate == kRate) return;
        std::vector<float> table;
        bool exact = host.mfx_table(kRate, table);
        for (auto &r : resample) r.init(kRate, exact ? table.data() : nullptr);
        fprintf(stderr, "openthx: output at %d Hz through THX's resampler (%s table)\n", audio.out_rate, exact ? "DLL" : "formula");
    };
    follow_rate();
    std::string preferred = out_name;
    uint64_t last_device_check = 0;
    // The volume bars macOS has no slider for: openTHX's (the headphones get
    // their bar x this, core/volume_link.h) and each app's (applied after THX).
    float own_volume = 1.0f;
    std::map<std::string, float> app_volumes;
    VolumeLink link;
    std::string linked_to;  // the headphones the link was made for
    audio.update_state(st);
    fprintf(stderr, "openthx: apps on %s -> THX -> %s (%s), control on 127.0.0.1:%d. Type 'quit' to stop.\n", st.input_name.c_str(),
            st.output_name.c_str(), capture == CaAudio::Capture::mix ? "one mix" : "per app", port);

    signal(SIGINT, [](int) { quit = true; });
    signal(SIGTERM, [](int) { quit = true; });
    std::thread server([&]() { control_server(st, audio, port, quit); });
    std::thread console([&]() {
        std::string line;
        while (!quit && std::getline(std::cin, line))
            if (line == "quit") quit = true;
    });

    uint64_t last_app_check = 0;
    unsigned logged_underruns = 0, logged_glitches = 0;
    bool rt_done = false;
    std::vector<double> busy;
    double stats_at = now_us() / 1000;
    while (!quit) {
        pollfd p{audio.wake_fd, POLLIN, 0};
        bool woken = poll(&p, 1, 50) > 0;
        if (woken) {
            uint8_t drain[64];
            while (read(audio.wake_fd, drain, sizeof(drain)) > 0) {
            }
        }
        double t0 = now_us();
        if (!rt_done && audio.data_priority.load() >= 0) {
            rt_done = true;
            int w = audio.acquire_rt(1);
            fprintf(stderr, "openthx: real time: worker time-constraint policy (%s)\n", w ? strerror(-w) : "ok");
        }
        if (now_ms() - last_app_check > 50) {
            last_app_check = now_ms();
            audio.update_state(st);
            unsigned under = audio.underruns.load(), glitch = audio.glitches.load();
            if (under != logged_underruns || glitch != logged_glitches) {
                logged_underruns = under;
                logged_glitches = glitch;
                fprintf(stderr, "openthx: %u underruns, %u glitches so far\n", under, glitch);
            }
            std::string picked, current, def;
            std::vector<std::string> outs;
            {
                std::lock_guard<std::mutex> g(st.lock);
                picked.swap(st.pending_output);
                current = st.output_name;
                def = st.default_output;
                outs = st.outputs;
            }
            // --sink same: one device for both. The system output changed (the
            // sound menu, headphones plugged in or out): play there too.
            if (picked.empty() && audio.same_device() && !def.empty() && def != current &&
                std::find(outs.begin(), outs.end(), def) != outs.end()) {
                fprintf(stderr, "openthx: the system output is now %s: following it\n", def.c_str());
                picked = def;
            }
            if (!picked.empty()) {
                preferred = picked;
                write_file(join(profiles_dir, "output.txt"), Blob(picked.begin(), picked.end()));
                std::string now = find_output(outs, picked);
                if (!now.empty() && now != current && audio.switch_output(now) && audio.same_device())
                    audio.update_state(st);  // the system output is ours again: the apps' pipes stay open
            } else if (now_ms() - last_device_check > 500) {
                last_device_check = now_ms();
                std::string want = find_output(outs, preferred);
                if (!want.empty() && want != current) {
                    audio.switch_output(want);
                } else if (std::find(outs.begin(), outs.end(), current) == outs.end()) {
                    std::string other = fallback_output(outs, preferred, def);
                    if (!other.empty()) audio.switch_output(other);
                }
            }
            std::vector<std::pair<std::string, float>> volumes;
            {
                std::lock_guard<std::mutex> g(st.lock);
                volumes.swap(st.volume_requests);
            }
            for (auto &[target, v] : volumes) {
                if (target == "device" && link.active()) link.bar = v;  // the headphones follow below
                else if (target == "device") audio.set_hp_volume(v);
                else if (target == "openthx") own_volume = v;
                else if (target.rfind("app:", 0) == 0) app_volumes[target.substr(4)] = v;
            }
            // openTHX's volume is the headphones' (core/volume_link.h): the mix
            // stays at full level, the headphones get their bar x openTHX's.
            float hw = audio.hp_level();
            std::string mode;
            {
                std::lock_guard<std::mutex> g(st.lock);
                mode = st.mode;
            }
            if ((mode == "openthx" || mode == "bypass") && hw >= 0) {
                if (current != linked_to) link.reset();  // another device: its own bar
                linked_to = current;
                float set = link.update(hw, own_volume, now_ms());
                if (set >= 0) audio.set_hp_volume(set);
                std::lock_guard<std::mutex> g(st.lock);
                if (st.hp_volume > 0) st.hp_volume = link.bar;  // the bar, unless muted
            } else {
                link.reset();
            }
            follow_rate();
            eng.on_output_mode();
            eng.handle_import();
            auto apps_now = audio.apps();
            for (auto &a : apps_now) {  // applied by the engine after THX, as an app's volume elsewhere
                auto it = app_volumes.find(a.exe);
                if (it != app_volumes.end()) a.volume = it->second;
            }
            eng.follow_apps(apps_now);
        }
        eng.drain();
        eng.apply_control();
        eng.speaker_test();
        eng.mix([&](const std::vector<float> &mixed) {
            const std::vector<float> *o = &mixed;
            if (audio.out_rate != kRate) {
                for (int c = 0; c < 2; c++) {
                    for (int f = 0; f < kBlock; f++) ear_in[f] = mixed[f * 2 + c];
                    resample[c].push(ear_in.data(), kBlock);
                    resample[c].pull(ear_out.data(), audio.out_block, kRate, audio.out_rate);
                    for (int f = 0; f < audio.out_block; f++) resampled[f * 2 + c] = ear_out[f];
                }
                o = &resampled;
            }
            // Full level: openTHX's volume is the headphones' (VolumeLink).
            if (!audio.out.push(o->data(), o->size())) audio.glitches++;
        });
        if (stats_every <= 0) continue;
        if (woken) busy.push_back(now_us() - t0);
        if (now_us() / 1000 - stats_at < stats_every) continue;
        stats_at = now_us() / 1000;
        std::sort(busy.begin(), busy.end());
        auto q = [&](double f) { return busy.empty() ? 0.0 : busy[std::min(busy.size() - 1, (size_t)(f * busy.size()))] / 1000; };
        size_t lo = audio.queued_min.exchange(SIZE_MAX), hi = audio.queued_max.exchange(0);
        double ms = 1000.0 / 2 / audio.out_rate;
        fprintf(stderr,
                "openthx: stats: quantum %u, %zu wake-ups, worker p50 %.2f p99 %.2f p99.9 %.2f max %.2f ms, mix queued %.1f-%.1f ms, "
                "%u underruns, %u glitches, %u input gaps (%u frames)\n",
                audio.quantum.load(), busy.size(), q(0.5), q(0.99), q(0.999), q(1.0), lo == SIZE_MAX ? 0.0 : lo * ms, hi * ms,
                audio.underruns.load(), audio.glitches.load(), audio.input_gaps.load(), audio.input_gap_frames.load());
        busy.clear();
    }
    quit = true;
    eng.pipes.clear();
    audio.stop();
    server.join();
    console.detach();
    return 0;
}
