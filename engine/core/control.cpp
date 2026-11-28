#include "control.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <chrono>
#include <thread>
#include <vector>

#include "util.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <sddl.h>
constexpr int kSendFlags = 0;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;  // macOS: SO_NOSIGPIPE on the socket instead (below)
#endif
inline int closesocket(SOCKET s) { return close(s); }
#endif

namespace openthx {

namespace {

// Compares in the same time whatever the first difference (no timing hint).
bool same_secret(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < a.size(); i++) diff |= (unsigned char)a[i] ^ (unsigned char)b[i];
    return diff == 0;
}

// The token file, readable by this user only. Windows: a fresh file whose
// access list names only its owner and SYSTEM (a portable install's folder
// often lets every user read). Elsewhere: created 0600 under a new name,
// never through a link someone left there, then moved into place.
bool write_private(const std::string &path, const std::string &data) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
    DeleteFileW(w.c_str());
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1,
                                                              &sa.lpSecurityDescriptor, nullptr))
        return false;
    HANDLE f = CreateFileW(w.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    LocalFree(sa.lpSecurityDescriptor);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &wrote, nullptr) && wrote == data.size();
    CloseHandle(f);
    return ok;
#else
    std::string tmp = path + ".new";
    unlink(tmp.c_str());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, data.data(), data.size()) == (ssize_t)data.size();
    close(fd);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
#endif
}

}  // namespace

std::string status_json(State &st) {
    std::lock_guard<std::mutex> g(st.lock);
    char nums[512];
    auto num = [](float v) { return std::isfinite(v) ? v : 0.0f; };  // JSON has no nan or inf
    snprintf(nums, sizeof(nums),
             "\"in_peak\":%.4f,\"out_peak\":%.4f,\"gain\":%.4f,\"underruns\":%u,\"glitches\":%u,"
             "\"hp_peak\":%.4f,\"hp_rms_db\":%.2f,\"hp_volume\":%.4f,\"hp_volume_db\":%.2f,\"app_volume\":%.4f,\"out_volume\":%.4f",
             num(st.in_peak), num(st.out_peak), num(st.gain), st.underruns, st.glitches, num(st.hp_peak), num(st.hp_rms_db), num(st.hp_volume),
             num(st.hp_volume_db), num(st.app_volume), num(st.out_volume));
    std::string profiles, apps, outputs;
    for (auto &o : st.outputs) outputs += (outputs.empty() ? "\"" : ",\"") + json_escape(o) + "\"";
    for (auto &p : st.profiles) profiles += (profiles.empty() ? "\"" : ",\"") + json_escape(p) + "\"";
    // Razer's list: system streams hidden, display-name overrides, active
    // apps first then by name, at most 50.
    static const char *const hidden[] = {"Shell", "Bootstrapper", "Service", "Razer Synapse 3", "Razer AppEngine",
                                         "Windows Audio Device Graph Isolation", "ChromaVisualizer", "Riot Client"};
    static const std::map<std::string, std::string> renamed = {
        {"DOOMEternalx64vk.exe", "DOOM Eternal"}, {"re3.exe", "Resident Evil 3"}, {"ShooterGame.exe", "Ark: Survival Evolved"}};
    struct Row {
        std::string exe, title;
        bool active;
    };
    std::vector<Row> rows;
    for (auto &a : st.known_apps) {
        auto t = st.app_titles.find(a);
        std::string title = t != st.app_titles.end() && !t->second.empty() ? t->second : a.substr(0, a.rfind(".exe") == a.size() - 4 ? a.size() - 4 : a.size());
        if (renamed.count(a)) title = renamed.at(a);
        bool skip = false;
        for (const char *h : hidden) skip = skip || title.find(h) != std::string::npos || a.find(h) != std::string::npos;
        if (!skip) rows.push_back({a, title, std::find(st.active_apps.begin(), st.active_apps.end(), a) != st.active_apps.end()});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) {
        if (x.active != y.active) return x.active;
        return less_nocase(x.title, y.title);
    });
    if (rows.size() > 50) rows.resize(50);
    for (auto &row : rows) {
        const std::string &a = row.exe;
        auto g = st.games.find(a);
        std::string modes = "\"stereo\",\"spatial\"";
        if (g != st.games.end() && !g->second.imm.empty()) modes += ",\"IMM\"";
        if (g != st.games.end() && !g->second.com.empty()) modes += ",\"COM\"";
        char peak[32];
        auto k = st.app_peaks.find(a);
        snprintf(peak, sizeof(peak), "%.4f", k == st.app_peaks.end() ? 0.0f : k->second);
        auto cs = st.capture_state.find(a);
        std::string capture = cs == st.capture_state.end() ? "ok" : cs->second;
        char volume[32] = "";  // the app's own volume, while it plays
        auto av = st.app_volumes.find(a);
        if (av != st.app_volumes.end()) snprintf(volume, sizeof(volume), ",\"volume\":%.4f", num(av->second));
        apps += std::string(apps.empty() ? "" : ",") + "{\"name\":\"" + json_escape(a) + "\",\"capture\":\"" + capture + "\",\"title\":\"" +
                json_escape(row.title) + "\",\"active\":" + (row.active ? "true" : "false") + ",\"peak\":" + peak + volume + ",\"mode\":\"" +
                effective_mode(st, a) + "\",\"game\":\"" + json_escape(g == st.games.end() ? "" : g->second.name) +
                "\",\"modes\":[" + modes + "]}";
    }
    return "{\"type\":\"status\",\"profile\":\"" + json_escape(st.profile) + "\",\"mode\":\"" + st.mode +
           "\",\"thx_available\":" + (st.thx_available ? "true" : "false") + ",\"input\":\"" + json_escape(st.input_name) +
           "\",\"output\":\"" + json_escape(st.output_name) + "\",\"cable_channels\":" + std::to_string(st.cable_channels) +
           ",\"outputs\":[" + outputs +
           "],\"default_output\":\"" + json_escape(st.default_output) +
           "\",\"app_name\":\"" + json_escape(st.app_name) +
           "\",\"settings_version\":" + std::to_string(st.settings_version) + ",\"test_channel\":" + std::to_string(st.test_channel) + ",\"apps\":[" + apps +
           "],\"profiles\":[" + profiles + "]," + nums + "}\n";
}

