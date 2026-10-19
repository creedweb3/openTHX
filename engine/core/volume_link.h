// openTHX's volume without touching the sound. The mix always plays at full
// level (bit-exact with THX's output), and the headphones' own volume is set
// to the headphones' bar times openTHX's bar, as real THX leaves the samples
// alone and lets the headphones' volume do the work. The two bars stay
// independent: moving one never moves the other.
//
// Volumes are as the system's sliders show them (0..1). A change of the
// headphones' volume made outside openTHX (volume keys, sound menu) moves the
// headphones' bar: volume / openTHX's.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace openthx {

struct VolumeLink {
    float bar = -1;   // the headphones' bar; -1 until first seen
    float seen = -1;  // the headphones' volume as last set or seen
    uint64_t sent_at = 0;

    bool active() const { return bar >= 0; }
    void reset() { bar = -1; }

    // `hw`: the headphones' volume now (not counting mute), `out`: openTHX's
    // (0 when muted). Returns the volume to set the headphones to, or -1.
    float update(float hw, float out, uint64_t now_ms) {
        if (bar < 0) {  // first look: the bars as they are, nothing changes
            bar = out > 0.001f ? std::min(1.0f, hw / out) : hw;
            seen = hw;
        } else if (fabsf(hw - seen) > 0.002f) {
            if (now_ms - sent_at < 1000) return -1;  // our last change is still on its way
            if (out > 0.001f) bar = std::min(1.0f, hw / out);  // changed outside openTHX
            seen = hw;
        }
        float want = bar * out;
        if (fabsf(want - hw) <= 0.002f) return -1;
        seen = want;
        sent_at = now_ms;
        return want;
    }
};

}  // namespace openthx
