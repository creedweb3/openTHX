// The platform-neutral side of the engine talks to THX through ThxBackend
// (one per app stream) and to the system's audio through AudioBackend.
// Windows hosts THX in process (ThxApo); Linux will forward the same calls
// to a Wine-hosted process (docs/LINUX_PORT.md).
#pragma once

#include <cstdint>
#include <vector>

namespace openthx {

using Blob = std::vector<uint8_t>;

// One THX stream effect instance, with the calls of ThxApo (thx_apo.h).
class ThxBackend {
public:
    virtual ~ThxBackend() = default;
    virtual bool load() = 0;
    virtual void set_settings(const Blob &stream, const Blob &device, const Blob &comm) = 0;
    virtual bool start(int in_channels, int frames) = 0;
    virtual void process(const float *in, float *out) = 0;
    virtual void stop() = 0;
    virtual void set_enabled(bool on) = 0;

    // A second instance started while the first one plays (Engine's seamless
    // settings change): start without holding up the caller's audio; ready()
    // once it can process, failed() if it never will. Default: start() as is.
    virtual bool start_async(int in_channels, int frames) { return start(in_channels, frames); }
    virtual bool ready() { return true; }
    virtual bool failed() { return false; }

    bool verbose = false;  // THX's trace in the log
};

}  // namespace openthx
