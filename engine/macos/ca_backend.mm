// The CoreAudio backend (ca_backend.h). Objective-C++ for CATapDescription.
#include "ca_backend.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/AudioHardwareTapping.h>
#include <CoreAudio/CATapDescription.h>
#include <Foundation/Foundation.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <thread>

namespace openthx {

namespace {

const AudioObjectPropertyAddress kDefaultOutput = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                                   kAudioObjectPropertyElementMain};

template <class T> bool get_prop(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, T &out,
                                 UInt32 element = kAudioObjectPropertyElementMain) {
    AudioObjectPropertyAddress a = {sel, scope, element};
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &out) == noErr;
}

std::string get_string(AudioObjectID obj, AudioObjectPropertySelector sel) {
    CFStringRef s = nullptr;
    if (!get_prop(obj, sel, kAudioObjectPropertyScopeGlobal, s) || !s) return "";
    char buf[512] = {};
    CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(s);
    return buf;
}

int channel_count(AudioObjectID dev, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || !size) return 0;
    std::vector<uint8_t> raw(size);
    auto *list = (AudioBufferList *)raw.data();
    if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, list) != noErr) return 0;
    int n = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; i++) n += list->mBuffers[i].mNumberChannels;
    return n;
}

int stream_count(AudioObjectID dev, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, scope, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr) return 0;
    return (int)(size / sizeof(AudioStreamID));
}

bool contains_nocase(const std::string &s, const std::string &part) {
    if (part.empty()) return true;
    std::string a = s, b = part;
    for (char &c : a) c = (char)tolower((unsigned char)c);
    for (char &c : b) c = (char)tolower((unsigned char)c);
    return a.find(b) != std::string::npos;
}

std::string basename_of(const std::string &path) { return path.substr(path.find_last_of('/') + 1); }

}  // namespace

CaAudio::~CaAudio() { stop(); }

bool CaAudio::device_info(AudioDeviceID id, CaDevice &d) const {
    d.id = id;
    d.uid = get_string(id, kAudioDevicePropertyDeviceUID);
    d.name = get_string(id, kAudioObjectPropertyName);
    d.in_channels = channel_count(id, kAudioObjectPropertyScopeInput);
    d.out_channels = channel_count(id, kAudioObjectPropertyScopeOutput);
    Float64 r = 0;
    get_prop(id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r);
    d.rate = r;
    return !d.uid.empty();
}

std::vector<CaDevice> CaAudio::devices(bool output) const {
    std::vector<CaDevice> out;
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr) return out;
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data()) != noErr) return out;
    for (AudioDeviceID id : ids) {
        CaDevice d;
        if (!device_info(id, d)) continue;
        if (d.uid.rfind("openthx-agg-", 0) == 0) continue;  // our own tap aggregates: private, but this process sees them
        if (output ? d.out_channels > 0 : d.in_channels > 0) out.push_back(d);
    }
    return out;
}

