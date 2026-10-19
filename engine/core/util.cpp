#include "util.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

namespace openthx {

Blob read_file(const std::string &path) {
    Blob data;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(data.data(), 1, data.size(), f);
    fclose(f);
    return data;
}

bool write_file(const std::string &path, const Blob &b) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fwrite(b.data(), 1, b.size(), f);
    fclose(f);
    return true;
}

std::vector<std::string> read_lines(const std::string &path) {
    std::vector<std::string> lines;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return lines;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (!l.empty()) lines.push_back(l);
    }
    fclose(f);
    return lines;
}

void make_dir(const std::string &path) {
    std::error_code ignored;
    std::filesystem::create_directory(path, ignored);
}

uint64_t now_ms() {
#ifdef _WIN32
    return GetTickCount64();
#else
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

bool less_nocase(const std::string &a, const std::string &b) {
    for (size_t i = 0;; i++) {
        int x = i < a.size() ? tolower((unsigned char)a[i]) : 0, y = i < b.size() ? tolower((unsigned char)b[i]) : 0;
        if (x != y || !x) return x < y;
    }
}

std::string json_escape(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20 || c == 0x7f) {  // control characters: the status is one line per message
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            out += esc;
        } else if (c < 0x80) {
            out += (char)c;
        } else {  // a UTF-8 sequence, or a stray byte that would break the decoder
            size_t n = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
            bool ok = n && i + n <= s.size();
            for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xc0) == 0x80;
            if (ok) {
                out.append(s, i, n);
                i += n - 1;
            } else {
                out += '?';
            }
        }
    }
    return out;
}

std::string safe_name(const std::string &s) {
    if (s.empty() || s == "." || s == ".." || s.size() > 255) return "";
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':' || c == '=' || strchr("<>\"|?*", c)) return "";
    // Windows device names (also with an extension: "NUL.stereo.pb" is NUL).
    std::string base = s.substr(0, s.find('.'));
    for (char &c : base) c = (char)tolower((unsigned char)c);
    static const char *devices[] = {"con", "prn", "aux", "nul"};
    for (const char *d : devices)
        if (base == d) return "";
    if (base.size() == 4 && (base.rfind("com", 0) == 0 || base.rfind("lpt", 0) == 0) && isdigit((unsigned char)base[3])) return "";
    return s;
}

std::string json_get(const std::string &msg, const std::string &key) {
    // The key: a quoted "key" followed by a colon (not the same text inside a value).
    const std::string quoted = "\"" + key + "\"";
    size_t v = std::string::npos;
    for (size_t k = msg.find(quoted); k != std::string::npos; k = msg.find(quoted, k + 1)) {
        size_t c = msg.find_first_not_of(" \t", k + quoted.size());
        if (c != std::string::npos && msg[c] == ':') {
            v = msg.find_first_not_of(" \t", c + 1);
            break;
        }
    }
    if (v == std::string::npos) return "";
    if (msg[v] == '"') {  // a string, with its escapes undone
        std::string out;
        for (size_t i = v + 1; i < msg.size(); i++) {
            char ch = msg[i];
            if (ch == '"') return out;
            if (ch != '\\') {
                out += ch;
                continue;
            }
            if (++i >= msg.size()) return "";
            switch (msg[i]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                if (i + 4 >= msg.size()) return "";
                unsigned cp = (unsigned)strtoul(msg.substr(i + 1, 4).c_str(), nullptr, 16);
                i += 4;
                if (cp < 0x80) {
                    out += (char)cp;
                } else if (cp < 0x800) {
                    out += (char)(0xC0 | cp >> 6);
                    out += (char)(0x80 | (cp & 0x3F));
                } else {
                    out += (char)(0xE0 | cp >> 12);
                    out += (char)(0x80 | (cp >> 6 & 0x3F));
                    out += (char)(0x80 | (cp & 0x3F));
                }
                break;
            }
            default: out += msg[i];  // \" \\ \/
            }
        }
        return "";  // unterminated
    }
    size_t e = msg.find_first_of(",} \t\r\n", v);
    return msg.substr(v, e - v);
}

std::string base64_encode(const Blob &in) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        uint32_t v = in[i] << 16 | (i + 1 < in.size() ? in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return out;
}

Blob base64_decode(const std::string &in) {
    Blob out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (d < 0) continue;
        v = v << 6 | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)(v >> bits));
        }
    }
    return out;
}

// "Headphones (Px7 S3 USB)" -> {"Headphones", "Px7 S3 USB"}; no parentheses -> {name, ""}.
static std::pair<std::string, std::string> split_device_name(const std::string &n) {
    size_t open = n.find(" (");
    if (open == std::string::npos) return {n, ""};
    size_t close = n.rfind(')');
    return {n.substr(0, open), n.substr(open + 2, close == std::string::npos || close < open ? std::string::npos : close - open - 2)};
}

std::string find_output(const std::vector<std::string> &outs, const std::string &want) {
    if (want.empty()) return "";
    for (auto &o : outs)
        if (o == want) return o;
    for (auto &o : outs)
        if (o.find(want) != std::string::npos) return o;
    return "";
}

std::string fallback_output(const std::vector<std::string> &outs, const std::string &want, const std::string &def) {
    auto prefix = [](const std::string &a, const std::string &b) { return a.rfind(b, 0) == 0 || b.rfind(a, 0) == 0; };
    auto w = split_device_name(want);
    for (auto &o : outs) {
        auto c = split_device_name(o);
        // Windows: same kind, one model a prefix of the other. Linux
        // ("Px7 S3", "Px7 S3 Analog Stereo"): one name a prefix of the other.
        bool same = !want.empty() && (w.second.empty() && c.second.empty() ? prefix(o, want)
                                                                             : !w.second.empty() && !c.second.empty() &&
                                                                                   c.first == w.first && prefix(c.second, w.second));
        if (same) return o;
    }
    for (auto &o : outs)
        if (o == def) return o;
    return outs.empty() ? "" : outs.front();
}

}  // namespace openthx
