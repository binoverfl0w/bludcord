#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include <pulse/pulseaudio.h>
#include <strings.h>
#include <unistd.h>

#include "sound.hpp"

// All of this runs under the main loop's lock. Functions called from outside are already one at a
// time (sound.cpp's device lock), except the desktop ones, which take `outer` themselves.
namespace pulse {
namespace {

std::recursive_mutex outer;
pa_threaded_mainloop* loop = nullptr;
pa_context* context = nullptr;
pa_stream* in = nullptr;
pa_stream* out = nullptr;

struct Lock {
    std::lock_guard<std::recursive_mutex> outside{outer};
    pa_threaded_mainloop* held = loop;
    Lock() { if (held) pa_threaded_mainloop_lock(held); }
    ~Lock() { if (held) pa_threaded_mainloop_unlock(held); }
};

void wake(pa_context*, void*) { pa_threaded_mainloop_signal(loop, 0); }
void wake_stream(pa_stream*, void*) { pa_threaded_mainloop_signal(loop, 0); }

void drop_all()
{
    if (!loop) return;
    pa_threaded_mainloop_stop(loop);
    for (auto s : {&in, &out})
        if (*s) {
            pa_stream_unref(*s);
            *s = nullptr;
        }
    if (context) {
        pa_context_disconnect(context);
        pa_context_unref(context);
        context = nullptr;
    }
    pa_threaded_mainloop_free(loop);
    loop = nullptr;
}

// Connects if need be; waits at most until the server answers or refuses.
bool connect()
{
    if (context && PA_CONTEXT_IS_GOOD(pa_context_get_state(context))) return true;
    if (loop) drop_all();
    loop = pa_threaded_mainloop_new();
    if (!loop) return false;
    pa_proplist* p = pa_proplist_new();
    pa_proplist_sets(p, PA_PROP_APPLICATION_NAME, "bludcord");
    pa_proplist_sets(p, PA_PROP_APPLICATION_ICON_NAME, "audio-headset");
    context = pa_context_new_with_proplist(pa_threaded_mainloop_get_api(loop), "bludcord", p);
    pa_proplist_free(p);
    if (!context) {
        drop_all();
        return false;
    }
    pa_context_set_state_callback(context, wake, nullptr);
    if (pa_context_connect(context, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0 || pa_threaded_mainloop_start(loop) < 0) {
        drop_all();
        return false;
    }
    pa_threaded_mainloop_lock(loop);
    pa_context_state_t s;
    while (PA_CONTEXT_IS_GOOD(s = pa_context_get_state(context)) && s != PA_CONTEXT_READY) pa_threaded_mainloop_wait(loop);
    pa_threaded_mainloop_unlock(loop);
    if (s == PA_CONTEXT_READY) return true;
    drop_all();
    return false;
}

void finish(pa_operation* op)
{
    if (!op) return;
    while (pa_operation_get_state(op) == PA_OPERATION_RUNNING && PA_CONTEXT_IS_GOOD(pa_context_get_state(context)))
        pa_threaded_mainloop_wait(loop);
    pa_operation_unref(op);
}

bool settled(pa_stream* s)
{
    pa_stream_state_t t;
    while (PA_STREAM_IS_GOOD(t = pa_stream_get_state(s)) && t != PA_STREAM_READY) pa_threaded_mainloop_wait(loop);
    return t == PA_STREAM_READY;
}

void on_read(pa_stream* s, size_t, void*)
{
    const void* data;
    size_t n;
    while (pa_stream_readable_size(s) > 0 && pa_stream_peek(s, &data, &n) == 0 && n > 0) {
        if (data) sound::captured(static_cast<const float*>(data), int(n / sizeof(float)));
        pa_stream_drop(s);
    }
}

void on_write(pa_stream* s, size_t bytes, void*)
{
    pa_usec_t us;
    int negative;
    if (pa_stream_get_latency(s, &us, &negative) == 0) sound::set_latency(negative ? 0 : int64_t(us));
    while (bytes >= 8) {
        void* data = nullptr;
        size_t n = std::min<size_t>(bytes, 8 * 4800);
        if (pa_stream_begin_write(s, &data, &n) < 0 || !data) return;
        n = std::min(n, bytes) / 8 * 8;
        sound::render(static_cast<float*>(data), int(n / 8));
        if (pa_stream_write(s, data, n, nullptr, 0, PA_SEEK_RELATIVE) < 0) return;
        bytes -= n;
    }
}

struct Found {
    bool yes = false;
};
void found_sink(pa_context*, const pa_sink_info* i, int, void* d)
{
    if (i) static_cast<Found*>(d)->yes = true;
    pa_threaded_mainloop_signal(loop, 0);
}
void found_source(pa_context*, const pa_source_info* i, int, void* d)
{
    if (i) static_cast<Found*>(d)->yes = true;
    pa_threaded_mainloop_signal(loop, 0);
}

// A device that is gone gives the system's own; the test run gets nothing instead, so that it can
// never touch real hardware.
bool pick(const std::string& wanted, bool sink, const char*& name)
{
    name = nullptr;
    if (wanted.empty()) return !testing();
    Found f;
    finish(sink ? pa_context_get_sink_info_by_name(context, wanted.c_str(), found_sink, &f)
                : pa_context_get_source_info_by_name(context, wanted.c_str(), found_source, &f));
    if (f.yes) name = wanted.c_str();
    return f.yes || !testing();
}

void close_stream(pa_stream*& s)
{
    if (!s) return;
    pa_stream_set_read_callback(s, nullptr, nullptr);
    pa_stream_set_write_callback(s, nullptr, nullptr);
    pa_stream_set_state_callback(s, nullptr, nullptr);
    pa_stream_disconnect(s);
    pa_stream_unref(s);
    s = nullptr;
}

const pa_sample_spec mono{PA_SAMPLE_FLOAT32LE, kRate, 1};
const pa_sample_spec stereo{PA_SAMPLE_FLOAT32LE, kRate, 2};

// ---- the desktop's sound

struct Tap {
    pa_stream* stream;
    uint32_t sink;
    std::vector<float> pcm;
};
std::map<uint32_t, Tap> taps;
std::set<uint32_t> heard_sinks;                // the sink indices the person listens with
std::map<std::string, uint32_t> sink_names;    // sink name to index, from the last look at the sinks
std::string default_sink;                      // the server's default sink name
std::string chosen_output;                     // sound::output_device() as last seen
bool tapping = false, refreshing = false, refresh_again = false;
int64_t refreshed_at = 0;                      // when the last look at sinks and inputs began

void on_tap(pa_stream* s, size_t, void* d)
{
    auto it = taps.find(uint32_t(uintptr_t(d)));
    const void* data;
    size_t n;
    while (pa_stream_readable_size(s) > 0 && pa_stream_peek(s, &data, &n) == 0 && n > 0) {
        if (data && it != taps.end()) {
            auto& pcm = it->second.pcm;
            auto f = static_cast<const float*>(data);
            pcm.insert(pcm.end(), f, f + n / sizeof(float));
            // More than 120 ms waiting means our clock is slower than theirs: catch up.
            if (pcm.size() > 2 * 5760) pcm.erase(pcm.begin(), pcm.end() - 2 * 2880);
        }
        pa_stream_drop(s);
    }
}

void untap(uint32_t index)
{
    auto it = taps.find(index);
    if (it == taps.end()) return;
    close_stream(it->second.stream);
    taps.erase(it);
}

bool official_discord(const pa_sink_input_info* i)
{
    const char* bin = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_BINARY);
    if (!bin) return false;
    return !strcasecmp(bin, "Discord") || !strcasecmp(bin, "DiscordCanary") || !strcasecmp(bin, "DiscordPTB");
}

// The sinks the person listens with: the server's default sink, the output chosen for bludcord (which
// may be a virtual sink, and then counts as heard too) and the sink our own playback is on. In a test
// run only the sink the test names, never the desktop's.
void heard_from_names()
{
    heard_sinks.clear();
    if (!tapping) return;
    auto add = [&](const char* name) {
        if (!name || !*name) return;
        auto it = sink_names.find(name);
        if (it != sink_names.end()) heard_sinks.insert(it->second);
    };
    if (testing()) {
        // A test hears only the sink it names, or (with none named) the output it chose, never the desk.
        const char* only = getenv("BLUDCORD_AV_TEST_SINK");
        if (only && *only) heard_sinks.insert(uint32_t(atoi(only)));
        else if (!chosen_output.empty()) add(chosen_output.c_str());
        else add(default_sink.c_str());
        return;
    }
    add(default_sink.c_str());
    add(chosen_output.c_str());
    if (out && PA_STREAM_IS_GOOD(pa_stream_get_state(out)) && pa_stream_get_state(out) == PA_STREAM_READY)
        add(pa_stream_get_device_name(out));
}

void on_player(pa_context* c, const pa_sink_input_info* i, int, void*)
{
    if (!i || !tapping) return;
    const char* pid = pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_ID);
    bool allowed = i->client != pa_context_get_index(c) && !(pid && atoi(pid) == getpid()) && !official_discord(i);
    auto it = taps.find(i->index);
    if (!allowed || !heard_sinks.contains(i->sink) || (it == taps.end() && taps.size() >= 32)) {
        if (it != taps.end()) untap(it->first);
        return;
    }
    if (it != taps.end()) {
        it->second.sink = i->sink;  // moved, still on a sink the person listens with
        return;
    }
    pa_stream* s = pa_stream_new(c, "Shared sound", &stereo, nullptr);
    if (!s) return;
    pa_stream_set_monitor_stream(s, i->index);
    pa_stream_set_read_callback(s, on_tap, reinterpret_cast<void*>(uintptr_t(i->index)));
    pa_buffer_attr a{uint32_t(-1), uint32_t(-1), uint32_t(-1), uint32_t(-1), 8 * 960};
    if (pa_stream_connect_record(s, nullptr, &a, pa_stream_flags_t(PA_STREAM_ADJUST_LATENCY | PA_STREAM_DONT_MOVE)) < 0) {
        pa_stream_unref(s);
        return;
    }
    say("desktop sound: listening to player %u", i->index);
    taps[i->index] = {s, i->sink, {}};
}

void refresh_sinks(pa_context* c);

void on_check_input(pa_context* c, const pa_sink_input_info* i, int eol, void*)
{
    if (!i) {
        if (eol) {
            refreshing = false;
            if (refresh_again && tapping) refresh_sinks(c);
        }
        return;
    }
    on_player(c, i, 0, nullptr);
}

void on_sink(pa_context* c, const pa_sink_info* i, int eol, void*)
{
    if (!tapping) return;
    if (!eol) {
        if (i) sink_names[i->name] = i->index;
        return;
    }
    heard_from_names();
    if (auto op = pa_context_get_sink_input_info_list(c, on_check_input, nullptr)) {
        pa_operation_unref(op);
        return;
    }
    refreshing = false;
    if (refresh_again) refresh_sinks(c);
}

void on_server(pa_context* c, const pa_server_info* i, void*)
{
    if (!tapping) return;
    if (i && i->default_sink_name) default_sink = i->default_sink_name;
    sink_names.clear();
    if (auto op = pa_context_get_sink_info_list(c, on_sink, nullptr)) {
        pa_operation_unref(op);
        return;
    }
    refreshing = false;
    if (refresh_again) refresh_sinks(c);
}

// Reads the default sink, all sinks and all sink inputs again, without waiting: whatever is heard is
// tapped, whatever is not heard (or moved to a sink that is not) is let go of.
void refresh_sinks(pa_context* c)
{
    if (!c || !tapping) return;
    if (refreshing) {
        refresh_again = true;
        return;
    }
    refreshing = true;
    refresh_again = false;
    refreshed_at = now_ms();
    if (auto op = pa_context_get_server_info(c, on_server, nullptr)) pa_operation_unref(op);
    else refreshing = false;
}

void on_change(pa_context* c, pa_subscription_event_type_t t, uint32_t index, void*)
{
    if (!tapping) return;
    auto facility = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    auto what = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    if (facility == PA_SUBSCRIPTION_EVENT_SINK_INPUT) {
        if (what == PA_SUBSCRIPTION_EVENT_REMOVE) untap(index);
        else if (auto op = pa_context_get_sink_input_info(c, index, on_player, nullptr)) pa_operation_unref(op);
    }
    else if (facility == PA_SUBSCRIPTION_EVENT_SINK || facility == PA_SUBSCRIPTION_EVENT_SERVER) refresh_sinks(c);
}

} // namespace

