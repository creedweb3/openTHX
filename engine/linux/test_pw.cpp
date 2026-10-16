// Test player and recorder for L3/L4 (docs/LINUX_PORT.md section 6), in
// place of pw-cat: raw interleaved f32 files, exact channel positions and
// the app properties openTHX identifies apps by.
//
//   test_pw play <in.f32> <channels> [--rate 48000] [--pos FL,FR,...] [--binary Game71.exe]
//                [--name Game71] [--volume v] [--target node.name] [--align 480]
//   test_pw record <out.f32> <seconds> --target <sink node.name>   (the sink's monitor, stereo)
//
// play: default positions MONO / FL,FR / 5.1 FL,FR,FC,LFE,SL,SR / 7.1
// FL,FR,FC,LFE,RL,RR,SL,SR; plays the file and 0.3 s of silence, then
// exits. --volume sets the stream's channelVolumes once it streams, as a
// volume slider moved while playing (S5).
// Test streams are not remembered by WirePlumber (state.restore-props=false).
// --target links to that sink instead of the default. --align: 1 s of
// silence, then more until the graph's position (the driver's
// clock.position, as openTHX's filter sees it) is at a multiple of it, then
// the file, so the file starts on openTHX's block grid (test L4). Both print
// the graph position of their first file frame or recorded frame, for the
// latency (L4).

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/node/io.h>
#include <spa/param/props.h>
#include <spa/utils/result.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct App {
    pw_main_loop *loop = nullptr;
    pw_stream *stream = nullptr;
    bool play = true;
    int channels = 2;
    std::vector<float> data;  // play: the file; record: what came
    size_t pos = 0, tail = 0, want = 0;
    float volume = -1;
    bool volume_set = false;
    FILE *out = nullptr;
    uint64_t align = 0;
    spa_io_position *position = nullptr;  // the driver's clock
    bool started = false;
    size_t lead_in = 0;       // frames of silence played before the file
    uint64_t start_tick = 0;  // graph tick of the first file frame (play) or recorded frame
};

uint32_t position(const std::string &s) {
    static const std::pair<const char *, uint32_t> names[] = {
        {"MONO", SPA_AUDIO_CHANNEL_MONO}, {"FL", SPA_AUDIO_CHANNEL_FL}, {"FR", SPA_AUDIO_CHANNEL_FR},
        {"FC", SPA_AUDIO_CHANNEL_FC},     {"LFE", SPA_AUDIO_CHANNEL_LFE}, {"RL", SPA_AUDIO_CHANNEL_RL},
        {"RR", SPA_AUDIO_CHANNEL_RR},     {"SL", SPA_AUDIO_CHANNEL_SL}, {"SR", SPA_AUDIO_CHANNEL_SR}};
    for (auto &n : names)
        if (s == n.first) return n.second;
    return SPA_AUDIO_CHANNEL_UNKNOWN;
}

void on_process(void *data) {
    App &a = *(App *)data;
    pw_buffer *b = pw_stream_dequeue_buffer(a.stream);
    if (!b) return;
    spa_data &d = b->buffer->datas[0];
    if (!d.data) return;
    size_t stride = sizeof(float) * a.channels;
    // The graph position of this cycle, as the engine's filter sees it.
    uint64_t tick = a.position ? a.position->clock.position : 0;
    if (a.play) {
        size_t frames = d.maxsize / stride;
        if (b->requested) frames = std::min<size_t>(frames, b->requested);
        float *dst = (float *)d.data;
        // With --align: 1 s of silence first, so the stream runs on the
        // headphones' clock (its first cycles can run on the dummy driver).
        size_t skip = 0;  // frames of silence before the file in this buffer
        if (!a.started) {
            skip = a.align ? (size_t)((a.align - tick % a.align) % a.align) : 0;
            a.started = (!a.align || a.lead_in >= 48000) && skip < frames;
            if (a.started) a.start_tick = tick + skip;
            else skip = frames;
            a.lead_in += frames;
        }
        for (size_t f = 0; f < frames; f++)
            for (int c = 0; c < a.channels; c++) {
                size_t i = (a.pos + f - skip) * a.channels + c;
                dst[f * a.channels + c] = f >= skip && i < a.data.size() ? a.data[i] : 0.0f;
            }
        a.pos += frames - skip;
        if (a.pos * a.channels >= a.data.size()) a.tail += frames;
        d.chunk->offset = 0;
        d.chunk->stride = (int32_t)stride;
        d.chunk->size = (uint32_t)(frames * stride);
    } else {
        size_t frames = d.chunk->size / stride;
        a.start_tick = tick - a.pos;  // as of the latest buffer, once on the headphones' clock
        fwrite((uint8_t *)d.data + d.chunk->offset, stride, frames, a.out);
        a.pos += frames;
    }
    pw_stream_queue_buffer(a.stream, b);
    if ((a.play && a.tail > 48000 * 3 / 10) || (!a.play && a.pos >= a.want)) pw_main_loop_quit(a.loop);
}

