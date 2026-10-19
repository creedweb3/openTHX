// Engine state shared with the control server, and the per-app sound modes
// as in Razer's app list (apps.txt, games.txt, profiles).
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "razer.h"
#include "thx_backend.h"

namespace openthx {

// Shared state between the audio loop and the control server.
struct State {
    std::mutex lock;
    std::string profiles_dir, profile, input_name, output_name, thx_name;
    std::vector<std::string> profiles;
    std::vector<std::string> outputs;  // devices openTHX can play to (not the cable or THX's own)
    int cable_channels = 0;            // the cable's channel count (8 = 7.1, so games send surround)
    // Derived from the system's default output: "openthx" or "bypass" when it
    // is openTHX's input, "thx" when it is THX Spatial, "other" for anything else.
    std::string mode = "openthx";
    bool bypass = false;  // cable output without THX processing
    bool thx_available = false;
    std::string default_output;
    std::string pending_output;  // set_output from the app; the platform main switches to it
    float in_peak = 0, out_peak = 0, gain = 1;
    // What actually reaches the headphones in any mode (loopback), and the
    // headphones' own volume, so openTHX and real THX can be compared.
    float hp_peak = 0, hp_rms_db = -120, hp_volume = 0, hp_volume_db = 0;
    // Per-app volume of the app playing into the cable.
    float app_volume = 1;
    // The volume bars, as the system's sliders show them (0..1): the
    // headphones' is hp_volume; openTHX's own (Windows: the cable's slider,
    // Linux: the openTHX sink's, macOS: the bar's own value, the system has
    // none) and each playing app's. The mix stays at full level: the
    // headphones' real volume is their bar x openTHX's (core/volume_link.h),
    // and hp_volume shows the bar.
    float out_volume = 1;
    std::map<std::string, float> app_volumes;
    bool cubic_volumes = false;  // Linux: a slider shows the cube root of its gain
    // set_volume from the app, as gains: "device", "openthx" or "app:<exe>".
    std::vector<std::pair<std::string, float>> volume_requests;
    std::string app_name;
    unsigned underruns = 0, glitches = 0;
    std::map<std::string, float> app_peaks;  // each playing app's input peak, for the app list
    // Settings in use, mirrored for get_settings.
    Blob stream, device, comm;
    // Set by the control server, applied by the audio loop.
    std::string pending_profile;
    bool pending_blobs = false, pending_import = false;
    std::vector<std::pair<std::string, std::string>> mode_changes;  // app, its mode before set_app_mode
    int pending_test = -2;   // speaker test asked for: channel, -1 all speakers, -3 stop
    int test_channel = -1;   // speaker playing a test sound now, -1 none
    Blob next_stream, next_device, next_comm;
    std::string next_name;
    // Per-app sound modes, as in Razer's app list: "stereo", "spatial", or a
    // game's "IMM" (Environmental) / "COM" (Competitive). Apps without one use
    // "spatial", Razer's default. Saved in <profiles>/apps.txt.
    std::map<std::string, std::string> app_modes;
    struct Game {
        std::string name, imm, com;  // preset names; empty when the game lacks that mode
    };
    std::map<std::string, Game> games;    // Razer's table, by exact executable name
    std::vector<std::string> known_apps;  // Razer's app list plus apps seen on the cable
    std::map<std::string, std::string> app_titles;  // program descriptions of apps seen
    std::vector<std::string> active_apps;           // apps with a capture now
    // The capture watchdog (Engine::follow_apps), per app: "reconnecting" while
    // a silent capture is being replaced, "silent" when the system says the
    // app plays but the new capture brings no sound either. Absent: fine.
    std::map<std::string, std::string> capture_state;
    std::string auto_app;                 // app whose mode was last applied
    bool auto_dirty = true;               // re-apply after a mode changes
    unsigned settings_version = 0;        // bumped when the settings in use are replaced
};

// apps.txt: one "app.exe=mode" per line.
void load_app_modes(State &st);
void save_app_modes(const State &st);
// games.txt (from tools/extract_thx_presets.py): "exe|game|IMM preset|COM preset".
void load_games(State &st);
// The mode an app plays in (Razer offers a game's modes only for its exact
// executable name).
std::string effective_mode(const State &st, const std::string &app);
std::string mode_title(const State &st, const std::string &app, const std::string &mode);
void add_known_app(State &st, const std::string &app);
// App profiles in the profiles folder (*.pb except device, comm and spatial).
std::vector<std::string> list_profiles(const std::string &dir);

// Copy Razer THX's settings into openTHX's own files (see settings.cpp).
bool import_razer(State &st, RazerSource &razer);

// Test sound for one speaker: `channels` interleaved, sound in `channel` only.
std::vector<float> test_sound(int channel, int channels, uint32_t &seed);

}  // namespace openthx
