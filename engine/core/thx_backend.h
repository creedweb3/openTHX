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
    // False while a started instance cannot process yet (Linux: the host
    // starts it in the background, and blocks given meanwhile wait).
    virtual bool ready() { return true; }
    virtual void stop() = 0;
    virtual void set_enabled(bool on) = 0;

    bool verbose = false;  // THX's trace in the log
};

}  // namespace openthx
