// The screen: the desktop's portal asks the person what to share and gives a PipeWire stream of it.
#include "video.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <map>
#include <optional>

#include <fcntl.h>
#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/video/format-utils.h>
#include <sys/prctl.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

namespace {

const char* const kPortal = "org.freedesktop.portal.Desktop";
const char* const kPath = "/org/freedesktop/portal/desktop";
const char* const kCast = "org.freedesktop.portal.ScreenCast";
const char* const kNot = "The desktop did not share the screen.";

// The portal looks up in /proc who asks it, and refuses those it cannot look up, as us: see sandbox().
// It does so at the first question and remembers it for the connection, so /proc is open that long.
struct Seen {
    int was = prctl(PR_GET_DUMPABLE);
    Seen() { prctl(PR_SET_DUMPABLE, 1, 0, 0, 0); }
    ~Seen() { prctl(PR_SET_DUMPABLE, was, 0, 0, 0); }
    Seen(const Seen&) = delete;
};

// One conversation with the portal. Everything on the thread that made it.
class Portal {
  public:
    ~Portal()
    {
        if (!session_.empty()) close(session_, "org.freedesktop.portal.Session");
        sd_bus_slot_unref(closed_slot_);
        sd_bus_flush_close_unref(bus_);
    }

    // The PipeWire connection and the node in it; false with the reason.
    bool open(int& fd, uint32_t& node, std::string& why, const std::function<bool()>& stopped)
    {
        why = "The desktop has no way to share the screen (xdg-desktop-portal).";
        if (sd_bus_open_user(&bus_) < 0) return false;
        stopped_ = stopped;

        sd_bus_message* m = nullptr;
        begin(&m, "CreateSession");
        sd_bus_message_open_container(m, 'a', "{sv}");
        token(m);
        std::string name = "bludcord" + std::to_string(getpid()) + "_" + std::to_string(now_us());
        sd_bus_message_append(m, "{sv}", "session_handle_token", "s", name.c_str());
        sd_bus_message_close_container(m);
        if (!call(m, true) || session_.empty()) {
            if (refused_) why = kNot;
            return false;
        }
        sd_bus_match_signal(bus_, &closed_slot_, kPortal, session_.c_str(), "org.freedesktop.portal.Session", "Closed",
                            [](sd_bus_message*, void* self, sd_bus_error*) {
                                static_cast<Portal*>(self)->closed_ = true;
                                return 0;
                            }, this);

        uint32_t cursors = 0, types = 0;
        sd_bus_get_property_trivial(bus_, kPortal, kPath, kCast, "AvailableCursorModes", nullptr, 'u', &cursors);
        sd_bus_get_property_trivial(bus_, kPortal, kPath, kCast, "AvailableSourceTypes", nullptr, 'u', &types);
        begin(&m, "SelectSources");
        sd_bus_message_append(m, "o", session_.c_str());
        sd_bus_message_open_container(m, 'a', "{sv}");
        token(m);
        sd_bus_message_append(m, "{sv}", "types", "u", types & 3 ? types & 3 : 1u);
        sd_bus_message_append(m, "{sv}", "multiple", "b", 0);
        if (cursors & 2) sd_bus_message_append(m, "{sv}", "cursor_mode", "u", 2u);
        sd_bus_message_close_container(m);
        // Some desktops ask the person here already, others at the start.
        if (!call(m)) {
            why = answer_ == 1 ? "" : kNot;
            return false;
        }

        begin(&m, "Start");
        sd_bus_message_append(m, "os", session_.c_str(), "");
        sd_bus_message_open_container(m, 'a', "{sv}");
        token(m);
        sd_bus_message_close_container(m);
        if (!call(m) || !found_) {
            why = answer_ == 1 ? "" : kNot;
            return false;
        }
        node = node_;

        sd_bus_message* reply = nullptr;
        int got = -1;
        if (sd_bus_call_method(bus_, kPortal, kPath, kCast, "OpenPipeWireRemote", nullptr, &reply, "oa{sv}", session_.c_str(), 0) < 0
            || sd_bus_message_read(reply, "h", &got) < 0 || (fd = fcntl(got, F_DUPFD_CLOEXEC, 3)) < 0) {
            sd_bus_message_unref(reply);
            why = kNot;
            return false;
        }
        sd_bus_message_unref(reply);
        return true;
    }

    // Waits a moment for the person to end the sharing from the desktop's side.
    bool closed(int wait_ms)
    {
        turn(wait_ms);
        return closed_;
    }

  private:
    void begin(sd_bus_message** m, const char* method)
    {
        *m = nullptr;
        sd_bus_message_new_method_call(bus_, m, kPortal, kPath, kCast, method);
    }

