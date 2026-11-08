// The CoreAudio backend (docs/MACOS_PORT.md section 2). The same shape as
// the PipeWire one: apps play into a virtual output device ("openTHX": a
// BlackHole 16ch device until openTHX ships its own HAL plug-in), the engine
// gets each app's audio, runs THX per app in the Wine host, and plays the
// mix to the headphones through a HAL output unit at their own rate (Mode B
// through THX's MFX resampler in main.cpp when that is not 48 kHz).
//
// Two ways to get the apps' audio:
// - tap (macOS 14.2+): one process tap per app, in an aggregate device whose
//   clock is the virtual device. Per-app THX, as on Windows and Linux.
//   Needs the user's one-time "audio capture" consent.
// - mix: the virtual device's own input side (BlackHole loops its output
//   back) read as one stream: everything mixed, one THX instance, no
//   consent needed. The fallback, and what the runners can test.
//
// Threads: CoreAudio's IO threads (one per aggregate / device) only move
// audio into rings and poke the worker through a pipe; the output unit's
// render thread pops the mix. The worker (macos/main.cpp) does the rest.
#pragma once

#include "../core/engine.h"
#include "../linux/tap.h"
#include "../linux/thx_remote.h"
#include "../thx_mfx_resampler.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace openthx {

struct CaDevice {
    AudioDeviceID id = 0;
    std::string uid, name;
    int in_channels = 0, out_channels = 0;
    double rate = 0;
};

class CaAudio : public AudioBackend {
public:
    enum class Capture { tap, mix };

    CaAudio(ThxHost &host, std::string profiles_dir) : host_(host), profiles_dir_(std::move(profiles_dir)) {}
    ~CaAudio() override;

    // Find the virtual device (`sink`: part of its name or UID; default
    // "openTHX", else "BlackHole 16ch"), the headphones (`out`: part of a
    // name; empty: the default output, else the first real one), start the
    // output unit and make the virtual device the default output.
    bool start(const std::string &out, const std::string &sink, Capture capture, int rate = 0);
    void stop();
    bool switch_output(const std::string &name);  // play to another device (name or part of it)
    bool same_device() const { return same_device_; }  // --sink same: the system output is the headphones

    // AudioBackend.
    std::unique_ptr<ThxBackend> make_thx() override;
    std::unique_ptr<AppPipe> open_capture(const AppSession &app, int channels) override;
    std::map<uint32_t, uint32_t> parent_pids() override { return {}; }
    void set_output(bool thx) override;
    bool captures_can_go_silent() const override { return true; }  // a tap can give only zeros until coreaudiod restarts

    // Worker side.
    std::vector<AppSession> apps();
    void close_tap(const std::shared_ptr<Tap> &t);
    void update_state(State &st);
    void set_hp_volume(float v);  // the headphones' own volume (0..1), as the sound menu sets it
    float gain() const { return 1.0f; }  // the virtual device has no volume of its own
    int acquire_rt(int priority);         // time-constraint policy for the calling thread; 0 when done

    Ring out{(size_t)kRate * 2 / 2};
    int out_rate = kRate;
    int out_block = kBlock;
    int wake_fd = -1;  // read end of the wake pipe
    std::atomic<unsigned> underruns{0}, glitches{0};
    // Input cycles the HAL skipped (the sample time jumped): their frames
    // are filled with silence so the timing holds; counted for the stats.
    std::atomic<unsigned> input_gaps{0}, input_gap_frames{0};
    std::atomic<uint32_t> rate{0}, quantum{0};
    std::atomic<int> data_priority{-1};
    std::atomic<size_t> queued_min{SIZE_MAX}, queued_max{0};
    Capture capture = Capture::tap;

    // IO threads call these (public for the C callbacks).
    // One tap's IO-thread state: its own scratch buffers (each aggregate has
    // its own IO thread), and a resampler to 48 kHz for a device at another
    // rate (rate: the aggregate's, kept current by update_state).
    struct TapInput {
        std::vector<float> scratch, chan_in, chan_out, out;
        ThxMfxResampler rs[kChannels];
        std::atomic<int> rate{kRate};
        int applied = kRate;
    };
    void on_input(Tap *t, TapInput *ti, const AudioBufferList *in, const AudioTimeStamp *when, int first_buffer);
    void render(float *interleaved, uint32_t frames);
    void wake();

private:
    struct CaTap {
        std::shared_ptr<Tap> tap;
        AudioObjectID tap_object = 0, aggregate = 0;
        AudioDeviceIOProcID proc = nullptr;
        int first_buffer = 0;  // index of the tap's buffer in the IO proc's input list
        std::shared_ptr<TapInput> input;  // per-app taps only
    };

    std::vector<CaDevice> devices(bool output) const;
    bool device_info(AudioDeviceID id, CaDevice &d) const;
    bool open_output(AudioDeviceID id, int rate);
    void close_output();
    bool make_tap(pid_t pid, AudioObjectID process, CaTap &t);
    void drop_tap(CaTap &t);
    bool open_mix_capture(CaTap &t);
    void move_taps();

    ThxHost &host_;
    std::string profiles_dir_;
    std::mutex lock_;
    CaDevice sink_{}, hp_{};
    bool same_device_ = false;  // --sink same: the headphones are the capture device, taps mute the originals
    AudioUnit unit_ = nullptr;
    int wake_write_ = -1;
    std::map<uint32_t, CaTap> taps_;  // by pid (mix: pid 1)
    std::atomic<bool> playing_{false}, in_play_{false};
    std::atomic<bool> mono_{false};  // the headphones have one output channel (AirPods in their call mode)
    std::vector<float> play_, scratch_;
    bool primed_ = false;
    int prime_blocks_ = 8;  // blocks queued before playing: 80 ms (as on Windows and Linux), doubled after an underrun up to 160 ms
    uint64_t frames_ = 0, short_at_ = 0, calm_since_ = 0;
    std::atomic<float> hp_peak_{0}, hp_mean_sq_{0};
};

}  // namespace openthx