bool CaAudio::start(const std::string &out, const std::string &sink, Capture cap, int rate_hz) {
    capture = cap;
    int fds[2];
    if (pipe(fds)) return false;
    wake_fd = fds[0];
    wake_write_ = fds[1];
    fcntl(wake_write_, F_SETFL, O_NONBLOCK);
    fcntl(wake_fd, F_SETFL, O_NONBLOCK);
    scratch_.assign((size_t)4096 * kChannels, 0.0f);

    auto outs = devices(true);
    // The device apps play into. "--sink same": the headphones themselves;
    // each app's stream is tapped there and muted at the device, so only
    // the processed mix is heard (no virtual device needed; stereo apps
    // only, since a tap carries the device's channel count). Otherwise a
    // virtual device: "openTHX" (our own plug-in, later), else BlackHole
    // 16ch, else what --sink names.
    same_device_ = sink == "same";
    if (!same_device_) {
        for (auto &d : outs)
            if (sink_.id == 0 && (sink.empty() ? contains_nocase(d.name, "openthx") : (contains_nocase(d.name, sink) || contains_nocase(d.uid, sink))))
                sink_ = d;
        if (sink_.id == 0 && sink.empty()) {
            same_device_ = true;  // no openTHX virtual device: the headphones themselves (BlackHole only when asked for)
        } else if (sink_.id == 0) {
            fprintf(stderr, "openthx: no output device named like '%s'\n", sink.c_str());
            return false;
        }
        if (!same_device_ && sink_.out_channels < kChannels) {
            fprintf(stderr, "openthx: %s has %d channels; openTHX needs %d\n", sink_.name.c_str(), sink_.out_channels, kChannels);
            return false;
        }
    }
    // The headphones: as asked, else the default output, else the first
    // real output device (not the virtual one, not another BlackHole).
    AudioDeviceID def = 0;
    get_prop(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, def);
    std::vector<std::string> names;
    std::string def_name;
    for (auto &d : outs) {
        if (!same_device_ && d.id == sink_.id) continue;
        names.push_back(d.name);
        if (d.id == def) def_name = d.name;
    }
    std::string pick = find_output(names, out);
    if (pick.empty()) pick = fallback_output(names, out, def_name);
    if (!out.empty() && pick != out) {
        fprintf(stderr, "openthx: output '%s' not found; playing to %s. Outputs:", out.c_str(), pick.c_str());
        for (auto &d : outs) fprintf(stderr, " [%s: %d ch, %.0f Hz]", d.name.c_str(), d.out_channels, d.rate);
        fprintf(stderr, "\n");
    }
    for (auto &d : outs)
        if (d.name == pick) hp_ = d;  // devices(true) lists only devices with outputs; a mono one plays both ears
    if (hp_.id == 0) {
        fprintf(stderr, "openthx: no output device for the headphones\n");
        return false;
    }
    if (same_device_) sink_ = hp_;
    {   // 480-frame IO buffers on both devices: one 10 ms block per cycle
        AudioObjectPropertyAddress a = {kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        UInt32 frames = kBlock * 4;  // the virtual device: 40 ms per cycle, slack for the capture side
        AudioObjectSetPropertyData(sink_.id, &a, 0, nullptr, sizeof(frames), &frames);
        frames = kBlock;
        AudioObjectSetPropertyData(hp_.id, &a, 0, nullptr, sizeof(frames), &frames);
    }
    if (!open_output(hp_.id, rate_hz)) return false;
    set_output(false);
    if (capture == Capture::mix) {
        CaTap t;
        if (!open_mix_capture(t)) return false;
        std::lock_guard<std::mutex> g(lock_);
        taps_[1] = std::move(t);
    }
    return true;
}

void CaAudio::stop() {
    std::vector<std::shared_ptr<Tap>> live;
    {
        std::lock_guard<std::mutex> g(lock_);
        for (auto &[pid, t] : taps_) live.push_back(t.tap);
    }
    for (auto &t : live) close_tap(t);
    close_output();
    // Give the default output back to the headphones.
    if (hp_.id) {
        AudioDeviceID id = hp_.id;
        AudioObjectSetPropertyData(kAudioObjectSystemObject, &kDefaultOutput, 0, nullptr, sizeof(id), &id);
    }
    if (wake_fd >= 0) close(wake_fd);
    if (wake_write_ >= 0) close(wake_write_);
    wake_fd = wake_write_ = -1;
}

void CaAudio::set_output(bool thx) {
    if (thx || !sink_.id) return;  // no real THX on macOS
    AudioDeviceID id = sink_.id, now = 0;
    OSStatus s = AudioObjectSetPropertyData(kAudioObjectSystemObject, &kDefaultOutput, 0, nullptr, sizeof(id), &id);
    get_prop(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, now);
    if (s != noErr || now != id)
        fprintf(stderr, "openthx: the default output did not become %s (status %d, default is device %u)\n", sink_.name.c_str(), (int)s, (unsigned)now);
}

// ---------------------------------------------------------------- output

static OSStatus render_cb(void *ref, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames,
                          AudioBufferList *io) {
    auto *self = (CaAudio *)ref;
    for (UInt32 b = 0; b < io->mNumberBuffers; b++) {
        if (b == 0) self->render((float *)io->mBuffers[b].mData, frames);
        else memset(io->mBuffers[b].mData, 0, io->mBuffers[b].mDataByteSize);
    }
    return noErr;
}

bool CaAudio::open_output(AudioDeviceID id, int rate_hz) {
    AudioComponentDescription desc = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp || AudioComponentInstanceNew(comp, &unit_) != noErr) return false;
    UInt32 one = 1, zero = 0;
    AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &one, sizeof(one));
    AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &zero, sizeof(zero));
    if (AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &id, sizeof(id)) != noErr) {
        fprintf(stderr, "openthx: cannot open the output device\n");
        return false;
    }
    CaDevice d;
    device_info(id, d);
    hp_ = d;
    mono_.store(d.out_channels == 1);
    out_rate = rate_hz > 0 ? rate_hz : (d.rate > 0 ? (int)d.rate : kRate);
    out_block = (int)((long long)kBlock * out_rate / kRate);  // as THX's MFX computes it (10 ms)
    AudioStreamBasicDescription fmt = {};
    fmt.mSampleRate = out_rate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 32;
    fmt.mBytesPerFrame = 8;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerPacket = 8;
    if (AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof(fmt)) != noErr) {
        fprintf(stderr, "openthx: the output device rejects stereo float at %d Hz\n", out_rate);
        return false;
    }
    AURenderCallbackStruct cb = {render_cb, this};
    AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Global, 0, &cb, sizeof(cb));
    if (AudioUnitInitialize(unit_) != noErr || AudioOutputUnitStart(unit_) != noErr) {
        fprintf(stderr, "openthx: the output unit did not start\n");
        return false;
    }
    play_.assign((size_t)out_block * 2 * 8, 0.0f);
    primed_ = false;
    playing_.store(true);
    fprintf(stderr, "openthx: playing to %s at %d Hz\n", hp_.name.c_str(), out_rate);
    return true;
}