// Up to kMaxClients at once, each on its own thread; status is pushed to each every 200 ms. The first line must be
//   {"cmd":"auth","token":"<profiles/control.token>"}
// (a random token written at start, readable by this user only), so no other
// local user and no web page can drive the engine. Commands (one JSON
// object per line):
//   {"cmd":"set_profile","name":"Valorant_COM"}
//   {"cmd":"set_mode","mode":"openthx"|"thx"|"bypass"}
//   {"cmd":"get_settings"}  -> {"type":"settings","profile":..,"stream":b64,"device":b64,"comm":b64}
//   {"cmd":"set_settings","stream":b64,"device":b64[,"comm":b64][,"name":..]}  edited settings
//   {"cmd":"set_app_mode","app":"RDR2.exe","mode":"stereo"|"spatial"|"IMM"|"COM"}
//   {"cmd":"import_razer"}  copy Razer THX's settings and app modes into openTHX
//   {"cmd":"test"[,"channel":n]}  test sound on speaker n, or all speakers in Razer's order
//   {"cmd":"test_stop"}
//   {"cmd":"remove_app","app":"x.exe"}  forget an app that is not playing
//   {"cmd":"set_output","name":"Headphones (Px7 S3)"}  play to another device (saved for next time)
//   {"cmd":"set_volume","target":"device"|"openthx"|"app"[,"app":"x.exe"],"value":0.42}  a volume bar (0..1, as the system shows it)
static constexpr int kMaxClients = 8;

