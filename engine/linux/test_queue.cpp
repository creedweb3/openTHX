// Offline check of the output queue's way back to the cushion
// (PwAudio::spare and over_cushion, docs/LINUX_PORT.md "Output delay"): a
// recorded stereo mix goes block by block through the worker's rule into
// the real output ring, while a copy of play()'s arithmetic (the cushion,
// the 200 ms trim, running short) takes a quantum at a time. No PipeWire
// connection, no THX, no sound.
//
//   test_queue <mix.f32> [extra_ms [quantum]]
//
// <mix.f32>: 48 kHz stereo float, what the engine's mixer puts out (a
// recording of the headphones' input will do). extra_ms (default 120):
// queued above the cushion at the start, as the queue is after it gained
// (0.5.5 reached 233 ms from stream to headphones). quantum: default 256.
//
// Passes (exit 0) when every block at or above -80 dB was queued, play()'s
// side never ran short and never trimmed, and, if the mix has 100 ms of
// silence in one piece, the queue is back at the cushion after it.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../core/util.h"
#include "pw_backend.h"

using namespace openthx;

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    Blob raw = read_file(argv[1]);
    const int extra_ms = argc > 2 ? atoi(argv[2]) : 120;
    const uint32_t quantum = argc > 3 ? (uint32_t)atoi(argv[3]) : 256;
    const size_t frames = raw.size() / sizeof(float) / 2;
    if (frames < (size_t)kRate || quantum < 16 || quantum > 8192) return 2;
    const float *mix = (const float *)raw.data();

    ThxHost host;  // never spawned
    PwAudio audio(host, ".");
    const size_t block = (size_t)kBlock * 2, cushion = (size_t)kBlock * 2 * PwAudio::kPrimeBlocks, want = (size_t)quantum * 2;
    // As after priming and a quantum played: the cushion, and what it gained.
    std::vector<float> zeros(block, 0.0f), scratch(want);
    for (size_t n = 0; n < PwAudio::kPrimeBlocks + (size_t)extra_ms / 10; n++) audio.out.push(zeros.data(), block);
    bool primed = true;

    size_t audible = 0, audible_queued = 0, left_out = 0, shorts = 0, trims = 0, full = 0;
    size_t silent_run = 0, longest_silence = 0, depth_after_silence = 0, high = 0, low = SIZE_MAX;
    float loudest_left_out = 0;
    size_t next_block = 0;  // frames of the mix the worker has had
    for (size_t t = 0; t + quantum <= frames; t += quantum) {
        // The data thread: play() without the ports.
        size_t have = audio.out.size();
        if (!primed && have >= want + cushion) primed = true;
        if (primed && have > want + (size_t)kBlock * 2 * 20) {
            audio.out.pop(nullptr, have - want - cushion);
            trims++;
        }
        size_t got = primed ? audio.out.pop(scratch.data(), want) : 0;
        if (primed && got < want) primed = false, shorts++;
        // over_cushion() reads the quantum play() stored; here the test stands in for it.
        audio.set_play_quantum_for_test(quantum);
        // The worker, woken by this cycle: every block the mixer has finished by now.
        for (; next_block + kBlock <= t + quantum; next_block += kBlock) {
            const float *b = mix + next_block * 2;
            float peak = 0;
            for (size_t k = 0; k < block; k++) peak = std::max(peak, fabsf(b[k]));
            const bool quiet = peak < 1e-4f;
            audible += !quiet;
            if (audio.spare(b, block)) {
                left_out++;
                loudest_left_out = std::max(loudest_left_out, peak);
            } else if (audio.out.push(b, block)) {
                audible_queued += !quiet;
            } else {
                full++;
            }
            silent_run = quiet ? silent_run + 1 : 0;
            if (silent_run >= 10) depth_after_silence = audio.out.size(), longest_silence = std::max(longest_silence, silent_run);
        }
        have = audio.out.size();
        high = std::max(high, have);
        low = std::min(low, have);
    }
    const double ms = 1000.0 / 2 / kRate;
    const size_t limit = (block / 2 * (PwAudio::kPrimeBlocks + 1) + quantum) * 2 + block;  // over_cushion()'s line, and the block that may just have gone in
    printf("mix: %.1f s, %zu blocks at or above -80 dB, longest silence %zu ms; quantum %u, %d ms above the cushion at the start\n",
           frames / (double)kRate, audible, longest_silence * 10, quantum, extra_ms);
    printf("left out: %zu blocks (%zu ms), the loudest at %.1f dB; audible blocks queued: %zu of %zu\n", left_out, left_out * 10,
           loudest_left_out > 0 ? 20 * log10(loudest_left_out) : -200.0, audible_queued, audible);
    printf("queue after a quantum's blocks: %.1f to %.1f ms; after the last silence of 100 ms or more: %.1f ms (cushion 80, limit %.1f)\n",
           low * ms, high * ms, depth_after_silence * ms, limit * ms);
    printf("play(): ran short %zu times, trimmed %zu times; ring full %zu times\n", shorts, trims, full);
    bool ok = audible_queued == audible && !shorts && !trims && !full && (!longest_silence || depth_after_silence <= limit) &&
              low >= cushion - block;
    printf("%s\n", ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}