void CaAudio::close_output() {
    playing_.store(false);
    while (in_play_.load()) std::this_thread::yield();
    if (unit_) {
        AudioOutputUnitStop(unit_);
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
    }
}

bool CaAudio::switch_output(const std::string &name) {
    auto outs = devices(true);
    std::vector<std::string> names;
    for (auto &d : outs)
        if (same_device_ || d.id != sink_.id) names.push_back(d.name);
    std::string pick = find_output(names, name);
    if (pick.empty()) return false;
    for (auto &d : outs)
        if (d.name == pick) {
            if (d.id == hp_.id) return true;
            close_output();
            out.pop(nullptr, out.size());
            if (!open_output(d.id, 0)) return false;
            if (same_device_) move_taps();
            return true;
        }
    return false;
}

// The output unit's render thread: a buffer of the mix, as PwAudio::play.
void CaAudio::render(float *dst, uint32_t n) {
    in_play_.store(true);
    if (!playing_.load()) {
        memset(dst, 0, (size_t)n * 2 * sizeof(float));
        in_play_.store(false);
        return;
    }
    size_t want = (size_t)n * 2, have = out.size();
    if (have < queued_min.load(std::memory_order_relaxed)) queued_min.store(have, std::memory_order_relaxed);
    if (have > queued_max.load(std::memory_order_relaxed)) queued_max.store(have, std::memory_order_relaxed);
    bool resumed = false;
    if (!primed_ && have >= want + (size_t)out_block * 2 * prime_blocks_) {  // enough ahead before playing
        primed_ = true;
        resumed = short_at_ != 0;
        if (short_at_ && frames_ - short_at_ < (uint64_t)out_rate / 5) {  // the worker was late: more slack from now on
            underruns.fetch_add(1, std::memory_order_relaxed);
            prime_blocks_ = std::min(16, prime_blocks_ * 2);
            calm_since_ = frames_;
        }
        short_at_ = 0;
    }
    // A minute without underruns: give back half the extra slack (latency).
    if (prime_blocks_ > 8 && frames_ - calm_since_ > (uint64_t)out_rate * 60) {
        prime_blocks_ /= 2;
        calm_since_ = frames_;
    }
    // Far more queued than needed (the clocks parted, or a slow moment left a
    // backlog): back to the prime depth. Capped so a deep prime (16 blocks)
    // cannot leave the sound up to the whole ring (0.5 s) late.
    if (primed_ && have > want + (size_t)out_block * 2 * std::min(prime_blocks_ * 5, prime_blocks_ + 16)) {
        out.pop(nullptr, have - want - (size_t)out_block * 2 * prime_blocks_);
        glitches.fetch_add(1, std::memory_order_relaxed);
    }
    size_t got = primed_ ? out.pop(dst, want) : 0;
    std::fill(dst + got, dst + want, 0.0f);
    // Soft edges: the last frames before an underrun fade out and the first
    // after it fade in (5 ms), so a late worker is a gap, not a click.
    const size_t edge = std::min<size_t>(240, n);
    if (primed_ && got < want) {
        size_t frames = got / 2, k = std::min(edge, frames);
        for (size_t f = 0; f < k; f++) {
            float g = (float)f / k;
            dst[(frames - k + f) * 2] *= 1.0f - g;
            dst[(frames - k + f) * 2 + 1] *= 1.0f - g;
        }
    } else if (resumed) {
        for (size_t f = 0; f < edge; f++) {
            float g = (float)(f + 1) / edge;
            dst[f * 2] *= g;
            dst[f * 2 + 1] *= g;
        }
    }
    float peak = hp_peak_.load(std::memory_order_relaxed), ms = hp_mean_sq_.load(std::memory_order_relaxed);
    const float a = 1.0f / (3.0f * out_rate);
    const bool mono = mono_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < want; i += 2) {
        float x = dst[i], y = dst[i + 1];
        if (!std::isfinite(x)) dst[i] = x = 0;
        if (!std::isfinite(y)) dst[i + 1] = y = 0;
        if (mono) dst[i] = dst[i + 1] = x = y = 0.5f * (x + y);  // one channel plays: it gets both ears
        peak = std::max(peak, std::max(fabsf(x), fabsf(y)));
        ms += ((x * x + y * y) * 0.5f - ms) * a;
    }
    hp_peak_.store(peak * powf(0.001f, n / (0.3f * out_rate)), std::memory_order_relaxed);
    hp_mean_sq_.store(ms, std::memory_order_relaxed);
    if (primed_ && got < want) {
        primed_ = false;
        short_at_ = frames_;
    }
    frames_ += n;
    in_play_.store(false);
}

