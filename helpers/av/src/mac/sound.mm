#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>

#include "../sound.hpp"

// Core Audio calls us on a thread that must never wait, while sound::captured and sound::render take
// locks, allocate and encode. So its callbacks only move samples through a ring and wake a thread of
// ours, which does the rest. That thread takes sound.cpp's locks, but never `guard` or sound.cpp's
// device_m; joining it under both is safe.
//
// The desktop's sound is the screen capture's business; it is not in this file.
namespace pulse {
namespace {

std::mutex guard;  // the streams, and what in_good() remembers between calls

// Counted by the HAL's own thread whenever a default device or the list of devices changed.
std::atomic<uint32_t> changes{0}, restarts{0};
std::atomic<int> open_streams{0};

enum class Asking { No, Yes };
std::atomic<Asking> asking{Asking::No};
bool in_waits = false;  // open_in() succeeded, but the person has not yet said whether we may listen

constexpr AudioObjectPropertyScope scope_of(bool input)
{
    return input ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
}

AudioObjectPropertyAddress address(AudioObjectPropertySelector what, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    return {what, scope, kAudioObjectPropertyElementMain};
}

template <class T>
std::optional<T> get(AudioObjectID object, AudioObjectPropertySelector what, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    auto a = address(what, scope);
    T value{};
    UInt32 size = sizeof value;
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value) != noErr || size != sizeof value) return {};
    return value;
}

template <class T>
bool get_list(AudioObjectID object, AudioObjectPropertySelector what, AudioObjectPropertyScope scope, std::vector<T>& list)
{
    auto a = address(what, scope);
    // The list may grow between the two questions.
    for (int i = 0; i < 3; ++i) {
        UInt32 size = 0;
        if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr) return false;
        list.resize(size / sizeof(T));
        if (list.empty()) return true;
        OSStatus err = AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, list.data());
        if (err == kAudioHardwareBadPropertySizeError) continue;
        list.resize(err == noErr ? size / sizeof(T) : 0);
        return err == noErr;
    }
    return false;
}

std::string get_text(AudioObjectID object, AudioObjectPropertySelector what)
{
    auto text = get<CFStringRef>(object, what);
    if (!text || !*text) return {};
    NSString* s = CFBridgingRelease(*text);
    const char* utf8 = s.UTF8String;
    return utf8 ? utf8 : "";
}

bool failed(OSStatus err, bool input, const char* what)
{
    if (err == noErr) return false;
    uint32_t v = uint32_t(err);
    char code[5] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v), 0};
    bool letters = std::all_of(code, code + 4, [](char c) { return c >= 32 && c < 127; });
    say("%s: %s (%d%s%s)", input ? "microphone" : "speakers", what, int(err), letters ? " " : "", letters ? code : "");
    return true;
}

int channels_of(AudioDeviceID device, bool input)
{
    auto a = address(kAudioDevicePropertyStreamConfiguration, scope_of(input));
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &a, 0, nullptr, &size) != noErr || size < sizeof(UInt32)) return 0;
    std::vector<uint64_t> room(size / sizeof(uint64_t) + 1);
    auto list = reinterpret_cast<AudioBufferList*>(room.data());
    if (AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, list) != noErr) return 0;
    int n = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) n += int(list->mBuffers[i].mNumberChannels);
    return n;
}

AudioDeviceID system_own(bool input)
{
    return get<AudioDeviceID>(kAudioObjectSystemObject, input ? kAudioHardwarePropertyDefaultInputDevice
                                                              : kAudioHardwarePropertyDefaultOutputDevice)
        .value_or(kAudioObjectUnknown);
}

bool alive(AudioDeviceID device)
{
    return get<UInt32>(device, kAudioDevicePropertyDeviceIsAlive).value_or(0) != 0;
}

// The device with that UID, if it is there and can do what is wanted of it.
AudioDeviceID find(const std::string& uid, bool input)
{
    NSString* text = @(uid.c_str());
    if (!text) return kAudioObjectUnknown;
    CFStringRef key = (__bridge CFStringRef)text;
    auto a = address(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof device;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof key, &key, &size, &device) != noErr) return kAudioObjectUnknown;
    return device != kAudioObjectUnknown && alive(device) && channels_of(device, input) > 0 ? device : kAudioObjectUnknown;
}

