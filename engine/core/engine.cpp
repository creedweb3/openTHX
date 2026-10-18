#include "engine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "razer_presets.h"
#include "util.h"

namespace openthx {

Engine::Engine(AudioBackend &audio, RazerSource &razer, const std::string &profiles_dir)
    : audio_(audio), razer_(razer), profiles_dir_(profiles_dir), dump_dir_(getenv("OPENTHX_DUMP")),
      fade_on_switch_(!getenv("OPENTHX_NO_FADE")) {
    st.profiles_dir = profiles_dir;
}

std::string Engine::profile_path(const std::string &name) const {
    return safe_name(name).empty() ? "" : join(profiles_dir_, name + ".pb");
}

std::string Engine::app_path(const std::string &app, const std::string &mode) const {
    if (safe_name(app).empty() || safe_name(mode).empty()) return "";
    return join(join(profiles_dir_, "apps"), app + "." + mode + ".pb");
}

// The stream settings for an app in a mode, and the file they are kept in
// (empty for an app in Stereo that has only ever been in Stereo: it uses
// the device settings). Missing files are built as Razer's app builds them
// (razer_presets.h): THX Spatial Audio from the device settings, a game
// mode from the app's THX Spatial Audio settings.
Blob Engine::mode_settings(const std::string &app, const std::string &mode, const Blob &device, std::string &path) {
    path.clear();
    // openTHX's own mode: the device settings as the app's settings,
    // which is what real THX plays when its service has not matched
    // the stream to its app (EQ, bass, normalization; no virtual
    // speakers or room).
    if (mode == "stereo") {
        path = app_path(app, "stereo");
        Blob b = app.empty() ? Blob() : read_file(path);
        if (b.empty()) path.clear();
        return b.empty() ? device : b;
    }
    if (mode == "spatial") {
        path = profile_path("spatial");
        Blob b = read_file(path);
        if (b.empty() && !device.empty()) write_file(path, b = razer_gaming(device));
        return b;
    }
    path = app_path(app, mode);
    Blob b = read_file(path);
    if (b.empty()) {
        const auto &g = st.games[app];
        Blob preset = read_file(profile_path(mode == "IMM" ? g.imm : g.com)), previous;
        std::string ignored;
        previous = mode_settings(app, "spatial", device, ignored);
        if (!preset.empty() && !previous.empty()) {
            make_dir(join(profiles_dir_, "apps"));
            write_file(path, b = razer_custom(previous, preset));
        }
    }
    return b;
}

// Razer rebuilds an app's settings from its previous ones when its mode
// changes: Stereo is PRESET 0 of them, a game mode the game's preset
// applied to them.
void Engine::mode_changed(const std::string &app, const std::string &old_mode, const std::string &new_mode) {
    if (old_mode == new_mode) return;
    std::string ignored;
    Blob previous = mode_settings(app, old_mode, device_, ignored);
    if (previous.empty()) return;
    make_dir(join(profiles_dir_, "apps"));
    if (new_mode == "stereo") {
        write_file(app_path(app, "stereo"), razer_preset0(previous));
    } else if (new_mode == "IMM" || new_mode == "COM") {
        const auto &g = st.games[app];
        Blob preset = read_file(profile_path(new_mode == "IMM" ? g.imm : g.com));
        if (!preset.empty()) write_file(app_path(app, new_mode), razer_custom(previous, preset));
    }
}

// Razer THX's current settings for `app` (its per-app blob; an app without
// one gets the device settings, which is what the renderer starts with).
// Returns false when THX's settings cannot be read.
bool Engine::razer_settings(const std::string &app, Blob &s, Blob &d, Blob &c) {
    d = razer_.blob("Devices", "HP_22AD");
    if (d.empty()) return false;
    Blob cm = razer_.blob("Devices", "COM_22AD");
    c = cm.empty() ? comm_ : cm;
    s = app.empty() ? Blob() : razer_.blob("Apps", app);
    if (s.empty()) s = d;
    return true;
}

bool Engine::init(std::string profile, bool profile_given) {
    st.profiles = list_profiles(profiles_dir_);
    st.profiles.insert(st.profiles.begin(), {kRazerDevice, kRazerLive});
    load_games(st);
    load_app_modes(st);
    // First run: take over Razer THX's settings once; afterwards openTHX uses
    // only its own files.
    if (read_file(profile_path("spatial")).empty() && import_razer(st, razer_))
        fprintf(stderr, "openthx: imported Razer THX settings\n");
    for (auto &[a, m] : st.app_modes) add_known_app(st, a);
    Blob stream;
    std::string stream_path;
    device_ = read_file(profile_path("device"));
    comm_ = read_file(profile_path("comm"));
    if (!profile_given) {
        stream = mode_settings("", "spatial", device_, stream_path);
        profile = mode_title(st, "", "spatial");
    } else {
        stream = read_file(profile_path(profile));
    }
    st.profile = profile;
    if (profile == kRazerLive || profile == kRazerDevice) {
        if (!razer_settings("", stream, device_, comm_)) {
            fprintf(stderr, "openthx: Razer THX settings not found; using profile spotify\n");
            st.profile = profile = "spotify";
            stream = read_file(profile_path(profile));
        }
    }
    if (stream.empty()) {
        fprintf(stderr, "openthx: profile %s not found in %s\n", profile.c_str(), profiles_dir_.c_str());
        return false;
    }
    st.stream = stream;
    st.device = device_;
    st.comm = comm_;
    override_profile_ = profile_given ? profile : "";
    return true;
}

// Settings for one app: a profile picked by hand (`override`) applies to
// every app; otherwise each app uses its own mode. The key says which
// settings a pipe has, so it is only updated when they change.
void Engine::settings_for(const std::string &exe, Blob &s, std::string &path, std::string &key, Blob &d, Blob &c) {
    path.clear();
    d = device_;
    c = comm_;
    if (spatial_off_) {
        std::string ignored;
        s = razer_preset0(mode_settings(exe, effective_mode(st, exe), device_, ignored));
        d = spatial_off_device(device_);
        c = spatial_off_comm(comm_);
        key = "off";
    } else if (override_profile_ == kRazerDevice || override_profile_ == kRazerLive) {
        Blob d, c;  // research/RE_SERVICE.md item 14: the pipe keeps openTHX's device/comm
        razer_settings(override_profile_ == kRazerLive ? exe : "", s, d, c);
        key = override_profile_ + ":" + std::string(s.begin(), s.end());
    } else if (!override_profile_.empty()) {
        path = profile_path(override_profile_);
        s = read_file(path);
        key = "profile:" + override_profile_;
    } else {
        std::string m = effective_mode(st, exe);
        s = mode_settings(exe, m, device_, path);
        key = "mode:" + m + ":" + path;
    }
    key += "|" + std::string(d.begin(), d.end()) + "|" + std::string(c.begin(), c.end()) + "|" + std::string(s.begin(), s.end());
}

void Engine::apply_settings(AppPipe &p) {
    Blob s, d, c;
    std::string path, key;
    settings_for(p.exe, s, path, key, d, c);
    if (s.empty() || key == p.settings_key) return;
    if (verbose || getenv("OPENTHX_DUMP")) fprintf(stderr, "openthx: %s: settings re-applied (%s)\n", p.exe.c_str(), key.substr(0, key.find('|')).c_str());
    p.settings_key = key;
    p.stream_path = path;
    p.thx->set_settings(s, d, c);
}

bool Engine::start_pipe(const AppSession &a) {
    // The capture runs from now on, while THX starts (the backend buffers
    // 2 s), so the start of the app's audio is not lost.
    std::unique_ptr<AppPipe> p = audio_.open_capture(a, channels);
    if (!p) return false;
    p->pid = a.pid;
    p->exe = a.exe;
    p->volume = p->gain = a.volume;
    p->capture_gain = a.capture_gain;
    uint64_t t0 = now_ms();
    Blob s, d, c;
    std::string key;
    settings_for(a.exe, s, p->stream_path, key, d, c);
    p->settings_key = key;
    p->thx = audio_.make_thx();
    p->thx->verbose = verbose;
    if (!p->thx->load()) return false;
    p->thx->set_settings(s, d, c);
    p->last_data = now_ms();
    fprintf(stderr, "openthx: %s (pid %lu) playing (THX loaded in %llu ms)\n", a.exe.c_str(), (unsigned long)a.pid,
            (unsigned long long)(now_ms() - t0));
    pipes.push_back(std::move(p));
    return true;
}

bool Engine::start_test_pipe() {
    if (test_pipe_) return true;
    auto p = std::make_unique<AppPipe>();
    p->exe = "openTHX test";
    std::string path;
    Blob s = mode_settings("", "spatial", device_, path);
    p->settings_key = "test";
    p->thx = audio_.make_thx();
    if (!p->thx->load()) return false;
    p->thx->set_settings(s, device_, comm_);
    if (!p->thx->start(channels, kBlock)) return false;
    p->last_data = now_ms();
    test_pipe_ = p.get();
    pipes.push_back(std::move(p));
    return true;
}

void Engine::on_output_mode() {
    std::lock_guard<std::mutex> g(st.lock);
    if (fade_on_switch_ && !prev_mode_.empty() && st.mode != prev_mode_ && st.mode == "openthx") fade_ = 0.0f;  // switched to openTHX
    prev_mode_ = st.mode;
    if ((st.mode == "bypass") != spatial_off_) {
        spatial_off_ = st.mode == "bypass";
        for (auto &p : pipes) apply_settings(*p);
    }
}

// Import from Razer now, even with nothing playing.
void Engine::handle_import() {
    std::lock_guard<std::mutex> g(st.lock);
    if (st.pending_import) {
        st.pending_import = false;
        if (import_razer(st, razer_)) {
            for (auto &[a, m] : st.app_modes) add_known_app(st, a);
            st.auto_dirty = true;
            st.settings_version++;
            fprintf(stderr, "openthx: imported Razer THX settings\n");
        }
        device_ = read_file(profile_path("device"));
        comm_ = read_file(profile_path("comm"));
    }
}

// Follow the apps on openTHX's input: a pipe per app playing, closed when its
// session goes away or it has been silent for 10 s.
void Engine::follow_apps(const std::vector<AppSession> &list) {
    // Process loopback records an app on every device, not only the
    // cable. When the system's output is not the cable (real THX or another
    // device), the app is already heard there: capture nothing, or the
    // headphones get the app twice.
    bool on_cable;
    {
        std::lock_guard<std::mutex> g(st.lock);
        on_cable = st.mode == "openthx" || st.mode == "bypass";
    }
    std::map<uint32_t, uint32_t> parents;
    for (auto &a : list) {
        if (!on_cable) break;
        auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->pid == a.pid; });
        if (it != pipes.end()) {
            (*it)->volume = a.volume;
            (*it)->capture_gain = a.capture_gain;
            continue;
        }
        if (!a.active || a.exe.empty() || a.pid == own_pid || pipes.size() >= max_pipes) continue;
        if (failed_pids_.count(a.pid) && now_ms() - failed_pids_[a.pid] < 10000) continue;
        if (parents.empty()) parents = audio_.parent_pids();
        bool covered = false;  // an ancestor's capture already includes it
        for (uint32_t q = parents[a.pid], hops = 0; q && hops < 16 && !covered; q = parents[q], hops++)
            covered = std::any_of(pipes.begin(), pipes.end(), [&](auto &p) { return p->pid == q; });
        if (covered) continue;
        if (!start_pipe(a)) failed_pids_[a.pid] = now_ms();
        std::lock_guard<std::mutex> g(st.lock);
        add_known_app(st, a.exe);
        if (!a.title.empty()) st.app_titles[a.exe] = a.title;
    }
    pipes.erase(std::remove_if(pipes.begin(), pipes.end(),
                               [&](auto &p) {
                                   if (p.get() == test_pipe_) {
                                       bool done = test_queue_.empty() && p->fifo.empty();
                                       if (done) test_pipe_ = nullptr;
                                       return done;
                                   }
                                   bool listed = std::any_of(list.begin(), list.end(), [&](auto &a) { return a.pid == p->pid; });
                                   bool idle = now_ms() - p->last_data > 10000;
                                   bool stop = !listed || idle || p->failed || !on_cable;
                                   if (stop) fprintf(stderr, "openthx: %s (pid %lu) stopped\n", p->exe.c_str(), (unsigned long)p->pid);
                                   return stop;
                               }),
                pipes.end());
    bool dirty;
    std::vector<std::pair<std::string, std::string>> changes;  // app, old mode
    std::vector<std::string> new_modes;
    {
        std::lock_guard<std::mutex> g(st.lock);
        st.active_apps.clear();
        for (auto &p : pipes)
            if (p.get() != test_pipe_) st.active_apps.push_back(p->exe);
        dirty = st.auto_dirty;
        st.auto_dirty = false;
        changes.swap(st.mode_changes);
        for (auto &[app, old_mode] : changes) new_modes.push_back(effective_mode(st, app));
    }
    for (size_t i = 0; i < changes.size(); i++) mode_changed(changes[i].first, changes[i].second, new_modes[i]);
    if (dirty) {
        override_profile_.clear();  // an app's mode was set: back to per-app modes
        for (auto &p : pipes) apply_settings(*p);
    }
}