void on_state(void *data, pw_stream_state, pw_stream_state state, const char *error) {
    App &a = *(App *)data;
    if (state == PW_STREAM_STATE_ERROR) {
        fprintf(stderr, "test_pw: %s\n", error ? error : "stream error");
        pw_main_loop_quit(a.loop);
    }
    if (state == PW_STREAM_STATE_STREAMING && a.volume >= 0 && !a.volume_set) {
        std::vector<float> v(a.channels, a.volume);
        pw_stream_set_control(a.stream, SPA_PROP_channelVolumes, a.channels, v.data(), 0);
        a.volume_set = true;
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    App a;
    a.play = !strcmp(argv[1], "play");
    std::string file = argv[2], binary = "test_pw", name = "test_pw", target, pos;
    int rate = 48000;
    double seconds = 0;
    if (a.play) a.channels = atoi(argv[3]);
    else seconds = atof(argv[3]);
    for (int i = 4; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--rate") rate = atoi(v.c_str());
        else if (k == "--pos") pos = v;
        else if (k == "--binary") binary = v;
        else if (k == "--name") name = v;
        else if (k == "--volume") a.volume = (float)atof(v.c_str());
        else if (k == "--target") target = v;
        else if (k == "--align") a.align = (uint64_t)atoll(v.c_str());
    }
    if (!a.play) a.channels = 2;
    if (pos.empty())
        pos = a.channels == 1 ? "MONO" : a.channels == 2 ? "FL,FR" : a.channels == 6 ? "FL,FR,FC,LFE,SL,SR" : "FL,FR,FC,LFE,RL,RR,SL,SR";

    if (a.play) {
        FILE *f = fopen(file.c_str(), "rb");
        if (!f) return 2;
        fseek(f, 0, SEEK_END);
        a.data.resize(ftell(f) / sizeof(float));
        fseek(f, 0, SEEK_SET);
        if (fread(a.data.data(), sizeof(float), a.data.size(), f) != a.data.size()) return 2;
        fclose(f);
    } else {
        a.out = fopen(file.c_str(), "wb");
        a.want = (size_t)(seconds * rate);
        if (!a.out) return 2;
    }

    pw_init(&argc, &argv);
    a.loop = pw_main_loop_new(nullptr);
    pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, a.play ? "Playback" : "Capture",
                                             PW_KEY_MEDIA_ROLE, "Music", PW_KEY_APP_NAME, name.c_str(), PW_KEY_APP_PROCESS_BINARY,
                                             binary.c_str(), "state.restore-props", "false", nullptr);  // no volume memory between tests
    if (!target.empty()) pw_properties_set(props, PW_KEY_TARGET_OBJECT, target.c_str());
    if (!a.play) pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, "true");
    static const pw_stream_events events = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = on_state;
        e.process = on_process;
        e.io_changed = [](void *data, uint32_t id, void *area, uint32_t) {
            if (id == SPA_IO_Position) ((App *)data)->position = (spa_io_position *)area;
        };
        return e;
    }();
    a.stream = pw_stream_new_simple(pw_main_loop_get_loop(a.loop), name.c_str(), props, &events, &a);

    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = rate;
    info.channels = a.channels;
    size_t at = 0;
    for (int c = 0; c < a.channels; c++) {
        size_t comma = pos.find(',', at);
        info.position[c] = position(pos.substr(at, comma - at));
        at = comma == std::string::npos ? pos.size() : comma + 1;
    }
    uint8_t buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const spa_pod *params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
    pw_stream_connect(a.stream, a.play ? PW_DIRECTION_OUTPUT : PW_DIRECTION_INPUT, PW_ID_ANY,
                      (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS), params, 1);
    pw_main_loop_run(a.loop);
    pw_stream_destroy(a.stream);
    pw_main_loop_destroy(a.loop);
    if (a.out) fclose(a.out);
    fprintf(stderr, "test_pw: %zu frames, first at tick %llu\n", a.pos, (unsigned long long)a.start_tick);
    return 0;
}
