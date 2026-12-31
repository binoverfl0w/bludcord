// A made-up desktop portal with a made-up screen (left red, right blue), for a D-Bus and a PipeWire
// of the test's own. SIGUSR1 ends the sharing as the desktop would. portal yes|no|early|busy: no is a
// person who shares nothing; with early they are asked, and say so, when the sources are chosen, as
// some desktops do it; busy answers nobody while the person has yet to choose, as those do too.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include <csignal>
#include <fcntl.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

static constexpr int W = 640, H = 360;
static bool yes, early, busy;
static std::atomic<bool> finish{false};
static sd_bus* bus;
static std::string session;
static pw_stream* stream;

static int respond(sd_bus_message* m, const char* token, uint32_t code, const char* key, const char* value, uint32_t node)
{
    std::string who = sd_bus_message_get_sender(m) + 1;
    for (char& c : who) if (c == '.') c = '_';
    std::string path = "/org/freedesktop/portal/desktop/request/" + who + "/" + token;
    sd_bus_reply_method_return(m, "o", path.c_str());
    sd_bus_message* s = nullptr;
    sd_bus_message_new_signal(bus, &s, path.c_str(), "org.freedesktop.portal.Request", "Response");
    sd_bus_message_append(s, "u", code);
    sd_bus_message_open_container(s, 'a', "{sv}");
    if (key) sd_bus_message_append(s, "{sv}", key, "s", value);
    if (node) {
        sd_bus_message_append(s, "{sv}", "persist_mode", "u", 0u);
        sd_bus_message_append(s, "{sv}", "streams", "a(ua{sv})", 1, node, 1, "size", "(ii)", W, H);
    }
    sd_bus_message_close_container(s);
    sd_bus_send(bus, s, nullptr);
    sd_bus_message_unref(s);
    return 1;
}

static std::map<std::string, std::string> options(sd_bus_message* m)
{
    std::map<std::string, std::string> out;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return out;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *k = "", *v = "", *inside;
        char t;
        sd_bus_message_read(m, "s", &k);
        sd_bus_message_peek_type(m, &t, &inside);
        if (!strcmp(inside, "s")) sd_bus_message_read(m, "v", "s", &v);
        else sd_bus_message_skip(m, "v");
        out[k] = v;
        sd_bus_message_exit_container(m);
    }
    return out;
}

// As the real one: who asks is looked up in /proc at their first question, and remembered.
static bool known(sd_bus_message* m, sd_bus_error* error)
{
    static std::set<std::string> all;
    std::string who = sd_bus_message_get_sender(m);
    if (all.count(who)) return true;
    sd_bus_creds* c = nullptr;
    pid_t pid = 0;
    sd_bus_get_name_creds(bus, who.c_str(), SD_BUS_CREDS_PID, &c);
    sd_bus_creds_get_pid(c, &pid);
    sd_bus_creds_unref(c);
    std::string root = "/proc/" + std::to_string(pid) + "/root";
    int fd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        sd_bus_error_setf(error, "org.freedesktop.portal.Error.NotAllowed", "Portal operation not allowed: Unable to open %s", root.c_str());
        return false;
    }
    close(fd);
    return all.insert(who).second;
}

static int create(sd_bus_message* m, void*, sd_bus_error* error)
{
    if (!known(m, error)) return -EACCES;
    auto o = options(m);
    session = "/org/freedesktop/portal/desktop/session/x/" + o["session_handle_token"];
    return respond(m, o["handle_token"].c_str(), 0, "session_handle", session.c_str(), 0);
}
static int select_sources(sd_bus_message* m, void*, sd_bus_error* error)
{
    if (!known(m, error)) return -EACCES;
    const char* s;
    sd_bus_message_read(m, "o", &s);
    if (busy) {
        std::string who = sd_bus_message_get_sender(m) + 1;
        for (char& c : who) if (c == '.') c = '_';
        sd_bus_reply_method_return(m, "o", ("/org/freedesktop/portal/desktop/request/" + who + "/" + options(m)["handle_token"]).c_str());
        sd_bus_flush(bus);
        sleep(12);
        return 1;
    }
    return respond(m, options(m)["handle_token"].c_str(), session != s ? 2 : early ? 1 : 0, nullptr, nullptr, 0);
}
static int start(sd_bus_message* m, void*, sd_bus_error* error)
{
    if (!known(m, error)) return -EACCES;
    const char *s, *parent;
    sd_bus_message_read(m, "os", &s, &parent);
    return respond(m, options(m)["handle_token"].c_str(), yes ? 0 : 1, nullptr, nullptr, yes ? pw_stream_get_node_id(stream) : 0);
}
static int remote(sd_bus_message* m, void*, sd_bus_error*)
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/pipewire-0", getenv("XDG_RUNTIME_DIR"));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) return -EIO;
    int r = sd_bus_reply_method_return(m, "h", fd);
    close(fd);
    return r;
}
static int modes(sd_bus*, const char*, const char*, const char*, sd_bus_message* m, void*, sd_bus_error*)
{
    return sd_bus_message_append(m, "u", 3u);
}
static const sd_bus_vtable table[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "a{sv}", "o", create, 0),
    SD_BUS_METHOD("SelectSources", "oa{sv}", "o", select_sources, 0),
    SD_BUS_METHOD("Start", "osa{sv}", "o", start, 0),
    SD_BUS_METHOD("OpenPipeWireRemote", "oa{sv}", "h", remote, 0),
    SD_BUS_PROPERTY("AvailableCursorModes", "u", modes, 0, 0),
    SD_BUS_PROPERTY("AvailableSourceTypes", "u", modes, 0, 0),
    SD_BUS_VTABLE_END};