// Devices made by this very process, such as one a screen share listens with, are only seen by it.
bool made_by_us(AudioDeviceID device)
{
    if (get<UInt32>(device, kAudioDevicePropertyTransportType) != kAudioDeviceTransportTypeAggregate) return false;
    auto made = get<CFDictionaryRef>(device, kAudioAggregateDevicePropertyComposition);
    if (!made || !*made) return false;
    NSDictionary* of = CFBridgingRelease(*made);
    id is_private = of[@kAudioAggregateDeviceIsPrivateKey];
    return [is_private isKindOfClass:NSNumber.class] && [is_private boolValue];
}

OSStatus on_change(AudioObjectID, UInt32 count, const AudioObjectPropertyAddress* what, void*)
{
    for (UInt32 i = 0; i < count; ++i)
        if (what[i].mSelector == kAudioHardwarePropertyServiceRestarted) restarts.fetch_add(1, std::memory_order_relaxed);
    changes.fetch_add(1, std::memory_order_relaxed);
    // The main thread then calls sound::tick(), which asks in_good() and out_good().
    if (open_streams.load(std::memory_order_relaxed) > 0) main_wake().ring();
    return noErr;
}

// Stays for the life of the process, so that no listener is ever taken away while it runs.
void watch()
{
    static std::once_flag once;
    std::call_once(once, [] {
        // Without this the HAL tells of changes through the main thread's run loop, and ours has none.
        CFRunLoopRef none = nullptr;
        auto a = address(kAudioHardwarePropertyRunLoop);
        AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof none, &none);
        for (auto what : {kAudioHardwarePropertyDefaultInputDevice, kAudioHardwarePropertyDefaultOutputDevice,
                          kAudioHardwarePropertyDevices, kAudioHardwarePropertyServiceRestarted}) {
            a = address(what);
            if (AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, on_change, nullptr) != noErr)
                say("sound: changes of the devices will not be noticed");
        }
    });
}

// One thread writes, one reads, neither waits.
class Ring {
  public:
    explicit Ring(size_t least) : data_(std::bit_ceil(least)) {}
    size_t capacity() const { return data_.size(); }
    size_t size() const { return wrote_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire); }
    // Takes all of it or nothing, so that channels never change places.
    bool write(const float* from, size_t n)
    {
        size_t at = wrote_.load(std::memory_order_relaxed);
        if (data_.size() - (at - read_.load(std::memory_order_acquire)) < n) return false;
        size_t i = at & (data_.size() - 1), first = std::min(n, data_.size() - i);
        memcpy(data_.data() + i, from, first * sizeof(float));
        memcpy(data_.data(), from + first, (n - first) * sizeof(float));
        wrote_.store(at + n, std::memory_order_release);
        return true;
    }
    size_t read(float* to, size_t n)
    {
        size_t at = read_.load(std::memory_order_relaxed);
        n = std::min(n, wrote_.load(std::memory_order_acquire) - at);
        size_t i = at & (data_.size() - 1), first = std::min(n, data_.size() - i);
        memcpy(to, data_.data() + i, first * sizeof(float));
        memcpy(to + first, data_.data(), (n - first) * sizeof(float));
        read_.store(at + n, std::memory_order_release);
        return n;
    }

  private:
    std::vector<float> data_;
    // Apart, so that the two threads do not fight over one cache line (128 bytes on Apple Silicon).
    alignas(128) std::atomic<size_t> wrote_{0};
    alignas(128) std::atomic<size_t> read_{0};
};
static_assert(std::atomic<size_t>::is_always_lock_free);

AudioStreamBasicDescription floats(double rate, int channels)
{
    AudioStreamBasicDescription f{};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = UInt32(channels);
    f.mBitsPerChannel = 32;
    f.mBytesPerFrame = f.mBytesPerPacket = UInt32(channels * 4);
    return f;
}

