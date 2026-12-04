// The platform-neutral engine: which settings each app's THX instance gets,
// following the apps that play, the speaker test, and mixing every app's THX
// output into one stereo stream. A platform main (windows/main.cpp) owns the
// devices and the loop, and calls these steps in order.
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "razer.h"
#include "settings.h"
#include "thx_backend.h"

namespace openthx {

// An app with audio sessions on openTHX's input.
struct AppSession {
    uint32_t pid = 0;
    std::string exe, title;  // title: the program's own description, as Razer's list shows
    float volume = 1;        // the app's own volume (0 when muted)
    float capture_gain = 1;  // what the system applies before capture, undone before THX
    bool active = false;
    std::string icon, binary, process;  // Linux: the stream's icon name, binary and process id, for its logo
};

// One app's capture and THX instance. The backend's subclass adds the capture.
struct AppPipe {
    uint32_t pid = 0;
    std::string exe, settings_key;  // settings_key: which settings the THX instance has
    std::vector<float> fifo;        // captured frames, interleaved
    std::unique_ptr<ThxBackend> thx;
    // Channels THX was started with, 0 until the first audible block. Windows
    // gives THX the app's own format (2 channels for a stereo app), and THX
    // builds one virtual source, with its own reverb, per input channel.
    int thx_channels = 0;
    std::string stream_path;     // file holding this app's stream settings ("" for stereo)
    float volume = 1, gain = 1;  // app volume now, and as applied to the previous block
    float capture_gain = 1;      // gain applied before capture, undone before THX
    uint64_t last_data = 0;
    bool failed = false;
    FILE *dump_in = nullptr, *dump_out = nullptr;  // OPENTHX_DUMP debugging

    // Switch smoothing (Engine::mix). New settings are not swapped into a
    // playing THX instance at once (THX jumps, a "chirp"): the app fades
    // out, the settings apply, a short hold lets THX's worker take them, and
    // it fades back in. Spatial off crossfades between THX and the dry sound.
    float level = 1;           // this app's switch gain now (0..1)
    float wet = 1;             // 1: THX's output, 0: the dry sound (spatial off)
    bool has_next = false;     // settings waiting to be applied
    Blob next_s, next_d, next_c;
    uint64_t next_at = 0;      // not before (edits wait until the slider rests)
    int hold = 0;              // blocks to stay silent after applying
    bool closing = false;      // fading out before the pipe is closed
    uint64_t closing_since = 0;

    // Capture watchdog: when this capture last brought a non-zero sample, and
    // when it was opened.
    uint64_t last_sound = 0, opened_at = 0;
    // The THX instance came from Engine::parked_, already started with this
    // many channels (0: a new instance, started at the first sound).
    int parked_channels = 0;
    // Speed check (Engine::check_speed): frames that arrived since
    // speed_since, while audio kept coming.
    uint64_t speed_since = 0, speed_last = 0;
    size_t speed_frames = 0;
    int speed_windows = 0;
    bool speed_wrong = false;

    AppPipe() = default;
    AppPipe(const AppPipe &) = delete;
    virtual ~AppPipe() {
        if (dump_in) fclose(dump_in);
        if (dump_out) fclose(dump_out);
    }
    // Move captured frames into fifo (the test sound pipe is fed by the engine).
    virtual void drain(int channels) { (void)channels; }
};

// What the engine needs from the platform.
class AudioBackend {
public:
    virtual ~AudioBackend() = default;
    // A THX instance, not loaded yet.
    virtual std::unique_ptr<ThxBackend> make_thx() = 0;
    // Start capturing `app` with `channels` channels; nullptr when it cannot be.
    virtual std::unique_ptr<AppPipe> open_capture(const AppSession &app, int channels) = 0;
    // Parent of each running process (a capture includes the child processes).
    virtual std::map<uint32_t, uint32_t> parent_pids() = 0;
    // Route the system's audio to openTHX's input, or to real THX.
    virtual void set_output(bool thx) = 0;
    // A capture can break by handing out only zeros (macOS taps, until its
    // audio service restarts): the engine then replaces a capture that went
    // silent while its app plays. Elsewhere a broken capture stops sending,
    // and the 10 s idle rule reopens it; true silence leaves it alone.
    virtual bool captures_can_go_silent() const { return false; }
    // Blocks of silence to run through a parked THX instance before the
    // app's next stream may take it (Engine::flush_parked); 0: none. Linux:
    // a pipe that closes leaves the end of its audio inside the instance
    // (the blocks that waited for its start, ThxRemote::waiting_, and THX's
    // tail), and the next stream played it with its first sound.
    virtual int parked_flush_blocks() const { return 0; }
};

class Engine {
public:
    Engine(AudioBackend &audio, RazerSource &razer, const std::string &profiles_dir);

    // Profiles, app modes and the starting settings. False when the profile
    // asked for is missing.
    bool init(std::string profile, bool profile_given);

