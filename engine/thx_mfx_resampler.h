// Reimplementation of the THX Spatial MFX resampler (RZTHXHPAPO.dll 21.13.12.850:
// init 0x180187fa0, push 0x180187e80, pull 0x1801880b0). One instance per channel.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

class ThxMfxResampler {
public:
    static constexpr int kPhases = 1024;
    static constexpr int kTaps = 8;
    static constexpr int kTable = kPhases * kTaps;  // 8192
    static constexpr int kRing = 4096;
    static constexpr uint32_t kRingMask = kRing - 1;
    static constexpr uint32_t kPosMask = 0x0FFFFFFF;  // 16.16 position wraps at 4096 samples

    // rate: THX endpoint rate (48000). table: optional 8192 coefficients taken from
    // the DLL (bit-exact); without it the formula is used (window differs by 1 ulp).
    void init(int rate, const float *table = nullptr) {
        table_.assign(kTable, 0.0f);
        if (table) {
            memcpy(table_.data(), table, sizeof(float) * kTable);
        } else {
            const float inv = 1.0f / (float)rate;
            const float phase_scale = (inv / (float)kPhases) * 3.14159274f;
            const float cut_scale = inv * 40000.0f;  // 20 kHz cutoff
            const float fr = (float)rate;
            for (int j = 0, i = -kTable / 2; j < kTable; ++j, ++i) {
                float x = (float)i * phase_scale;
                x = x * fr;
                x = x * cut_scale;
                table_[j] = (x == 0.0f) ? 1.0f : sinf(x) / x;
            }
            for (int n = 0; n < kTable; ++n) {
                float w = (n == kTable - 1) ? 0.0f
                        : (1.0f - cosf(((float)n * 6.28318548f) / (float)(kTable - 1))) * 0.5f;
                table_[n] *= w;
            }
        }
        ring_.assign(kRing, 0.0f);
        read_pos_ = (float)(kRing - kTaps / 2 - 1);  // 4091
        write_ = 0;
        avail_ = 0;
    }

    void push(const float *in, int n) {
        for (int k = 0; k < n; ++k) {
            ring_[write_] = in[k];
            write_ = (write_ + 1) & kRingMask;
        }
        float w = (float)write_;
        if (w <= read_pos_) w = (float)(uint32_t)(kRingMask + write_);  // sic: 4095
        avail_ = (uint32_t)(int64_t)(w - read_pos_);
    }

    // Unity gain at DC for every phase. THX's own table (above) is kept as
    // it is, for a bit-exact output; this is for other uses, such as the
    // macOS capture's resampling up to 48 kHz, where the table's cutoff
    // gives each phase a gain of about +0.9 dB (music near full scale clips).
    void normalize() {
        for (int p = 0; p < kPhases; ++p) {
            float sum = 0.0f;
            for (int t = 0; t < kTaps; ++t) sum += table_[p + t * kPhases];
            if (sum > 0.0f)
                for (int t = 0; t < kTaps; ++t) table_[p + t * kPhases] /= sum;
        }
    }

    uint32_t available() const { return avail_; }  // input samples ready to read

    void pull(float *out, int n, int in_rate, int out_rate) {
        uint32_t pos = (uint32_t)(int64_t)(read_pos_ * 65536.0f);
        const float need = ((float)in_rate / (float)out_rate) * (float)n;
        const uint32_t step = (uint32_t)(int64_t)((need / (float)n) * 65536.0f);
        if (avail_ < (uint32_t)(int32_t)need) {  // underflow: silence, state unchanged
            for (int k = 0; k < n; ++k) out[k] = 0.0f;
            return;
        }
        for (int k = 0; k < n; ++k) {
            const uint32_t p = pos + 32;  // half a phase step: nearest phase
            const uint32_t idx = p >> 16;
            const int phase = kPhases - (int)((p & 0xFFFF) >> 6) - 1;
            float acc = 0.0f;
            for (int t = 0; t < kTaps; ++t)
                acc = ring_[(idx + t) & kRingMask] * table_[phase + t * kPhases] + acc;
            out[k] = acc;
            pos = (pos + step) & kPosMask;
        }
        read_pos_ = (float)(int64_t)pos * (1.0f / 65536.0f);
    }

private:
    std::vector<float> table_, ring_;
    float read_pos_ = 0.0f;
    uint32_t write_ = 0, avail_ = 0;
};

#ifdef _WIN32  // the Linux engine gets the table from the Wine host (core/thx_ipc.h MFX_TABLE)
#include <windows.h>

// Has the installed DLL build its own coefficient table, so the output is
// bit-exact. Returns false if the DLL build differs; then use init(rate)
// without a table (the window differs by 1 ulp in some entries).
static bool thx_mfx_table_from_dll(HMODULE mod, int rate, float *out /*8192*/) {
    static const BYTE sig[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20,
                               0x8b, 0xda, 0xc7, 0x41, 0x0c, 0x00, 0x04, 0x00, 0x00};
    if (!mod) return false;
    BYTE *init = (BYTE *)mod + 0x187fa0;     // FUN_180187fa0(obj, rate)
    BYTE *destroy = (BYTE *)mod + 0x187920;  // FUN_180187920(obj): frees ring and table
    if (memcmp(init, sig, sizeof(sig)) != 0) return false;
    alignas(16) BYTE obj[0x48] = {};
    ((void (*)(void *, int))init)(obj, rate);
    memcpy(out, *(float **)(obj + 0x18), sizeof(float) * 8192);
    ((void (*)(void *))destroy)(obj);
    return true;
}
#endif
