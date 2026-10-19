#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "util.h"

namespace openthx {

void load_app_modes(State &st) {
    for (auto &l : read_lines(join(st.profiles_dir, "apps.txt"))) {
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string mode = l.substr(eq + 1), app = safe_name(l.substr(0, eq));
        if (mode == "crisp") mode = "stereo";  // an old mode: with the virtualizer off THX renders both the same
        if (!app.empty() && !safe_name(mode).empty()) st.app_modes[app] = mode;
    }
}

void save_app_modes(const State &st) {
    FILE *f = fopen(join(st.profiles_dir, "apps.txt").c_str(), "w");
    if (!f) return;
    for (auto &[app, mode] : st.app_modes) fprintf(f, "%s=%s\n", app.c_str(), mode.c_str());
    fclose(f);
}

void load_games(State &st) {
    for (auto &l : read_lines(join(st.profiles_dir, "games.txt"))) {
        size_t a = l.find('|'), b = l.find('|', a + 1), c = l.find('|', b + 1);
        if (c == std::string::npos) continue;
        st.games[l.substr(0, a)] = {l.substr(a + 1, b - a - 1), l.substr(b + 1, c - b - 1), l.substr(c + 1)};
    }
}

std::string effective_mode(const State &st, const std::string &app) {
    // Razer applies VALORANT's choice to its Riot client stream as well.
    if (app == "RiotClientServices.exe" && st.app_modes.count("VALORANT-Win64-Shipping.exe"))
        return effective_mode(st, "VALORANT-Win64-Shipping.exe");
    // An app Razer has never seen is in Stereo (its settings are a copy of
    // the device settings), in Razer's app as in its service.
    auto it = st.app_modes.find(app);
    std::string mode = it == st.app_modes.end() ? "stereo" : it->second;
    auto g = st.games.find(app);
    if ((mode == "IMM" || mode == "COM") &&
        (g == st.games.end() || (mode == "IMM" ? g->second.imm : g->second.com).empty()))
        mode = "spatial";
    return mode;
}

std::string mode_title(const State &st, const std::string &app, const std::string &mode) {
    if (mode == "stereo") return "Stereo";
    if (mode == "spatial") return "THX Spatial Audio";
    auto g = st.games.find(app);
    std::string game = g == st.games.end() ? app : g->second.name;
    return game + (mode == "IMM" ? " - THX Environmental Mode" : " - THX Competitive Mode");
}

void add_known_app(State &st, const std::string &app) {
    if (!safe_name(app).empty() && std::find(st.known_apps.begin(), st.known_apps.end(), app) == st.known_apps.end()) {
        st.known_apps.push_back(app);
        std::sort(st.known_apps.begin(), st.known_apps.end(), less_nocase);
    }
}

std::vector<std::string> list_profiles(const std::string &dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (auto &e : std::filesystem::directory_iterator(dir, ec)) {
        if (!e.is_regular_file() || e.path().extension() != ".pb") continue;
        std::string n = e.path().stem().string();
        if (n != "device" && n != "comm" && n != "spatial") names.push_back(n);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// Copy Razer THX's settings into openTHX's own files, so openTHX no longer
// reads them from Razer: device and comm settings, the "THX Spatial Audio"
// settings (the blob most apps in that mode share), each game's stored
// settings for the mode Razer has it in (apps/<exe>.<IMM|COM>.pb), and the
// per-app modes of every app Razer lists (apps only openTHX knows keep theirs).
bool import_razer(State &st, RazerSource &razer) {
    Blob device = razer.blob("Devices", "HP_22AD");
    if (device.empty()) return false;
    const std::string dir = st.profiles_dir;
    write_file(join(dir, "device.pb"), device);
    Blob comm = razer.blob("Devices", "COM_22AD");
    if (!comm.empty()) write_file(join(dir, "comm.pb"), comm);

    std::map<std::string, Blob> blobs;
    std::map<std::string, int> votes;
    for (auto &app : razer.apps()) {
        if (safe_name(app).empty()) continue;  // used in file names below: never a path
        Blob b = razer.blob("Apps", app);
        if (b.empty()) continue;
        blobs[app] = b;
        if (top_fields(b)[1] == std::string("\x08\x01", 2)) votes[sound_key(b)]++;
    }
    std::string spatial_key;
    int best = 0;
    for (auto &[k, n] : votes)
        if (n > best) best = n, spatial_key = k;
    // Of the blobs with that sound, the one most apps hold byte for byte:
    // Razer keeps older calibration snapshots in some apps' blobs (the first
    // by name was ArmouryCrate's, with the rear speakers at +-150 instead of
    // the +-120 real THX plays now).
    std::map<Blob, int> exact;
    for (auto &[app, b] : blobs)
        if (!spatial_key.empty() && sound_key(b) == spatial_key) exact[b]++;
    const Blob *spatial = nullptr;
    for (auto &[b, n] : exact)
        if (!spatial || n > exact[*spatial]) spatial = &b;
    if (spatial) write_file(join(dir, "spatial.pb"), *spatial);

    const std::string apps_dir = join(dir, "apps");
    make_dir(apps_dir);
    for (auto &[app, b] : blobs) {
        std::string mode;
        auto g = st.games.find(app);
        if (top_fields(b)[1] != std::string("\x08\x01", 2)) {
            mode = "stereo";
            write_file(join(apps_dir, app + ".stereo.pb"), b);
        } else if (sound_key(b) == spatial_key || g == st.games.end()) {
            mode = "spatial";
        } else {
            // A game in one of its modes; with both available, the one whose
            // room (environment, field 3) matches the preset.
            const auto &game = g->second;
            mode = game.com.empty() ? "IMM" : game.imm.empty() ? "COM" : "";
            if (mode.empty()) {
                std::string env = top_fields(b)[3];
                mode = top_fields(read_file(join(dir, game.com + ".pb")))[3] == env ? "COM" : "IMM";
            }
            write_file(join(apps_dir, app + "." + mode + ".pb"), b);
        }
        // Razer's mode wins: the import makes openTHX sound as real THX does
        // now (an app left in stereo here while Razer plays it in THX Spatial
        // was the audible difference).
        if (!mode.empty()) st.app_modes[app] = mode;
    }
    save_app_modes(st);
    return true;
}

// 1.5 s of rotor-like pulsed pink noise (our own signal, in place of Razer's
// helicopter clips).
std::vector<float> test_sound(int channel, int channels, uint32_t &seed) {
    const int n = 72000;  // 1.5 s at 48 kHz
    std::vector<float> out((size_t)n * channels, 0.0f);
    float b0 = 0, b1 = 0, b2 = 0;
    for (int i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        float white = (float)((seed >> 8) & 0xFFFF) / 32768.0f - 1.0f;
        b0 = 0.99765f * b0 + white * 0.0990460f;  // Paul Kellet's economy pink filter
        b1 = 0.96300f * b1 + white * 0.2965164f;
        b2 = 0.57000f * b2 + white * 1.0526913f;
        float pink = (b0 + b1 + b2 + white * 0.1848f) * 0.11f;
        float t = (float)i / 48000.0f;
        float chop = 0.5f + 0.5f * sinf(2.0f * 3.14159265f * 11.0f * t);
        float env = std::min(1.0f, std::min(t, 1.5f - t) / 0.05f);  // 50 ms fades
        out[(size_t)i * channels + channel] = pink * chop * chop * env * 0.5f;
    }
    return out;
}

}  // namespace openthx
