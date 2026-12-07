#include "pw_backend.h"

#include <pipewire/extensions/metadata.h>
#include <pipewire/filter.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/props.h>

#include <cmath>
#include <spa/support/thread.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/utils/defs.h>
#include <spa/utils/result.h>

#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <thread>

#include "../core/util.h"

namespace openthx {

namespace {

// 7.1 in the order of the Windows cable's mask 0x63F (RL/RR are Windows' back pair).
const char *const kPos[kChannels] = {"FL", "FR", "FC", "LFE", "RL", "RR", "SL", "SR"};
constexpr const char *kSinkName = "openthx";
constexpr uint32_t kMaxQuantum = 8192;

std::string prop(const spa_dict *d, const char *key) {
    const char *v = d ? spa_dict_lookup(d, key) : nullptr;
    return v ? v : "";
}

bool ends_with_nocase(const std::string &s, const std::string &end) {
    if (s.size() < end.size()) return false;
    for (size_t i = 0; i < end.size(); i++)
        if (tolower((unsigned char)s[s.size() - end.size() + i]) != tolower((unsigned char)end[i])) return false;
    return true;
}

// The "name" in a metadata value such as { "name": "openthx" }.
std::string json_name(const char *value) {
    std::string v = value ? value : "";
    size_t k = v.find("\"name\"");
    if (k == std::string::npos) return "";
    size_t a = v.find('"', v.find(':', k) + 1);
    size_t b = a == std::string::npos ? a : v.find('"', a + 1);
    return b == std::string::npos ? "" : v.substr(a + 1, b - a - 1);
}

}  // namespace

// ---------------------------------------------------------------- PipeWire glue

namespace {

void node_info(void *data, const pw_node_info *info) {
    auto *n = (PwAudio::Node *)data;
    n->self->on_node_info(*n, (info->change_mask & PW_NODE_CHANGE_MASK_PROPS) ? info->props : nullptr, info->state);
}

void node_param(void *data, int, uint32_t id, uint32_t, uint32_t, const spa_pod *param) {
    auto *n = (PwAudio::Node *)data;
    if (id == SPA_PARAM_Props && param) n->self->on_node_props(*n, param);
    spa_audio_info_raw info{};
    uint32_t type = 0, subtype = 0;
    if (id == SPA_PARAM_Format && param && spa_format_parse(param, &type, &subtype) >= 0 && subtype == SPA_MEDIA_SUBTYPE_raw &&
        spa_format_audio_raw_parse(param, &info) >= 0)
        n->rate = info.rate;
}

const pw_node_events kNodeEvents = [] {
    pw_node_events e{};
    e.version = PW_VERSION_NODE_EVENTS;
    e.info = node_info;
    e.param = node_param;
    return e;
}();

const pw_node_events kOwnNodeEvents = [] {
    pw_node_events e{};
    e.version = PW_VERSION_NODE_EVENTS;
    e.info = [](void *data, const pw_node_info *info) {
        auto *n = (PwAudio::OwnNode *)data;
        n->self->on_own_node_info(*n, info);
    };
    return e;
}();

const pw_registry_events kRegistryEvents = [] {
    pw_registry_events e{};
    e.version = PW_VERSION_REGISTRY_EVENTS;
    e.global = [](void *data, uint32_t id, uint32_t, const char *type, uint32_t, const spa_dict *props) {
        ((PwAudio *)data)->on_global(id, type, props);
    };
    e.global_remove = [](void *data, uint32_t id) { ((PwAudio *)data)->on_global_remove(id); };
    return e;
}();

const pw_core_events kCoreEvents = [] {
    pw_core_events e{};
    e.version = PW_VERSION_CORE_EVENTS;
    e.done = [](void *data, uint32_t id, int seq) { ((PwAudio *)data)->on_core_done(id, seq); };
    e.error = [](void *, uint32_t id, int, int res, const char *message) {
        fprintf(stderr, "openthx: PipeWire error on object %u: %s (%s)\n", id, message, spa_strerror(res));
    };
    return e;
}();

const pw_filter_events kFilterEvents = [] {
    pw_filter_events e{};
    e.version = PW_VERSION_FILTER_EVENTS;
    e.state_changed = [](void *, pw_filter_state, pw_filter_state state, const char *error) {
        if (state == PW_FILTER_STATE_ERROR) fprintf(stderr, "openthx: PipeWire filter error: %s\n", error ? error : "?");
    };
    e.process = [](void *data, spa_io_position *pos) { ((PwAudio *)data)->on_process(pos); };
    return e;
}();

const pw_filter_events kOutputEvents = [] {
    pw_filter_events e = kFilterEvents;
    e.process = [](void *data, spa_io_position *pos) { ((PwAudio *)data)->on_output_process(pos); };
    return e;
}();

const pw_metadata_events kMetadataEvents = [] {
    pw_metadata_events e{};
    e.version = PW_VERSION_METADATA_EVENTS;
    e.property = [](void *data, uint32_t subject, const char *key, const char *, const char *value) {
        if (subject == PW_ID_CORE) ((PwAudio *)data)->on_default(key, value);
        return 0;
    };
    return e;
}();

}  // namespace

// ---------------------------------------------------------------- start / stop

PwAudio::~PwAudio() { stop(); }

bool PwAudio::start(const std::string &out, int rate) {
    for (const std::string &line : read_lines(join(profiles_dir_, "linux_aliases.txt"))) {
        size_t eq = line.find('=');
        if (eq != std::string::npos && line[0] != '#') aliases_[line.substr(0, eq)] = line.substr(eq + 1);
    }
    scratch_.resize((size_t)kMaxQuantum * kChannels);
    play_.resize((size_t)kMaxQuantum * 2);
    zeros_.assign((size_t)kBlock * kChannels, 0.0f);
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    started_ms_ = now_ms();
    if (const char *t = getenv("OPENTHX_TEST_STUCK")) test_stuck_ms_ = (uint64_t)std::max(1, atoi(t));

    pw_init(nullptr, nullptr);
    loop_ = pw_thread_loop_new("openthx-pw", nullptr);
    context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
    if (!loop_ || !context_ || pw_thread_loop_start(loop_) < 0) return false;
    pw_thread_loop_lock(loop_);
    core_ = pw_context_connect(context_, nullptr, 0);
    if (!core_) {
        pw_thread_loop_unlock(loop_);
        fprintf(stderr, "openthx: cannot connect to PipeWire\n");
        return false;
    }
    pw_core_add_listener(core_, &core_hook_, &kCoreEvents, this);
    registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(registry_, &registry_hook_, &kRegistryEvents, this);
    sync();  // every global
    sync();  // the info and volumes of the nodes bound on the way

    // The headphones: as asked, else (fallback_output) another entry of the
    // same headphones, the default output or the first real one.
    uint32_t hp = find_sink(out);
    if (!hp) {
        std::vector<std::string> sinks;
        std::string def;
        for (auto &[id, n] : nodes_) {
            if (n->media_class != "Audio/Sink" || n->name == kSinkName) continue;
            sinks.push_back(label(*n));
            if (n->name == default_sink_) def = sinks.back();
        }
        hp = find_sink(fallback_output(sinks, out, def));
        if (hp && !out.empty()) fprintf(stderr, "openthx: output '%s' not found; playing to %s\n", out.c_str(), label(*nodes_[hp]).c_str());
    }
    if (!hp) {
        pw_thread_loop_unlock(loop_);
        fprintf(stderr, "openthx: output '%s' not found\n", out.c_str());
        return false;
    }

    // openTHX's input: a null sink, gone with the engine (WirePlumber then
    // moves the apps to the headphones). Low driver priority: the
    // headphones drive the graph (Mode A).
    pw_properties *sink = pw_properties_new("factory.name", "support.null-audio-sink", PW_KEY_NODE_NAME, kSinkName,
                                            PW_KEY_NODE_DESCRIPTION, "openTHX", PW_KEY_MEDIA_CLASS, "Audio/Sink",
                                            "audio.channels", "8", "audio.rate", "48000", "audio.position",
                                            "[ FL FR FC LFE RL RR SL SR ]", PW_KEY_OBJECT_LINGER, "false",
                                            PW_KEY_PRIORITY_DRIVER, "1", nullptr);
    sink_proxy_ = (pw_proxy *)pw_core_create_object(core_, "adapter", PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, &sink->dict, 0);
    pw_properties_free(sink);

    // The engine: no media.class, so the session manager leaves its ports alone.
    filter_ = pw_filter_new(core_, "openthx-engine",
                            pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Filter", PW_KEY_MEDIA_ROLE, "DSP",
                                              PW_KEY_NODE_DESCRIPTION, "openTHX engine", PW_KEY_NODE_LATENCY, "480/48000",
                                              PW_KEY_NODE_AUTOCONNECT, "false", nullptr));
    pw_filter_add_listener(filter_, &filter_hook_, &kFilterEvents, this);
    open_output(hp, rate, false);
    if (pw_filter_connect(filter_, PW_FILTER_FLAG_RT_PROCESS, nullptr, 0) < 0 ||
        (out_filter_ && pw_filter_connect(out_filter_, PW_FILTER_FLAG_RT_PROCESS, nullptr, 0) < 0)) {
        pw_thread_loop_unlock(loop_);
        fprintf(stderr, "openthx: cannot start the PipeWire filter\n");
        return false;
    }
    sync();
    sync();
    if (!metadata_) fprintf(stderr, "openthx: no default metadata (is WirePlumber running?); route apps to openTHX by hand\n");
    set_default_sink(kSinkName);
    reconcile();
    pw_thread_loop_unlock(loop_);
    return sink_node_ != 0;
}