bool open_in(const std::string& device)
{
    std::lock_guard guard(outer);
    if (!connect()) return false;
    Lock lock;
    const char* name;
    if (!pick(device, false, name)) return false;
    in = pa_stream_new(context, "Microphone", &mono, nullptr);
    if (!in) return false;
    pa_stream_set_state_callback(in, wake_stream, nullptr);
    pa_stream_set_read_callback(in, on_read, nullptr);
    pa_buffer_attr a{uint32_t(-1), uint32_t(-1), uint32_t(-1), uint32_t(-1), 4 * kTick};
    int flags = PA_STREAM_ADJUST_LATENCY | (testing() ? PA_STREAM_DONT_MOVE : 0);
    if (pa_stream_connect_record(in, name, &a, pa_stream_flags_t(flags)) < 0 || !settled(in)) {
        close_stream(in);
        return false;
    }
    return true;
}

void close_in()
{
    Lock lock;
    if (loop) close_stream(in);
}

bool open_out(const std::string& device)
{
    std::lock_guard guard(outer);
    if (!connect()) return false;
    Lock lock;
    const char* name;
    if (!pick(device, true, name)) return false;
    out = pa_stream_new(context, "Sound", &stereo, nullptr);
    if (!out) return false;
    pa_stream_set_state_callback(out, wake_stream, nullptr);
    pa_stream_set_write_callback(out, on_write, nullptr);
    pa_buffer_attr a{uint32_t(-1), 8 * kFrame * 2, 0, 8 * kTick, uint32_t(-1)};
    int flags = PA_STREAM_ADJUST_LATENCY | PA_STREAM_AUTO_TIMING_UPDATE | PA_STREAM_INTERPOLATE_TIMING
        | (testing() ? PA_STREAM_DONT_MOVE : 0);
    if (pa_stream_connect_playback(out, name, &a, pa_stream_flags_t(flags), nullptr, nullptr) < 0 || !settled(out)) {
        close_stream(out);
        return false;
    }
    return true;
}

