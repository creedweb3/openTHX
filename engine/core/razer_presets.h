// Razer's per-app settings blobs, built the way Razer's THX app builds them
// (THXServiceApi.dll; see research/RE_RAZER_APP.md 2.4 and Appendix A):
// PRESET 0 (Stereo), PRESET 3 (THX Spatial Audio) and a game preset applied
// field by field. Encoding follows Razer's protobuf-lite runtime: zero
// scalars are not written, present sub-messages always are (even empty), and
// fields come out in ascending field-number order.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "thx_backend.h"

namespace openthx {
namespace pb {

struct Msg;

struct Field {
    int num = 0, wt = 0;
    uint64_t v = 0;             // varint, fixed32 or fixed64 value
    std::string bytes;          // wire type 2, while not parsed
    std::shared_ptr<Msg> sub;   // wire type 2, once used as a message
};

struct Msg {
    std::vector<Field> f;

    static bool varint(const std::string &b, size_t &i, uint64_t &v) {
        v = 0;
        for (int shift = 0; i < b.size() && shift < 64; shift += 7) {
            uint8_t c = (uint8_t)b[i++];
            v |= (uint64_t)(c & 0x7F) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    }

    static Msg parse(const std::string &b) {
        Msg m;
        size_t i = 0;
        while (i < b.size()) {
            uint64_t key, v = 0;
            if (!varint(b, i, key) || (key >> 3) == 0) break;
            Field x;
            x.num = (int)(key >> 3);
            x.wt = (int)(key & 7);
            if (x.wt == 0) {
                if (!varint(b, i, x.v)) break;
            } else if (x.wt == 5 || x.wt == 1) {
                size_t n = x.wt == 5 ? 4 : 8;
                if (i + n > b.size()) break;
                memcpy(&x.v, b.data() + i, n);
                i += n;
            } else if (x.wt == 2) {
                if (!varint(b, i, v) || v > b.size() - i) break;
                x.bytes = b.substr(i, (size_t)v);
                i += (size_t)v;
            } else {
                break;
            }
            m.f.push_back(std::move(x));
        }
        return m;
    }
    static Msg parse(const Blob &b) { return parse(std::string(b.begin(), b.end())); }

    static void put_varint(std::string &out, uint64_t v) {
        while (v >= 0x80) {
            out += (char)((v & 0x7F) | 0x80);
            v >>= 7;
        }
        out += (char)v;
    }

    std::string encode() const {
        std::vector<const Field *> order;
        for (auto &x : f) order.push_back(&x);
        std::stable_sort(order.begin(), order.end(), [](const Field *a, const Field *b) { return a->num < b->num; });
        std::string out;
        for (const Field *x : order) {
            put_varint(out, (uint64_t)x->num << 3 | x->wt);
            if (x->wt == 0) {
                put_varint(out, x->v);
            } else if (x->wt == 5 || x->wt == 1) {
                out.append((const char *)&x->v, x->wt == 5 ? 4 : 8);
            } else {
                std::string body = x->sub ? x->sub->encode() : x->bytes;
                put_varint(out, body.size());
                out += body;
            }
        }
        return out;
    }
    Blob blob() const {
        std::string s = encode();
        return Blob(s.begin(), s.end());
    }

    void remove(int num) {
        f.erase(std::remove_if(f.begin(), f.end(), [&](const Field &x) { return x.num == num; }), f.end());
    }
    Field *find(int num) {
        for (auto &x : f)
            if (x.num == num) return &x;
        return nullptr;
    }
    static Msg &as_msg(Field &x) {
        if (!x.sub) x.sub = std::make_shared<Msg>(parse(x.bytes));
        return *x.sub;
    }
    // The sub-message `num`, created (empty) when missing.
    Msg &sub(int num) {
        if (Field *x = find(num)) return as_msg(*x);
        return add(num);
    }
    // Appends a new sub-message `num` (for repeated fields).
    Msg &add(int num) {
        Field x;
        x.num = num;
        x.wt = 2;
        x.sub = std::make_shared<Msg>();
        f.push_back(x);
        return *f.back().sub;
    }
    std::vector<Msg *> all(int num) {
        std::vector<Msg *> out;
        for (auto &x : f)
            if (x.num == num && x.wt == 2) out.push_back(&as_msg(x));
        return out;
    }
    void set_varint(int num, uint64_t v) {
        remove(num);
        if (v) f.push_back({num, 0, v, {}, nullptr});
    }
    void set_float(int num, float v) {
        remove(num);
        uint32_t bits;
        memcpy(&bits, &v, 4);
        if (bits) f.push_back({num, 5, bits, {}, nullptr});
    }
    uint64_t get_varint(int num) {
        Field *x = find(num);
        return x && x->wt == 0 ? x->v : 0;
    }
    float get_float(int num) {
        Field *x = find(num);
        float v = 0;
        if (x && x->wt == 5) memcpy(&v, &x->v, 4);
        return v;
    }
};

}  // namespace pb

// A speaker distance (range) of exactly 0 silences a THX instance for good:
// within half a second its output is 0 and stays 0, even after the distance
// changes back (engine/test_live_edit.cpp, RANGE=0). Razer's app never sends
// 0 (its slider's 0 is 0.0001). Settings with a range <= 0 (or a missing
// range, which protobuf writes for 0) get 0.0001; others are returned
// unchanged, byte for byte.
inline Blob fix_zero_ranges(const Blob &b) {
    if (b.empty()) return b;
    pb::Msg m = pb::Msg::parse(std::string(b.begin(), b.end()));
    bool changed = false;
    for (pb::Msg *cs : m.all(8))
        for (pb::Msg *chans : cs->all(3))
            for (pb::Msg *ch : chans->all(1))
                for (pb::Msg *sp : ch->all(2))
                    if (!(sp->get_float(3) > 0.0f)) {
                        sp->set_float(3, 0.0001f);
                        changed = true;
                    }
    return changed ? m.blob() : b;
}

// Settings fields (research/hp_22AD.proto).
enum { kVirtualizer = 1, kChannels = 2, kEnvironment = 3, kPre = 4, kPost = 5, kPreset = 7 };

// Every PRESET value starts with this.
inline void razer_preset_prelude(pb::Msg &s) {
    s.sub(kPre).set_varint(1, 0);       // surround_upmix_enabled
    s.sub(kEnvironment).set_varint(11, 0);  // early_response_enabled
    s.sub(kEnvironment).set_float(14, 1.0f);  // num_reflections
    s.sub(kPost).set_varint(10, 0);     // vocal_clarity_enabled
}

// PRESET 0: Razer's "Stereo" for one app. Everything else is kept.
inline Blob razer_preset0(const Blob &previous) {
    pb::Msg s = pb::Msg::parse(previous);
    razer_preset_prelude(s);
    s.set_varint(kVirtualizer, 0);
    s.sub(kPost).set_varint(1, 0);  // eq_enabled
    s.set_varint(kPreset, 0);
    return s.blob();
}

// PRESET 3: "THX Spatial Audio". Razer also copies this speaker layout over
// the device's global calibration; openTHX keeps the user's calibration.
inline Blob razer_gaming(const Blob &previous) {
    pb::Msg s = pb::Msg::parse(previous);
    razer_preset_prelude(s);
    s.set_varint(kVirtualizer, 1);
    s.set_varint(kPreset, 3);
    pb::Msg &p = s.sub(kPost);
    p.set_varint(4, 0);
    p.set_float(5, 0.3f);
    p.set_varint(6, 0);
    p.set_float(7, 0.0f);
    p.set_varint(10, 0);
    p.set_float(11, 0.2f);
    p.set_varint(8, 1);
    p.set_float(9, 0.66f);
    p.set_float(14, 0.48f);
    p.set_varint(1, 0);
    pb::Msg &e = s.sub(kEnvironment);
    e.set_varint(10, 1);
    e.set_varint(11, 0);
    e.set_varint(12, 1);
    e.set_varint(13, 1);
    e.set_float(15, 0.3f);
    e.set_float(16, 0.5f);
    e.set_varint(1, 2);  // Medium
    static const int materials[] = {6, 1, 9, 3, 3, 3};
    auto walls = e.all(5);
    for (size_t i = 0; i < walls.size() && i < 6; i++) walls[i]->set_varint(1, (uint64_t)materials[i]);
    static const float az[] = {-30, 30, 0, 0, -90, 90, -120, 120};
    s.remove(kChannels);
    pb::Msg &cs = s.sub(kChannels);
    for (int i = 0; i < 8; i++) {
        pb::Msg &c = cs.add(1);
        pb::Msg &sp = c.sub(2);
        sp.set_float(1, az[i]);
        sp.set_float(2, 0.0f);
        sp.set_float(3, i == 2 ? 0.35f : 0.53f);
        c.set_float(5, 1.0f);
        c.set_float(6, -24.0f);
        c.set_float(7, (float)((double)az[i] + 180.0));
        c.set_float(8, i == 2 ? 4.0f : 0.0f);
    }
    p.remove(2);
    static const float gains[] = {0, 0.8f, 1.6f, 1.0f, 0, 2.1f, 1.2f, 2.2f, 2.1f, -0.3f};
    for (float g : gains) p.add(2).set_float(2, g);
    return s.blob();
}

// A game preset (Razer's custom presets >= 100), copied field by field onto
// PRESET 0 of the app's previous settings. Razer also writes the preset's
// speaker angles and ranges into the global calibration; openTHX does not.
inline Blob razer_custom(const Blob &previous, const Blob &preset_blob) {
    pb::Msg s = pb::Msg::parse(razer_preset0(previous));
    pb::Msg pr = pb::Msg::parse(preset_blob);
    s.set_varint(kVirtualizer, pr.get_varint(kVirtualizer));
    s.set_varint(kPreset, 3);
    pb::Msg &p = s.sub(kPost), &pp = pr.sub(kPost);
    for (int k : {4, 6, 10, 8}) p.set_varint(k, pp.get_varint(k));
    for (int k : {5, 7, 11, 9, 14}) p.set_float(k, pp.get_float(k));
    pb::Msg &e = s.sub(kEnvironment), &pe = pr.sub(kEnvironment);
    for (int k : {10, 11, 12, 13, 1}) e.set_varint(k, pe.get_varint(k));
    for (int k : {15, 16}) e.set_float(k, pe.get_float(k));
    auto walls = e.all(5), pwalls = pe.all(5);
    for (size_t i = 0; i < walls.size() && i < 6; i++) walls[i]->set_varint(1, i < pwalls.size() ? pwalls[i]->get_varint(1) : 0);
    s.remove(kChannels);
    pb::Msg &cs = s.sub(kChannels);
    for (pb::Msg *pc : pr.sub(kChannels).all(1)) {
        pb::Msg &psp = pc->sub(2);
        pb::Msg &c = cs.add(1);
        pb::Msg &sp = c.sub(2);
        float a = psp.get_float(1);
        sp.set_float(1, a);
        sp.set_float(2, psp.get_float(2));
        sp.set_float(3, psp.get_float(3));
        c.set_float(5, pc->get_float(5));
        c.set_float(6, pc->get_float(6));
        c.set_float(7, (float)((double)a + 180.0));
        c.set_float(8, pc->get_float(8));
    }
    p.set_varint(1, pp.get_varint(1));
    auto bands = p.all(2), pbands = pp.all(2);
    for (size_t i = 0; i < bands.size() && i < pbands.size(); i++) bands[i]->set_float(2, pbands[i]->get_float(2));
    return s.blob();
}

// Razer's SPATIAL OFF (research/RE_RAZER_APP.md 2.3, 4.4): the device's
// global EQ, bass boost and normalization switches go off (treble, vocal
// clarity and the levels are left alone), comm voice clarity goes off, and
// every app gets PRESET 0 of its own settings.
inline Blob spatial_off_device(const Blob &device) {
    pb::Msg d = pb::Msg::parse(device);
    if (d.find(8)) {
        pb::Msg &g = d.sub(8);
        for (int k : {1, 4, 8}) g.set_varint(k, 0);
    }
    return d.blob();
}

inline Blob spatial_off_comm(const Blob &comm) {
    pb::Msg c = pb::Msg::parse(comm);
    c.set_varint(2, 0);
    return c.blob();
}

}  // namespace openthx