// ---------------------------------------------------------------- capture

void CaAudio::wake() {
    uint8_t one = 1;
    if (wake_write_ >= 0 && write(wake_write_, &one, 1) < 0) {
    }
}

// An IO thread: the app's buffer onto its ring, on the 480-frame grid of
// the device's sample time (as PwAudio::on_process).
void CaAudio::on_input(Tap *t, TapInput *ti, const AudioBufferList *in, const AudioTimeStamp *when, int first_buffer) {
    if (!in || (int)in->mNumberBuffers <= first_buffer) return;
    const AudioBuffer &b = in->mBuffers[first_buffer];
    int ch = (int)b.mNumberChannels;
    uint32_t n = ch ? b.mDataByteSize / (4 * ch) : 0;
    std::vector<float> &scratch = ti ? ti->scratch : scratch_;
    if (!n || n * kChannels > scratch.size()) return;
    rate.store((uint32_t)sink_.rate, std::memory_order_relaxed);
    quantum.store(n, std::memory_order_relaxed);
    if (data_priority.load(std::memory_order_relaxed) < 0) data_priority.store(1);
    const float *src = (const float *)b.mData;
    for (uint32_t f = 0; f < n; f++)
        for (int c = 0; c < kChannels; c++) scratch[f * kChannels + c] = c < ch ? src[f * ch + c] : 0.0f;
    if (ti) {
        // A device not at 48 kHz (44.1 kHz, or Bluetooth headphones in their
        // 16 kHz call mode): the tap's audio is at the device's rate, and THX
        // takes 48 kHz. Resampled first, or it plays too fast (48 / rate).
        int r = ti->rate.load(std::memory_order_relaxed);
        if (r != ti->applied) {
            for (auto &x : ti->rs) {
                x.init(std::max(r, 44100));  // cutoff just below the input's Nyquist
                x.normalize();               // unity gain: no clipping of music near full scale
            }
            ti->applied = r;
        }
        if (r != kRate && r > 0) {
            t->next = UINT64_MAX;  // back at 48 kHz, the grid starts again
            for (int c = 0; c < kChannels; c++) {
                for (uint32_t f = 0; f < n; f++) ti->chan_in[f] = scratch[f * kChannels + c];
                ti->rs[c].push(ti->chan_in.data(), (int)n);
            }
            // available() is counted at push: the blocks it holds now (keeping
            // the filter's taps), each block taking kBlock * r / 48000 inputs.
            const float per_block = (float)kBlock * r / kRate;
            const float have = (float)ti->rs[0].available() - ThxMfxResampler::kTaps;
            for (int blocks = have > 0 ? (int)(have / per_block) : 0; blocks > 0; blocks--) {
                for (int c = 0; c < kChannels; c++) {
                    ti->rs[c].pull(ti->chan_out.data(), kBlock, r, kRate);
                    for (int f = 0; f < kBlock; f++) ti->out[f * kChannels + c] = ti->chan_out[f];
                }
                if (!t->ring.push(ti->out.data(), (size_t)kBlock * kChannels)) glitches.fetch_add(1, std::memory_order_relaxed);
            }
            wake();
            return;
        }
    }
    uint64_t pos = (uint64_t)when->mSampleTime;
    static const std::vector<float> zeros((size_t)kBlock * kChannels, 0.0f);
    const float *data = scratch.data();
    const uint32_t cycle = n;  // the whole cycle, for the next timestamp
    if (t->next == UINT64_MAX) {
        // The app's blocks start at its first sound, as the Windows capture
        // (and an offline render) sees it: THX cuts the same 10 ms blocks.
        // Leading silence is dropped; a cycle with no sound at all is skipped.
        uint32_t first = n;
        for (uint32_t f = 0; f < n && first == n; f++)
            for (int c = 0; c < kChannels; c++)
                if (scratch[f * kChannels + c] != 0.0f) {
                    first = f;
                    break;
                }
        if (first == n) return;
        data += (size_t)first * kChannels;
        n -= first;
    } else if (pos > t->next && (pos - t->next) % cycle == 0 && pos - t->next < (uint64_t)kRate) {
        // Whole cycles the HAL skipped: silence for the frames that never came, so the timing holds.
        size_t gap = (size_t)(pos - t->next);
        input_gaps.fetch_add(1, std::memory_order_relaxed);
        input_gap_frames.fetch_add((unsigned)gap, std::memory_order_relaxed);
        while (gap) {
            size_t k = std::min(gap, (size_t)kBlock);
            if (!t->ring.push(zeros.data(), k * kChannels)) glitches.fetch_add(1, std::memory_order_relaxed);
            gap -= k;
        }
    }  // any other timestamp jitter: the data is contiguous, append it as it comes
    t->next = pos + cycle;
    if (!t->ring.push(data, (size_t)n * kChannels)) glitches.fetch_add(1, std::memory_order_relaxed);
    wake();
}

