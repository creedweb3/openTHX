#include "razer.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "util.h"

namespace openthx {

const char *const kRazerLive = "Razer THX live";
const char *const kRazerDevice = "Razer THX device live";

Blob RazerSnapshot::blob(const std::string &group, const std::string &name) {
    return read_file(join(join(dir_, group), name + ".pb"));
}

std::vector<std::string> RazerSnapshot::apps() {
    std::vector<std::string> names;
    std::error_code ec;
    for (auto &e : std::filesystem::directory_iterator(join(dir_, "Apps"), ec))
        if (e.path().extension() == ".pb") names.push_back(e.path().stem().string());
    std::sort(names.begin(), names.end());
    return names;
}

bool export_razer(RazerSource &src, const std::string &dir) {
    Blob device = src.blob("Devices", "HP_22AD");
    if (device.empty()) {
        fprintf(stderr, "openthx: Razer THX settings not found\n");
        return false;
    }
    make_dir(dir);
    make_dir(join(dir, "Devices"));
    make_dir(join(dir, "Apps"));
    std::vector<std::pair<std::string, std::string>> items = {{"Devices", "HP_22AD"}, {"Devices", "COM_22AD"}};
    for (auto &app : src.apps()) items.push_back({"Apps", app});
    RazerSnapshot back(dir);
    int written = 0;
    for (auto &[group, name] : items) {
        Blob b = src.blob(group, name);
        if (b.empty()) continue;
        if (!write_file(join(join(dir, group), name + ".pb"), b) || back.blob(group, name) != b) {
            fprintf(stderr, "openthx: cannot write %s %s to %s\n", group.c_str(), name.c_str(), dir.c_str());
            return false;
        }
        written++;
    }
    fprintf(stderr, "openthx: exported %d Razer THX settings blobs (%zu apps) to %s\n", written, back.apps().size(), dir.c_str());
    return true;
}

size_t valid_prefix(const Blob &b) {
    auto varint = [&](size_t &i, uint64_t &v) {
        v = 0;
        for (int shift = 0; i < b.size() && shift < 64; shift += 7) {
            uint8_t c = b[i++];
            v |= (uint64_t)(c & 0x7F) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    };
    size_t i = 0;
    while (i < b.size()) {
        size_t j = i;
        uint64_t key, v;
        if (!varint(j, key) || (key >> 3) == 0) break;
        switch (key & 7) {
        case 0: if (!varint(j, v)) return i; break;
        case 1: j += 8; break;
        case 2:
            if (!varint(j, v) || v > b.size() - j) return i;  // a length past the end (or one that would wrap)
            j += v;
            break;
        case 5: j += 4; break;
        default: return i;
        }
        if (j > b.size()) break;
        i = j;
    }
    return i;
}

std::map<int, std::string> top_fields(const Blob &b) {
    std::map<int, std::string> out;
    size_t i = 0, n = valid_prefix(b);
    while (i < n) {
        size_t start = i;
        uint64_t key = 0;
        for (int shift = 0; i < n; shift += 7) {
            key |= (uint64_t)(b[i] & 0x7F) << shift;
            if (!(b[i++] & 0x80)) break;
        }
        size_t j = i;
        uint64_t len = 0;
        switch (key & 7) {
        case 0: while (j < n && (b[j++] & 0x80)) {} break;
        case 1: j += 8; break;
        case 2:
            for (int shift = 0; j < n; shift += 7) {
                len |= (uint64_t)(b[j] & 0x7F) << shift;
                if (!(b[j++] & 0x80)) break;
            }
            j += len;
            break;
        case 5: j += 4; break;
        }
        out[(int)(key >> 3)] += std::string(b.begin() + start, b.begin() + std::min(j, n));
        i = j;
    }
    return out;
}

std::string sound_key(const Blob &b) {
    auto f = top_fields(b);
    return f[1] + "|" + f[2] + "|" + f[3] + "|" + f[4] + "|" + f[5];
}

}  // namespace openthx
