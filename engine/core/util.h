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
// A name that is safe as a file name part and as a line of apps.txt: no
// path separators, drive colons, '=', control characters, and not "." or
// "..". Returns "" when the name is not.
std::string safe_name(const std::string &s);
// Value of a top-level "key" in a flat JSON object: string contents or the raw
// token (number, true, false). Enough for the engine's own control messages.
std::string json_get(const std::string &msg, const std::string &key);

// Output devices by name (Windows: friendly names, Linux: sink descriptions).
// The device the user picked, when it is in `outs`: exact name, else the
// first that contains it (output.txt and --out may hold part of a name).
std::string find_output(const std::vector<std::string> &outs, const std::string &want);
// Where to play while the device picked is missing: another entry of the
// same headphones ("Headphones (Px7 S3)" over Bluetooth, "Headphones (Px7 S3
// USB)" over USB), else the system's default output when it is in `outs`,
// else the first device; "" when there is none.
std::string fallback_output(const std::vector<std::string> &outs, const std::string &want, const std::string &def);

std::string base64_encode(const Blob &in);
Blob base64_decode(const std::string &in);

}  // namespace openthx
