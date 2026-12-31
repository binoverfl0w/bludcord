// Pictures of a call: decoding other people's, and capturing and encoding our own.
#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "film.hpp"
#include "rtp.hpp"

struct AVCodecContext;
struct Json;

bool can_decode(Codec codec);
void close_codec(AVCodecContext*);
// Only decoders from a short list, set up without surprises. Null if there is none.
AVCodecContext* open_decoder(int id, const void* parameters, bool live);

class Watcher {
  public:
    // `bad` asks for a new key frame, `sized` tells the real size. Both on the watcher's own thread.
    Watcher(std::string key, int w, int h, std::function<void()> bad, std::function<void(int, int)> sized);
    ~Watcher();
    void size(int w, int h) { film_.size(w, h); }
    void frame(Codec codec, Frame frame);

  private:
    void run();
    std::mutex m_;
    std::condition_variable wake_;
    std::deque<std::pair<Codec, Frame>> queue_;
    size_t bytes_ = 0;
    bool stop_ = false, poked_ = false, broken_ = false;
    std::function<void()> bad_;
    std::function<void(int, int)> sized_;
    Film film_;
    std::thread thread_;
};

// Where our own pictures come from. The pictures are handed to `got` on the source's own thread.
class Camera {
  public:
    using Got = std::function<void(AVFrame*)>;   // takes a reference if it wants to keep it
    using Gone = std::function<void(std::string why)>;
    virtual ~Camera() = default;
};

// Null, with `why` in plain words, if it cannot be opened.
std::unique_ptr<Camera> open_camera(const std::string& device, int w, int h, int fps, Camera::Got got, Camera::Gone gone, std::string& why);
// `source` is one of the ids of screen_items(): "m:<number>" or "w:<number>" on Windows, ignored on Linux.
std::unique_ptr<Camera> open_screen(const std::string& source, int fps, Camera::Got got, Camera::Gone gone, std::string& why, std::function<bool()> stopped);
std::unique_ptr<Camera> open_pattern(int w, int h, int fps, Camera::Got got, Camera::Gone gone);  // for tests
struct CameraName {
    std::string id, name;
};
std::vector<CameraName> cameras();

// One thing that can be shared, as the panel lists it.
struct ScreenItem {
    std::string id, kind, name, app;  // id "m:<number>" or "w:<number>"; kind "screen" or "window"
    int w = 0, h = 0;
};
// Whether the system asks itself (the portal on Linux); the list is empty then.
bool screen_asks();
// The screens, left to right, then the windows, those used last first; at most 24 together. With
// BLUDCORD_AV_TEST only the windows named by BLUDCORD_AV_TEST_WINDOW, and no screen.
std::vector<ScreenItem> screen_items();
// Notes that a source was chosen, so that its window comes first next time.
void screen_used(const std::string& id);
// The size of a source that is in the list now; false when it is not there.
bool screen_size(const std::string& id, int& w, int& h);
// A picture of `item` now for the panel, as BGR0 in a frame the caller frees; null if it cannot be had.
// Not much larger than `box_w` x `box_h`: two dozen whole windows would take hundreds of megabytes.
// On Windows it runs on a thread of its own, so that nothing waits for another program's window.
AVFrame* screen_picture(const ScreenItem& item, int box_w, int box_h);
// The `screens` command: the list and its small live pictures, until told off or five minutes pass.
void screens_command(const Json& c);
void screens_stop();

// The most bits a second a share of w x h at `fps` pictures uses; the server is told, and the encoder starts there.
int share_top_rate(int w, int h, int fps);

// Encodes a source to H264 for one call.
class Share {
  public:
    struct Plan {
        std::string what, device, source;  // "camera" or "screen"; source from screen_items()
        int w = 1280, h = 720, fps = 30;   // w 0: as large as the source, at most 3840x2160, even
        bool sound = false;
    };
    using Send = std::function<void(const uint8_t* data, size_t size, bool key, int64_t at_us)>;
    // `began` is called with the first picture of the source, whether or not anybody looks; `ended`
    // at most once, when the source stops of itself or never started. `renewed` is called after the
    // first picture of a changed source has been sent (why empty), or when a change could not be
    // made (why says why; the old source keeps running).
    Share(Plan plan, Send send, std::function<void()> began, std::function<void(std::string)> ended,
          std::function<void(std::string)> renewed);
    ~Share();
    Plan plan() const
    {
        std::lock_guard lock(m_);
        return plan_;
    }
    // A screen share can change its source or size without ending: a key frame at once, `began`
    // is not called again, and the picture's size may change.
    void change(Plan plan);
    void need_key() { key_ = true; poke(); }
    void want(int quality, double pixels);          // from the server: 0 pauses
    void loss(double part, double limit);           // how the line does; limit in bits, 0 if unknown
    int rate() const { return rate_; }
    // Whether the person sees what they show, as a film of that name.
    void mirror(bool on, const std::string& key, int w, int h);

  private:
    void run();
    void poke();
    bool open_encoder(int w, int h, int fps);
    void close_encoder();
    Plan plan_;
    Send send_;
    std::function<void()> began_;
    std::function<void(std::string)> ended_;
    std::function<void(std::string)> renewed_;
    mutable std::mutex m_;
    std::condition_variable wake_;
    bool stop_ = false, change_pending_ = false;
    Plan next_plan_;
    AVFrame* newest_;
    bool fresh_ = false;
    std::mutex mirror_m_;  // never taken while holding m_
    std::unique_ptr<Film> mirror_;
    std::atomic<bool> mirror_poked_{false};
    std::atomic<bool> key_{true};
    std::atomic<int> quality_{100};
    std::atomic<double> pixels_{0};
    std::atomic<int> rate_{0};
    int most_ = 0;
    int64_t raised_ = 0, lowered_ = 0;
    AVCodecContext* enc_ = nullptr;
    int enc_rate_ = 0;
    int old_most_ = 0;
    SwsContext* sws_ = nullptr;
    std::thread thread_;
};
