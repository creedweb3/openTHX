// The engine's side of the Wine host (docs/LINUX_PORT.md section 2): ThxHost
// starts openthx-thxhost.exe under Wine and talks to it over its stdin and
// stdout; ThxRemote is one THX instance in it, behind ThxBackend.
// One thread at a time per ThxHost.
#pragma once

#include "../core/thx_backend.h"
#include "../core/thx_ipc.h"

#include <sys/types.h>

#include <map>
#include <string>
#include <vector>

namespace openthx {

class ThxRemote;

class ThxHost {
public:
    ThxHost() = default;
    ThxHost(const ThxHost &) = delete;
    ThxHost &operator=(const ThxHost &) = delete;
    ~ThxHost();  // closes the host's stdin (it exits) and waits for it

    // Run `argv` (for example {"wine", ".../openthx-thxhost.exe"}; the
    // environment, WINEPREFIX included, is inherited) and say hello.
    // `dll` is the Windows path of RZTHXHPAPO.dll inside the prefix.
    bool spawn(const std::vector<std::string> &argv, const std::string &dll, bool verbose);

    // One request and its reply. Returns the reply's status (0 = ok) or -1
    // when the host is gone; the reply payload after the status is in `reply`.
    int call(uint16_t type, uint16_t instance, const void *payload, uint32_t len, std::vector<uint8_t> &reply);
    // A request for an instance: waited for (call) unless `async`, else
    // sent and its reply read later; a failure is logged then.
    bool request(uint16_t type, uint16_t instance, const void *payload, uint32_t len);
    // Read the replies that have arrived, without waiting.
    void poll();
    // Whether START for `instance` has finished (ms: how long it took).
    bool started(uint16_t instance, uint32_t &ms) const;
    bool start_failed(uint16_t instance) const;

    // One block for each instance in one round trip: in[i] is
    // frames x channels of thx[i], out[i] gets frames x 2.
    bool process_batch(ThxRemote *const *thx, const float *const *in, float *const *out, int n);

    // The MFX resampler's coefficients as the DLL builds them for `rate`
    // (8192 floats). False for another DLL build or a lost host.
    bool mfx_table(int rate, std::vector<float> &table);

    uint16_t new_id() { return next_id_++; }
    pid_t pid() const { return pid_; }

    // From HELLO: what the DLL sees in the host.
    uint8_t dll_sha256[32] = {};
    uint32_t mxcsr = 0, cpuid1_ecx = 0, cpuid7_ebx = 0, xcr0 = 0;
    // The engine's worker: instance requests do not wait for the host, and
    // an instance plays once THX has started (docs/LINUX_PORT.md 2.3).
    bool async = false;

private:
    bool send(uint16_t type, uint16_t instance, const void *payload, uint32_t len);
    bool read_reply();  // one reply into the fields below; an async one is handled
    void lost();

    pid_t pid_ = -1;
    int to_host_ = -1, from_host_ = -1;
    uint32_t seq_ = 0;
    uint16_t next_id_ = 1;
    std::vector<uint8_t> buf_, batch_, batch_reply_;
    std::vector<uint8_t> reply_;  // the payload of the last reply read
    ipc::FrameHeader last_{};
    int32_t last_status_ = 0;
    std::map<uint32_t, ipc::FrameHeader> pending_;  // async requests by seq
    std::map<uint16_t, uint32_t> started_;          // instance -> START ms
    std::map<uint16_t, bool> start_failed_;
};

class ThxRemote : public ThxBackend {
public:
    explicit ThxRemote(ThxHost &host) : host_(host), id_(host.new_id()) {}
    ~ThxRemote() override;

    bool load() override;
    void set_settings(const Blob &stream, const Blob &device, const Blob &comm) override;
    bool start(int in_channels, int frames) override;
    // Until THX has started (async host), blocks wait here and silence comes
    // out; then they play in order, so this app is late by that much.
    void process(const float *in, float *out) override;
    void stop() override;
    void set_enabled(bool on) override;
    // START is already asynchronous with an async host; these ask whether it has finished.
    bool ready() override;
    bool failed() override;

    uint16_t id() const { return id_; }
    int channels() const { return channels_; }
    int frames() const { return frames_; }
    uint32_t start_ms = 0;  // how long THX took to start, measured in the host

private:
    ThxHost &host_;
    uint16_t id_;
    bool loaded_ = false, ready_ = false, failed_ = false;
    int channels_ = 0, frames_ = 0;
    std::vector<float> waiting_;  // blocks that came before THX had started
    int force_wait_ = -1;         // OPENTHX_WAIT_BLOCKS (tests): queue this many blocks as if THX were still starting
    std::vector<uint8_t> reply_;
};

}  // namespace openthx