bool Engine::test_busy() {
    std::lock_guard<std::mutex> g(st.lock);
    return test_pipe_ || st.pending_test != -2;
}

void Engine::drain() {
    for (auto &p : pipes) p->drain(channels);
}

void Engine::apply_control() {
    std::string change, blob_name, focus;
    bool blobs = false;
    Blob next_stream, next_device, next_comm;
    {
        std::lock_guard<std::mutex> g(st.lock);
        mode = st.mode;
        focus = st.app_name;
        change.swap(st.pending_profile);
        if (st.pending_blobs) {
            blobs = true;
            st.pending_blobs = false;
            next_stream.swap(st.next_stream);
            next_device.swap(st.next_device);
            next_comm.swap(st.next_comm);
            blob_name = st.next_name;
        }
    }
    if (!change.empty()) {  // a profile picked by hand, for every app
        override_profile_ = change.rfind("mode:", 0) == 0 ? "" : change;
        for (auto &p : pipes) apply_settings(*p);
        fprintf(stderr, "openthx: profile %s\n", override_profile_.empty() ? "(per app)" : override_profile_.c_str());
    }
    if (blobs) {
        // Edits from the app: the device settings apply to every app; the
        // stream settings to the app shown and every app sharing its file.
        if (!next_device.empty()) {
            device_ = next_device;
            write_file(profile_path("device"), device_);
        }
        if (!next_comm.empty() && next_comm != comm_) {
            comm_ = next_comm;
            write_file(profile_path("comm"), comm_);
        }
        auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->exe == focus; });
        std::string path = it != pipes.end() ? (*it)->stream_path : "";
        if (!path.empty() && next_stream != device_) write_file(path, next_stream);
        for (auto &p : pipes) {
            if (path.empty() ? p->exe == focus : p->stream_path == path) {
                p->thx->set_settings(next_stream, device_, comm_);
                p->settings_key = "edited";
            } else {
                apply_settings(*p);
            }
        }
        std::lock_guard<std::mutex> g(st.lock);
        st.stream = next_stream;
        st.device = device_;
        st.comm = comm_;
        fprintf(stderr, "openthx: settings updated (%s)\n", blob_name.c_str());
    }
    // Follow Razer THX's own settings when a live Razer profile is picked.
    if ((override_profile_ == kRazerDevice || override_profile_ == kRazerLive) && now_ms() - last_razer_check_ > 500) {
        last_razer_check_ = now_ms();
        Blob s, d, c;
        if (razer_settings("", s, d, c) && (d != device_ || c != comm_)) {
            device_ = d;
            comm_ = c;
        }
        for (auto &p : pipes) apply_settings(*p);
    }
    // What the UI shows: the settings of the app in focus.
    auto it = std::find_if(pipes.begin(), pipes.end(), [&](auto &p) { return p->exe == focus; });
    if (it != pipes.end()) {
        Blob s, d, c;
        std::string path, key;
        settings_for(focus, s, path, key, d, c);
        std::string title = !override_profile_.empty() ? override_profile_ : mode_title(st, focus, effective_mode(st, focus));
        std::lock_guard<std::mutex> g(st.lock);
        if (st.profile != title || ((*it)->settings_key != "edited" && st.stream != s)) {
            st.profile = title;
            st.stream = s;
            st.device = device_;
            st.comm = comm_;
            st.settings_version++;
        }
    }
}