std::string PwAudio::label(const Node &n) { return n.desc.empty() ? n.name : n.desc; }

// A sink by node.name, description or part of it (as update_state lists them).
uint32_t PwAudio::find_sink(const std::string &out) const {
    std::vector<std::string> sinks;
    std::vector<uint32_t> ids;
    for (auto &[id, n] : nodes_) {
        if (n->media_class != "Audio/Sink" || n->name == kSinkName) continue;
        if (n->name == out) return id;
        sinks.push_back(label(*n));
        ids.push_back(id);
    }
    std::string pick = find_output(sinks, out);
    for (size_t i = 0; i < sinks.size(); i++)
        if (!pick.empty() && sinks[i] == pick) return ids[i];
    return 0;
}

// The headphones' rate: their Format (none while suspended), else audio.rate.
// Looked up again after the sync, which unlocks the loop: the node may be
// gone by then (a Bluetooth profile switch).
int PwAudio::node_rate(uint32_t id) {
    auto it = nodes_.find(id);
    if (it == nodes_.end()) return kRate;
    uint32_t ids[] = {SPA_PARAM_Props, SPA_PARAM_Format};
    pw_node_subscribe_params((pw_node *)it->second->proxy, ids, 2);
    sync();
    it = nodes_.find(id);
    if (it == nodes_.end()) return kRate;
    Node &n = *it->second;
    int rate = n.rate ? (int)n.rate : atoi(n.props["audio.rate"].c_str());
    return rate > 0 ? rate : kRate;
}