    // The loop's steps, in this order. Every 50 ms, after State::mode was
    // updated: on_output_mode, handle_import, follow_apps. Then on every
    // wake-up: drain, apply_control, speaker_test, mix.
    void on_output_mode();
    void handle_import();
    void follow_apps(const std::vector<AppSession> &list);
    bool test_busy();  // the speaker test runs on the output's clock
    void drain();
    void apply_control();
    void speaker_test();
    // Mix 10 ms blocks while every app delivering audio has one; `out` gets
    // each stereo block.
    void mix(const std::function<void(const std::vector<float> &)> &out);

    State st;
    int channels = 2;               // input channels per app (the cable's count)
    bool verbose = false;           // THX's trace for app pipes
    uint32_t own_pid = 0;           // never captured: that is openTHX's own output
    size_t max_pipes = SIZE_MAX;    // no new app while this many pipes run
    // The captures get their audio in the same cycles and on one grid of
    // blocks (Linux): mix never waits for an app that is short, which can
    // only be one that stopped.
    bool lockstep = false;
    // Without lockstep, how far (in blocks) the fullest app may get ahead
    // while mix waits for an app whose block is still on its way. Captures
    // that arrive in bursts of several blocks (macOS at 16 or 24 kHz) need
    // more than the 3 that Windows needs.
    size_t wait_blocks = 3;
    std::string mode;               // State::mode as of the last apply_control
    std::vector<std::unique_ptr<AppPipe>> pipes;

private:
    std::string profile_path(const std::string &name) const;
    std::string app_path(const std::string &app, const std::string &mode) const;
    Blob mode_settings(const std::string &app, const std::string &mode, const Blob &device, std::string &path);
    void mode_changed(const std::string &app, const std::string &old_mode, const std::string &new_mode);
    bool razer_settings(const std::string &app, Blob &s, Blob &d, Blob &c);
    void settings_for(const std::string &exe, Blob &s, std::string &path, std::string &key, Blob &d, Blob &c);
    void apply_settings(AppPipe &p);
    // New settings for a pipe: at once while it is silent (or in tests),
    // otherwise faded (see AppPipe::level); not before `delay_ms` from now.
    void queue_settings(AppPipe &p, const Blob &s, const Blob &d, const Blob &c, uint64_t delay_ms = 0);
    // Gain of `p` for this block (fade out / apply / hold / fade in), ramped
    // into `out` (stereo, kBlock frames).
    void switch_envelope(AppPipe &p, std::vector<float> &out);
    bool start_pipe(const AppSession &a);
    bool start_test_pipe();
    void check_speed(AppPipe &p, size_t frames);
    void flush_parked();

    AudioBackend &audio_;
    RazerSource &razer_;
    std::string profiles_dir_;
    Blob device_, comm_;
    // A profile picked by hand applies to every app; empty: each app's mode.
    std::string override_profile_;
    bool spatial_off_ = false;  // Stereo mode: Razer's SPATIAL OFF for every app
    std::map<uint32_t, uint64_t> failed_pids_;  // do not retry a failing app every 50 ms
    std::set<uint32_t> surround_pids_;          // apps that sent surround: THX gets every channel
    // Capture watchdog: apps whose silent capture was replaced in this silence
    // (one try per silence; cleared once sound comes back).
    std::map<uint32_t, uint64_t> rebuilt_at_;
    // Started THX instances of apps whose pipe closed in the last 30 s (the
    // output went to real THX, the app paused), by exe: taken back when the
    // app plays again, so no new start holds up the audio.
    struct Parked {
        std::unique_ptr<ThxBackend> thx;
        int channels = 0;
        uint64_t at = 0;
        int flush = 0;  // blocks of silence it still gets before it is taken back (flush_parked)
    };
    std::map<std::string, Parked> parked_;
    uint64_t last_razer_check_ = 0;
    // Speaker test: a pipe without capture, fed in real time with test sounds
    // and processed like an app in THX Spatial Audio mode (Razer plays its
    // test clips through a spatial stream too).
    AppPipe *test_pipe_ = nullptr;
    std::vector<int> test_queue_;  // channels still to play
    std::vector<float> test_signal_;
    size_t test_pos_ = 0;
    uint64_t test_start_ = 0;
    uint32_t test_seed_ = 12345;
    const char *dump_dir_;
    std::vector<float> block_in_, block_out_, mix_;
    std::vector<float> flush_in_, flush_out_;
    // Fade in after a switch to openTHX, so audio arriving before the app's
    // volume is known is not heard. Real THX has no fade; within a mode the
    // output is left untouched.
    float fade_ = 1.0f;
    bool fade_on_switch_;     // A/B tests compare the audio without it
    std::string prev_mode_;   // the output at the last check; a switch to openTHX fades in
};

}  // namespace openthx