bool CaAudio::make_tap(pid_t pid, AudioObjectID process, CaTap &t) {
    if (@available(macOS 14.2, *)) {
        @autoreleasepool {
            NSString *uid = [NSString stringWithUTF8String:sink_.uid.c_str()];
            CATapDescription *desc = [[CATapDescription alloc] initWithProcesses:@[ @(process) ] andDeviceUID:uid withStream:0];
            desc.name = [NSString stringWithFormat:@"openthx-%d", pid];
            desc.muteBehavior = same_device_ ? CATapMutedWhenTapped : CATapUnmuted;  // same device: only the mix is heard
            desc.privateTap = YES;
            if (AudioHardwareCreateProcessTap(desc, &t.tap_object) != noErr) {
                fprintf(stderr, "openthx: no process tap for pid %d (audio capture permission?)\n", pid);
                return false;
            }
            // The tap alone, without the device as a sub-device: a sub-device
            // brings its input streams, and opening the microphone of
            // Bluetooth headphones (AirPods) switches them to their 16 kHz
            // call mode. A system that refuses a tap-only aggregate gets the
            // device as before.
            for (int with_device = 0; with_device < 2 && !t.aggregate; with_device++) {
                NSMutableDictionary *agg = [@{
                    @(kAudioAggregateDeviceNameKey) : [NSString stringWithFormat:@"openthx-agg-%d", pid],
                    @(kAudioAggregateDeviceUIDKey) : [NSString stringWithFormat:@"openthx-agg-%d-%@", pid, [[NSUUID UUID] UUIDString]],
                    @(kAudioAggregateDeviceIsPrivateKey) : @YES,
                    @(kAudioAggregateDeviceTapAutoStartKey) : @YES,
                    @(kAudioAggregateDeviceTapListKey) : @[ @{@(kAudioSubTapUIDKey) : desc.UUID.UUIDString, @(kAudioSubTapDriftCompensationKey) : @NO} ],
                } mutableCopy];
                if (with_device) {
                    agg[@(kAudioAggregateDeviceMainSubDeviceKey)] = uid;
                    agg[@(kAudioAggregateDeviceSubDeviceListKey)] = @[ @{@(kAudioSubDeviceUIDKey) : uid} ];
                }
                if (AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)agg, &t.aggregate) != noErr) t.aggregate = 0;
                // A sub-device's own input streams come first in the IO proc's list; the tap after them.
                t.first_buffer = with_device ? stream_count(sink_.id, kAudioObjectPropertyScopeInput) : 0;
            }
            if (!t.aggregate) {
                AudioHardwareDestroyProcessTap(t.tap_object);
                t.tap_object = 0;
                fprintf(stderr, "openthx: no aggregate device for pid %d\n", pid);
                return false;
            }
        }
        t.input = std::make_shared<TapInput>();
        t.input->scratch.assign((size_t)4096 * kChannels, 0.0f);
        t.input->chan_in.assign(4096, 0.0f);
        t.input->chan_out.assign(kBlock, 0.0f);
        t.input->out.assign((size_t)kBlock * kChannels, 0.0f);
        for (auto &x : t.input->rs) x.init(44100);
        t.input->applied = -1;  // set from the rate at the first cycle
        Float64 agg_rate = 0;
        if (get_prop(t.aggregate, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, agg_rate) && agg_rate > 0)
            t.input->rate.store((int)agg_rate);
        if ((int)agg_rate != kRate) fprintf(stderr, "openthx: pid %d is captured at %.0f Hz: resampled to %d\n", pid, agg_rate, kRate);
        Tap *raw = t.tap.get();
        TapInput *ti = t.input.get();
        CaAudio *self = this;
        int first = t.first_buffer;
        OSStatus s = AudioDeviceCreateIOProcIDWithBlock(
            &t.proc, t.aggregate, nullptr,
            ^(const AudioTimeStamp *, const AudioBufferList *in, const AudioTimeStamp *in_time, AudioBufferList *, const AudioTimeStamp *) {
              self->on_input(raw, ti, in, in_time, first);
            });
        if (s != noErr || AudioDeviceStart(t.aggregate, t.proc) != noErr) {
            fprintf(stderr, "openthx: the tap of pid %d does not run\n", pid);
            drop_tap(t);
            return false;
        }
        return true;
    }
    fprintf(stderr, "openthx: process taps need macOS 14.2; use --capture mix\n");
    return false;
}

