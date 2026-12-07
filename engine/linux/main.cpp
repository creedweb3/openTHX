// openthx-engine for Linux (docs/LINUX_PORT.md): apps play into the
// "openTHX" null sink, each app stream gets its own THX instance in the Wine
// host, and the mix plays on the headphones. Mode A: the graph runs at
// 48 kHz, driven by the headphones. Mode B: headphones at another rate get
// the mix through THX's MFX resampler, as on Windows (pw_backend.h).
//
//   openthx-engine [--profiles dir] [--profile name] [--out sink] [--port 47800]
//                  [--thxhost path.exe] [--dll "C:\\Windows\\System32\\RZTHXHPAPO.dll"]
//                  [--razer snapshot_dir] [--out-rate hz] [--verbose]
//
// --out: the headphones' node.name or part of their description (default:
// profiles/output.txt, else the default output). The host runs as
// `wine <thxhost>` with the environment's WINEPREFIX (WINEDEBUG=-all unless
// set); the DLL path is the Windows path inside that prefix. --razer: a
// folder written on Windows by `openthx-engine --export-razer` (default
// <profiles>/razer). --out-rate: the headphones' rate when their format
// does not say (default: from the format; other than 48000 is Mode B).
//
// Real time (docs/LINUX_PORT.md 2.3): the worker and the THX host's
// processing thread get SCHED_FIFO one step below PipeWire's data thread.
// OPENTHX_STATS=<seconds> logs the worker's time per wake-up and the mix
// queued for the data thread (the engine's latency) that often.
//
// Control: the same JSON lines on 127.0.0.1:<port> as on Windows
// (core/control.cpp). "quit" on stdin, SIGINT or SIGTERM stop the engine.

#include <dirent.h>
#include <poll.h>
#include <sched.h>
#include <limits.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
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
#include "../thx_mfx_resampler.h"
#include "pw_backend.h"
#include "thx_remote.h"

using namespace openthx;

static std::atomic<bool> quit{false};

static double now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

// The host's processing thread (named othx-rt) to SCHED_FIFO. Wine threads
// are not real time upstream. Needs CAP_SYS_NICE or an RLIMIT_RTPRIO (the
// realtime group on Arch); RTKit is not asked. 0 or an errno.
static int raise_host_thread(pid_t pid, int priority) {
    std::string dir = "/proc/" + std::to_string(pid) + "/task";
    DIR *d = opendir(dir.c_str());
    if (!d) return ESRCH;
    int result = ESRCH;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::vector<std::string> comm = read_lines(dir + "/" + e->d_name + "/comm");
        if (comm.empty() || comm[0] != "othx-rt") continue;
        sched_param sp{};
        sp.sched_priority = priority;
        result = sched_setscheduler(atoi(e->d_name), SCHED_FIFO | SCHED_RESET_ON_FORK, &sp) ? errno : 0;
    }
    closedir(d);
    return result;
}

// The app's icon as profiles/icons/<exe>.png, for the app list: found and
// converted by packaging/linux/openthx-icon (next to the engine's folder,
// else on PATH), run off the audio thread, once per app.
static void save_app_icon(const AppSession &a, const std::string &profiles_dir) {
    if (safe_name(a.exe).empty()) return;
    std::string script = std::string(getenv("HOME") ? getenv("HOME") : "") + "/.local/bin/openthx-icon";  // as setup.sh installs it
    char self[PATH_MAX] = {};
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) {
        std::string dir(self, (size_t)n);
        for (int up = 0; up < 3; up++) {  // engine/linux/, engine/ or the root
            dir = dir.substr(0, dir.find_last_of('/'));
            std::string candidate = dir + "/packaging/linux/openthx-icon";
            if (access(candidate.c_str(), X_OK) == 0) {
                script = candidate;
                break;
            }
        }
    }
    std::string out = join(join(profiles_dir, "icons"), a.exe + ".png");
    if (access(out.c_str(), F_OK) == 0 || access(script.c_str(), X_OK) != 0) return;
    std::thread([script, exe = a.exe, pid = a.process, icon = a.icon, bin = a.binary, out]() {
        pid_t child = fork();
        if (child == 0) {
            execlp(script.c_str(), script.c_str(), exe.c_str(), pid.c_str(), icon.c_str(), bin.c_str(), out.c_str(), (char *)nullptr);
            _exit(127);
        }
        if (child > 0) {
            int status = 0;
            waitpid(child, &status, 0);
        }
    }).detach();
}

