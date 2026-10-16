// Hosts the THX Spatial stream APO (RZTHXHPAPO.dll) outside the Windows audio
// engine. See FINDINGS.md for how the pieces fit together.
#pragma once

#include <cstdint>
#include <vector>

namespace openthx {

using Blob = std::vector<uint8_t>;

class ThxApo {
public:
    ThxApo() = default;
    ThxApo(const ThxApo &) = delete;
    ThxApo &operator=(const ThxApo &) = delete;
    ~ThxApo();

    // Load the user's RZTHXHPAPO.dll and install the in-process stand-ins for
    // RZTHXService, the trace logger and the settings event.
    bool load(const wchar_t *dll_path);

    // Settings protobufs (dysonics...headphones.Settings). `stream` is the app
    // profile, `device` the device-wide settings, `comm` the voice-chat ones.
    // Before start() they are the initial settings; afterwards they are pushed
    // to the running APO as an update.
    void set_settings(const Blob &stream, const Blob &device, const Blob &comm);

    // Negotiate in_channels -> 2 at 48 kHz float32 and start processing in
    // blocks of `frames`. Blocks until THX has applied the settings.
    bool start(int in_channels, int frames);

    // Process one block: `in` is frames*in_channels, `out` frames*2.
    void process(const float *in, float *out);

    void stop();

    // Off: THX copies (or downmixes) its input unprocessed, as it does when
    // Razer's app switches THX off. Takes effect on THX's next settings check.
    void set_enabled(bool on);

    bool verbose = false;
    // How often start() checks whether THX has read its settings (up to 3 s
    // in all). The Linux host uses 1 ms: an app waits that much less for THX.
    int poll_ms = 10;

private:
    void apply_update();

    struct Impl;
    Impl *impl_ = nullptr;
};

}  // namespace openthx