// The virtual device's input side (BlackHole loops its output back): one
// capture of everything, as one app.
bool CaAudio::open_mix_capture(CaTap &t) {
    t.tap = std::make_shared<Tap>();
    t.tap->node = 1;
    t.tap->running.store(true);
    t.first_buffer = 0;
    Tap *raw = t.tap.get();
    CaAudio *self = this;
    OSStatus s = AudioDeviceCreateIOProcIDWithBlock(
        &t.proc, sink_.id, nullptr,
        ^(const AudioTimeStamp *, const AudioBufferList *in, const AudioTimeStamp *in_time, AudioBufferList *outb, const AudioTimeStamp *) {
          // Also keep the device's output silent: what apps send is read on its input.
          for (UInt32 b = 0; outb && b < outb->mNumberBuffers; b++) memset(outb->mBuffers[b].mData, 0, outb->mBuffers[b].mDataByteSize);
          self->on_input(raw, nullptr, in, in_time, 0);
        });
    if (s != noErr || AudioDeviceStart(sink_.id, t.proc) != noErr) {
        fprintf(stderr, "openthx: cannot read %s\n", sink_.name.c_str());
        return false;
    }
    return true;
}

void CaAudio::drop_tap(CaTap &t) {
    if (t.proc) {
        AudioDeviceStop(t.aggregate ? t.aggregate : sink_.id, t.proc);
        AudioDeviceDestroyIOProcID(t.aggregate ? t.aggregate : sink_.id, t.proc);
        t.proc = nullptr;
    }
    if (t.aggregate) AudioHardwareDestroyAggregateDevice(t.aggregate);
    if (t.tap_object) {
        if (@available(macOS 14.2, *)) AudioHardwareDestroyProcessTap(t.tap_object);
    }
    t.aggregate = t.tap_object = 0;
}