// Speaker test: queue the speakers asked for and feed their sounds in real time.
void Engine::speaker_test() {
    int ask;
    {
        std::lock_guard<std::mutex> g(st.lock);
        ask = st.pending_test;
        st.pending_test = -2;
    }
    if (ask == -3) {
        test_queue_.clear();
        test_signal_.clear();
        if (test_pipe_) test_pipe_->fifo.clear();
    } else if (ask >= -1 && ask < channels && channels >= 2) {
        // Razer's order: centre, front right, front left, rear right,
        // rear left, side right, side left (no subwoofer).
        test_queue_ = ask == -1 ? std::vector<int>{2, 1, 0, 7, 6, 5, 4} : std::vector<int>{ask};
        test_queue_.erase(std::remove_if(test_queue_.begin(), test_queue_.end(), [&](int c) { return c >= channels; }),
                          test_queue_.end());
        test_signal_.clear();
        if (test_pipe_) test_pipe_->fifo.clear();
        if (!start_test_pipe()) test_queue_.clear();
    }
    if (test_pipe_) {
        if (test_pos_ >= test_signal_.size() && !test_queue_.empty()) {
            test_signal_ = test_sound(test_queue_.front(), channels, test_seed_);
            test_pos_ = 0;
            test_start_ = now_ms();
            std::lock_guard<std::mutex> g(st.lock);
            st.test_channel = test_queue_.front();
            test_queue_.erase(test_queue_.begin());
        }
        size_t due = std::min(test_signal_.size(), (size_t)((now_ms() - test_start_ + 30) * 48) * channels);
        if (due > test_pos_) {
            test_pipe_->fifo.insert(test_pipe_->fifo.end(), test_signal_.begin() + test_pos_, test_signal_.begin() + due);
            test_pos_ = due;
            test_pipe_->last_data = now_ms();
        }
        if (test_pos_ >= test_signal_.size() && test_queue_.empty() && test_pipe_->fifo.empty()) {
            std::lock_guard<std::mutex> g(st.lock);
            st.test_channel = -1;
        }
    }
}