// Our threads feed the hardware and have to be done within 10 ms; the scheduler should know.
void hurry()
{
    mach_timebase_info_data_t t;
    mach_timebase_info(&t);
    auto ms = [&](uint32_t n) { return uint32_t(uint64_t(n) * 1000000 * t.denom / t.numer); };
    thread_time_constraint_policy_data_t p{ms(10), ms(3), ms(8), 1};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                      reinterpret_cast<thread_policy_t>(&p), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

struct Stream {
    const bool input;
    AudioDeviceID device = kAudioObjectUnknown;
    bool uses_default = false;
    std::string wanted;
    double nominal = 0;       // the device's rate and channels as they were when it was opened
    int device_channels = 0;
    uint32_t change = 0, restart = 0;
    uint32_t seen = 0;        // `calls` when in_good() or out_good() last looked, and since when it is that
    int64_t seen_at = 0;

    AudioUnit unit = nullptr;
    double rate = kRate;      // of what is in the ring
    int channels = 1;         // that the unit gives us or gets from us
    UInt32 most = 4096;       // frames the unit asks for at once
    std::unique_ptr<Ring> ring;
    std::vector<float> scratch;  // the callback's own

    semaphore_t wake = MACH_PORT_NULL;
    std::thread thread;
    std::atomic<bool> stop{false}, broken{false};
    std::atomic<uint32_t> calls{0}, missed{0};

    AudioConverterRef converter = nullptr;  // microphone only, when it does not run at 48 kHz
    float piece[kTick];

    std::atomic<uint32_t> pull{0};  // speakers only: the most frames asked for at once, at 48 kHz
    int64_t hardware_us = 0;

    explicit Stream(bool in) : input(in) { open_streams.fetch_add(1, std::memory_order_relaxed); }
    ~Stream()
    {
        if (unit) {
            AudioOutputUnitStop(unit);
            AudioUnitUninitialize(unit);
            AudioComponentInstanceDispose(unit);  // no callback runs from here on
        }
        if (thread.joinable()) {
            stop = true;
            semaphore_signal(wake);
            thread.join();
        }
        if (converter) AudioConverterDispose(converter);
        if (wake != MACH_PORT_NULL) semaphore_destroy(mach_task_self(), wake);
        if (uint32_t n = missed) say("%s: %u callbacks came too soon for us", input ? "microphone" : "speakers", n);
        open_streams.fetch_sub(1, std::memory_order_relaxed);
    }
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
};

std::unique_ptr<Stream> in, out;

// ---- on Core Audio's thread: no locks, no memory, no Objective-C

OSStatus on_input(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* when, UInt32, UInt32 frames, AudioBufferList*)
{
    auto& s = *static_cast<Stream*>(self);
    s.calls.fetch_add(1, std::memory_order_relaxed);
    if (frames > s.most) {
        s.broken = true;
        return kAudioUnitErr_TooManyFramesToProcess;
    }
    float* pcm = s.scratch.data();
    AudioBufferList list;
    list.mNumberBuffers = 1;
    list.mBuffers[0] = {UInt32(s.channels), UInt32(frames * UInt32(s.channels) * sizeof(float)), pcm};
    OSStatus err = AudioUnitRender(s.unit, flags, when, 1, frames, &list);
    if (err != noErr) {
        s.missed.fetch_add(1, std::memory_order_relaxed);
        return err;
    }
    if (s.channels == 2)
        for (UInt32 i = 0; i < frames; ++i) pcm[i] = 0.5f * (pcm[2 * i] + pcm[2 * i + 1]);
    if (!s.ring->write(pcm, frames)) s.missed.fetch_add(1, std::memory_order_relaxed);
    semaphore_signal(s.wake);
    return noErr;
}

OSStatus on_output(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* list)
{
    auto& s = *static_cast<Stream*>(self);
    s.calls.fetch_add(1, std::memory_order_relaxed);
    auto to = static_cast<float*>(list->mBuffers[0].mData);
    size_t want = size_t(frames) * size_t(s.channels), got = s.ring->read(to, want);
    if (got < want) {
        memset(to + got, 0, (want - got) * sizeof(float));
        if (!got) *flags |= kAudioUnitRenderAction_OutputIsSilence;
        s.missed.fetch_add(1, std::memory_order_relaxed);
    }
    if (frames > s.pull.load(std::memory_order_relaxed)) s.pull.store(frames, std::memory_order_relaxed);
    semaphore_signal(s.wake);
    return noErr;
}

// ---- on our threads

constexpr OSStatus kDry = 'dry ';  // nothing more for now; the converter keeps its state

OSStatus feed(AudioConverterRef, UInt32* packets, AudioBufferList* list, AudioStreamPacketDescription**, void* self)
{
    auto& s = *static_cast<Stream*>(self);
    size_t n = s.ring->read(s.piece, std::min<size_t>(*packets, std::size(s.piece)));
    *packets = UInt32(n);
    list->mBuffers[0] = {1, UInt32(n * sizeof(float)), s.piece};
    return n ? noErr : kDry;
}

void listen(Stream& s)
{
    name_thread("av-mic");
    hurry();
    float pcm[kTick];
    while (!s.stop) {
        for (;;) {
            if (!s.converter) {
                size_t n = s.ring->read(pcm, kTick);
                if (!n) break;
                sound::captured(pcm, int(n));
                continue;
            }
            AudioBufferList list;
            list.mNumberBuffers = 1;
            list.mBuffers[0] = {1, sizeof pcm, pcm};
            UInt32 n = kTick;
            OSStatus err = AudioConverterFillComplexBuffer(s.converter, feed, &s, &n, &list, nullptr);
            if (n) sound::captured(pcm, int(n));
            if (err == kDry) break;
            if (err != noErr) {
                failed(err, true, "cannot change the sample rate");
                s.broken = true;
                return;
            }
        }
        semaphore_wait(s.wake);
    }
}

void speak(Stream& s)
{
    name_thread("av-speakers");
    hurry();
    float pcm[2 * kTick];
    const size_t c = size_t(s.channels);
    // What lies ready beyond the next callback's share. It grows when that was not enough.
    size_t spare = kTick;
    uint32_t missed = 0;
    while (!s.stop) {
        if (uint32_t now = s.missed.load(std::memory_order_relaxed); now != missed) {
            missed = now;
            spare = std::min<size_t>(spare + kTick, 4 * kTick);
        }
        size_t target = std::min(s.pull.load(std::memory_order_relaxed) + spare, s.ring->capacity() / c - kTick);
        for (size_t queued; !s.stop && (queued = s.ring->size() / c) < target;) {
            sound::set_latency(s.hardware_us + int64_t(queued) * 1000000 / kRate);
            sound::render(pcm, kTick);
            if (c == 1)
                for (int i = 0; i < kTick; ++i) pcm[i] = 0.5f * (pcm[2 * i] + pcm[2 * i + 1]);
            s.ring->write(pcm, kTick * c);
        }
        semaphore_wait(s.wake);
    }
}

// ---- opening

// 10 ms at a time, as near as the device allows. Counts for this process only.
UInt32 set_buffer(AudioDeviceID device, double rate)
{
    UInt32 frames = UInt32(std::lround(rate / 100));
    if (auto range = get<AudioValueRange>(device, kAudioDevicePropertyBufferFrameSizeRange); range && range->mMaximum >= range->mMinimum)
        frames = UInt32(std::clamp(double(frames), range->mMinimum, range->mMaximum));
    auto a = address(kAudioDevicePropertyBufferFrameSize);
    AudioObjectSetPropertyData(device, &a, 0, nullptr, sizeof frames, &frames);
    return get<UInt32>(device, kAudioDevicePropertyBufferFrameSize).value_or(frames);
}

// From a sample leaving our callback until it is heard, as the device tells it.
int64_t hardware_latency(AudioDeviceID device, UInt32 buffer, double rate)
{
    auto scope = scope_of(false);
    double frames = buffer;
    frames += get<UInt32>(device, kAudioDevicePropertyLatency, scope).value_or(0);
    frames += get<UInt32>(device, kAudioDevicePropertySafetyOffset, scope).value_or(0);
    std::vector<AudioStreamID> streams;
    if (get_list(device, kAudioDevicePropertyStreams, scope, streams) && !streams.empty())
        frames += get<UInt32>(streams[0], kAudioStreamPropertyLatency).value_or(0);
    return int64_t(frames * 1e6 / rate);
}

// The two channels, counted from 0, that the device is listened with or hears with.
std::pair<int, int> pair_of(AudioDeviceID device, bool input, int channels)
{
    struct Pair { UInt32 left, right; };
    auto p = get<Pair>(device, kAudioDevicePropertyPreferredChannelsForStereo, scope_of(input));
    if (!p || !p->left || !p->right || int(p->left) > channels || int(p->right) > channels) return {0, 1};
    return {int(p->left) - 1, int(p->right) - 1};
}

bool start(Stream& s)
{
    const bool input = s.input;
    auto set = [&](AudioUnitPropertyID what, AudioUnitScope scope, AudioUnitElement element, const auto& value, const char* name) {
        return !failed(AudioUnitSetProperty(s.unit, what, scope, element, &value, sizeof value), input, name);
    };
    if (semaphore_create(mach_task_self(), &s.wake, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) return false;

    s.nominal = get<Float64>(s.device, kAudioDevicePropertyNominalSampleRate).value_or(0);
    s.device_channels = channels_of(s.device, input);
    if (s.nominal <= 0 || s.device_channels <= 0) {
        say("%s: the device went away", input ? "microphone" : "speakers");
        return false;
    }
    s.channels = std::min(s.device_channels, 2);

    AudioComponentDescription kind{kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent component = AudioComponentFindNext(nullptr, &kind);
    if (!component || failed(AudioComponentInstanceNew(component, &s.unit), input, "no audio unit")) return false;

    // Element 1 is the microphone's side of the unit, element 0 the speakers'.
    const AudioUnitElement side = input ? 1 : 0;
    const AudioUnitScope ours = input ? kAudioUnitScope_Output : kAudioUnitScope_Input;
    const AudioUnitScope theirs = input ? kAudioUnitScope_Input : kAudioUnitScope_Output;
    if (input && (!set(kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, UInt32(1), "cannot listen") ||
                  !set(kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, UInt32(0), "cannot only listen")))
        return false;
    if (!set(kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, s.device, "cannot take the device")) return false;

    AudioStreamBasicDescription hardware{};
    UInt32 size = sizeof hardware;
    if (failed(AudioUnitGetProperty(s.unit, kAudioUnitProperty_StreamFormat, theirs, side, &hardware, &size), input, "no format")) return false;
    double device_rate = hardware.mSampleRate > 0 ? hardware.mSampleRate : s.nominal;
    // The unit changes the rate of what we play, but not of what we hear.
    s.rate = input ? device_rate : kRate;
    if (!set(kAudioUnitProperty_StreamFormat, ours, side, floats(s.rate, s.channels), "format refused")) return false;

    if (s.device_channels > 1) {
        auto [left, right] = pair_of(s.device, input, s.device_channels);
        if (input ? s.device_channels > 2 : left != 0 || right != 1) {
            // One entry for each channel of the destination, saying which of the source goes there.
            std::vector<SInt32> map;
            if (input) map = {left, right};
            else {
                map.assign(size_t(s.device_channels), -1);
                map[size_t(left)] = 0;
                map[size_t(right)] = 1;
            }
            failed(AudioUnitSetProperty(s.unit, kAudioOutputUnitProperty_ChannelMap, kAudioUnitScope_Output, side, map.data(),
                                        UInt32(map.size() * sizeof(SInt32))), input, "channel map refused");
        }
    }

    UInt32 buffer = set_buffer(s.device, device_rate);
    // Room for whatever somebody else in this process may set the buffer to later.
    s.most = std::max<UInt32>(4096, 2 * buffer);
    if (!set(kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, s.most, "buffer refused")) return false;

    AURenderCallbackStruct callback{input ? on_input : on_output, &s};
    if (input) {
        s.scratch.resize(size_t(s.most) * size_t(s.channels));
        s.ring = std::make_unique<Ring>(std::max(size_t(s.rate / 2), size_t(2 * s.most)));
        if (s.rate != kRate) {
            auto from = floats(s.rate, 1), to = floats(kRate, 1);
            if (failed(AudioConverterNew(&from, &to, &s.converter), true, "no converter")) return false;
        }
        if (!set(kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, callback, "callback refused")) return false;
    }
    else {
        s.pull = UInt32(std::ceil(buffer * double(kRate) / device_rate));
        // The unit may ask for a whole slice of the device's at our rate.
        s.ring = std::make_unique<Ring>(size_t(2 * s.channels) * std::max<size_t>(s.most, s.pull + 4 * kTick));
        s.hardware_us = hardware_latency(s.device, buffer, device_rate);
        if (!set(kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, callback, "callback refused")) return false;
    }
    if (failed(AudioUnitInitialize(s.unit), input, "cannot be made ready")) return false;
    s.thread = std::thread(input ? listen : speak, std::ref(s));
    if (failed(AudioOutputUnitStart(s.unit), input, "cannot be started")) return false;
    s.seen_at = now_ms();
    say("%s: open at %.0f Hz, %d channels, %u frames at a time", input ? "microphone" : "speakers", device_rate, s.device_channels, buffer);
    return true;
}

// A named device that is gone gives the system's own. A test run never gets here: whatever its devices are
// called, it must not touch real hardware.
std::unique_ptr<Stream> open(bool input, const std::string& wanted)
{
    const char* what = input ? "microphone" : "speakers";
    watch();
    auto s = std::make_unique<Stream>(input);
    s->wanted = wanted;
    s->change = changes.load(std::memory_order_relaxed);
    s->restart = restarts.load(std::memory_order_relaxed);
    if (!wanted.empty()) s->device = find(wanted, input);
    if (s->device == kAudioObjectUnknown) {
        s->uses_default = true;
        s->device = system_own(input);
    }
    if (s->device == kAudioObjectUnknown) {
        say("%s: there is none", what);
        return nullptr;
    }
    if (!start(*s)) return nullptr;
    return s;
}

// False when the stream should be opened anew: its device is gone or has changed its ways, or a
// better one came.
bool good(Stream& s)
{
    const char* what = s.input ? "microphone" : "speakers";
    if (s.broken || restarts.load(std::memory_order_relaxed) != s.restart) return false;
    if (uint32_t now = changes.load(std::memory_order_relaxed); now != s.change) {
        s.change = now;
        if (s.uses_default) {
            if (!s.wanted.empty() && find(s.wanted, s.input) != kAudioObjectUnknown) return false;
            AudioDeviceID own = system_own(s.input);
            if (own != kAudioObjectUnknown && own != s.device) return false;
        }
    }
    if (!alive(s.device)) {
        say("%s: the device went away", what);
        return false;
    }
    // Bluetooth headsets do this when their microphone is opened or let go of.
    if (get<Float64>(s.device, kAudioDevicePropertyNominalSampleRate).value_or(s.nominal) != s.nominal ||
        channels_of(s.device, s.input) != s.device_channels) {
        say("%s: the device changed its format", what);
        return false;
    }
    int64_t now = now_ms();
    if (uint32_t calls = s.calls.load(std::memory_order_relaxed); calls != s.seen) {
        s.seen = calls;
        s.seen_at = now;
    }
    else if (now - s.seen_at > 5000) {
        say("%s: the device stands still", what);
        return false;
    }
    return true;
}

} // namespace

bool open_in(const std::string& device)
{
    std::lock_guard lock(guard);
    in.reset();
    in_waits = false;
    if (testing()) {
        say("microphone: not opened in a test run");
        return false;
    }
    @autoreleasepool {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
        case AVAuthorizationStatusAuthorized: break;
        case AVAuthorizationStatusNotDetermined:
            // Nobody waits for the answer here: in_good() is true until it comes and false then, so that
            // sound::tick() opens the microphone once more, which now either works or fails for good.
            in_waits = true;
            if (asking.exchange(Asking::Yes) == Asking::No)
                [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) {
                    asking = Asking::No;
                    main_wake().ring();
                }];
            return true;
        default:
            say("microphone: macOS refused access; see System Settings > Privacy & Security > Microphone");
            return false;
        }
        in = open(true, device);
    }
    return bool(in);
}

