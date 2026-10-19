// openthx-thxhost.exe: runs THX instances (ThxApo, unchanged) for the Linux
// engine. Started by the engine under Wine, it reads requests (core/thx_ipc.h)
// on stdin and writes replies on stdout until stdin closes. THX's messages and
// the trace go to stderr. docs/LINUX_PORT.md sections 1 and 2.
//
// Threads: the main thread ("othx-rt", raised to real time by the engine)
// reads every request and runs HELLO and PROCESS_BATCH; a setup thread
// ("othx-setup") runs the other requests in order, so a THX instance that
// starts (tens of ms) does not hold up the other apps' audio. THX's own
// threads are created on the setup thread and inherit its name.

#include "../core/thx_ipc.h"
#include "../thx_apo.h"
#include "../thx_mfx_resampler.h"

#include <windows.h>
#include <bcrypt.h>
#include <intrin.h>
#include <xmmintrin.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace openthx;
using namespace openthx::ipc;

namespace {

HANDLE in_pipe, out_pipe;

bool read_all(void *p, DWORD n) {
    while (n) {
        DWORD got = 0;
        if (!ReadFile(in_pipe, p, n, &got, nullptr) || !got) return false;
        p = (BYTE *)p + got;
        n -= got;
    }
    return true;
}

bool write_all(const void *p, DWORD n) {
    while (n) {
        DWORD put = 0;
        if (!WriteFile(out_pipe, p, n, &put, nullptr) || !put) return false;
        p = (const BYTE *)p + put;
        n -= put;
    }
    return true;
}

struct Instance {
    ThxApo apo;
    // Written by START on the setup thread, read by PROCESS_BATCH on the main one.
    std::atomic<int> channels{0}, frames{0};
};

constexpr uint32_t kMaxFrame = 16u << 20;  // a batch of every app's block is well under 1 MB

std::wstring dll_path = L"C:\\Windows\\System32\\RZTHXHPAPO.dll";
bool verbose = false;
std::map<uint16_t, std::unique_ptr<Instance>> instances;
std::mutex instances_lock, write_lock;

Instance *find(uint16_t id) {
    std::lock_guard<std::mutex> g(instances_lock);
    auto it = instances.find(id);
    return it == instances.end() ? nullptr : it->second.get();
}

// What the DLL will see: its hash, and the CPU and floating-point state
// that pick and shape Intel IPP's code path.
void hello(std::vector<uint8_t> &out) {
    uint8_t sha[32] = {};
    HANDLE f = CreateFileW(dll_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE h = nullptr;
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
        std::vector<uint8_t> buf(1 << 20);
        DWORD got = 0;
        while (ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr) && got) BCryptHashData(h, buf.data(), got, 0);
        BCryptFinishHash(h, sha, sizeof(sha), 0);
        BCryptDestroyHash(h);
        BCryptCloseAlgorithmProvider(alg, 0);
        CloseHandle(f);
    }
    int r1[4], r7[4];
    __cpuid(r1, 1);
    __cpuidex(r7, 7, 0);
    uint32_t xcr0 = 0, xcr0_hi = 0;
    if (r1[2] & (1 << 27)) __asm__ volatile("xgetbv" : "=a"(xcr0), "=d"(xcr0_hi) : "c"(0));  // OSXSAVE
    uint32_t info[4] = {_mm_getcsr(), (uint32_t)r1[2], (uint32_t)r7[1], xcr0};
    out.insert(out.end(), sha, sha + 32);
    out.insert(out.end(), (uint8_t *)info, (uint8_t *)info + sizeof(info));
}

Blob take_blob(const uint8_t *&p, const uint8_t *end) {
    uint32_t n = 0;
    if (end - p < 4) return {};
    memcpy(&n, p, 4);
    p += 4;
    if ((size_t)(end - p) < n) n = (uint32_t)(end - p);
    Blob b(p, p + n);
    p += n;
    return b;
}