void close_out()
{
    Lock lock;
    if (loop) close_stream(out);
}

bool in_good()
{
    Lock lock;
    return loop && in && PA_STREAM_IS_GOOD(pa_stream_get_state(in));
}

bool out_good()
{
    Lock lock;
    return loop && out && PA_STREAM_IS_GOOD(pa_stream_get_state(out));
}

void close()
{
    std::lock_guard guard(outer);
    if (!in && !out && !tapping) drop_all();
}

bool devices(std::vector<Device>& inputs, std::vector<Device>& outputs)
{
    std::lock_guard guard(outer);
    if (!connect()) return false;
    Lock lock;
    finish(pa_context_get_source_info_list(context, [](pa_context*, const pa_source_info* i, int, void* d) {
        if (i && i->monitor_of_sink == PA_INVALID_INDEX)
            static_cast<std::vector<Device>*>(d)->push_back({i->name, i->description ? i->description : i->name});
        pa_threaded_mainloop_signal(loop, 0);
    }, &inputs));
    finish(pa_context_get_sink_info_list(context, [](pa_context*, const pa_sink_info* i, int, void* d) {
        if (i) static_cast<std::vector<Device>*>(d)->push_back({i->name, i->description ? i->description : i->name});
        pa_threaded_mainloop_signal(loop, 0);
    }, &outputs));
    return true;
}