// Volumes the engine sets (the volume bars, and openTHX's volume passed on
// to the headphones): wpctl sets a node's volume as the sound settings do (a
// device's route, a stream's channels), on the cubic scale they show. One
// worker, the newest value per node, so a dragged bar ends where it was let go.
class VolumeSetter {
public:
    // mute: 1 mute, 0 unmute, -1 leave it.
    void set(uint32_t node, float shown, int mute) {
        {
            std::lock_guard<std::mutex> g(lock_);
            want_[node] = {shown, mute};
        }
        wake_.notify_one();
    }
    ~VolumeSetter() {
        {
            std::lock_guard<std::mutex> g(lock_);
            stop_ = true;
        }
        wake_.notify_one();
        worker_.join();
    }

private:
    void run() {
        for (;;) {
            std::map<uint32_t, std::pair<float, int>> todo;
            {
                std::unique_lock<std::mutex> g(lock_);
                wake_.wait(g, [&] { return stop_ || !want_.empty(); });
                if (stop_) return;
                todo.swap(want_);
            }
            for (auto &[node, want] : todo) {
                char vol[16];
                snprintf(vol, sizeof(vol), "%.4f", want.first);
                wpctl({"set-volume", std::to_string(node), vol});
                if (want.second >= 0) wpctl({"set-mute", std::to_string(node), want.second ? "1" : "0"});
            }
        }
    }
    static void wpctl(const std::vector<std::string> &args) {
        pid_t child = fork();
        if (child == 0) {
            std::vector<char *> argv = {(char *)"wpctl"};
            for (auto &a : args) argv.push_back((char *)a.c_str());
            argv.push_back(nullptr);
            execv("/usr/bin/wpctl", argv.data());  // not PATH: nothing planted earlier on it runs
            _exit(127);
        }
        if (child > 0) {
            int status = 0;
            waitpid(child, &status, 0);
        }
    }
    std::mutex lock_;
    std::condition_variable wake_;
    std::map<uint32_t, std::pair<float, int>> want_;
    bool stop_ = false;
    std::thread worker_{[this] { run(); }};
};