static void draw(void*)
{
    auto b = pw_stream_dequeue_buffer(stream);
    if (!b) return;
    auto& d = b->buffer->datas[0];
    if (d.data) {
        auto p = static_cast<uint32_t*>(d.data);
        for (int i = 0; i < W * H; ++i) p[i] = i % W < W / 2 ? 0xFF0000 : 0x0000FF;
        d.chunk->offset = 0;
        d.chunk->stride = W * 4;
        d.chunk->size = W * H * 4;
    }
    pw_stream_queue_buffer(stream, b);
}

static void param(void*, uint32_t id, const spa_pod* p)
{
    if (id != SPA_PARAM_Format || !p) return;
    uint8_t room[512];
    spa_pod_builder b;
    spa_pod_builder_init(&b, room, sizeof room);
    const spa_pod* params[1] = {static_cast<spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size, SPA_POD_Int(W * H * 4), SPA_PARAM_BUFFERS_stride, SPA_POD_Int(W * 4),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd)))};
    pw_stream_update_params(stream, params, 1);
}

int main(int argc, char** argv)
{
    std::string how = argc > 1 ? argv[1] : "";
    yes = how == "yes", early = how == "early", busy = how == "busy";
    signal(SIGUSR1, [](int) { finish = true; });
    pw_init(nullptr, nullptr);
    auto loop = pw_thread_loop_new("screen", nullptr);
    static pw_stream_events events{};
    events.version = PW_VERSION_STREAM_EVENTS;
    events.process = draw;
    events.param_changed = param;
    pw_thread_loop_lock(loop);
    pw_thread_loop_start(loop);
    stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "made-up screen",
                                  pw_properties_new(PW_KEY_MEDIA_CLASS, "Video/Source", PW_KEY_NODE_NAME, "made-up-screen", nullptr), &events, nullptr);
    uint8_t room[512];
    spa_pod_builder b;
    spa_pod_builder_init(&b, room, sizeof room);
    spa_video_info_raw info{};
    info.format = SPA_VIDEO_FORMAT_BGRx;
    info.size = {W, H};
    info.framerate = {30, 1};
    const spa_pod* params[1] = {spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
    pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, pw_stream_flags(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
    pw_thread_loop_unlock(loop);
    for (int i = 0; i < 100 && pw_stream_get_node_id(stream) == SPA_ID_INVALID; ++i) usleep(20000);

    if (sd_bus_open_user(&bus) < 0) return 1;
    sd_bus_add_object_vtable(bus, nullptr, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast", table, nullptr);
    if (sd_bus_request_name(bus, "org.freedesktop.portal.Desktop", 0) < 0) return 1;
    puts("ready");
    fflush(stdout);
    for (;;) {
        while (sd_bus_process(bus, nullptr) > 0) {}
        sd_bus_wait(bus, 33000);
        pw_thread_loop_lock(loop);
        if (pw_stream_get_state(stream, nullptr) == PW_STREAM_STATE_STREAMING) pw_stream_trigger_process(stream);
        pw_thread_loop_unlock(loop);
        if (finish.exchange(false))
            sd_bus_emit_signal(bus, session.c_str(), "org.freedesktop.portal.Session", "Closed", "a{sv}", 0);
    }
}
