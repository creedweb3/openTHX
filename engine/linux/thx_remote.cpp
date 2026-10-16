#include "thx_remote.h"

#include <fcntl.h>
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
    if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC)) return false;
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

int ThxHost::call(uint16_t type, uint16_t instance, const void *payload, uint32_t len, std::vector<uint8_t> &reply) {
    if (to_host_ < 0) return -1;
    FrameHeader h{kMagic, type, instance, ++seq_, len};
    buf_.resize(sizeof(h) + len);
    memcpy(buf_.data(), &h, sizeof(h));
    if (len) memcpy(buf_.data() + sizeof(h), payload, len);
    FrameHeader r;
    int32_t status = 0;
    if (!write_all(to_host_, buf_.data(), buf_.size()) || !read_all(from_host_, &r, sizeof(r)) || r.magic != kMagic ||
        r.type != (type | kReply) || r.seq != h.seq || r.len < 4 || !read_all(from_host_, &status, 4)) {
        fprintf(stderr, "openthx: THX host stopped answering\n");
        close(to_host_);
        to_host_ = -1;
        return -1;
    }
    reply.resize(r.len - 4);
    if (!reply.empty() && !read_all(from_host_, reply.data(), reply.size())) {
        close(to_host_);
        to_host_ = -1;
        return -1;
    }
    return status;
}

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
    std::vector<uint8_t> &r = reply_;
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
    if (loaded_) host_.call(DESTROY, id_, nullptr, 0, reply_);
}

bool ThxRemote::load() {
    loaded_ = host_.call(CREATE, id_, nullptr, 0, reply_) == 0;
    return loaded_;
}

void ThxRemote::set_settings(const Blob &stream, const Blob &device, const Blob &comm) {
    std::vector<uint8_t> p;
    for (const Blob *b : {&stream, &device, &comm}) {
        uint32_t n = (uint32_t)b->size();
        p.insert(p.end(), (uint8_t *)&n, (uint8_t *)&n + 4);
        p.insert(p.end(), b->begin(), b->end());
    }
    host_.call(SETTINGS, id_, p.data(), (uint32_t)p.size(), reply_);
}

bool ThxRemote::start(int in_channels, int frames) {
    uint32_t p[2] = {(uint32_t)in_channels, (uint32_t)frames};
    if (host_.call(START, id_, p, sizeof(p), reply_) || reply_.size() < 4) return false;
    memcpy(&start_ms, reply_.data(), 4);
    channels_ = in_channels;
    frames_ = frames;
    return true;
}

void ThxRemote::process(const float *in, float *out) {
    ThxRemote *self = this;
    if (!host_.process_batch(&self, &in, &out, 1)) memset(out, 0, (size_t)frames_ * 2 * sizeof(float));
}

void ThxRemote::stop() {
    host_.call(STOP, id_, nullptr, 0, reply_);
}

void ThxRemote::set_enabled(bool on) {
    uint8_t p = on ? 1 : 0;
    host_.call(ENABLE, id_, &p, 1, reply_);
}

}  // namespace openthx