// The output side for headphones `id` (loop locked): out_rate, and the two
// output ports on the engine's filter (Mode A) or, at another rate, on
// their own filter (Mode B, docs/LINUX_PORT.md 1.5), as THX's MFX resamples
// when the device mix format is not 48 kHz. `rate`: 0 for the headphones'
// own. `connect`: connect the Mode B filter now (start connects both).
bool PwAudio::open_output(uint32_t id, int rate, bool connect) {
    hp_node_ = id;
    hp_name_ = nodes_[id]->name;
    hp_seen_rate_ = node_rate(id);
    out_rate = rate > 0 ? rate : hp_seen_rate_;
    out_block = (int)((float)out_rate / 100.0 + 0.5);
    // Mode B: the output ports on their own filter, linked only to the
    // headphones, so it runs in their graph; force-rate makes that graph
    // run at their rate (default.clock.allowed-rates is [ 48000 ]).
    pw_filter *outf = filter_;
    if (out_rate != kRate) {
        std::string r = std::to_string(out_rate), latency = std::to_string(out_block) + "/" + r, one = "1/" + r;
        out_filter_ = pw_filter_new(core_, "openthx-output",
                                    pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Filter", PW_KEY_MEDIA_ROLE,
                                                      "DSP", PW_KEY_NODE_DESCRIPTION, "openTHX output", PW_KEY_NODE_LATENCY,
                                                      latency.c_str(), PW_KEY_NODE_RATE, one.c_str(), PW_KEY_NODE_FORCE_RATE,
                                                      r.c_str(), PW_KEY_NODE_AUTOCONNECT, "false", nullptr));
        pw_filter_add_listener(out_filter_, &out_filter_hook_, &kOutputEvents, this);
        outf = out_filter_;
    }
    for (int c = 0; c < 2; c++)
        out_port_[c] = pw_filter_add_port(outf, PW_DIRECTION_OUTPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS, sizeof(int),
                                          pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio", PW_KEY_PORT_NAME,
                                                            c ? "out_FR" : "out_FL", PW_KEY_AUDIO_CHANNEL, kPos[c], nullptr),
                                          nullptr, 0);
    mode_b_.store(out_filter_ != nullptr);
    primed_ = false;
    playing_.store(true);
    return !connect || !out_filter_ || pw_filter_connect(out_filter_, PW_FILTER_FLAG_RT_PROCESS, nullptr, 0) >= 0;
}

// Undo open_output (loop locked): the data thread stops playing first.
void PwAudio::close_output() {
    playing_.store(false);
    while (in_play_.load()) std::this_thread::yield();
    drop_hp_links();
    // Forget the output ports now: their global_remove comes later, and a
    // reconcile before it (open_output's sync) would link a port the server
    // no longer has ("link-factory: unknown output port").
    const uint32_t dropped = out_filter_ ? out_node_ : filter_node_;
    for (auto it = ports_.begin(); it != ports_.end();)
        it = dropped && it->second.node == dropped && it->second.output ? ports_.erase(it) : std::next(it);
    if (out_filter_) {
        unwatch_own_node(out_node_);  // its last states are those of a node going away
        spa_hook_remove(&out_filter_hook_);
        pw_filter_destroy(out_filter_);
        out_filter_ = nullptr;
    } else {
        for (void *p : out_port_)
            if (p) pw_filter_remove_port(p);
    }
    out_port_[0] = out_port_[1] = nullptr;
    out_node_ = 0;
    mode_b_.store(false);
    out.pop(nullptr, out.size());  // queued at the old rate
}

