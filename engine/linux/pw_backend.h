// The PipeWire backend (docs/LINUX_PORT.md sections 1.3-1.6). Mode A: one
// graph at 48 kHz driven by the headphones. Mode B (headphones at another
// rate, 44.1 kHz Bluetooth): openTHX's sink drives a 48 kHz graph with the
// apps and the engine's filter; a second filter, "openthx-output", plays
// the mix to the headphones in their own graph at their rate. The worker
// resamples with THX's MFX resampler; the clocks are not matched (whole
// quanta short or trimmed when they part, as with THX's MFX).
//
// - A null sink "openTHX" (8 ch, 7.1) is the default output. It discards
//   what it gets; apps linked to it are what openTHX processes.
// - The engine's pw_filter gets 8 input ports per app stream linked to the
//   null sink and links them from the app's output ports, so each app
//   arrives unmixed. The app's own volume is held at 1.0 inside its stream
//   (softVolumes) and applied by the engine after THX, as on Windows.
// - The filter's two output ports are linked to the headphone sink.
//
// Threads: PipeWire's main loop (registry, links, volumes) runs on a
// pw_thread_loop; the filter's process callback runs on PipeWire's
// real-time data thread and only moves audio between rings; the engine's
// worker (linux/main.cpp) drains the rings, runs THX and the mixer, and
// fills the output ring.
#pragma once

#include "../core/engine.h"
#include "stuck.h"
#include "tap.h"
#include "thx_remote.h"

#include <spa/utils/hook.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_registry;
struct pw_filter;
struct pw_proxy;
struct pw_metadata;
struct pw_node_info;
struct spa_io_position;
struct spa_pod;
struct spa_dict;

namespace openthx {

class PwAudio : public AudioBackend {
public:
    PwAudio(ThxHost &host, std::string profiles_dir) : host_(host), profiles_dir_(std::move(profiles_dir)) {}
    ~PwAudio() override;

    // Connect, pick the headphones (`out`: node.name or part of its
    // description; empty: the default output, else the first real one),
    // create openTHX's sink and filter and make the sink the default.
    // `rate`: the headphones' rate (0: from their format); other than
    // 48000 is Mode B.
    bool start(const std::string &out, int rate = 0);
    // Give the default back to the headphones and disconnect.
    void stop();
    // Play to another sink (node.name, description or part of it), called
    // by the worker. Same rate: only the links move. Another rate rebuilds
    // the output side (Mode A <-> B) and changes out_rate; the worker
    // follows. False when there is no such sink.
    bool switch_output(const std::string &name);
    // The headphones' own rate changed while they play (a Bluetooth mode
    // switch): rebuild the output side at the new rate, as switch_output
    // does for other headphones. Called by the worker; true when it did.
    bool follow_output_rate();
    // One of openTHX's own nodes (the engine's filter, Mode B's output
    // filter) has been in the server's error state for StuckWatch::kStuckMs:
    // its id, and the server's message in `why`; 0 when none is. Nothing
    // brings such a node back but a restart. Called by the worker.
    // OPENTHX_TEST_STUCK=<ms> (testing the restart): the engine's filter
    // counts as in error from <ms> after start.
    uint32_t stuck_node(std::string &why);

    // AudioBackend. On Linux an AppSession's pid is the stream's node id:
    // every app stream gets its own THX instance.
    std::unique_ptr<ThxBackend> make_thx() override;
    std::unique_ptr<AppPipe> open_capture(const AppSession &app, int channels) override;
    std::map<uint32_t, uint32_t> parent_pids() override { return {}; }
    void set_output(bool thx) override;
    int parked_flush_blocks() const override { return 50; }  // 0.5 s: the blocks that waited, and THX's tail

    // Worker side.
    std::vector<AppSession> apps();  // app streams linked to openTHX's sink
    void close_tap(const std::shared_ptr<Tap> &t);
    void update_state(State &st);  // mode, devices, volume, counters
    // Nodes behind a volume bar: "device" (the headphones), "openthx" (its
    // sink) or "app:<exe>" (that app's streams).
    std::vector<uint32_t> volume_nodes(const std::string &target);
    float gain() const { return gain_.load(); }  // openTHX's sink volume (0 when muted)
    // Its slider and mute apart, to pass a change on to the headphones;
    // level -1 until the sink's volume is known.
    float sink_level() const { return sink_level_.load(); }
    bool sink_mute() const { return sink_mute_.load(); }