    // Ends a request or the session. Not waited for: while it asks the person, a portal may answer nobody.
    void close(const std::string& path, const char* interface)
    {
        sd_bus_message* m = nullptr;
        if (sd_bus_message_new_method_call(bus_, &m, kPortal, path.c_str(), interface, "Close") < 0) return;
        sd_bus_message_set_expect_reply(m, 0);
        sd_bus_send(bus_, m, nullptr);
        sd_bus_message_unref(m);
    }

    void token(sd_bus_message* m)
    {
        static std::atomic<int> count{0};
        token_ = "bludcord" + std::to_string(getpid()) + "r" + std::to_string(++count);
        sd_bus_message_append(m, "{sv}", "handle_token", "s", token_.c_str());
    }

    void turn(int wait_ms)
    {
        int r;
        while ((r = sd_bus_process(bus_, nullptr)) > 0) {}
        if (r < 0) closed_ = true;
        else sd_bus_wait(bus_, uint64_t(wait_ms) * 1000);
        while (sd_bus_process(bus_, nullptr) > 0) {}
    }

    static int answered(sd_bus_message* m, void* user, sd_bus_error*)
    {
        auto& self = *static_cast<Portal*>(user);
        uint32_t code = 2;
        sd_bus_message_read(m, "u", &code);
        self.answer_ = int(code);
        if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return 0;
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char* key = "";
            sd_bus_message_read(m, "s", &key);
            if (!strcmp(key, "session_handle")) {
                const char* s = nullptr;
                char type;
                const char* inside;
                sd_bus_message_peek_type(m, &type, &inside);
                if (inside && sd_bus_message_read(m, "v", inside, &s) > 0 && s && sd_bus_object_path_is_valid(s)) self.session_ = s;
            }
            else if (!strcmp(key, "streams") && sd_bus_message_enter_container(m, 'v', "a(ua{sv})") > 0) {
                if (sd_bus_message_enter_container(m, 'a', "(ua{sv})") > 0) {
                    if (sd_bus_message_enter_container(m, 'r', "ua{sv}") > 0) {
                        self.found_ = sd_bus_message_read(m, "u", &self.node_) > 0;
                        sd_bus_message_skip(m, "a{sv}");
                        sd_bus_message_exit_container(m);
                    }
                    while (sd_bus_message_skip(m, "(ua{sv})") > 0) {}
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }
            else sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
        }
        return 0;
    }

    // Every request answers by a signal on an object named after us and the token.
    bool call(sd_bus_message* m, bool first = false)
    {
        const char* me = nullptr;
        sd_bus_get_unique_name(bus_, &me);
        std::string sender = me ? me + 1 : "";
        std::replace(sender.begin(), sender.end(), '.', '_');
        std::string path = std::string(kPath) + "/request/" + sender + "/" + token_;
        sd_bus_slot* slot = nullptr;
        answer_ = -1;
        sd_bus_match_signal(bus_, &slot, kPortal, path.c_str(), "org.freedesktop.portal.Request", "Response", answered, this);
        sd_bus_error error = SD_BUS_ERROR_NULL;
        int r;
        {
            std::optional<Seen> seen;
            if (first) seen.emplace();
            r = sd_bus_call(bus_, m, 10000000, &error, nullptr);
        }
        refused_ = sd_bus_error_has_name(&error, "org.freedesktop.portal.Error.NotAllowed");
        if (r < 0) say("portal: %s", error.message ? error.message : strerror(-r));
        sd_bus_error_free(&error);
        sd_bus_message_unref(m);
        while (r >= 0 && answer_ < 0 && !closed_ && !stopped_()) turn(200);
        if (r >= 0 && answer_ < 0 && !closed_) close(path, "org.freedesktop.portal.Request");
        sd_bus_slot_unref(slot);
        return answer_ == 0;
    }

    sd_bus* bus_ = nullptr;
    sd_bus_slot* closed_slot_ = nullptr;
    std::function<bool()> stopped_;
    std::string token_, session_;
    int answer_ = -1;
    uint32_t node_ = 0;
    bool found_ = false, closed_ = false, refused_ = false;
};

const std::map<uint32_t, AVPixelFormat> kFormats{
    {SPA_VIDEO_FORMAT_BGRx, AV_PIX_FMT_BGR0}, {SPA_VIDEO_FORMAT_BGRA, AV_PIX_FMT_BGR0},
    {SPA_VIDEO_FORMAT_RGBx, AV_PIX_FMT_RGB0}, {SPA_VIDEO_FORMAT_RGBA, AV_PIX_FMT_RGB0},
    {SPA_VIDEO_FORMAT_xRGB, AV_PIX_FMT_0RGB}, {SPA_VIDEO_FORMAT_xBGR, AV_PIX_FMT_0BGR},
    {SPA_VIDEO_FORMAT_xBGR_210LE, AV_PIX_FMT_X2BGR10LE}, {SPA_VIDEO_FORMAT_xRGB_210LE, AV_PIX_FMT_X2RGB10LE},
    {SPA_VIDEO_FORMAT_BGR, AV_PIX_FMT_BGR24}, {SPA_VIDEO_FORMAT_RGB, AV_PIX_FMT_RGB24}};

class Cast : public Camera {
  public:
    Cast(Got got, Gone gone) : got_(std::move(got)), gone_(std::move(gone)) {}