// Our links into the headphones (loop locked).
void PwAudio::drop_hp_links() {
    for (auto it = my_links_.begin(); it != my_links_.end();) {
        auto p = ports_.find(it->first.second);
        if (hp_node_ && p != ports_.end() && p->second.node == hp_node_) {
            pw_proxy_destroy(it->second.proxy);
            it = my_links_.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------- own nodes

void PwAudio::watch_own_nodes() {
    const uint32_t mine[] = {filter_node_, out_filter_ ? out_node_ : 0};
    for (uint32_t id : mine) {
        if (!id || own_.count(id)) continue;
        auto n = std::make_unique<OwnNode>();
        n->self = this;
        n->id = id;
        n->proxy = (pw_proxy *)pw_registry_bind(registry_, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
        if (!n->proxy) continue;
        pw_node_add_listener((pw_node *)n->proxy, &n->listener, &kOwnNodeEvents, n.get());
        own_[id] = std::move(n);
    }
    for (auto it = own_.begin(); it != own_.end();) {
        uint32_t id = it->first;
        ++it;
        if (id != mine[0] && id != mine[1]) unwatch_own_node(id);
    }
}

void PwAudio::unwatch_own_node(uint32_t id) {
    auto it = own_.find(id);
    if (it == own_.end()) return;
    spa_hook_remove(&it->second->listener);
    pw_proxy_destroy(it->second->proxy);
    own_.erase(it);
    stuck_.forget(id);
}

void PwAudio::on_own_node_info(OwnNode &n, const pw_node_info *info) {
    bool error = info->state == PW_NODE_STATE_ERROR;
    if (error != n.error)
        fprintf(stderr, error ? "openthx: PipeWire put openTHX's node %u in its error state: %s\n" : "openthx: openTHX's node %u is out of its error state%s\n",
                n.id, error && info->error ? info->error : error ? "?" : "");
    n.error = error;
    stuck_.seen(n.id, error, info->error ? info->error : "", now_ms());
}

uint32_t PwAudio::stuck_node(std::string &why) {
    pw_thread_loop_lock(loop_);
    const uint64_t now = now_ms();
    if (test_stuck_ms_ && filter_node_ && now >= started_ms_ + test_stuck_ms_) {
        stuck_.seen(filter_node_, true, "OPENTHX_TEST_STUCK", now);
        test_stuck_ms_ = 0;
    }
    uint32_t id = stuck_.stuck(now, &why);
    pw_thread_loop_unlock(loop_);
    return id;
}

bool PwAudio::switch_output(const std::string &name) {
    pw_thread_loop_lock(loop_);
    uint32_t id = find_sink(name);
    if (id && id != hp_node_) {
        const std::string name = label(*nodes_[id]), node_name = nodes_[id]->name;  // node_rate unlocks the loop
        if (node_rate(id) == out_rate) {  // same rate: only the links move, the queued mix plays on
            drop_hp_links();
            hp_node_ = nodes_.count(id) ? id : 0;  // gone meanwhile: reconcile finds it again by name
            hp_name_ = node_name;
        } else {
            close_output();
            if (!open_output(id, 0, true)) fprintf(stderr, "openthx: cannot start the PipeWire output filter\n");
        }
        reconcile();
        fprintf(stderr, "openthx: playing to %s at %d Hz\n", name.c_str(), out_rate);
    }
    pw_thread_loop_unlock(loop_);
    return id != 0;
}

// Compared with the rate seen at open_output, not with out_rate: a device
// that keeps its own rate under Mode B's forced graph rate is not rebuilt
// over and over.
bool PwAudio::follow_output_rate() {
    pw_thread_loop_lock(loop_);
    const uint32_t id = hp_node_;
    auto it = nodes_.find(id);
    int now = it != nodes_.end() ? (int)it->second->rate : 0;  // their Format, kept current by the subscription
    bool changed = now > 0 && hp_seen_rate_ > 0 && now != hp_seen_rate_;
    if (changed) {
        const std::string name = label(*it->second);  // open_output unlocks the loop: the node may go meanwhile
        fprintf(stderr, "openthx: %s now runs at %d Hz, not %d\n", name.c_str(), now, hp_seen_rate_);
        close_output();
        if (!open_output(id, now, true)) fprintf(stderr, "openthx: cannot start the PipeWire output filter\n");
        hp_seen_rate_ = now;
        reconcile();
        fprintf(stderr, "openthx: playing to %s at %d Hz\n", name.c_str(), out_rate);
    }
    pw_thread_loop_unlock(loop_);
    return changed;
}

void PwAudio::stop() {
    if (!loop_) return;
    pw_thread_loop_lock(loop_);
    if (core_) {
        if (default_sink_ == kSinkName && !hp_name_.empty()) set_default_sink(hp_name_);
        for (auto &[id, n] : nodes_)
            if (n->held) hold_volume(*n, false);
        sync();
        for (auto &[k, l] : my_links_) pw_proxy_destroy(l.proxy);
        my_links_.clear();
        for (auto &[id, n] : nodes_) {
            spa_hook_remove(&n->listener);
            pw_proxy_destroy(n->proxy);
        }
        nodes_.clear();
        while (!own_.empty()) unwatch_own_node(own_.begin()->first);
        if (metadata_proxy_) {
            spa_hook_remove(&metadata_hook_);
            pw_proxy_destroy(metadata_proxy_);
        }
        if (out_filter_) pw_filter_destroy(out_filter_);
        if (filter_) pw_filter_destroy(filter_);
        if (sink_proxy_) pw_proxy_destroy(sink_proxy_);
        pw_core_disconnect(core_);
        core_ = nullptr;
    }
    pw_thread_loop_unlock(loop_);
    pw_thread_loop_stop(loop_);
    if (context_) pw_context_destroy(context_);
    pw_thread_loop_destroy(loop_);
    loop_ = nullptr;
    if (wake_fd >= 0) close(wake_fd);
    wake_fd = -1;
}

void PwAudio::sync() {
    sync_seq_ = pw_core_sync(core_, PW_ID_CORE, sync_seq_);
    synced_ = false;
    while (!synced_) pw_thread_loop_wait(loop_);
}

void PwAudio::on_core_done(uint32_t id, int seq) {
    if (id == PW_ID_CORE && seq == sync_seq_) {
        synced_ = true;
        pw_thread_loop_signal(loop_, false);
    }
}

// ---------------------------------------------------------------- registry

void PwAudio::on_global(uint32_t id, const char *type, const spa_dict *props) {
    if (!strcmp(type, PW_TYPE_INTERFACE_Node)) {
        std::string cls = prop(props, PW_KEY_MEDIA_CLASS);
        if (cls != "Stream/Output/Audio" && cls != "Audio/Sink") return;
        auto n = std::make_unique<Node>();
        n->self = this;
        n->id = id;
        n->media_class = cls;
        n->name = prop(props, PW_KEY_NODE_NAME);
        n->desc = prop(props, PW_KEY_NODE_DESCRIPTION);
        if (n->name == kSinkName) sink_node_ = id;
        n->proxy = (pw_proxy *)pw_registry_bind(registry_, id, type, PW_VERSION_NODE, 0);
        if (!n->proxy) return;
        pw_node_add_listener((pw_node *)n->proxy, &n->listener, &kNodeEvents, n.get());
        // Sinks' Format too: their rate stays known when headphones come back
        // as a new node (follow_output_rate).
        uint32_t ids[] = {SPA_PARAM_Props, SPA_PARAM_Format};
        pw_node_subscribe_params((pw_node *)n->proxy, ids, cls == "Audio/Sink" ? 2 : 1);
        nodes_[id] = std::move(n);
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Port)) {
        Port p;
        p.node = (uint32_t)atoi(prop(props, PW_KEY_NODE_ID).c_str());
        p.name = prop(props, PW_KEY_PORT_NAME);
        p.output = prop(props, PW_KEY_PORT_DIRECTION) == "out";
        p.monitor = prop(props, PW_KEY_PORT_MONITOR) == "true";
        p.channel = prop(props, PW_KEY_AUDIO_CHANNEL);
        if (p.channel.empty() && p.name.find('_') != std::string::npos) p.channel = p.name.substr(p.name.rfind('_') + 1);
        ports_[id] = p;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Link)) {
        Link l;
        l.out_port = (uint32_t)atoi(prop(props, PW_KEY_LINK_OUTPUT_PORT).c_str());
        l.in_port = (uint32_t)atoi(prop(props, PW_KEY_LINK_INPUT_PORT).c_str());
        links_[id] = l;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Metadata)) {
        if (metadata_proxy_ || prop(props, PW_KEY_METADATA_NAME) != "default") return;
        metadata_proxy_ = (pw_proxy *)pw_registry_bind(registry_, id, type, PW_VERSION_METADATA, 0);
        metadata_ = (pw_metadata *)metadata_proxy_;
        if (metadata_) pw_metadata_add_listener(metadata_, &metadata_hook_, &kMetadataEvents, this);
    } else {
        return;
    }
    if (filter_) reconcile();
}

void PwAudio::on_global_remove(uint32_t id) {
    auto n = nodes_.find(id);
    if (n != nodes_.end()) {
        spa_hook_remove(&n->second->listener);
        pw_proxy_destroy(n->second->proxy);
        nodes_.erase(n);
        if (id == hp_node_) hp_node_ = 0;
        if (id == sink_node_) sink_node_ = 0;
    }
    unwatch_own_node(id);
    ports_.erase(id);
    // A link going away needs no reaction here: an app stream being torn
    // down loses its links before its ports, and relinking those would fail.
    // The worker's next apps() call restores links lost otherwise.
    if (links_.erase(id)) return;
    if (filter_) reconcile();
}

void PwAudio::on_node_info(Node &n, const spa_dict *props, int state) {
    if (props) {
        const spa_dict_item *it;
        spa_dict_for_each(it, props) n.props[it->key] = it->value ? it->value : "";
        if (!n.props["node.description"].empty()) n.desc = n.props["node.description"];
    }
    n.running = state == PW_NODE_STATE_RUNNING;
    for (auto &t : taps_)
        if (t->node == n.id) t->running.store(n.running);
}

void PwAudio::on_node_props(Node &n, const spa_pod *param) {
    if (!spa_pod_is_object_type(param, SPA_TYPE_OBJECT_Props)) return;
    const spa_pod_object *obj = (const spa_pod_object *)param;
    const spa_pod_prop *p;
    float v[64];
    bool b;
    SPA_POD_OBJECT_FOREACH(obj, p) {
        switch (p->key) {
        case SPA_PROP_channelVolumes: {
            uint32_t k = spa_pod_copy_array(&p->value, SPA_TYPE_Float, v, 64);
            n.volumes.assign(v, v + k);
            n.has_props = k > 0;
            break;
        }
        case SPA_PROP_mute:
            if (spa_pod_get_bool(&p->value, &b) == 0) n.mute = b;
            break;
        default:
            break;
        }
    }
    if (n.held) hold_volume(n, true);  // a new setting: the stream recomputes its soft volume from it
    if (n.id == sink_node_ && n.has_props) {
        float sum = 0;
        for (float x : n.volumes) sum += x;
        gain_.store(n.mute ? 0.0f : sum / n.volumes.size());
        sink_mute_.store(n.mute);
        sink_level_.store(sum / n.volumes.size());
    }
}

void PwAudio::on_default(const char *key, const char *value) {
    if (!key || !strcmp(key, "default.audio.sink")) default_sink_ = json_name(value);
}

// docs/LINUX_PORT.md 1.4: an app's stream applies its volume before its
// output ports, so THX would get quieter input. While the stream plays into
// openTHX (from its first link, before its THX pipe opens), its softVolumes
// stay at 1 and the engine applies channelVolumes after THX.
// Unequal channel volumes (balance) are left to the stream.
void PwAudio::hold_volume(Node &n, bool hold) {
    n.held = hold;
    if (!n.has_props || n.volumes.empty()) return;
    bool equal = std::all_of(n.volumes.begin(), n.volumes.end(), [&](float x) { return x == n.volumes[0]; });
    std::vector<float> want = hold && equal ? std::vector<float>(n.volumes.size(), 1.0f) : n.volumes;
    bool want_mute = hold && equal ? false : n.mute;
    std::string key = std::string(hold ? "h" : "r") + (n.mute ? "m" : "") +
                      std::string((const char *)n.volumes.data(), n.volumes.size() * sizeof(float));
    if (key == n.sent) return;
    n.sent = key;
    uint8_t buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    spa_pod_frame f;
    spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_softVolumes, 0);
    spa_pod_builder_array(&b, sizeof(float), SPA_TYPE_Float, (uint32_t)want.size(), want.data());
    spa_pod_builder_prop(&b, SPA_PROP_softMute, 0);
    spa_pod_builder_bool(&b, want_mute);
    pw_node_set_param((pw_node *)n.proxy, SPA_PARAM_Props, 0, (spa_pod *)spa_pod_builder_pop(&b, &f));
}