int main(int argc, char **argv) {
    std::string profiles_dir = "profiles", profile = kRazerDevice, out_name, razer_dir;
    std::string dll = "C:\\Windows\\System32\\RZTHXHPAPO.dll", thxhost;
    {  // engine/linux/openthx-engine -> engine/openthx-thxhost.exe
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        std::string dir = n > 0 ? std::string(exe, n) : std::string(".");
        thxhost = dir.substr(0, dir.rfind('/')) + "/../openthx-thxhost.exe";
    }
    int port = 47800, out_rate = 0;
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
        else if (a == "--out-rate") out_rate = atoi(next().c_str());
        else if (a == "--verbose") verbose = true;
        else if (a == "--managed") {  // started by the app (accepted for symmetry with Windows; it changes nothing here)
        }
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
    const char *stats_env = getenv("OPENTHX_STATS");
    double stats_every = stats_env ? atof(stats_env) * 1000 : 0;

    setenv("WINEDEBUG", "-all", 0);  // Wine's debug channels cost time in the audio path
    ThxHost host;
    if (!host.spawn({"wine", thxhost}, dll, verbose)) {
        fprintf(stderr, "openthx: THX host did not start (%s); if setup has not run yet: openthx-setup\n", thxhost.c_str());
        return 1;
    }
    host.async = true;  // the worker never waits for an instance to load or start
    fprintf(stderr, "openthx: THX host up, DLL sha256 %02x%02x%02x%02x..., MXCSR %04x\n", host.dll_sha256[0], host.dll_sha256[1],
            host.dll_sha256[2], host.dll_sha256[3], host.mxcsr);
    {   // Only the analysed build of the DLL (the one every result was measured with).
        static const uint8_t kDllSha[32] = {0x64, 0xee, 0xbc, 0x3c, 0xe3, 0x2c, 0x59, 0x27, 0x20, 0xdf, 0xe7, 0x95, 0xf1, 0x30, 0x99, 0xd5,
                                            0x19, 0x1e, 0x64, 0xb4, 0x35, 0xf8, 0x40, 0x9f, 0x30, 0xcc, 0x26, 0x8e, 0x8b, 0x0e, 0xa8, 0x6c};
        if (memcmp(host.dll_sha256, kDllSha, 32) != 0 && !getenv("OPENTHX_ANY_DLL")) {
            fprintf(stderr, "openthx: this is not the analysed RZTHXHPAPO.dll (it has SHA-256 %02x%02x%02x%02x..., needs 64eebc3c...); "
                            "OPENTHX_ANY_DLL=1 runs it anyway\n", host.dll_sha256[0], host.dll_sha256[1], host.dll_sha256[2], host.dll_sha256[3]);
            return 1;
        }
    }

    RazerSnapshot razer(razer_dir);
    PwAudio audio(host, profiles_dir);
    Engine eng(audio, razer, profiles_dir);
    State &st = eng.st;
    eng.verbose = verbose;
    eng.channels = kChannels;
    eng.lockstep = true;  // PwAudio puts every tap on the mix's block grid
    if (!eng.init(profile, profile_given)) return 1;
    if (!audio.start(out_name, out_rate)) return 1;
    // Mode B: THX's MFX resampler, one per ear, with the DLL's own table;
    // fresh whenever the headphones' rate changes (a switch to other ones).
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
    // The headphones picked (--out or output.txt). Switched live: by
    // set_output from the app, to fallback_output when they go away, and
    // back when they return.
    std::string preferred = out_name;
    uint64_t last_device_check = 0;
    VolumeSetter volume_setter;
    float sink_level = -1.0f;  // openTHX's sink volume as last seen (-1: not yet)
    bool sink_mute = false;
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
    uint32_t warned_rate = 0, warned_hp_rate = 0;
    unsigned logged_underruns = 0, logged_glitches = 0;
    bool rt_done = false;
    int exit_code = 0;
    std::vector<double> busy;  // OPENTHX_STATS: the worker's time per wake-up, us
    double stats_at = now_us() / 1000;
    while (!quit) {
        pollfd p{audio.wake_fd, POLLIN, 0};
        bool woken = poll(&p, 1, 50) > 0;
        if (woken) {
            uint64_t n;
            if (read(audio.wake_fd, &n, sizeof(n)) < 0) {
            }
        }
        double t0 = now_us();
        if (!rt_done && audio.data_priority.load() >= 0) {
            rt_done = true;
            int data = audio.data_priority.load(), prio = std::max(1, data - 1);
            if (data == 0) {
                fprintf(stderr, "openthx: PipeWire's data thread is not real time; neither is the engine\n");
            } else {
                int w = audio.acquire_rt(prio), h = raise_host_thread(host.pid(), prio);
                fprintf(stderr, "openthx: real time: PipeWire data thread %d, worker %d (%s), THX host thread %d (%s)\n", data, prio,
                        w ? strerror(-w) : "ok", prio, h ? strerror(h) : "ok");
            }
        }
        if (now_ms() - last_app_check > 50) {
            last_app_check = now_ms();
            audio.update_state(st);
            uint32_t rate = audio.rate.load();
            if (rate && rate != (uint32_t)kRate && rate != warned_rate) {
                warned_rate = rate;
                fprintf(stderr, "openthx: the graph runs at %u Hz: apps are resampled to 48000 (bit-exact only at 48000)\n", rate);
            }
            uint32_t hp_rate = audio.out_graph_rate.load();
            if (hp_rate && hp_rate != (uint32_t)audio.out_rate && hp_rate != warned_hp_rate) {
                warned_hp_rate = hp_rate;
                fprintf(stderr, "openthx: the headphones' graph runs at %u Hz, not %d\n", hp_rate, audio.out_rate);
            }
            unsigned under = audio.underruns.load(), glitch = audio.glitches.load();
            if (under != logged_underruns || glitch != logged_glitches) {
                logged_underruns = under;
                logged_glitches = glitch;
                fprintf(stderr, "openthx: %u underruns, %u glitches so far\n", under, glitch);
            }
            std::string picked, current, def, mode;
            std::vector<std::string> outs;
            {
                std::lock_guard<std::mutex> g(st.lock);
                picked.swap(st.pending_output);
                current = st.output_name;
                def = st.default_output;
                outs = st.outputs;
                mode = st.mode;
            }
            // One device for both: the default output was changed to a real
            // device (the sound menu, headphones plugged in): openTHX plays
            // there, and the default goes back to openTHX so apps stay on it.
            if (picked.empty() && mode == "other" && !def.empty() && std::find(outs.begin(), outs.end(), def) != outs.end()) {
                fprintf(stderr, "openthx: the default output is now %s: playing there through openTHX\n", def.c_str());
                picked = def;
                audio.set_output(false);
                std::lock_guard<std::mutex> g(st.lock);
                st.mode = st.bypass ? "bypass" : "openthx";  // the apps' pipes stay open meanwhile
            }
            if (!picked.empty()) {  // set_output from the app: play there now, and next time
                preferred = picked;
                write_file(join(profiles_dir, "output.txt"), Blob(picked.begin(), picked.end()));
                std::string now = find_output(outs, picked);
                if (!now.empty() && now != current) audio.switch_output(now);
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
            for (auto &[target, gain] : volumes)
                for (uint32_t node : audio.volume_nodes(target)) volume_setter.set(node, cbrtf(gain), gain > 0 ? 0 : -1);
            // Volume, as Razer's service (and the Windows engine) does it: the
            // mix plays at full level, and a change of openTHX's sink volume
            // (the system volume: the volume keys and the sound menu move it)
            // is passed on to the headphones' own volume once. In between the
            // headphones keep whatever is set on them.
            if (mode == "openthx" || mode == "bypass") {
                float level = audio.sink_level();
                bool mute = audio.sink_mute();
                if (level >= 0 && sink_level < 0) {  // first look: nothing has changed yet
                    sink_level = level;
                    sink_mute = mute;
                } else if (level >= 0 && (fabsf(level - sink_level) > 0.001f || mute != sink_mute)) {
                    for (uint32_t node : audio.volume_nodes("device"))
                        volume_setter.set(node, std::isfinite(level) ? std::min(cbrtf(level), 1.0f) : 1.0f, mute != sink_mute ? (mute ? 1 : 0) : -1);
                    sink_level = level;
                    sink_mute = mute;
                }
            }
            audio.follow_output_rate();
            // A node of ours stuck in PipeWire's error state: the apps play
            // into openTHX and nothing reaches the headphones. Nothing in here
            // brings it back; a fresh start does (systemd's Restart=on-failure).
            std::string why;
            if (uint32_t node = audio.stuck_node(why)) {
                fprintf(stderr, "openthx: openTHX's node %u has been in PipeWire's error state for %llu ms (%s): quitting to be restarted\n",
                        node, (unsigned long long)StuckWatch::kStuckMs, why.c_str());
                exit_code = 1;
                quit = true;
            }
            follow_rate();
            eng.on_output_mode();
            eng.handle_import();
            auto apps_now = audio.apps();
            static std::set<std::string> icons_done, icons_tried;  // apps whose icon was looked for this run: with a stream, by name
            for (auto &a : apps_now)
                if (!a.exe.empty() && icons_done.insert(a.exe).second) save_app_icon(a, profiles_dir);
            {   // idle entries of the list: by name only
                std::vector<std::string> by_name;
                {
                    std::lock_guard<std::mutex> g(st.lock);
                    for (auto &a : st.known_apps)
                        if (icons_tried.insert(a).second && !icons_done.count(a)) by_name.push_back(a);
                }
                for (auto &a : by_name) {
                    AppSession s;
                    s.exe = a;
                    save_app_icon(s, profiles_dir);
                }
            }
            eng.follow_apps(apps_now);
        }
        eng.drain();
        eng.apply_control();
        eng.speaker_test();
        eng.mix([&](const std::vector<float> &mixed) {
            // The output queue only ever grew: a skip no longer empties it
            // (Tap::tail feeds it through the gap), so what it gained (a
            // burst of blocks at an app's start, about 20 ms whenever the
            // graph skips the engine for a cycle) stayed for every song
            // after, up to the 200 ms trim, which cuts audio. Silence is
            // where it can come back for free: a block below -80 dB is not
            // queued while more than the cushion is (PwAudio::spare).
            const bool spare = audio.spare(mixed.data(), mixed.size());
            const std::vector<float> *o = &mixed;
            if (audio.out_rate != kRate) {  // as the Windows engine and THX's MFX: 480 frames in, out_block out
                for (int c = 0; c < 2; c++) {
                    for (int f = 0; f < kBlock; f++) ear_in[f] = mixed[f * 2 + c];
                    resample[c].push(ear_in.data(), kBlock);
                    resample[c].pull(ear_out.data(), audio.out_block, kRate, audio.out_rate);
                    for (int f = 0; f < audio.out_block; f++) resampled[f * 2 + c] = ear_out[f];
                }
                o = &resampled;
            }
            // Full level: openTHX's volume is passed on to the headphones.
            if (!spare && !audio.out.push(o->data(), o->size())) audio.glitches++;
        });
        if (stats_every <= 0) continue;
        if (woken) busy.push_back(now_us() - t0);
        if (now_us() / 1000 - stats_at < stats_every) continue;
        stats_at = now_us() / 1000;
        std::sort(busy.begin(), busy.end());
        auto q = [&](double f) { return busy.empty() ? 0.0 : busy[std::min(busy.size() - 1, (size_t)(f * busy.size()))] / 1000; };
        size_t lo = audio.queued_min.exchange(SIZE_MAX), hi = audio.queued_max.exchange(0);
        double ms = 1000.0 / 2 / audio.out_rate;  // per stereo sample
        fprintf(stderr,
                "openthx: stats: quantum %u, %zu wake-ups, worker p50 %.2f p99 %.2f p99.9 %.2f max %.2f ms, mix queued %.1f-%.1f ms, "
                "%u underruns, %u glitches\n",
                audio.quantum.load(), busy.size(), q(0.5), q(0.99), q(0.999), q(1.0), lo == SIZE_MAX ? 0.0 : lo * ms, hi * ms,
                audio.underruns.load(), audio.glitches.load());
        busy.clear();
    }
    quit = true;
    eng.pipes.clear();
    audio.stop();
    server.join();
    console.detach();
    return exit_code;
}