bool open_desktop(const DesktopWish&)
{
    std::lock_guard guard(outer);
    if (!connect()) return false;
    Lock lock;
    tapping = true;
    chosen_output = sound::output_device();
    refreshing = refresh_again = false;
    refreshed_at = 0;
    pa_context_set_subscribe_callback(context, on_change, nullptr);
    auto mask = pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK_INPUT | PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER);
    finish(pa_context_subscribe(context, mask, [](pa_context* c, int, void*) { wake(c, nullptr); }, nullptr));
    refresh_sinks(context);
    return true;
}

void read_desktop(float* pcm, int frames)
{
    std::fill(pcm, pcm + 2 * frames, 0.0f);
    Lock lock;
    if (!loop) return;
    if (tapping) {
        // PipeWire does not always say when a stream moved, so the sinks and players are looked at
        // again twice a second as well as on every event.
        std::string chosen = sound::output_device();
        if (chosen != chosen_output) {
            chosen_output = chosen;
            refresh_sinks(context);
        }
        else if (now_ms() - refreshed_at >= 500) refresh_sinks(context);
    }
    for (auto& [index, tap] : taps) {
        size_t n = std::min(tap.pcm.size(), size_t(frames) * 2);
        for (size_t i = 0; i < n; ++i) pcm[i] += tap.pcm[i];
        tap.pcm.erase(tap.pcm.begin(), tap.pcm.begin() + long(n));
    }
    for (int i = 0; i < 2 * frames; ++i) pcm[i] = std::clamp(pcm[i], -1.0f, 1.0f);
}

void close_desktop()
{
    Lock lock;
    if (!loop || !tapping) return;
    tapping = false;
    pa_context_set_subscribe_callback(context, nullptr, nullptr);
    while (!taps.empty()) untap(taps.begin()->first);
    heard_sinks.clear();
    sink_names.clear();
    refreshing = refresh_again = false;
}

bool choose_test(std::string& why)
{
    why.clear();
    return true;
}

} // namespace pulse