void PwAudio::set_default_sink(const std::string &name) {
    if (!metadata_) return;
    std::string v = "{ \"name\": \"" + name + "\" }";
    pw_metadata_set_property(metadata_, PW_ID_CORE, "default.configured.audio.sink", "Spa:String:JSON", v.c_str());
}

uint32_t PwAudio::find_port(uint32_t node, bool output, const std::string &channel) const {
    for (auto &[id, p] : ports_)
        if (p.node == node && p.output == output && !p.monitor && p.channel == channel) return id;
    return 0;
}

void PwAudio::make_link(uint32_t out_port, uint32_t in_port) {
    for (auto &[id, l] : links_)
        if (l.out_port == out_port && l.in_port == in_port) return;
    auto key = std::make_pair(out_port, in_port);
    if (my_links_.count(key)) return;
    std::string o = std::to_string(out_port), i = std::to_string(in_port);
    pw_properties *p = pw_properties_new(PW_KEY_LINK_OUTPUT_PORT, o.c_str(), PW_KEY_LINK_INPUT_PORT, i.c_str(),
                                         PW_KEY_LINK_OUTPUT_NODE, std::to_string(ports_.at(out_port).node).c_str(),
                                         PW_KEY_LINK_INPUT_NODE, std::to_string(ports_.at(in_port).node).c_str(),
                                         PW_KEY_OBJECT_LINGER, "false", nullptr);
    pw_proxy *proxy = (pw_proxy *)pw_core_create_object(core_, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &p->dict, 0);
    pw_properties_free(p);
    if (proxy) my_links_[key] = {proxy, now_ms()};
}

