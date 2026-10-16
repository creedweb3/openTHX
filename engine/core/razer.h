// Razer THX's own stored settings: the device and comm blobs and the per-app
// blobs its service keeps (on Windows in HKLM\Software\RAZER\THX Spatial\
// Settings). Read live on Windows, or from a snapshot folder written by
// `openthx-engine --export-razer <dir>` (for Linux).
#pragma once

#include <map>
#include <string>
#include <vector>

#include "thx_backend.h"

namespace openthx {

// Profiles that follow Razer THX's own current settings, as stored by its
// service. kRazerLive uses the per-app blob of the app playing (what THX is
// meant to apply); kRazerDevice uses only the device blob, which is what real
// THX was measured to apply to every app when its per-app lookup does not
// happen (virtualizer off: EQ, effects and normalization only).
extern const char *const kRazerLive;
extern const char *const kRazerDevice;

class RazerSource {
public:
    virtual ~RazerSource() = default;
    // A stored blob, trimmed to its protobuf message: `group` "Devices" with
    // `name` "HP_22AD" (device) or "COM_22AD" (comm), or "Apps" with an exe
    // name. Empty when missing.
    virtual Blob blob(const std::string &group, const std::string &name) = 0;
    // Apps Razer THX keeps per-app settings for (its app list).
    virtual std::vector<std::string> apps() = 0;
};

// A folder written by export_razer: <dir>/Devices/<name>.pb, <dir>/Apps/<exe>.pb.
class RazerSnapshot : public RazerSource {
public:
    explicit RazerSnapshot(std::string dir) : dir_(std::move(dir)) {}
    Blob blob(const std::string &group, const std::string &name) override;
    std::vector<std::string> apps() override;

private:
    std::string dir_;
};

// Write every blob of `src` to a snapshot folder and read it back to check.
bool export_razer(RazerSource &src, const std::string &dir);

// The service stores fixed-size buffers, so the message is followed by
// leftover memory; length of the leading whole protobuf fields.
size_t valid_prefix(const Blob &b);

// Raw bytes of each top-level protobuf field, keyed by field number.
std::map<int, std::string> top_fields(const Blob &b);

// What a Razer per-app blob sounds like, ignoring global_settings (field 8),
// which the APO takes from the device settings.
std::string sound_key(const Blob &b);

}  // namespace openthx
