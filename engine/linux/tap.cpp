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
    size_t old = fifo.size();
    fifo.resize(old + n);
    tap->ring.pop(&fifo[old], n);
    last_data = now_ms();
}

}  // namespace openthx