    Ring out{(size_t)kRate * 2 / 2};  // mixed stereo for the data thread, 0.5 s, at out_rate
    // The cushion play() builds before it (re)starts: 80 ms.
    static constexpr size_t kPrimeBlocks = 8;
    // More is queued than that cushion needs: a block above what play()
    // primes with (its quantum and the cushion), so leaving a block out
    // never takes the queue below the cushion.
    bool over_cushion() const {
        return out.size() > ((size_t)out_block * (kPrimeBlocks + 1) + play_quantum_.load(std::memory_order_relaxed)) * 2;
    }
    // Worker: leave this mixed block (interleaved stereo) out of the queue?
    // Only one below -80 dB throughout, and only while over_cushion(): the
    // queue then comes back to the cushion in every silence instead of
    // keeping what it once gained, and nothing that can be heard is cut.
    bool spare(const float *block, size_t samples) const {
        if (!over_cushion()) return false;
        for (size_t k = 0; k < samples; k++)
            if (!(fabsf(block[k]) < 1e-4f)) return false;
        return true;
    }
    void set_play_quantum_for_test(uint32_t n) { play_quantum_.store(n, std::memory_order_relaxed); }  // test_queue: no play() runs there
    int out_rate = kRate;             // the headphones' rate: kRate in Mode A
    int out_block = kBlock;           // frames per 10 ms block at out_rate, as THX's MFX computes it
    std::atomic<uint32_t> out_graph_rate{0};  // Mode B: the headphones' graph rate as seen
    int wake_fd = -1;                 // written by the data thread every cycle
    std::atomic<unsigned> underruns{0}, glitches{0};
    std::atomic<uint32_t> rate{0}, quantum{0};  // the graph's rate and quantum
    // The data thread's real-time priority (0: not real time); -1 until it ran.
    std::atomic<int> data_priority{-1};
    // The mix queued for the data thread before each quantum, in samples
    // (stereo): lowest and highest since the worker last took them.
    std::atomic<size_t> queued_min{SIZE_MAX}, queued_max{0};
    // Real-time scheduling for the calling thread, through PipeWire's RT
    // module (RTKit or sched_setscheduler). 0 when done.
    int acquire_rt(int priority);

    // A sink or app stream node, bound for its properties, state and volume.
    struct Node {
        PwAudio *self = nullptr;
        uint32_t id = 0;
        std::string media_class, name, desc;
        std::map<std::string, std::string> props;  // from the node's info: application.* and the rest
        pw_proxy *proxy = nullptr;
        spa_hook listener{};
        bool running = false;
        bool has_props = false, mute = false;
        uint32_t rate = 0;           // from its Format (0: none yet)
        std::vector<float> volumes;  // channelVolumes: what the user set
        bool held = false;           // softVolumes held at 1 for openTHX
        uint64_t off_sink = 0;       // when it stopped playing into openTHX (0: it plays there)
        // What softVolumes were last set for (held, channelVolumes, mute).
        // A stream's reported softVolumes say 1.0 while it applies
        // channelVolumes, so they cannot tell whether the hold is in place.
        std::string sent;
    };

    // PipeWire callbacks (glue in pw_backend.cpp).
    void on_global(uint32_t id, const char *type, const spa_dict *props);
    void on_global_remove(uint32_t id);
    void on_node_info(Node &n, const spa_dict *props, int state);
    void on_node_props(Node &n, const spa_pod *param);
    void on_default(const char *key, const char *value);
    void on_process(spa_io_position *pos);
    void on_output_process(spa_io_position *pos);  // Mode B
    void on_core_done(uint32_t id, int seq);

