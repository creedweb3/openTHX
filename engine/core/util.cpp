#include "util.h"

#include <cctype>
#include <cstdio>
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
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

std::string json_get(const std::string &msg, const std::string &key) {
    size_t k = msg.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t c = msg.find(':', k);
    if (c == std::string::npos) return "";
    size_t v = msg.find_first_not_of(" \t", c + 1);
    if (v == std::string::npos) return "";
    if (msg[v] == '"') {
        size_t e = msg.find('"', v + 1);
        return e == std::string::npos ? "" : msg.substr(v + 1, e - v - 1);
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

}  // namespace openthx