// Make the links openTHX needs and drop the ones it no longer does: each
// tapped app's channels to the filter, the filter to the headphones.
void PwAudio::reconcile() {
    if (!filter_node_) {
        uint32_t id = pw_filter_get_node_id(filter_);
        if (id != SPA_ID_INVALID) filter_node_ = id;
    }
    if (out_filter_ && !out_node_) {
        uint32_t id = pw_filter_get_node_id(out_filter_);
        if (id != SPA_ID_INVALID) out_node_ = id;
    }
    watch_own_nodes();
    uint32_t out_node = out_filter_ ? out_node_ : filter_node_;
    if (!hp_node_) {  // the headphones came back
        for (auto &[id, n] : nodes_)
            if (n->media_class == "Audio/Sink" && n->name == hp_name_) hp_node_ = id;
    }
    for (auto it = my_links_.begin(); it != my_links_.end();) {
        bool ports = ports_.count(it->first.first) && ports_.count(it->first.second);
        bool made = std::any_of(links_.begin(), links_.end(), [&](auto &l) {
            return l.second.out_port == it->first.first && l.second.in_port == it->first.second;
        });
        if (!ports || (!made && now_ms() - it->second.made > 3000)) {  // gone, or failed: retried below
            pw_proxy_destroy(it->second.proxy);
            it = my_links_.erase(it);
        } else {
            ++it;
        }
    }
    if (!filter_node_) return;
    if (hp_node_ && out_node)
        for (int c = 0; c < 2; c++) {
            uint32_t o = find_port(out_node, true, kPos[c]), i = find_port(hp_node_, false, kPos[c]);
            if (o && i) make_link(o, i);
        }
    // Only apps still playing into openTHX: a stream going away drops its
    // links to the sink before its ports.
    std::vector<uint32_t> on_sink;
    for (auto &[id, l] : links_) {
        auto in = ports_.find(l.in_port), out = ports_.find(l.out_port);
        if (in != ports_.end() && out != ports_.end() && in->second.node == sink_node_) on_sink.push_back(out->second.node);
    }
    // Released 200 ms after the stream left openTHX: moved to another
    // output. A stream being torn down is gone by then.
    for (auto &[id, n] : nodes_) {
        bool on = n->media_class == "Stream/Output/Audio" && std::count(on_sink.begin(), on_sink.end(), id);
        n->off_sink = on ? 0 : n->off_sink ? n->off_sink : now_ms();
        if (on && !n->held) hold_volume(*n, true);
        if (!on && n->held && now_ms() - n->off_sink >= 200) hold_volume(*n, false);
    }
    for (auto &t : taps_)
        for (int c = 0; c < kChannels && std::count(on_sink.begin(), on_sink.end(), t->node); c++) {
            uint32_t o = find_port(t->node, true, kPos[c]), i = 0;
            for (auto &[id, p] : ports_)
                if (p.node == filter_node_ && !p.output && p.name == t->port_name[c]) i = id;
            if (o && i) make_link(o, i);
        }
}

// ---------------------------------------------------------------- apps

// docs/LINUX_PORT.md section 4: Wine and Proton games by their Windows exe,
// so games.txt and app modes carry over; native apps by their binary,
// mapped through profiles/linux_aliases.txt.
std::string PwAudio::app_exe(const Node &n) const {
    auto get = [&](const char *k) {
        auto it = n.props.find(k);
        return it == n.props.end() ? std::string() : it->second;
    };
    std::string bin = get(PW_KEY_APP_PROCESS_BINARY), pid = get(PW_KEY_APP_PROCESS_ID);
    // Both are set by the app itself: a base name only, and a number only.
    bin = safe_name(bin.substr(bin.find_last_of("\\/") + 1));
    if (pid.find_first_not_of("0123456789") != std::string::npos) pid.clear();
    if (ends_with_nocase(bin, ".exe")) return bin;
    if (!pid.empty() && (bin.empty() || bin.find("wine") != std::string::npos || bin.find("preloader") != std::string::npos)) {
        std::string cmd;
        if (FILE *f = fopen(("/proc/" + pid + "/cmdline").c_str(), "rb")) {
            char tmp[4096];
            size_t got = fread(tmp, 1, sizeof(tmp), f);
            cmd.assign(tmp, got);
            fclose(f);
        }
        for (size_t at = 0; at < cmd.size();) {
            std::string arg = cmd.c_str() + at;
            at += arg.size() + 1;
            if (ends_with_nocase(arg, ".exe") && !safe_name(arg.substr(arg.find_last_of("\\/") + 1)).empty())
                return safe_name(arg.substr(arg.find_last_of("\\/") + 1));
        }
    }
    auto alias = aliases_.find(bin);
    if (alias != aliases_.end()) return alias->second;
    if (!bin.empty()) return bin;
    std::string name = safe_name(get(PW_KEY_APP_NAME));
    return name.empty() ? (safe_name(n.name).empty() ? "app" : n.name) : name;
}

std::vector<AppSession> PwAudio::apps() {
    std::vector<AppSession> list;
    pw_thread_loop_lock(loop_);
    reconcile();
    std::vector<uint32_t> seen;
    for (auto &[id, l] : links_) {
        auto in = ports_.find(l.in_port), out = ports_.find(l.out_port);
        if (!sink_node_ || in == ports_.end() || out == ports_.end() || in->second.node != sink_node_) continue;
        auto n = nodes_.find(out->second.node);
        if (n == nodes_.end() || n->second->media_class != "Stream/Output/Audio") continue;
        if (std::find(seen.begin(), seen.end(), n->first) != seen.end()) continue;
        seen.push_back(n->first);
        Node &node = *n->second;
        AppSession a;
        a.pid = node.id;
        a.exe = app_exe(node);
        auto t = node.props.find(PW_KEY_APP_NAME);
        a.title = t == node.props.end() ? "" : t->second;
        auto prop = [&](const char *k) {
            auto it = node.props.find(k);
            return it == node.props.end() ? std::string() : it->second;
        };
        a.icon = prop(PW_KEY_APP_ICON_NAME);
        a.binary = prop(PW_KEY_APP_PROCESS_BINARY);
        a.process = prop(PW_KEY_APP_PROCESS_ID);
        bool equal = std::all_of(node.volumes.begin(), node.volumes.end(), [&](float x) { return x == node.volumes[0]; });
        a.volume = node.mute ? 0.0f : !node.volumes.empty() && equal ? node.volumes[0] : 1.0f;
        a.capture_gain = 1;  // softVolumes held at 1: nothing to undo
        a.active = node.running;
        list.push_back(a);
    }
    pw_thread_loop_unlock(loop_);
    return list;
}

