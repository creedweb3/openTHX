// openthx-engine for Linux (docs/LINUX_PORT.md): apps play into the
// "openTHX" null sink, each app stream gets its own THX instance in the Wine
// host, and the mix plays on the headphones. Mode A: the graph runs at
// 48 kHz, driven by the headphones.
//
//   openthx-engine [--profiles dir] [--profile name] [--out sink] [--port 47800]
//                  [--thxhost path.exe] [--dll "C:\\Windows\\System32\\RZTHXHPAPO.dll"]
//                  [--razer snapshot_dir] [--verbose]
//
// --out: the headphones' node.name or part of their description (default:
// profiles/output.txt, else the default output). The host runs as
// `wine <thxhost>` with the environment's WINEPREFIX; the DLL path is the
// Windows path inside that prefix. --razer: a folder written on Windows by
// `openthx-engine --export-razer` (default <profiles>/razer).
//
// Control: the same JSON lines on 127.0.0.1:<port> as on Windows
// (core/control.cpp). "quit" on stdin, SIGINT or SIGTERM stop the engine.

#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "../core/control.h"
#include "../core/util.h"
#include "pw_backend.h"
#include "thx_remote.h"

using namespace openthx;

static std::atomic<bool> quit{false};

int main(int argc, char **argv) {
    std::string profiles_dir = "profiles", profile = kRazerDevice, out_name, razer_dir;
    std::string dll = "C:\\Windows\\System32\\RZTHXHPAPO.dll", thxhost;
    {  // engine/linux/openthx-engine -> engine/openthx-thxhost.exe
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        std::string dir = n > 0 ? std::string(exe, n) : std::string(".");
        thxhost = dir.substr(0, dir.rfind('/')) + "/../openthx-thxhost.exe";
    }
    int port = 47800;
    bool verbose = false, profile_given = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--out") out_name = next();
        else if (a == "--profiles") profiles_dir = next();
        else if (a == "--profile") profile = next(), profile_given = true;
        else if (a == "--port") port = atoi(next().c_str());
        else if (a == "--dll") dll = next();
        else if (a == "--thxhost") thxhost = next();
        else if (a == "--razer") razer_dir = next();
        else if (a == "--verbose") verbose = true;
        else {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (razer_dir.empty()) razer_dir = join(profiles_dir, "razer");
    if (out_name.empty()) {
        auto saved = read_lines(join(profiles_dir, "output.txt"));
        if (!saved.empty()) out_name = saved.front();
    }

    ThxHost host;
    if (!host.spawn({"wine", thxhost}, dll, verbose)) {
        fprintf(stderr, "openthx: THX host did not start (%s)\n", thxhost.c_str());
        return 1;
    }
    fprintf(stderr, "openthx: THX host up, DLL sha256 %02x%02x%02x%02x..., MXCSR %04x\n", host.dll_sha256[0], host.dll_sha256[1],
            host.dll_sha256[2], host.dll_sha256[3], host.mxcsr);

    RazerSnapshot razer(razer_dir);
    PwAudio audio(host, profiles_dir);
    Engine eng(audio, razer, profiles_dir);
    State &st = eng.st;
    eng.verbose = verbose;
    eng.channels = kChannels;
    if (!eng.init(profile, profile_given)) return 1;
    if (!audio.start(out_name)) return 1;
    audio.update_state(st);
    fprintf(stderr, "openthx: apps on %s -> THX -> %s, control on 127.0.0.1:%d. Type 'quit' to stop.\n", st.input_name.c_str(),
            st.output_name.c_str(), port);

    signal(SIGINT, [](int) { quit = true; });
    signal(SIGTERM, [](int) { quit = true; });
    std::thread server([&]() { control_server(st, audio, port, quit); });
    std::thread console([&]() {
        std::string line;
        while (!quit && std::getline(std::cin, line))
            if (line == "quit") quit = true;
    });

    // The worker (docs/LINUX_PORT.md 1.6): woken by the data thread every
    // quantum, it moves the apps' audio into the engine, runs THX in blocks
    // of 480 and queues the mix for the data thread.
    uint64_t last_app_check = 0;
    uint32_t warned_rate = 0;
    unsigned logged_underruns = 0, logged_glitches = 0;
    while (!quit) {
        pollfd p{audio.wake_fd, POLLIN, 0};
        if (poll(&p, 1, 50) > 0) {
            uint64_t n;
            if (read(audio.wake_fd, &n, sizeof(n)) < 0) {
            }
        }
        if (now_ms() - last_app_check > 50) {
            last_app_check = now_ms();
            audio.update_state(st);
            uint32_t rate = audio.rate.load();
            if (rate && rate != (uint32_t)kRate && rate != warned_rate) {
                warned_rate = rate;
                fprintf(stderr, "openthx: the graph runs at %u Hz; openTHX needs 48000 (default.clock.rate)\n", rate);
            }
            unsigned under = audio.underruns.load(), glitch = audio.glitches.load();
            if (under != logged_underruns || glitch != logged_glitches) {
                logged_underruns = under;
                logged_glitches = glitch;
                fprintf(stderr, "openthx: %u underruns, %u glitches so far\n", under, glitch);
            }
            eng.on_output_mode();
            eng.handle_import();
            eng.follow_apps(audio.apps());
        }
        eng.drain();
        eng.apply_control();
        eng.speaker_test();
        eng.mix([&](const std::vector<float> &out) {
            // openTHX's sink volume (the system volume) applies to the mix,
            // as the cable's volume is mirrored onto the headphones on Windows.
            float g = audio.gain();
            if (g == 1.0f) {
                if (!audio.out.push(out.data(), out.size())) audio.glitches++;
                return;
            }
            std::vector<float> v(out);
            for (float &x : v) x *= g;
            if (!audio.out.push(v.data(), v.size())) audio.glitches++;
        });
    }
    quit = true;
    eng.pipes.clear();
    audio.stop();
    server.join();
    console.detach();
    return 0;
}