// --sink same, after the headphones changed: the new ones become the system
// output, and every app's tap moves there. The pipes keep their Tap, so the
// apps go on playing through THX without starting again.
void CaAudio::move_taps() {
    std::lock_guard<std::mutex> g(lock_);
    sink_ = hp_;
    AudioObjectPropertyAddress a = {kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 frames = kBlock;
    AudioObjectSetPropertyData(sink_.id, &a, 0, nullptr, sizeof(frames), &frames);
    set_output(false);
    if (capture != Capture::tap) return;
    for (auto &[pid, t] : taps_) {
        drop_tap(t);
        t.tap->next = UINT64_MAX;  // a new device clock: the grid starts again at the next sound
        AudioObjectPropertyAddress pa = {kAudioHardwarePropertyTranslatePIDToProcessObject, kAudioObjectPropertyScopeGlobal,
                                         kAudioObjectPropertyElementMain};
        pid_t p = (pid_t)pid;
        AudioObjectID obj = 0;
        UInt32 size = sizeof(obj);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &pa, sizeof(p), &p, &size, &obj) != noErr || !obj || !make_tap(p, obj, t))
            fprintf(stderr, "openthx: the tap of pid %d did not move to %s\n", p, sink_.name.c_str());
    }
}

std::unique_ptr<ThxBackend> CaAudio::make_thx() { return std::make_unique<ThxRemote>(host_); }

std::vector<AppSession> CaAudio::apps() {
    std::vector<AppSession> list;
    if (capture == Capture::mix) {
        AppSession a;
        a.pid = 1;
        a.exe = "system";
        a.title = "Everything (one mix)";
        a.active = true;
        list.push_back(a);
        return list;
    }
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr) return list;
    std::vector<AudioObjectID> procs(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, procs.data()) != noErr) return list;
    pid_t me = getpid();
    for (AudioObjectID p : procs) {
        pid_t pid = 0;
        UInt32 running = 0;
        if (!get_prop(p, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, pid) || pid <= 0 || pid == me) continue;
        get_prop(p, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, running);
        char path[PROC_PIDPATHINFO_MAXSIZE] = {};
        proc_pidpath(pid, path, sizeof(path));
        AppSession s;
        s.pid = (uint32_t)pid;
        s.exe = safe_name(basename_of(path));
        if (s.exe.empty() || s.exe == "coreaudiod" || s.exe == "openthx-engine" || s.exe == "wine64-preloader") continue;
        s.binary = s.exe;
        s.process = std::to_string(pid);
        s.title = get_string(p, kAudioProcessPropertyBundleID);
        s.active = running != 0;
        list.push_back(s);
    }
    return list;
}

std::unique_ptr<AppPipe> CaAudio::open_capture(const AppSession &app, int channels) {
    if (channels != kChannels) return nullptr;
    std::shared_ptr<Tap> tap;
    {
        std::lock_guard<std::mutex> g(lock_);
        auto it = taps_.find(app.pid);
        if (it != taps_.end()) tap = it->second.tap;  // mix: made at start
    }
    if (!tap) {
        // The process object of this pid.
        AudioObjectPropertyAddress a = {kAudioHardwarePropertyTranslatePIDToProcessObject, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
        pid_t pid = (pid_t)app.pid;
        AudioObjectID obj = 0;
        UInt32 size = sizeof(obj);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(pid), &pid, &size, &obj) != noErr || !obj) return nullptr;
        CaTap t;
        t.tap = std::make_shared<Tap>();
        t.tap->node = app.pid;
        t.tap->running.store(true);
        if (!make_tap(pid, obj, t)) return nullptr;
        tap = t.tap;
        std::lock_guard<std::mutex> g(lock_);
        taps_[app.pid] = std::move(t);
    }
    auto p = std::make_unique<TapPipe>();
    p->tap = tap;
    p->on_close = [this, tap] { close_tap(tap); };
    return p;
}

void CaAudio::close_tap(const std::shared_ptr<Tap> &t) {
    std::lock_guard<std::mutex> g(lock_);
    for (auto it = taps_.begin(); it != taps_.end(); ++it)
        if (it->second.tap == t) {
            if (capture == Capture::mix && it->first == 1) return;  // the mix capture lives as long as the engine
            drop_tap(it->second);
            taps_.erase(it);
            return;
        }
}

