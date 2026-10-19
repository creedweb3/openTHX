// Repro: does a THX instance go quiet after a live settings edit, as the app
// sends when the calibration distance changes?
//   test_live_edit <stream.pb> <device.pb> <comm.pb> [dll]
#include "thx_apo.h"
#include "core/razer_presets.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <vector>
using namespace openthx;
static Blob rd(const char *p) { Blob d; FILE *f = fopen(p, "rb"); if (!f) return d; fseek(f, 0, SEEK_END); d.resize(ftell(f)); fseek(f, 0, SEEK_SET); fread(d.data(), 1, d.size(), f); fclose(f); return d; }
static Blob with_range(const Blob &b, float r) {  // every speaker's range, like Settings.setDistance
    if (b.empty()) return b;
    pb::Msg m = pb::Msg::parse(std::string(b.begin(), b.end()));
    for (pb::Msg *ch : m.sub(8).sub(3).all(1)) ch->sub(2).set_float(3, r);
    return m.blob();
}
int main(int argc, char **argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring dll = argc > 4 ? std::wstring(argv[4], argv[4] + strlen(argv[4])) : L"C:\Windows\System32\RZTHXHPAPO.dll";
    Blob s = rd(argv[1]), d = rd(argv[2]), c = rd(argv[3]);
    ThxApo thx;
    if (!thx.load(dll.c_str())) return 1;
    thx.set_settings(s, d, c);
    if (!thx.start(2, 480)) return 1;
    std::vector<float> in(960), out(960);
    auto run = [&](int blocks, const char *tag) {
        double acc = 0; size_t n = 0, nans = 0; static double ph = 0;
        for (int b = 0; b < blocks; b++) {
            for (int f = 0; f < 480; f++) { float v = 0.3f * sinf(ph); ph += 2 * 3.14159265 * 440 / 48000; in[f*2] = in[f*2+1] = v; }
            thx.process(in.data(), out.data());
            for (float v : out) { if (std::isnan(v)) nans++; else acc += v * v; n++; }
            Sleep(10);
        }
        printf("%-28s rms %.1f dB\n", tag, 10 * log10(acc / n + 1e-12));
    };
    run(100, "before edit");
    if (getenv("TIMING")) {  // how long process() takes per block around a settings change (stereo <-> spatial)
        Blob st = getenv("EDIT_STREAM") ? rd(getenv("EDIT_STREAM")) : d;
        LARGE_INTEGER fq, t0, t1;
        QueryPerformanceFrequency(&fq);
        static double ph = 0;
        for (int round = 0; round < 6; round++) {
            thx.set_settings(round % 2 ? s : st, d, c);
            double worst = 0, total = 0;
            for (int b = 0; b < 30; b++) {
                for (int f = 0; f < 480; f++) { float v = 0.3f * sinf(ph); ph += 2 * 3.14159265 * 440 / 48000; in[f*2] = in[f*2+1] = v; }
                QueryPerformanceCounter(&t0);
                thx.process(in.data(), out.data());
                QueryPerformanceCounter(&t1);
                double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart;
                worst = std::max(worst, ms);
                total += ms;
                if (b < 3) printf("  block %d after switch: %.2f ms\n", b, ms);
                Sleep(10);
            }
            printf("switch %d to %s: worst %.2f ms, mean %.2f ms per 10 ms block\n", round, round % 2 ? "spatial" : "stereo", worst, total / 30);
        }
        thx.stop();
        return 0;
    }
    if (const char *z = getenv("RANGE")) {  // one edit to this distance (0..1), e.g. 0: the slider at its end
        float r = (float)atof(z);
        // ONLY=stream / ONLY=device: change the distance in that blob alone (which one THX reads).
        const char *only = getenv("ONLY");
        bool in_s = !only || !strcmp(only, "stream"), in_d = !only || !strcmp(only, "device");
        thx.set_settings(in_s ? with_range(s, r) : s, in_d ? with_range(d, r) : d, c);
        for (int i = 0; i < 8; i++) run(50, "after edit, next 0.5 s");
        thx.set_settings(with_range(s, 0.53f), with_range(d, 0.53f), c);
        run(100, "after edit back to 53");
        thx.stop();
        return 0;
    }
    if (getenv("DRAG")) {  // the slider dragged from 53 to 18: an edit every 120 ms, as the app sends
        for (int r = 53; r >= 18; r -= 3) {
            thx.set_settings(with_range(s, r / 100.0f), with_range(d, r / 100.0f), c);
            run(12, "  during drag");
        }
        for (int i = 0; i < 10; i++) run(50, "after drag, next 0.5 s");
        thx.stop();
        return 0;
    }
    Blob es =getenv("EDIT_STREAM") ? rd(getenv("EDIT_STREAM")) : with_range(s, 0.26f);
    Blob ed = getenv("EDIT_DEVICE") ? rd(getenv("EDIT_DEVICE")) : with_range(d, 0.26f);
    thx.set_settings(es, ed, c);
    run(50, "0-0.5 s after edit");
    run(100, "0.5-1.5 s after edit");
    run(200, "1.5-3.5 s after edit");
    thx.set_settings(with_range(s, 0.53f), with_range(d, 0.53f), c);
    run(100, "after edit back");
    thx.stop();
    return 0;
}
