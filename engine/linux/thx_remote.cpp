#include "thx_remote.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

extern char **environ;

namespace openthx {

using namespace ipc;

namespace {

bool write_all(int fd, const void *p, size_t n) {
    while (n) {
        ssize_t put = write(fd, p, n);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        p = (const uint8_t *)p + put;
        n -= (size_t)put;
    }
    return true;
}

bool read_all(int fd, void *p, size_t n) {
    while (n) {
        ssize_t got = read(fd, p, n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        p = (uint8_t *)p + got;
        n -= (size_t)got;
    }
    return true;
}

}  // namespace

ThxHost::~ThxHost() {
    if (to_host_ >= 0) close(to_host_);
    if (from_host_ >= 0) close(from_host_);
    if (pid_ > 0) waitpid(pid_, nullptr, 0);
}

bool ThxHost::spawn(const std::vector<std::string> &argv, const std::string &dll, bool verbose) {
    int in[2], out[2];
    auto cloexec_pipe = [](int fd[2]) {  // pipe2 is Linux only; macOS gets pipe + FD_CLOEXEC
#ifdef __linux__
        return pipe2(fd, O_CLOEXEC);
#else
        if (pipe(fd)) return -1;
        fcntl(fd[0], F_SETFD, FD_CLOEXEC);
        fcntl(fd[1], F_SETFD, FD_CLOEXEC);
        return 0;
#endif
    };
    if (cloexec_pipe(in) || cloexec_pipe(out)) return false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    std::vector<char *> args;
    for (const std::string &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    int err = posix_spawnp(&pid_, args[0], &fa, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(in[0]);
    close(out[1]);
    to_host_ = in[1];
    from_host_ = out[0];
    if (err) {
        fprintf(stderr, "openthx: cannot start %s (%s)\n", args[0], strerror(err));
        pid_ = -1;
        return false;
    }
    signal(SIGPIPE, SIG_IGN);  // a dead host shows up as a failed call instead

    std::string p = (verbose ? "\1" : std::string(1, '\0')) + dll;
    std::vector<uint8_t> r;
    if (call(HELLO, 0, p.data(), (uint32_t)p.size(), r) || r.size() < 48) return false;
    memcpy(dll_sha256, r.data(), 32);
    memcpy(&mxcsr, &r[32], 4);
    memcpy(&cpuid1_ecx, &r[36], 4);
    memcpy(&cpuid7_ebx, &r[40], 4);
    memcpy(&xcr0, &r[44], 4);
    return true;
}

void ThxHost::lost() {
    if (to_host_ < 0) return;
    fprintf(stderr, "openthx: THX host stopped answering\n");
    close(to_host_);
    to_host_ = -1;
}

bool ThxHost::send(uint16_t type, uint16_t instance, const void *payload, uint32_t len) {
    if (to_host_ < 0) return false;
    FrameHeader h{kMagic, type, instance, ++seq_, len};
    buf_.resize(sizeof(h) + len);
    memcpy(buf_.data(), &h, sizeof(h));
    if (len) memcpy(buf_.data() + sizeof(h), payload, len);
    if (write_all(to_host_, buf_.data(), buf_.size())) return true;
    lost();
    return false;
}

bool ThxHost::read_reply() {
    FrameHeader r;
    int32_t status = 0;
    // A reply is at most every app's block (well under 1 MB); anything far
    // larger is a broken stream, not something to allocate.
    if (to_host_ < 0 || !read_all(from_host_, &r, sizeof(r)) || r.magic != kMagic || r.len < 4 || r.len > (16u << 20) ||
        !read_all(from_host_, &status, 4))
        return false;
    reply_.resize(r.len - 4);
    if (!reply_.empty() && !read_all(from_host_, reply_.data(), reply_.size())) return false;
    last_ = r;
    last_status_ = status;
    auto it = pending_.find(r.seq);
    if (it == pending_.end()) return true;
    FrameHeader req = it->second;
    pending_.erase(it);
    if (status) fprintf(stderr, "openthx: THX host: request %u for instance %u failed (%d)\n", req.type, req.instance, status);
    if (req.type == START) {
        if (!status && reply_.size() >= 4) memcpy(&started_[req.instance], reply_.data(), 4);
        else start_failed_[req.instance] = true;
    }
    return true;
}

int ThxHost::call(uint16_t type, uint16_t instance, const void *payload, uint32_t len, std::vector<uint8_t> &reply) {
    if (!send(type, instance, payload, len)) return -1;
    uint32_t seq = seq_;
    do {
        if (!read_reply()) {
            lost();
            return -1;
        }
    } while (last_.seq != seq);  // replies to async requests come in between
    if (last_.type != (type | kReply)) {
        lost();
        return -1;
    }
    reply.swap(reply_);
    return last_status_;
}

bool ThxHost::mfx_table(int rate, std::vector<float> &table) {
    uint32_t r = (uint32_t)rate;
    std::vector<uint8_t> reply;
    if (call(MFX_TABLE, 0, &r, 4, reply) || reply.size() != 8192 * sizeof(float)) return false;
    table.resize(8192);
    memcpy(table.data(), reply.data(), reply.size());
    return true;
}

bool ThxHost::request(uint16_t type, uint16_t instance, const void *payload, uint32_t len) {
    if (!async) {
        std::vector<uint8_t> r;
        return call(type, instance, payload, len, r) == 0;
    }
    if (!send(type, instance, payload, len)) return false;
    pending_[seq_] = FrameHeader{kMagic, type, instance, seq_, len};
    return true;
}

void ThxHost::poll() {
    pollfd p{from_host_, POLLIN, 0};
    while (to_host_ >= 0 && !pending_.empty() && ::poll(&p, 1, 0) > 0)
        if (!read_reply()) lost();
}

bool ThxHost::started(uint16_t instance, uint32_t &ms) const {
    auto it = started_.find(instance);
    if (it == started_.end()) return false;
    ms = it->second;
    return true;
}

bool ThxHost::start_failed(uint16_t instance) const { return start_failed_.count(instance) != 0; }

bool ThxHost::process_batch(ThxRemote *const *thx, const float *const *in, float *const *out, int n) {
    size_t len = 4;
    for (int i = 0; i < n; i++) len += 4 + (size_t)thx[i]->frames() * thx[i]->channels() * sizeof(float);
    std::vector<uint8_t> &p = batch_;
    p.resize(len);
    uint32_t count = (uint32_t)n;
    memcpy(p.data(), &count, 4);
    size_t at = 4;
    for (int i = 0; i < n; i++) {
        uint32_t id = thx[i]->id();
        size_t bytes = (size_t)thx[i]->frames() * thx[i]->channels() * sizeof(float);
        memcpy(&p[at], &id, 4);
        memcpy(&p[at + 4], in[i], bytes);
        at += 4 + bytes;
    }
    std::vector<uint8_t> &r = batch_reply_;
    if (call(PROCESS_BATCH, 0, p.data(), (uint32_t)len, r)) return false;
    at = 4;
    for (int i = 0; i < n; i++) {
        size_t bytes = (size_t)thx[i]->frames() * 2 * sizeof(float);
        if (r.size() < at + 4 + bytes) return false;
        memcpy(out[i], &r[at + 4], bytes);
        at += 4 + bytes;
    }
    return true;
}

ThxRemote::~ThxRemote() {
    if (loaded_) host_.request(DESTROY, id_, nullptr, 0);
}

bool ThxRemote::load() {
    loaded_ = host_.request(CREATE, id_, nullptr, 0);
    return loaded_;
}

void ThxRemote::set_settings(const Blob &stream, const Blob &device, const Blob &comm) {
    std::vector<uint8_t> p;
    for (const Blob *b : {&stream, &device, &comm}) {
        uint32_t n = (uint32_t)b->size();
        p.insert(p.end(), (uint8_t *)&n, (uint8_t *)&n + 4);
        p.insert(p.end(), b->begin(), b->end());
    }
    host_.request(SETTINGS, id_, p.data(), (uint32_t)p.size());
}

bool ThxRemote::start(int in_channels, int frames) {
    uint32_t p[2] = {(uint32_t)in_channels, (uint32_t)frames};
    channels_ = in_channels;
    frames_ = frames;
    if (host_.async) return host_.request(START, id_, p, sizeof(p));
    if (host_.call(START, id_, p, sizeof(p), reply_) || reply_.size() < 4) return false;
    memcpy(&start_ms, reply_.data(), 4);
    ready_ = true;
    return true;
}

void ThxRemote::process(const float *in, float *out) {
    size_t n = (size_t)frames_ * channels_;
    if (force_wait_ < 0) force_wait_ = getenv("OPENTHX_WAIT_BLOCKS") ? atoi(getenv("OPENTHX_WAIT_BLOCKS")) : 0;
    if (force_wait_ > 0) {  // tests: a long start, with these blocks waiting
        force_wait_--;
        waiting_.insert(waiting_.end(), in, in + n);
        memset(out, 0, (size_t)frames_ * 2 * sizeof(float));
        return;
    }
    if (!ready_ && !failed_) {
        host_.poll();
        ready_ = host_.started(id_, start_ms);
        failed_ = host_.start_failed(id_);
        if (ready_ || failed_)
            fprintf(stderr, "openthx: THX instance %u %s after %u ms, %zu blocks waited\n", id_, ready_ ? "started" : "did not start",
                    start_ms, waiting_.size() / n);
    }
    if (!ready_ || !waiting_.empty()) waiting_.insert(waiting_.end(), in, in + n);
    if (!ready_) {
        if (failed_) waiting_.clear();
        memset(out, 0, (size_t)frames_ * 2 * sizeof(float));
        return;
    }
    const float *block = waiting_.empty() ? in : waiting_.data();
    ThxRemote *self = this;
    if (!host_.process_batch(&self, &block, &out, 1)) memset(out, 0, (size_t)frames_ * 2 * sizeof(float));
    if (!waiting_.empty()) waiting_.erase(waiting_.begin(), waiting_.begin() + n);
}

bool ThxRemote::ready() {
    if (!ready_ && !failed_ && loaded_) {
        host_.poll();
        ready_ = host_.started(id_, start_ms);
        failed_ = host_.start_failed(id_);
    }
    return ready_;
}

bool ThxRemote::failed() {
    ready();
    return failed_;
}

void ThxRemote::stop() { host_.request(STOP, id_, nullptr, 0); }

void ThxRemote::set_enabled(bool on) {
    uint8_t p = on ? 1 : 0;
    host_.request(ENABLE, id_, &p, 1);
}

}  // namespace openthx