// An app that has fallen 30 ms behind the others counts as silent.
void Engine::mix(const std::function<void(const std::vector<float> &)> &out) {
    block_in_.resize((size_t)kBlock * channels);
    block_out_.resize((size_t)kBlock * 2);
    mix_.resize((size_t)kBlock * 2);
    const float fade_step = (float)kBlock / (0.3f * 48000.0f);
    float in_peak = 0, out_peak = 0;
    std::map<std::string, float> peaks;  // each app's input peak over this call, for the app list
    bool produced = false;
    for (;;) {
        size_t need = block_in_.size(), most = 0;
        bool waiting = false;
        for (auto &p : pipes) {
            most = std::max(most, p->fifo.size());
            if (!lockstep && p->fifo.size() < need && now_ms() - p->last_data < 60) waiting = true;
        }
        if (most < need || (waiting && most < need * 3)) break;
        produced = true;
        std::fill(mix_.begin(), mix_.end(), 0.0f);
        float block_peak = 0;
        for (auto &p : pipes) {
            if (p->fifo.size() < need) continue;
            memcpy(block_in_.data(), p->fifo.data(), need * sizeof(float));
            p->fifo.erase(p->fifo.begin(), p->fifo.begin() + need);
            // Windows applies an app's volume after THX: undo it on the
            // capture (which has it), run THX, apply it again.
            float app = p->volume;
            if (p->capture_gain > 1e-6f)
                for (float &v : block_in_) v /= p->capture_gain;
            float pipe_peak = 0, surround_peak = 0;
            for (size_t i = 0; i < block_in_.size(); i++) {
                pipe_peak = std::max(pipe_peak, fabsf(block_in_[i]));
                if ((int)(i % channels) >= 2) surround_peak = std::max(surround_peak, fabsf(block_in_[i]));
            }
            block_peak = std::max(block_peak, pipe_peak);
            if (p.get() != test_pipe_) peaks[p->exe] = std::max(peaks[p->exe], pipe_peak);
            if (p.get() != test_pipe_ && p->thx_channels == 0) {
                if (pipe_peak == 0) continue;  // nothing heard yet: THX starts on the app's first sound
                p->thx_channels = surround_peak > 0 || surround_pids_.count(p->pid) ? channels : 2;
                if (!p->thx->start(p->thx_channels, kBlock)) {
                    fprintf(stderr, "openthx: THX failed to start for %s\n", p->exe.c_str());
                    p->failed = true;
                    continue;
                }
                fprintf(stderr, "openthx: %s: THX started with %d input channels\n", p->exe.c_str(), p->thx_channels);
            }
            if (p->thx_channels == 2 && channels != 2) {
                if (surround_peak > 0) {  // surround after all: restart this app's pipe with every channel
                    surround_pids_.insert(p->pid);
                    p->failed = true;
                    continue;
                }
                for (int f = 0; f < kBlock; f++) {
                    block_in_[f * 2] = block_in_[f * channels];
                    block_in_[f * 2 + 1] = block_in_[f * channels + 1];
                }
            }
            if (spatial_off_ && p.get() != test_pipe_) {
                // Spatial off: nothing between the app and the headphones.
                // Stereo is copied as is; surround gets a plain downmix.
                const int in_ch = p->thx_channels;
                for (int f = 0; f < kBlock; f++) {
                    const float *x = &block_in_[(size_t)f * in_ch];
                    float l = x[0], r = x[1];
                    if (in_ch >= 6) {  // C, LFE, BL, BR (5.1); SL, SR (7.1)
                        l += 0.7071f * (x[2] + x[3]) + 0.5f * x[4];
                        r += 0.7071f * (x[2] + x[3]) + 0.5f * x[5];
                        if (in_ch >= 8) l += 0.5f * x[6], r += 0.5f * x[7];
                    }
                    block_out_[f * 2] = l;
                    block_out_[f * 2 + 1] = r;
                }
            } else {
                p->thx->process(block_in_.data(), block_out_.data());
            }
            if (dump_dir_) {  // debugging: each app's THX input and output, block by block
                if (!p->dump_in) {
                    std::string base = join(dump_dir_, p->exe + "." + std::to_string(p->pid));
                    p->dump_in = fopen((base + ".in.f32").c_str(), "wb");
                    p->dump_out = fopen((base + ".out.f32").c_str(), "wb");
                }
                fwrite(block_in_.data(), sizeof(float), (size_t)kBlock * (p->thx_channels ? p->thx_channels : channels), p->dump_in);
                fwrite(block_out_.data(), sizeof(float), block_out_.size(), p->dump_out);
                fflush(p->dump_in);
                fflush(p->dump_out);
            }
            for (int f = 0; f < kBlock; f++) {  // ramped across the block to avoid zipper noise
                float g = p->gain + (app - p->gain) * (f + 1) / kBlock;
                mix_[f * 2] += block_out_[f * 2] * g;
                mix_[f * 2 + 1] += block_out_[f * 2 + 1] * g;
            }
            p->gain = app;
        }
        in_peak = std::max(in_peak, block_peak);
        float next_fade = std::min(1.0f, fade_ + fade_step);
        for (int f = 0; f < kBlock; f++) {
            float g = fade_ + (next_fade - fade_) * (f + 1) / kBlock;
            mix_[f * 2] *= g;
            mix_[f * 2 + 1] *= g;
        }
        if (block_peak >= 1e-5f) fade_ = next_fade;  // hold at the start until audio arrives
        out(mix_);
        for (float v : mix_) out_peak = std::max(out_peak, fabsf(v));
    }
    if (produced) {
        std::lock_guard<std::mutex> g(st.lock);
        st.in_peak = in_peak;
        st.out_peak = out_peak;
        // Per-app peaks decay over about 0.3 s; apps that stopped drop out.
        std::map<std::string, float> next;
        for (auto &p : pipes) {
            if (p.get() == test_pipe_) continue;
            auto old = st.app_peaks.find(p->exe);
            next[p->exe] = std::max(peaks[p->exe], old == st.app_peaks.end() ? 0.0f : old->second * 0.9f);
        }
        st.app_peaks.swap(next);
    }
}

}  // namespace openthx
