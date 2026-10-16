// Small portable helpers: files, paths, the clock, JSON and base64.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "thx_backend.h"

namespace openthx {

constexpr int kRate = 48000;
constexpr int kBlock = 480;  // 10 ms, the block size the audio engine gives the APO

#ifdef _WIN32
constexpr char kSep = '\\';
#else
constexpr char kSep = '/';
#endif

inline std::string join(const std::string &dir, const std::string &name) { return dir + kSep + name; }

Blob read_file(const std::string &path);
bool write_file(const std::string &path, const Blob &b);
std::vector<std::string> read_lines(const std::string &path);  // non-empty lines, without line ends
void make_dir(const std::string &path);

// Milliseconds on a monotonic clock (GetTickCount64 on Windows).
uint64_t now_ms();

// Case-insensitive ASCII order, as _stricmp.
bool less_nocase(const std::string &a, const std::string &b);

std::string json_escape(const std::string &s);
// Value of a top-level "key" in a flat JSON object: string contents or the raw
// token (number, true, false). Enough for the engine's own control messages.
std::string json_get(const std::string &msg, const std::string &key);

std::string base64_encode(const Blob &in);
Blob base64_decode(const std::string &in);

}  // namespace openthx