    // One of openTHX's own nodes, bound for its state (stuck_node).
    struct OwnNode {
        PwAudio *self = nullptr;
        uint32_t id = 0;
        pw_proxy *proxy = nullptr;
        spa_hook listener{};
        bool error = false;  // in the server's error state, as last reported
    };
    void on_own_node_info(OwnNode &n, const pw_node_info *info);

private:
    struct Port {
        uint32_t node = 0;
        std::string name, channel;
        bool output = false, monitor = false;
    };
    struct Link {
        uint32_t out_port = 0, in_port = 0;
    };
    struct MyLink {
        pw_proxy *proxy = nullptr;
        uint64_t made = 0;
    };

    void sync();  // wait for the server to have handled everything sent so far
    void reconcile();
    void make_link(uint32_t out_port, uint32_t in_port);
    void hold_volume(Node &n, bool hold);
    void set_default_sink(const std::string &name);
    std::string app_exe(const Node &n) const;
    uint32_t find_port(uint32_t node, bool output, const std::string &channel) const;
    static std::string label(const Node &n);  // what the app lists: description, else node.name
    uint32_t find_sink(const std::string &out) const;
    int node_rate(uint32_t id);
    bool open_output(uint32_t id, int rate, bool connect);
    int hp_seen_rate_ = 0;  // the headphones' own rate when the output was opened
    void close_output();
    void drop_hp_links();
    void watch_own_nodes();  // bind filter_node_ and out_node_, let go of the rest (loop locked)
    void unwatch_own_node(uint32_t id);
    void play(uint32_t n);  // data thread: a quantum of the mix to the output ports

    ThxHost &host_;
    std::string profiles_dir_;
    std::map<std::string, std::string> aliases_;  // profiles/linux_aliases.txt: binary=Exe.exe
    pw_thread_loop *loop_ = nullptr;
    pw_context *context_ = nullptr;
    pw_core *core_ = nullptr;
    pw_registry *registry_ = nullptr;
    pw_filter *filter_ = nullptr;
    pw_filter *out_filter_ = nullptr;  // Mode B: the output ports, in the headphones' graph
    pw_proxy *sink_proxy_ = nullptr;
    pw_metadata *metadata_ = nullptr;
    pw_proxy *metadata_proxy_ = nullptr;
    spa_hook core_hook_{}, registry_hook_{}, filter_hook_{}, out_filter_hook_{}, metadata_hook_{};
    int sync_seq_ = 0;
    bool synced_ = false;

    std::map<uint32_t, std::unique_ptr<Node>> nodes_;
    std::map<uint32_t, Port> ports_;
    std::map<uint32_t, Link> links_;
    std::map<std::pair<uint32_t, uint32_t>, MyLink> my_links_;
    std::vector<std::shared_ptr<Tap>> taps_;  // the worker's list (loop lock)
    void *out_port_[2] = {};
    uint32_t sink_node_ = 0, filter_node_ = 0, out_node_ = 0, hp_node_ = 0;
    std::string hp_name_, default_sink_;
    std::map<uint32_t, std::unique_ptr<OwnNode>> own_;  // loop lock
    StuckWatch stuck_;                                  // loop lock
    uint64_t started_ms_ = 0, test_stuck_ms_ = 0;       // OPENTHX_TEST_STUCK

    // Data thread side: taps published to the process callback.
    static constexpr int kMaxTaps = 64;
    std::atomic<Tap *> slots_[kMaxTaps] = {};
    std::atomic<bool> in_process_{false};
    // The output side: play() runs only while playing_; close_output waits
    // for in_play_ to clear. mode_b_: the output ports are on out_filter_.
    std::atomic<bool> playing_{false}, in_play_{false}, mode_b_{false};
    std::atomic<uint32_t> play_quantum_{0};  // frames play() was last asked for (the headphones' graph in Mode B)
    std::vector<float> scratch_, zeros_;
    std::vector<float> play_;  // play(): Mode B runs it on the headphones' data thread
    bool primed_ = false;
    uint64_t frames_ = 0, short_at_ = 0;  // frames played; when the ring last ran short
    std::atomic<float> gain_{1.0f}, sink_level_{-1.0f};
    std::atomic<bool> sink_mute_{false};
    // What goes to the headphones: peak decaying over ~0.3 s and a 3 s
    // running mean square, as the Windows loopback meter.
    std::atomic<float> hp_peak_{0}, hp_mean_sq_{0};
};

}  // namespace openthx
