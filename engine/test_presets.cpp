// Checks razer_presets.h against the blobs Razer's app stored in the
// registry: THX Spatial Audio apps, and games in a game mode.
//   test_presets [profiles dir]
#include "core/razer_presets.h"

#include <windows.h>

#include <cstdio>
#include <string>

using namespace openthx;

static Blob read_file(const std::string &path) {
    Blob b;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        int c;
        while ((c = fgetc(f)) != EOF) b.push_back((uint8_t)c);
        fclose(f);
    }
    return b;
}

// Razer's service stores each value with twice its length (the message,
// then as many bytes of heap memory): keep the first half.
static Blob razer_app(const wchar_t *exe) {
    DWORD size = 0;
    const wchar_t *key = L"Software\\RAZER\\THX Spatial\\Settings\\Apps";
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, exe, RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS) return {};
    Blob b(size);
    RegGetValueW(HKEY_LOCAL_MACHINE, key, exe, RRF_RT_REG_BINARY, nullptr, b.data(), &size);
    b.resize(size / 2);
    return b;
}

// `built` with field 8 (global settings, a snapshot Razer never refreshes in
// app blobs) taken from `stored`.
static Blob with_stored_globals(const Blob &built, const Blob &stored) {
    pb::Msg b = pb::Msg::parse(built), s = pb::Msg::parse(stored);
    b.remove(8);
    for (auto &x : s.f)
        if (x.num == 8) b.f.push_back(x);
    return b.blob();
}

static int check(const char *what, const Blob &built, const Blob &stored) {
    size_t diff = 0, first = (size_t)-1;
    for (size_t i = 0; i < std::max(built.size(), stored.size()); i++)
        if (i >= built.size() || i >= stored.size() || built[i] != stored[i]) {
            diff++;
            if (first == (size_t)-1) first = i;
        }
    if (!diff) printf("%-34s identical (%zu bytes)\n", what, built.size());
    else printf("%-34s DIFFERS: %zu vs %zu bytes, %zu bytes differ, first at %zu\n", what, built.size(), stored.size(), diff, first);
    return diff ? 1 : 0;
}

int main(int argc, char **argv) {
    std::string dir = argc > 1 ? argv[1] : "..\\profiles";
    Blob device = read_file(dir + "\\device.pb");
    if (device.empty()) {
        fprintf(stderr, "no %s\\device.pb\n", dir.c_str());
        return 2;
    }
    int bad = 0;
    Blob spatial = razer_gaming(device);
    for (const wchar_t *app : {L"Spotify.exe", L"TIDALPlayer.exe", L"brave.exe", L"vlc.exe"}) {
        Blob stored = razer_app(app);
        if (stored.empty()) continue;
        char name[64];
        snprintf(name, sizeof(name), "GAMING(device) vs %ls", app);
        bad += check(name, with_stored_globals(spatial, stored), stored);
    }
    struct Game {
        const wchar_t *exe;
        const char *preset;
    };
    for (Game g : {Game{L"RDR2.exe", "RedDeadRedemption_IMM"}, Game{L"RainbowSix.exe", "Rainbow6_IMM"}}) {
        Blob stored = razer_app(g.exe), preset = read_file(dir + "\\" + g.preset + ".pb");
        if (stored.empty() || preset.empty()) continue;
        char name[96];
        snprintf(name, sizeof(name), "CUSTOM(spatial) vs %ls", g.exe);
        int a = check(name, with_stored_globals(razer_custom(spatial, preset), stored), stored);
        snprintf(name, sizeof(name), "CUSTOM(device) vs %ls", g.exe);
        int b = check(name, with_stored_globals(razer_custom(device, preset), stored), stored);
        bad += a && b;
    }
    return bad;
}