void close_in()
{
    std::lock_guard lock(guard);
    in.reset();
    in_waits = false;
}

bool open_out(const std::string& device)
{
    std::lock_guard lock(guard);
    out.reset();
    if (testing()) {
        say("speakers: not opened in a test run");
        return false;
    }
    @autoreleasepool {
        out = open(false, device);
    }
    return bool(out);
}

void close_out()
{
    std::lock_guard lock(guard);
    out.reset();
}

bool in_good()
{
    std::lock_guard lock(guard);
    if (in_waits) return asking == Asking::Yes;
    @autoreleasepool {
        return in && good(*in);
    }
}

bool out_good()
{
    std::lock_guard lock(guard);
    @autoreleasepool {
        return out && good(*out);
    }
}

bool devices(std::vector<Device>& inputs, std::vector<Device>& outputs)
{
    @autoreleasepool {
        watch();
        std::vector<AudioDeviceID> all;
        if (!get_list(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, all)) return false;
        for (AudioDeviceID d : all) {
            if (get<UInt32>(d, kAudioDevicePropertyIsHidden).value_or(0) || !alive(d) || made_by_us(d)) continue;
            Device found{get_text(d, kAudioDevicePropertyDeviceUID), get_text(d, kAudioObjectPropertyName)};
            if (found.id.empty()) continue;
            if (found.name.empty()) found.name = found.id;
            if (channels_of(d, true) > 0) inputs.push_back(found);
            if (channels_of(d, false) > 0) outputs.push_back(std::move(found));
        }
        return true;
    }
}

void close()
{
    // Each stream lets go of its device by itself, and there is no connection of ours to drop.
}

bool choose_test(std::string& why)
{
    // Test helpers may not fall through to real devices, even for an explicit UID.
    if (!testing()) { why = "Only available in test mode."; return false; }
    if (open_in("") || open_out("")) { why = "Opened a system device in test mode."; return false; }
    return true;
}

} // namespace pulse