std::unique_ptr<ThxBackend> PwAudio::make_thx() { return std::make_unique<ThxRemote>(host_); }

std::unique_ptr<AppPipe> PwAudio::open_capture(const AppSession &app, int channels) {
    if (channels != kChannels) return nullptr;
    auto t = std::make_shared<Tap>();
    t->node = app.pid;
    pw_thread_loop_lock(loop_);
    int slot = -1;
    for (int i = 0; i < kMaxTaps && slot < 0; i++)
        if (!slots_[i].load()) slot = i;
    bool ok = slot >= 0 && nodes_.count(app.pid);
    for (int c = 0; c < kChannels && ok; c++) {
        t->port_name[c] = "app" + std::to_string(app.pid) + "_" + kPos[c];
        t->port[c] = pw_filter_add_port(filter_, PW_DIRECTION_INPUT, PW_FILTER_PORT_FLAG_MAP_BUFFERS, sizeof(int),
                                        pw_properties_new(PW_KEY_FORMAT_DSP, "32 bit float mono audio", PW_KEY_PORT_NAME,
                                                          t->port_name[c].c_str(), PW_KEY_AUDIO_CHANNEL, kPos[c], nullptr),
                                        nullptr, 0);
        ok = t->port[c] != nullptr;
    }
    if (!ok) {
        for (void *p : t->port)
            if (p) pw_filter_remove_port(p);
        pw_thread_loop_unlock(loop_);
        return nullptr;
    }
    t->running.store(nodes_[app.pid]->running);
    taps_.push_back(t);
    slots_[slot].store(t.get());
    reconcile();
    pw_thread_loop_unlock(loop_);
    auto p = std::make_unique<TapPipe>();
    p->tap = t;
    p->on_close = [this, t] { close_tap(t); };
    return p;
}

void PwAudio::close_tap(const std::shared_ptr<Tap> &t) {
    if (!loop_) return;
    pw_thread_loop_lock(loop_);
    for (auto &s : slots_)
        if (s.load() == t.get()) s.store(nullptr);
    while (in_process_.load()) std::this_thread::yield();  // the data thread is done with it
    for (void *p : t->port)
        if (p) pw_filter_remove_port(p);
    taps_.erase(std::remove(taps_.begin(), taps_.end(), t), taps_.end());
    reconcile();
    pw_thread_loop_unlock(loop_);
}

void PwAudio::set_output(bool thx) {
    if (thx || !loop_) return;  // no real THX on Linux
    pw_thread_loop_lock(loop_);
    set_default_sink(kSinkName);
    pw_thread_loop_unlock(loop_);
}

void PwAudio::update_state(State &st) {
    std::vector<std::string> outputs;
    std::string hp, def;
    pw_thread_loop_lock(loop_);
    for (auto &[id, n] : nodes_)
        if (n->media_class == "Audio/Sink" && id != sink_node_) outputs.push_back(label(*n));
    float hp_gain = 0;  // the headphones' own volume, as wpctl shows it (cubic)
    if (hp_node_) {
        hp = label(*nodes_[hp_node_]);
        Node &h = *nodes_[hp_node_];
        if (h.has_props && !h.mute)
            for (float x : h.volumes) hp_gain += x / h.volumes.size();
    }
    for (auto &[id, n] : nodes_)
        if (n->name == default_sink_) def = label(*n);  // as in `outputs`
    bool on_openthx = default_sink_ == kSinkName;
    pw_thread_loop_unlock(loop_);
    std::lock_guard<std::mutex> g(st.lock);
    st.hp_peak = hp_peak_.load(std::memory_order_relaxed);
    st.hp_rms_db = 10 * log10f(hp_mean_sq_.load(std::memory_order_relaxed) + 1e-12f);
    st.hp_volume = cbrtf(hp_gain);
    st.hp_volume_db = hp_gain > 0 ? 20 * log10f(hp_gain) : -120;
    st.mode = on_openthx ? (st.bypass ? "bypass" : "openthx") : "other";
    st.input_name = "openTHX";
    st.output_name = hp;
    st.default_output = def;
    st.outputs = outputs;
    st.cable_channels = kChannels;
    st.thx_available = false;
    st.gain = gain_.load();
    st.out_volume = cbrtf(st.gain);
    st.cubic_volumes = true;
    st.underruns = underruns.load();
    st.glitches = glitches.load();
}

std::vector<uint32_t> PwAudio::volume_nodes(const std::string &target) {
    std::vector<uint32_t> ids;
    pw_thread_loop_lock(loop_);
    if (target == "device" && hp_node_) ids.push_back(hp_node_);
    if (target == "openthx" && sink_node_) ids.push_back(sink_node_);
    if (target.rfind("app:", 0) == 0)
        for (auto &[id, n] : nodes_)
            if (n->media_class == "Stream/Output/Audio" && app_exe(*n) == target.substr(4)) ids.push_back(id);
    pw_thread_loop_unlock(loop_);
    return ids;
}