    ~Cast() override
    {
        stop_ = true;
        if (watch_.joinable()) watch_.join();
        if (loop_) pw_thread_loop_stop(loop_);
        if (stream_) pw_stream_destroy(stream_);
        if (core_) pw_core_disconnect(core_);
        if (context_) pw_context_destroy(context_);
        if (loop_) pw_thread_loop_destroy(loop_);
    }

    // `fd` < 0: the ordinary PipeWire of this session (tests).
    bool open(int fd, uint32_t node, int fps, std::string& why)
    {
        why = "The desktop's picture stream could not be opened.";
        static std::once_flag once;
        std::call_once(once, [] { pw_init(nullptr, nullptr); });
        loop_ = pw_thread_loop_new("av-screen", nullptr);
        if (!loop_) return false;
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!context_ || pw_thread_loop_start(loop_) < 0) return false;
        pw_thread_loop_lock(loop_);
        core_ = fd >= 0 ? pw_context_connect_fd(context_, fd, nullptr, 0) : pw_context_connect(context_, nullptr, 0);
        bool ok = core_ && start(node, fps);
        pw_thread_loop_unlock(loop_);
        return ok;
    }

    void watch(std::unique_ptr<Portal> portal)
    {
        portal_ = std::move(portal);
        watch_ = std::thread([this] {
            name_thread("av-portal");
            while (!stop_)
                if (portal_->closed(500)) {
                    gone_("");
                    break;
                }
            portal_.reset();
        });
    }