void CaAudio::update_state(State &st) {
    {   // Each tap's rate, kept current: Bluetooth headphones change it when they switch modes.
        std::lock_guard<std::mutex> g(lock_);
        for (auto &[pid, t] : taps_) {
            Float64 r = 0;
            if (t.input && t.aggregate && get_prop(t.aggregate, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r) && r > 0 &&
                (int)r != t.input->rate.load()) {
                fprintf(stderr, "openthx: pid %u now captured at %.0f Hz\n", pid, r);
                t.input->rate.store((int)r);
            }
        }
    }
    auto outs = devices(true);
    std::vector<std::string> names;
    std::string def_name;
    AudioDeviceID def = 0;
    get_prop(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, def);
    for (auto &d : outs) {
        if (same_device_ || d.id != sink_.id) names.push_back(d.name);
        if (d.id == def) def_name = d.name;
        if (d.id == hp_.id && (d.out_channels == 1) != mono_.load()) {  // Bluetooth headphones change it when they switch modes
            fprintf(stderr, "openthx: %s now has %d output channel%s\n", d.name.c_str(), d.out_channels, d.out_channels == 1 ? "" : "s");
            mono_.store(d.out_channels == 1);
        }
    }
    // The headphones' own volume (scalar 0..1) and mute.
    float vol = 0;
    if (hp_.id) {
        Float32 v = 0;
        UInt32 mute = 0;
        int got = 0;
        for (UInt32 e : {0u, 1u, 2u})
            if (get_prop(hp_.id, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, v, e)) {
                vol += v;
                got++;
                if (e == 0) break;
            }
        if (got) vol /= got;
        get_prop(hp_.id, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, mute);
        if (mute) vol = 0;
    }
    std::lock_guard<std::mutex> g(st.lock);
    st.mode = def == sink_.id ? (st.bypass ? "bypass" : "openthx") : "other";
    st.input_name = sink_.name;
    st.output_name = hp_.name;
    st.default_output = def_name;
    st.outputs = names;
    st.cable_channels = kChannels;
    st.thx_available = false;
    st.gain = 1.0f;
    st.underruns = underruns.load();
    st.glitches = glitches.load();
    st.hp_peak = hp_peak_.load(std::memory_order_relaxed);
    st.hp_rms_db = 10 * log10f(hp_mean_sq_.load(std::memory_order_relaxed) + 1e-12f);
    st.hp_volume = vol;
    st.hp_volume_db = vol > 0 ? 20 * log10f(vol) : -120;
}

void CaAudio::set_hp_volume(float v) {
    if (!hp_.id) return;
    Float32 f = v;
    // The main element when the device has one, else each stereo channel.
    for (UInt32 e : {0u, 1u, 2u}) {
        AudioObjectPropertyAddress a = {kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, e};
        Boolean settable = false;
        if (!AudioObjectHasProperty(hp_.id, &a) || AudioObjectIsPropertySettable(hp_.id, &a, &settable) != noErr || !settable) continue;
        AudioObjectSetPropertyData(hp_.id, &a, 0, nullptr, sizeof(f), &f);
        if (e == 0) break;
    }
    if (v > 0) {
        UInt32 mute = 0;
        AudioObjectPropertyAddress a = {kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
        if (AudioObjectHasProperty(hp_.id, &a)) AudioObjectSetPropertyData(hp_.id, &a, 0, nullptr, sizeof(mute), &mute);
    }
}

int CaAudio::acquire_rt(int) {
    // A time-constraint thread: 10 ms period, up to 2 ms of work, as the HAL IO threads are.
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    double ns_per_tick = (double)tb.numer / tb.denom;
    thread_time_constraint_policy_data_t policy;
    policy.period = (uint32_t)(10e6 / ns_per_tick);
    policy.computation = (uint32_t)(2e6 / ns_per_tick);
    policy.constraint = (uint32_t)(5e6 / ns_per_tick);
    policy.preemptible = 1;
    kern_return_t k = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&policy,
                                        THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    return k == KERN_SUCCESS ? 0 : -EPERM;
}

}  // namespace openthx
