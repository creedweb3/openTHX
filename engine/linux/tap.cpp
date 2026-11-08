#include "tap.h"

#include <algorithm>
#include <cstring>

namespace openthx {

bool Ring::push(const float *p, size_t n) {
    size_t w = w_.load(std::memory_order_relaxed), cap = buf_.size();
    if (cap - (w - r_.load(std::memory_order_acquire)) < n) return false;
    size_t at = w % cap, first = std::min(n, cap - at);
    memcpy(&buf_[at], p, first * sizeof(float));
    memcpy(&buf_[0], p + first, (n - first) * sizeof(float));
    w_.store(w + n, std::memory_order_release);
    return true;
}

size_t Ring::pop(float *p, size_t n) {
    size_t r = r_.load(std::memory_order_relaxed), cap = buf_.size();
    n = std::min(n, w_.load(std::memory_order_acquire) - r);
    if (p) {
        size_t at = r % cap, first = std::min(n, cap - at);
        memcpy(p, &buf_[at], first * sizeof(float));
        memcpy(p + first, &buf_[0], (n - first) * sizeof(float));
    }
    r_.store(r + n, std::memory_order_release);
    return n;
}

void TapPipe::drain(int channels) {
    size_t n = tap->ring.size();
    n -= n % channels;
    if (!n) return;
    int r = (int)tap->rate.load(std::memory_order_relaxed);
    if (r > 0 && r != kRate && channels == kChannels) {
        resample(n / channels, r);
    } else {
        applied_ = kRate;  // back at 48 kHz: a later change starts the resamplers afresh
        size_t old = fifo.size();
        fifo.resize(old + n);
        tap->ring.pop(&fifo[old], n);
    }
    last_data = now_ms();
}

// The graph runs at another rate: its audio to 48 kHz blocks, as the macOS
// capture does (ca_backend.mm). In the worker, so the data thread only copies.
void TapPipe::resample(size_t frames, int r) {
    if (r != applied_) {
        for (auto &x : rs_) {
            x.init(std::max(r, 44100));  // cutoff just below the input's Nyquist
            x.normalize();               // unity gain, as the macOS capture: music near full scale does not clip
        }
        applied_ = r;
    }
    const float per_block = (float)kBlock * r / kRate;
    // The resampler's ring holds 4096 inputs: under a block plus its taps
    // are left after each pull, so a chunk fits beside them.
    const size_t chunk = std::min<size_t>(1024, ThxMfxResampler::kRing - (size_t)per_block - 4 * ThxMfxResampler::kTaps);
    in_.resize(chunk * kChannels);
    chan_in_.resize(chunk);
    chan_out_.resize(kBlock);
    while (frames) {
        size_t k = std::min(frames, chunk);
        tap->ring.pop(in_.data(), k * kChannels);
        frames -= k;
        for (int c = 0; c < kChannels; c++) {
            for (size_t f = 0; f < k; f++) chan_in_[f] = in_[f * kChannels + c];
            rs_[c].push(chan_in_.data(), (int)k);
        }
        // available() is counted at push: the blocks it holds now (keeping
        // the filter's taps), each block taking kBlock * r / 48000 inputs.
        const float have = (float)rs_[0].available() - ThxMfxResampler::kTaps;
        for (int blocks = have > 0 ? (int)(have / per_block) : 0; blocks > 0; blocks--) {
            size_t old = fifo.size();
            fifo.resize(old + (size_t)kBlock * kChannels);
            for (int c = 0; c < kChannels; c++) {
                rs_[c].pull(chan_out_.data(), kBlock, r, kRate);
                for (int f = 0; f < kBlock; f++) fifo[old + f * kChannels + c] = chan_out_[f];
            }
        }
    }
}

}  // namespace openthx