  private:
    bool start(uint32_t node, int fps)
    {
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.state_changed = [](void* self, pw_stream_state, pw_stream_state now, const char* error) {
                say("screen: stream is %s %s", pw_stream_state_as_string(now), error ? error : "");
                auto& c = *static_cast<Cast*>(self);
                if (now == PW_STREAM_STATE_STREAMING) c.ran_ = true;
                if (!c.stop_ && (now == PW_STREAM_STATE_ERROR || (c.ran_ && now == PW_STREAM_STATE_UNCONNECTED))) c.gone_("");
            };
            e.param_changed = [](void* self, uint32_t id, const spa_pod* p) { static_cast<Cast*>(self)->format(id, p); };
            e.process = [](void* self) { static_cast<Cast*>(self)->process(); };
            return e;
        }();
        stream_ = pw_stream_new(core_, "bludcord screen", pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                                         PW_KEY_MEDIA_ROLE, "Screen", nullptr));
        if (!stream_) return false;
        pw_stream_add_listener(stream_, &listener_, &events, this);
        uint8_t room[2048];
        spa_pod_builder b;
        spa_pod_builder_init(&b, room, sizeof room);
        spa_rectangle size{1920, 1080}, least{1, 1}, most{16384, 16384};
        spa_fraction rate{uint32_t(fps), 1}, slow{0, 1}, fast{240, 1};
        // No modifier is offered, so the compositor hands over plain memory and not a GPU's.
        spa_pod_frame f;
        spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
                            SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), 0);
        spa_pod_frame choice;
        spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_format, 0);
        spa_pod_builder_push_choice(&b, &choice, SPA_CHOICE_Enum, 0);
        spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_BGRx);
        for (auto& [id, unused] : kFormats) spa_pod_builder_id(&b, id);
        spa_pod_builder_pop(&b, &choice);
        spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&size, &least, &most),
                            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&rate, &slow, &fast), 0);
        const spa_pod* params[1] = {static_cast<spa_pod*>(spa_pod_builder_pop(&b, &f))};
        return pw_stream_connect(stream_, PW_DIRECTION_INPUT, node, pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                 params, 1) >= 0;
    }

    void format(uint32_t id, const spa_pod* p)
    {
        if (id != SPA_PARAM_Format || !p) return;
        spa_video_info_raw info{};
        if (spa_format_video_raw_parse(p, &info) < 0) return;
        auto it = kFormats.find(info.format);
        pixels_ = it == kFormats.end() ? AV_PIX_FMT_NONE : it->second;
        w_ = int(std::min(info.size.width, 16384u));
        h_ = int(std::min(info.size.height, 16384u));
        say("screen: %dx%d %s", w_, h_, spa_debug_type_find_short_name(spa_type_video_format, info.format));
        uint8_t room[1024];
        spa_pod_builder b;
        spa_pod_builder_init(&b, room, sizeof room);
        const spa_pod* params[3];
        params[0] = static_cast<spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
        params[1] = static_cast<spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
            SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size, SPA_POD_Int(int(sizeof(spa_meta_header)))));
        params[2] = static_cast<spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
            SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop), SPA_PARAM_META_size, SPA_POD_Int(int(sizeof(spa_meta_region)))));
        pw_stream_update_params(stream_, params, 3);
    }

    void process()
    {
        pw_buffer* last = nullptr;
        while (auto b = pw_stream_dequeue_buffer(stream_)) {
            if (last) pw_stream_queue_buffer(stream_, last);
            last = b;
        }
        if (!last) return;
        picture(last->buffer);
        pw_stream_queue_buffer(stream_, last);
    }

    void picture(spa_buffer* b)
    {
        if (stop_ || pixels_ == AV_PIX_FMT_NONE || b->n_datas < 1 || !b->datas[0].data) return;
        auto header = static_cast<spa_meta_header*>(spa_buffer_find_meta_data(b, SPA_META_Header, sizeof(spa_meta_header)));
        if (header && header->flags & SPA_META_HEADER_FLAG_CORRUPTED) return;
        auto& d = b->datas[0];
        if (d.chunk->size == 0 || d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) return;
        int x = 0, y = 0, w = w_, h = h_;
        auto crop = static_cast<spa_meta_region*>(spa_buffer_find_meta_data(b, SPA_META_VideoCrop, sizeof(spa_meta_region)));
        if (crop && spa_meta_region_is_valid(crop)) {
            x = std::clamp(crop->region.position.x, 0, w_);
            y = std::clamp(crop->region.position.y, 0, h_);
            w = std::min(int(std::min(crop->region.size.width, 16384u)), w_ - x);
            h = std::min(int(std::min(crop->region.size.height, 16384u)), h_ - y);
        }
        int each = pixels_ == AV_PIX_FMT_BGR24 || pixels_ == AV_PIX_FMT_RGB24 ? 3 : 4;
        int stride = d.chunk->stride > 0 ? d.chunk->stride : w_ * each;
        if (w < 2 || h < 2 || stride < w_ * each || d.chunk->offset > d.maxsize) return;
        if (size_t(stride) * size_t(y + h - 1) + size_t(x + w) * size_t(each) > d.maxsize - d.chunk->offset) return;
        auto from = static_cast<uint8_t*>(d.data) + d.chunk->offset + y * stride + x * each;
        auto f = av_frame_alloc();
        f->format = pixels_;
        f->width = w;
        f->height = h;
        if (av_frame_get_buffer(f, 0) == 0) {
            for (int r = 0; r < h; ++r) memcpy(f->data[0] + r * f->linesize[0], from + r * stride, size_t(w * each));
            got_(f);
        }
        av_frame_free(&f);
    }

    Got got_;
    Gone gone_;
    std::atomic<bool> stop_{false};
    bool ran_ = false;
    pw_thread_loop* loop_ = nullptr;
    pw_context* context_ = nullptr;
    pw_core* core_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_hook listener_{};
    AVPixelFormat pixels_ = AV_PIX_FMT_NONE;
    int w_ = 0, h_ = 0;
    std::unique_ptr<Portal> portal_;
    std::thread watch_;
};

} // namespace

std::unique_ptr<Camera> open_screen(const std::string&, int fps, Camera::Got got, Camera::Gone gone, std::string& why,
                                    std::function<bool()> stopped)
{
    // Tests get a made-up screen and never the person's; only a portal on a bus of their own is asked.
    if (testing() && !getenv("BLUDCORD_AV_TEST_PORTAL")) return open_pattern(1280, 720, fps, std::move(got), std::move(gone));
    auto portal = std::make_unique<Portal>();
    int fd = -1;
    uint32_t node = 0;
    if (!portal->open(fd, node, why, stopped)) return nullptr;
    auto cast = std::make_unique<Cast>(std::move(got), std::move(gone));
    if (!cast->open(fd, node, fps, why)) return nullptr;
    cast->watch(std::move(portal));
    return cast;
}

// The desktop's portal asks by itself: there is nothing to list or to picture here.
bool screen_asks() { return true; }
std::vector<ScreenItem> screen_items() { return {}; }
void screen_used(const std::string&) {}
bool screen_size(const std::string&, int&, int&) { return false; }
AVFrame* screen_picture(const ScreenItem&, int, int) { return nullptr; }