// Run one request; append the reply payload after the status to `out`.
int32_t handle(const FrameHeader &h, const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
    Instance *inst = find(h.instance);
    switch (h.type) {
    case HELLO: {
        if (in.empty()) return 1;
        verbose = in[0] != 0;
        if (in.size() > 1) {
            int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)in.data() + 1, (int)in.size() - 1, nullptr, 0);
            dll_path.assign(n, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, (const char *)in.data() + 1, (int)in.size() - 1, &dll_path[0], n);
        }
        hello(out);
        // Load the DLL now, as the Windows engine does at start-up, so the
        // first app does not wait for it.
        ThxApo probe;
        probe.verbose = verbose;
        return probe.load(dll_path.c_str()) ? 0 : 2;
    }
    case CREATE: {
        if (inst) return 1;
        auto made = std::make_unique<Instance>();
        made->apo.verbose = verbose;
        made->apo.poll_ms = 1;  // START in about 9 ms instead of 25
        if (!made->apo.load(dll_path.c_str())) return 2;
        std::lock_guard<std::mutex> g(instances_lock);
        instances[h.instance] = std::move(made);
        return 0;
    }
    case DESTROY: {
        std::unique_ptr<Instance> gone;  // destroyed outside the lock
        std::lock_guard<std::mutex> g(instances_lock);
        auto it = instances.find(h.instance);
        if (it == instances.end()) return 1;
        gone.swap(it->second);
        instances.erase(it);
        return 0;
    }
    case SETTINGS: {
        if (!inst) return 1;
        const uint8_t *p = in.data(), *end = p + in.size();
        Blob stream = take_blob(p, end), device = take_blob(p, end), comm = take_blob(p, end);
        inst->apo.set_settings(stream, device, comm);
        return 0;
    }
    case ENABLE:
        if (!inst || in.empty()) return 1;
        inst->apo.set_enabled(in[0] != 0);
        return 0;
    case START: {
        uint32_t a[2];
        if (!inst || in.size() < sizeof(a)) return 1;
        memcpy(a, in.data(), sizeof(a));
        if (a[0] < 1 || a[0] > 8 || a[1] < 1 || a[1] > 4096) return 1;  // THX's channel and block limits
        DWORD t0 = GetTickCount();
        if (!inst->apo.start((int)a[0], (int)a[1])) return 2;
        inst->channels = (int)a[0];
        inst->frames = (int)a[1];
        uint32_t ms = GetTickCount() - t0;
        out.insert(out.end(), (uint8_t *)&ms, (uint8_t *)&ms + 4);
        return 0;
    }
    case STOP:
        if (!inst) return 1;
        inst->apo.stop();
        return 0;
    case PROCESS_BATCH: {
        const uint8_t *p = in.data(), *end = p + in.size();
        uint32_t n = 0;
        if (end - p < 4) return 1;
        memcpy(&n, p, 4);
        p += 4;
        out.insert(out.end(), (uint8_t *)&n, (uint8_t *)&n + 4);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t id = 0;
            if (end - p < 4) return 1;
            memcpy(&id, p, 4);
            p += 4;
            Instance *x = find((uint16_t)id);
            int frames = x ? x->frames.load() : 0, channels = x ? x->channels.load() : 0;  // channels is set before frames
            if (!frames) return 1;
            size_t in_bytes = (size_t)frames * channels * sizeof(float), out_bytes = (size_t)frames * 2 * sizeof(float);
            if ((size_t)(end - p) < in_bytes) return 1;
            size_t at = out.size();
            out.resize(at + 4 + out_bytes);
            memcpy(&out[at], &id, 4);
            x->apo.process((const float *)p, (float *)&out[at + 4]);  // ThxApo copies in and out, so alignment is free
            p += in_bytes;
        }
        return 0;
    }
    case MFX_TABLE: {
        uint32_t rate = 0;
        if (in.size() < 4) return 1;
        memcpy(&rate, in.data(), 4);
        std::vector<float> table(ThxMfxResampler::kTable);
        if (!thx_mfx_table_from_dll(LoadLibraryW(dll_path.c_str()), (int)rate, table.data())) return 1;
        out.insert(out.end(), (uint8_t *)table.data(), (uint8_t *)(table.data() + table.size()));
        return 0;
    }
    }
    return 1;
}

void reply(const FrameHeader &h, int32_t status, std::vector<uint8_t> &out) {
    if (status) out.resize(sizeof(FrameHeader) + 4);
    FrameHeader r{kMagic, (uint16_t)(h.type | kReply), h.instance, h.seq, (uint32_t)(out.size() - sizeof(FrameHeader))};
    memcpy(out.data(), &r, sizeof(r));
    memcpy(out.data() + sizeof(r), &status, 4);
    std::lock_guard<std::mutex> g(write_lock);
    write_all(out.data(), (DWORD)out.size());
}

// The setup thread's requests, in the order they came.
struct Job {
    FrameHeader h;
    std::vector<uint8_t> in;
};
std::deque<Job> jobs;
std::mutex jobs_lock;
std::condition_variable jobs_ready;
bool done = false;

void setup_thread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadDescription(GetCurrentThread(), L"othx-setup");
    std::vector<uint8_t> out;
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> g(jobs_lock);
            jobs_ready.wait(g, [] { return done || !jobs.empty(); });
            if (jobs.empty()) return;
            j = std::move(jobs.front());
            jobs.pop_front();
        }
        out.assign(sizeof(FrameHeader) + 4, 0);
        reply(j.h, handle(j.h, j.in, out), out);
    }
}

}  // namespace

int main() {
    in_pipe = GetStdHandle(STD_INPUT_HANDLE);
    out_pipe = GetStdHandle(STD_OUTPUT_HANDLE);
    // Keep stdout for the protocol: anything else that writes to it (the
    // DLL's own CRT is set up when it loads) goes to stderr.
    SetStdHandle(STD_OUTPUT_HANDLE, GetStdHandle(STD_ERROR_HANDLE));
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::thread setup(setup_thread);

    FrameHeader h;
    std::vector<uint8_t> in, out;
    while (read_all(&h, sizeof(h)) && h.magic == kMagic) {
        if (h.len > kMaxFrame) break;  // no real request is near this: a broken stream
        in.resize(h.len);
        if (h.len && !read_all(in.data(), h.len)) break;
        if (h.type != HELLO && h.type != PROCESS_BATCH) {
            std::lock_guard<std::mutex> g(jobs_lock);
            jobs.push_back({h, in});
            jobs_ready.notify_one();
            continue;
        }
        out.assign(sizeof(FrameHeader) + 4, 0);
        reply(h, handle(h, in, out), out);
        // Named after HELLO's DLL load, so only this thread has the name
        // the engine raises to real time.
        if (h.type == HELLO) SetThreadDescription(GetCurrentThread(), L"othx-rt");
    }
    {
        std::lock_guard<std::mutex> g(jobs_lock);
        done = true;
        jobs_ready.notify_one();
    }
    setup.join();
    instances.clear();
    return 0;
}