int PwAudio::acquire_rt(int priority) {
    pw_thread_loop_lock(loop_);
    auto *utils = (spa_thread_utils *)pw_context_get_object(context_, SPA_TYPE_INTERFACE_ThreadUtils);
    pw_thread_loop_unlock(loop_);
    if (utils) return spa_thread_utils_acquire_rt(utils, (spa_thread *)pthread_self(), priority);
    sched_param sp{};
    sp.sched_priority = priority;
    return -pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

// ---------------------------------------------------------------- data thread

// Real time: append each app's quantum to its ring, play a quantum of the
// mix, wake the worker. Never waits on the worker or Wine.
void PwAudio::on_process(spa_io_position *pos) {
    uint32_t n = pos->clock.duration;
    rate.store(pos->clock.rate.denom, std::memory_order_relaxed);
    quantum.store(n, std::memory_order_relaxed);
    if (data_priority.load(std::memory_order_relaxed) < 0) {
        int policy = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
        sched_param sp{};
        sched_getparam(0, &sp);
        data_priority.store(policy == SCHED_FIFO || policy == SCHED_RR ? sp.sched_priority : 0);
    }
    if (n <= kMaxQuantum) {
        in_process_.store(true);
        for (auto &s : slots_) {
            Tap *t = s.load();
            if (!t) continue;
            // A node that stopped: silence for Tap::kTail more, then nothing.
            const bool live = t->running.load(std::memory_order_relaxed);
            if (!live && !t->tail) continue;
            t->tail = live ? Tap::kTail : t->tail - std::min(t->tail, n);
            for (int c = 0; c < kChannels; c++) {
                const float *b = live ? (const float *)pw_filter_get_dsp_buffer(t->port[c], n) : nullptr;
                for (uint32_t f = 0; f < n; f++) scratch_[f * kChannels + c] = b ? b[f] : 0.0f;
            }
            if (t->next != pos->clock.position && pos->clock.rate.denom == (uint32_t)kRate) {  // resampled otherwise: no grid
                // First audio: from the grid line before it. After a pause:
                // what keeps the blocks already queued on the grid.
                int64_t off = t->next == UINT64_MAX ? (int64_t)pos->clock.position : (int64_t)(pos->clock.position - t->next);
                size_t pad = (size_t)(((off % kBlock) + kBlock) % kBlock) * kChannels;
                if (!t->ring.push(zeros_.data(), pad)) glitches.fetch_add(1, std::memory_order_relaxed);
            }
            t->rate.store(pos->clock.rate.denom, std::memory_order_relaxed);
            t->next = pos->clock.position + n;
            if (!t->ring.push(scratch_.data(), (size_t)n * kChannels)) glitches.fetch_add(1, std::memory_order_relaxed);  // audio lost
        }
        in_process_.store(false);
        if (!mode_b_.load(std::memory_order_relaxed)) play(n);
    }
    uint64_t one = 1;
    if (write(wake_fd, &one, sizeof(one)) < 0) {
    }
}

// Mode B: the headphones' graph, at their rate.
void PwAudio::on_output_process(spa_io_position *pos) {
    out_graph_rate.store(pos->clock.rate.denom, std::memory_order_relaxed);
    if (pos->clock.duration <= kMaxQuantum) play(pos->clock.duration);
}

void PwAudio::play(uint32_t n) {
    in_play_.store(true);
    if (!playing_.load()) {  // the output is being replaced (close_output)
        in_play_.store(false);
        return;
    }
    float *l = (float *)pw_filter_get_dsp_buffer(out_port_[0], n), *r = (float *)pw_filter_get_dsp_buffer(out_port_[1], n);
    size_t want = (size_t)n * 2, have = out.size();
    play_quantum_.store(n, std::memory_order_relaxed);
    if (have < queued_min.load(std::memory_order_relaxed)) queued_min.store(have, std::memory_order_relaxed);
    if (have > queued_max.load(std::memory_order_relaxed)) queued_max.store(have, std::memory_order_relaxed);
    // An 80 ms cushion before playing (re)starts (as on Windows and macOS):
    // audio arriving unevenly after a switch, or a late reply from Wine,
    // builds up instead of chopping into short bursts with gaps.
    bool resumed = false;
    if (!primed_ && have >= want + (size_t)out_block * 2 * kPrimeBlocks) {
        primed_ = true;
        resumed = short_at_ != 0;
        // Audio back within 200 ms of running short: the worker was late
        // (not an app that stopped).
        if (short_at_ && frames_ - short_at_ < (uint64_t)out_rate / 5) underruns.fetch_add(1, std::memory_order_relaxed);
        short_at_ = 0;
    }
    if (primed_ && have > want + (size_t)out_block * 2 * 20) {  // > 200 ms queued: back to the cushion, as on Windows
        out.pop(nullptr, have - want - (size_t)out_block * 2 * kPrimeBlocks);
        glitches.fetch_add(1, std::memory_order_relaxed);
    }
    // Short of a quantum (an app stopped, or the worker is late): play
    // what there is, then silence, and prime again.
    size_t got = primed_ ? out.pop(play_.data(), want) : 0;
    std::fill(play_.begin() + got, play_.begin() + want, 0.0f);
    // Soft edges (5 ms): the last frames before running short fade out, the
    // first after priming again fade in, so a late worker is a gap, not a click.
    const size_t edge = std::min<size_t>(240, n);
    if (primed_ && got < want) {
        size_t frames = got / 2, k = std::min(edge, frames);
        for (size_t f = 0; f < k; f++) {
            float g = 1.0f - (float)f / k;
            play_[(frames - k + f) * 2] *= g;
            play_[(frames - k + f) * 2 + 1] *= g;
        }
    } else if (resumed) {
        for (size_t f = 0; f < edge; f++) {
            float g = (float)(f + 1) / edge;
            play_[f * 2] *= g;
            play_[f * 2 + 1] *= g;
        }
    }
    float peak = hp_peak_.load(std::memory_order_relaxed), ms = hp_mean_sq_.load(std::memory_order_relaxed);
    const float rate = out_rate > 0 ? (float)out_rate : 48000.0f, a = 1.0f / (3.0f * rate);
    for (uint32_t f = 0; f < n; f++) {
        float x = play_[f * 2], y = play_[f * 2 + 1];
        if (!std::isfinite(x)) x = 0;  // never send NaN or inf to the device
        if (!std::isfinite(y)) y = 0;
        if (l) l[f] = x;
        if (r) r[f] = y;
        peak = std::max(peak, std::max(fabsf(x), fabsf(y)));
        ms += ((x * x + y * y) * 0.5f - ms) * a;
    }
    hp_peak_.store(peak * powf(0.001f, n / (0.3f * rate)), std::memory_order_relaxed);
    hp_mean_sq_.store(ms, std::memory_order_relaxed);
    if (primed_ && got < want) {
        primed_ = false;
        short_at_ = frames_;
    }
    frames_ += n;
    in_play_.store(false);
}

}  // namespace openthx
