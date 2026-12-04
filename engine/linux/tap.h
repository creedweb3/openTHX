// An app's audio on its way from PipeWire's data thread to the engine's
// worker, and the app pipe it feeds. No PipeWire here, so the L2 test
// (test_l2.cpp) runs the same path offline.
#pragma once

#include "../core/engine.h"
#include "../core/util.h"
#include "../thx_mfx_resampler.h"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace openthx {

constexpr int kChannels = 8;  // openTHX's input, as the 7.1 cable on Windows (mask 0x63F)

// One producer, one consumer: the data thread on one side, the worker on the other.
class Ring {
public:
    explicit Ring(size_t capacity) : buf_(capacity) {}
    size_t size() const { return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire); }
    bool push(const float *p, size_t n);  // all or nothing
    size_t pop(float *p, size_t n);       // p may be null: discard

private:
    std::vector<float> buf_;
    std::atomic<size_t> r_{0}, w_{0};
};

struct Tap {
    uint32_t node = 0;                         // the app stream's node id
    void *port[kChannels] = {};                // the filter's input ports
    std::string port_name[kChannels];
    Ring ring{(size_t)kRate * 2 * kChannels};  // 2 s: holds the audio while THX starts
    // Taken only while the app's node runs: a paused app sends nothing, as
    // with process loopback on Windows, so its pipe closes after 10 s.
    std::atomic<bool> running{false};
    // Once the node stops (the gap between two songs, a pause, the stream
    // closed) the data thread queues this much silence behind its audio, so
    // what the pipeline still holds (the last partial block, the blocks
    // that waited for THX's start, ThxRemote::waiting_, and THX's tail)
    // plays out where it belongs. Left inside, it came out when the node
    // ran again: a burst of the old song in the silence before the next.
    // 1 s: longer than what is left inside (0.3 s at most) and than the
    // time a player's node stays idle between two songs (TIDAL: 0.5 s), so
    // the output queue is fed through the whole gap. With 0.5 s it was
    // sometimes part drained, sometimes run dry, just before the next song.
    static constexpr uint32_t kTail = kRate;  // frames
    uint32_t tail = 0;                        // data thread: of them, still to queue
    // Data thread: the graph position (clock.position) its next quantum
    // follows on. Audio that starts anywhere else (the app's first, or after
    // a pause) is put on the grid of 480-frame blocks of the graph's clock
    // with up to 479 frames of silence first, so every app's blocks fill in
    // the same cycle (Engine::lockstep), and an app that starts its sound on
    // the grid gives THX the same blocks as an offline run (test L4).
    uint64_t next = UINT64_MAX;
    // Data thread: the graph's rate for the audio it last queued. Other
    // than 48 kHz (clock.force-rate, or default.clock.rate set to 44.1 kHz)
    // the worker resamples it to 48 kHz, or it plays at the wrong speed.
    std::atomic<uint32_t> rate{kRate};
};

// An app pipe fed by a Tap.
struct TapPipe : AppPipe {
    std::shared_ptr<Tap> tap;
    std::function<void()> on_close;  // the backend's clean-up
    ~TapPipe() override {
        if (on_close) on_close();
    }
    void drain(int channels) override;

private:
    void resample(size_t frames, int rate);
    int applied_ = kRate;  // the rate the resamplers were set up for
    ThxMfxResampler rs_[kChannels];
    std::vector<float> in_, chan_in_, chan_out_;
};

}  // namespace openthx