void control_server(State &st, AudioBackend &audio, int port, std::atomic<bool> &quit) {
    std::atomic<int> clients{0};
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
#ifndef _WIN32
    // A restart right after the last engine stopped: its old connections
    // still hold the port (TIME_WAIT). A second listener is still refused.
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    if (bind(srv, (sockaddr *)&addr, sizeof(addr)) || listen(srv, kMaxClients)) {
        fprintf(stderr, "openthx: control port %d is taken: another openTHX engine is running; stopping this one\n", port);
        quit = true;
        return;
    }
    // The token, written once the port is ours (the engine that is stopping
    // above must not overwrite the running engine's, or the app loses it).
    std::string token;
    {
        std::random_device rd;
        char hex[33] = {};
        for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", (unsigned)(rd() & 0xff));
        token = hex;
        std::string path;
        {
            std::lock_guard<std::mutex> g(st.lock);
            path = join(st.profiles_dir, "control.token");
        }
        if (!write_private(path, token)) fprintf(stderr, "openthx: cannot write %s\n", path.c_str());
    }
    while (!quit) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(srv, &rs);
        timeval tv{0, 200000};
        if (select((int)srv + 1, &rs, nullptr, nullptr, &tv) <= 0) continue;
        SOCKET c = accept(srv, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        // Several clients at once (the app, the desktop bar's pop-up, openthx-ctl), each served
        // on its own thread as the one client was before; commands still go through st.lock.
        if (clients.load() >= kMaxClients) {
            closesocket(c);
            continue;
        }
        clients++;
        std::thread([&st, &audio, &quit, &clients, token, c]() {
    #ifdef SO_NOSIGPIPE
            {
                int one = 1;
                setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
            }
    #endif
            std::string buf;
            uint64_t last = 0, opened = now_ms();
            bool authed = false;  // after the token line; nothing is served or run before it
            while (!quit) {
                if (!authed && now_ms() - opened > 5000) break;  // a client that never says who it is
                if (authed && now_ms() - last >= 200) {
                    std::string s = status_json(st);
                    if (send(c, s.data(), (int)s.size(), kSendFlags) <= 0) break;
                    last = now_ms();
                }
                fd_set cs;
                FD_ZERO(&cs);
                FD_SET(c, &cs);
                timeval t2{0, 50000};
                if (select((int)c + 1, &cs, nullptr, nullptr, &t2) <= 0) continue;
                char tmp[1024];
                int n = recv(c, tmp, sizeof(tmp), 0);
                if (n <= 0) break;
                buf.append(tmp, n);
                if (buf.size() > 65536) break;  // no line that long is a command
                if (!authed && buf.size() >= 4 && buf[0] != '{') break;  // "GET /", "POST /": a web page, not the app
                size_t nl;
                bool drop = false;
                while (!drop && (nl = buf.find('\n')) != std::string::npos) {
                    std::string msg = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    if (!authed) {
                        if (json_get(msg, "cmd") == "auth" && same_secret(json_get(msg, "token"), token)) {
                            authed = true;
                            last = 0;  // status at once
                            continue;
                        }
                        drop = true;
                        break;
                    }
                    std::string cmd = json_get(msg, "cmd"), reply;
                    if (getenv("OPENTHX_DUMP") && cmd != "get_settings")  // debugging: what the app asked, and when
                        fprintf(stderr, "openthx: %llu ms: %.90s\n", (unsigned long long)now_ms(), msg.c_str());
                    {
                        std::lock_guard<std::mutex> g(st.lock);
                        if (cmd == "set_profile") st.pending_profile = safe_name(json_get(msg, "name"));
                        else if (cmd == "set_mode") {
                            // Switch the system's output: openTHX's input for
                            // openTHX/stereo, THX Spatial for real THX. The mode
                            // follows on the next check.
                            std::string m = json_get(msg, "mode");
                            if (m == "openthx" || m == "bypass") {
                                st.bypass = m == "bypass";
                                if (st.mode == "openthx" || st.mode == "bypass") st.mode = m;
                                audio.set_output(false);
                            } else if (m == "thx" && st.thx_available) {
                                audio.set_output(true);
                            }
                        } else if (cmd == "get_settings") {
                            reply = "{\"type\":\"settings\",\"profile\":\"" + json_escape(st.profile) + "\",\"stream\":\"" +
                                    base64_encode(st.stream) + "\",\"device\":\"" + base64_encode(st.device) + "\",\"comm\":\"" +
                                    base64_encode(st.comm) + "\"}\n";
                        } else if (cmd == "set_settings") {
                            Blob stream = base64_decode(json_get(msg, "stream")), device = base64_decode(json_get(msg, "device")),
                                 comm = base64_decode(json_get(msg, "comm"));
                            // THX reads at most 4096 bytes of each (thx_apo.cpp); longer ones are not settings.
                            if (stream.size() <= 4096 && device.size() <= 4096 && comm.size() <= 4096) {
                                st.next_stream = stream;
                                st.next_device = device;
                                // Comm settings hold Vocal Clarity, which THX applies to every stream.
                                st.next_comm = comm.empty() ? st.comm : comm;
                                std::string name = safe_name(json_get(msg, "name"));
                                st.next_name = name.empty() ? st.profile : name;
                                st.pending_blobs = !st.next_stream.empty();
                            }
                        } else if (cmd == "set_app_mode") {
                            std::string app = safe_name(json_get(msg, "app")), mode = safe_name(json_get(msg, "mode"));
                            if (!app.empty() && !mode.empty()) {
                                st.mode_changes.push_back({app, effective_mode(st, app)});
                                st.app_modes[app] = mode;
                                add_known_app(st, app);
                                save_app_modes(st);
                                st.auto_dirty = true;
                            }
                        } else if (cmd == "remove_app") {  // forget an app (Razer's close icon on inactive apps)
                            std::string app = safe_name(json_get(msg, "app"));
                            if (!app.empty() && std::find(st.active_apps.begin(), st.active_apps.end(), app) == st.active_apps.end()) {
                                st.app_modes.erase(app);
                                st.known_apps.erase(std::remove(st.known_apps.begin(), st.known_apps.end(), app), st.known_apps.end());
                                save_app_modes(st);
                            }
                        } else if (cmd == "set_output") {
                            // A device name: matched against the devices there are, saved to output.txt.
                            std::string name = json_get(msg, "name");
                            bool plain = name.size() <= 255 &&
                                         std::none_of(name.begin(), name.end(), [](char ch) { return (unsigned char)ch < 0x20 || ch == 0x7f; });
                            if (plain) st.pending_output = name;
                        } else if (cmd == "set_volume") {
                            // A volume bar moved: shown at once, set by the platform main.
                            std::string target = json_get(msg, "target"), app = safe_name(json_get(msg, "app"));
                            float v = std::min(std::max((float)atof(json_get(msg, "value").c_str()), 0.0f), 1.0f);
                            if (!std::isfinite(v)) v = 0;
                            float gain = st.cubic_volumes ? v * v * v : v;
                            bool playing = std::find(st.active_apps.begin(), st.active_apps.end(), app) != st.active_apps.end();
                            if (st.volume_requests.size() >= 64) {
                                // the platform main drains them every 50 ms: a client flooding them is ignored
                            } else if (target == "device") {
                                st.hp_volume = v;
                                st.volume_requests.push_back({target, gain});
                            } else if (target == "openthx") {
                                st.out_volume = v;
                                st.volume_requests.push_back({target, gain});
                            } else if (target == "app" && !app.empty() && playing) {
                                st.app_volumes[app] = v;
                                st.volume_requests.push_back({"app:" + app, gain});
                            }
                        } else if (cmd == "import_razer") {
                            st.pending_import = true;
                        } else if (cmd == "test") {
                            std::string ch = json_get(msg, "channel");
                            st.pending_test = ch.empty() ? -1 : atoi(ch.c_str());
                        } else if (cmd == "test_stop") {
                            st.pending_test = -3;
                        } else if (cmd == "quit") quit = true;
                    }
                    if (!reply.empty() && send(c, reply.data(), (int)reply.size(), kSendFlags) <= 0) break;
                }
                if (drop) break;
            }
            closesocket(c);
            clients--;
        }).detach();
    }
    closesocket(srv);
    // The clients hold references to st and audio: let them see `quit` and finish first.
    for (int i = 0; i < 100 && clients.load() > 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

}  // namespace openthx
