// Wire format between the engine (ThxRemote) and the Wine-hosted THX process
// (openthx-thxhost.exe), docs/LINUX_PORT.md section 2. Both ends are x86-64,
// so fields are little-endian and copied as they are.
//
// Every message is a FrameHeader and `len` payload bytes. The engine sends a
// request and waits for its reply before the next one; a reply has the
// request's type with kReply set, the same seq, and starts with an int32
// status (0 = ok).
#pragma once

#include <cstdint>

namespace openthx::ipc {

constexpr uint32_t kMagic = 'OTHX';
constexpr uint16_t kReply = 0x8000;

struct FrameHeader {
    uint32_t magic;
    uint16_t type;
    uint16_t instance;  // the THX instance a request is for (not used by HELLO and PROCESS_BATCH)
    uint32_t seq;
    uint32_t len;
};
static_assert(sizeof(FrameHeader) == 16, "packed header");

enum Type : uint16_t {
    // u8 verbose, DLL path (UTF-8, Windows path, rest of the payload).
    // Reply: 32-byte SHA-256 of the DLL, u32 MXCSR, u32 cpuid(1).ecx,
    // u32 cpuid(7).ebx, u32 XCR0 (low half).
    HELLO = 1,
    CREATE = 2,    // load a new instance; reply: status
    DESTROY = 3,   // reply: status
    SETTINGS = 4,  // 3 x (u32 len, bytes): stream, device, comm
    ENABLE = 5,    // u8 on
    START = 6,     // u32 channels, u32 frames; reply: status, u32 ms
    STOP = 7,
    // u32 n, n x (u32 instance, frames x channels f32 of that instance).
    // Reply: status, u32 n, n x (u32 instance, frames x 2 f32).
    PROCESS_BATCH = 8,
    // u32 rate (48000). Reply: status (1: another DLL build), 8192 f32: the
    // MFX resampler's coefficients as the DLL builds them (Mode B).
    MFX_TABLE = 9,
};

}  // namespace openthx::ipc
