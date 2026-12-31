#include "play.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswresample/swresample.h>
}

#include "film.hpp"
#include "json.hpp"
#include "sound.hpp"
#include "video.hpp"
#include "web.hpp"

namespace {

// Files that are one file: nothing here can name other files or addresses to open.
const char* const kFormats = "mov,mp4,m4a,3gp,3g2,mj2,matroska,webm,ogg,mp3,wav,flac,aac,gif";

// A file from the web, opened and looked into.
class Media {
  public:
    Media(const std::string& url, size_t keep) : file_(url, keep) {}
    ~Media()
    {
        close_codec(audio);
        close_codec(video);
        swr_free(&swr_);
        if (fmt) avformat_close_input(&fmt);
        if (io_) {
            av_freep(&io_->buffer);
            avio_context_free(&io_);
        }
    }

    bool open(bool with_sound, bool with_film, std::string& why)
    {
        why = "This kind of file cannot be played.";
        fmt = avformat_alloc_context();
        auto buffer = static_cast<uint8_t*>(av_malloc(32768));
        io_ = avio_alloc_context(buffer, 32768, 0, this,
            [](void* self, uint8_t* to, int n) -> int {
                int got = static_cast<Media*>(self)->file_.read(to, n);
                return got > 0 ? got : got == 0 ? AVERROR_EOF : AVERROR(EIO);
            },
            nullptr,
            [](void* self, int64_t to, int how) -> int64_t {
                auto& f = static_cast<Media*>(self)->file_;
                if (how & AVSEEK_SIZE) return f.size() < 0 ? AVERROR(ENOSYS) : f.size();
                if ((how & 3) != SEEK_SET) return AVERROR(EINVAL);
                return f.seek(to) ? to : AVERROR(EIO);
            });
        fmt->pb = io_;
        fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        fmt->io_open = [](AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**) { return AVERROR(EPERM); };
        fmt->probesize = 5 << 20;
        fmt->max_analyze_duration = 5 * AV_TIME_BASE;
        fmt->max_streams = 32;
        AVDictionary* o = nullptr;
        av_dict_set(&o, "format_whitelist", kFormats, 0);
        av_dict_set(&o, "protocol_whitelist", "none", 0);
        int r = avformat_open_input(&fmt, nullptr, nullptr, &o);
        av_dict_free(&o);
        if (r < 0 || avformat_find_stream_info(fmt, nullptr) < 0) {
            if (!file_.why().empty()) why = file_.why();
            return false;
        }
        for (unsigned i = 0; i < fmt->nb_streams; ++i) fmt->streams[i]->discard = AVDISCARD_ALL;
        if (with_film) {
            int i = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            if (i >= 0 && !(fmt->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC)
                && (video = open_decoder(fmt->streams[i]->codecpar->codec_id, fmt->streams[i]->codecpar, false)))
                video_at = i;
        }
        if (with_sound) {
            int i = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, video_at, nullptr, 0);
            if (i >= 0 && (audio = open_decoder(fmt->streams[i]->codecpar->codec_id, fmt->streams[i]->codecpar, false))) audio_at = i;
        }
        for (int i : {video_at, audio_at})
            if (i >= 0) fmt->streams[i]->discard = AVDISCARD_DEFAULT;
        if (video_at < 0 && audio_at < 0) return false;
        start = fmt->start_time == AV_NOPTS_VALUE ? 0 : double(fmt->start_time) / AV_TIME_BASE;
        length = fmt->duration > 0 ? double(fmt->duration) / AV_TIME_BASE : 0;
        if (video_at >= 0) {
            auto par = fmt->streams[video_at]->codecpar;
            if (auto s = av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX); s && s->size >= 36) {
                double a = -av_display_rotation_get(reinterpret_cast<int32_t*>(s->data));
                if (!std::isnan(a)) turned = (int(std::lround(a / 90)) * 90 % 360 + 360) % 360;
            }
        }
        return true;
    }

    // Decoded sound as 48 kHz stereo at the end of `out`.
    bool resample(const AVFrame* f, std::vector<float>& out)
    {
        if (f->sample_rate < 1000 || f->sample_rate > 768000 || f->ch_layout.nb_channels < 1 || f->ch_layout.nb_channels > 64) return false;
        if (!swr_ || f->sample_rate != rate_ || f->format != format_ || av_channel_layout_compare(&f->ch_layout, &layout_)) {
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            swr_free(&swr_);
            if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLT, kRate, &f->ch_layout, AVSampleFormat(f->format), f->sample_rate, 0, nullptr) < 0
                || swr_init(swr_) < 0) {
                swr_free(&swr_);
                return false;
            }
            rate_ = f->sample_rate;
            format_ = f->format;
            av_channel_layout_copy(&layout_, &f->ch_layout);
        }
        int most = swr_get_out_samples(swr_, f->nb_samples);
        if (most <= 0 || most > kRate * 60) return false;
        size_t had = out.size();
        out.resize(had + size_t(most) * 2);
        auto to = reinterpret_cast<uint8_t*>(out.data() + had);
        int n = swr_convert(swr_, &to, most, f->extended_data, f->nb_samples);
        out.resize(had + size_t(std::max(n, 0)) * 2);
        return n > 0;
    }

    double seconds(int stream, int64_t t) const { return double(t) * av_q2d(fmt->streams[stream]->time_base) - start; }

    web::File file_;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* audio = nullptr;
    AVCodecContext* video = nullptr;
    int audio_at = -1, video_at = -1, turned = 0;
    double start = 0, length = 0;

  private:
    AVIOContext* io_ = nullptr;
    SwrContext* swr_ = nullptr;
    int rate_ = 0, format_ = -1;
    AVChannelLayout layout_{};
};

struct Plan {
    std::string id, url;
    double at = 0;
    bool loop = false, quiet = false, film = true;
    int w = 0, h = 0;
};

class Player : public Source, public std::enable_shared_from_this<Player> {
  public:
    explicit Player(Plan p) : plan_(std::move(p)), media_(plan_.url, plan_.loop ? 12 << 20 : 0), seek_(plan_.at) {}

    void start()
    {
        auto self = shared_from_this();
        std::thread([self] {
            name_thread("av-play");
            self->run();
            self->ended_ = true;
        }).detach();
    }
    void stop()
    {
        std::lock_guard lock(m_);
        stop_ = true;
        media_.file_.stop();
        wake_.notify_all();
    }
    bool ended() const { return ended_; }
    void hold(bool on)
    {
        std::lock_guard lock(m_);
        want_held_ = on;
        wake_.notify_all();
    }
    void seek(double to)
    {
        std::lock_guard lock(m_);
        seek_ = std::max(0.0, to);
        wake_.notify_all();
    }
    void loud(double to) { loud_ = slider(to); }

    bool mix(float* out, int frames, bool) override
    {
        std::lock_guard lock(m_);
        if (held_ || stop_) return true;
        size_t n = std::min(size_t(frames) * 2, pcm_.size() - pcm_at_);
        float g = loud_;
        for (size_t i = 0; i < n; ++i) out[i] += pcm_[pcm_at_ + i] * g;
        pcm_at_ += n;
        head_ += double(n) / 2 / kRate;
        head_at_ = now_us();
        if (n && pcm_.size() - pcm_at_ < kRate / 2) wake_.notify_all();
        return true;
    }

  private:
    struct Shot {
        AVFrame* f;
        double at;
    };

    void run();
    void tell(double at)
    {
        if (media_.length > 0) at = std::min(at, media_.length);
        emit(Obj().s("on", "time").s("id", plan_.id).f("at", std::max(0.0, at)).f("of", media_.length).b("held", held_).done());
        told_ = now_us();
    }
    // With m_ held: where we are, as it is heard and seen.
    double clock() const
    {
        int64_t now = now_us();
        if (sounding_) {
            double since = held_ || pcm_at_ == pcm_.size() ? 0 : std::min(0.05, double(now - head_at_) / 1e6);
            return head_ + since - double(sound::latency_us()) / 1e6;
        }
        return held_ ? base_ : base_ + double(now - base_at_) / 1e6;
    }
    void set_clock(double at)
    {
        base_ = at;
        base_at_ = now_us();
    }
    void clear();
    void decode_audio(AVPacket* p);
    void decode_video(AVPacket* p);

    Plan plan_;
    Media media_;
    std::unique_ptr<Film> film_;
    std::mutex m_;
    std::condition_variable wake_;
    std::atomic<bool> ended_{false};
    bool stop_ = false, want_held_ = false, held_ = false, poked_ = false;
    double seek_ = -1;
    std::atomic<float> loud_{1};

    std::vector<float> pcm_;    // what the sound thread takes from
    size_t pcm_at_ = 0;
    double head_ = 0;           // the time of the next sample taken
    int64_t head_at_ = 0;
    bool sounding_ = false;     // the clock is the sound's, not our own
    bool added_ = false;
    double base_ = 0;
    int64_t base_at_ = 0;

    std::deque<AVPacket*> audio_in_, video_in_;
    size_t in_bytes_ = 0;
    std::deque<Shot> shots_;
    bool file_end_ = false, audio_end_ = false, video_end_ = false;
    double from_ = 0;           // of a seek: earlier things are dropped
    bool first_ = true;         // the next picture is shown at once
    int64_t told_ = 0;
    AVFrame* frame_ = nullptr;
};

void Player::clear()
{
    for (auto q : {&audio_in_, &video_in_}) {
        for (auto p : *q) av_packet_free(&p);
        q->clear();
    }
    in_bytes_ = 0;
    for (auto& s : shots_) av_frame_free(&s.f);
    shots_.clear();
    std::lock_guard lock(m_);
    pcm_.clear();
    pcm_at_ = 0;
}

void Player::decode_audio(AVPacket* p)
{
    if (avcodec_send_packet(media_.audio, p) < 0 && p) return;
    while (avcodec_receive_frame(media_.audio, frame_) == 0) {
        std::vector<float> more;
        double at = frame_->best_effort_timestamp == AV_NOPTS_VALUE ? -1 : media_.seconds(media_.audio_at, frame_->best_effort_timestamp);
        bool ok = media_.resample(frame_, more);
        av_frame_unref(frame_);
        if (!ok) continue;
        if (at >= 0 && at < from_) {
            size_t cut = size_t((from_ - at) * kRate) * 2;
            if (cut >= more.size()) continue;
            more.erase(more.begin(), more.begin() + ptrdiff_t(cut));
            at = from_;
        }
        std::lock_guard lock(m_);
        if (pcm_at_ == pcm_.size()) {
            pcm_.clear();
            pcm_at_ = 0;
            if (at >= 0) head_ = at;
            head_at_ = now_us();
            sounding_ = true;
        }
        else if (pcm_at_ > kRate) {
            pcm_.erase(pcm_.begin(), pcm_.begin() + ptrdiff_t(pcm_at_));
            pcm_at_ = 0;
        }
        pcm_.insert(pcm_.end(), more.begin(), more.end());
    }
}

void Player::decode_video(AVPacket* p)
{
    if (avcodec_send_packet(media_.video, p) < 0 && p) return;
    while (avcodec_receive_frame(media_.video, frame_) == 0) {
        double at = frame_->best_effort_timestamp == AV_NOPTS_VALUE ? (shots_.empty() ? from_ : shots_.back().at + 0.04)
                                                                    : media_.seconds(media_.video_at, frame_->best_effort_timestamp);
        double lasts = double(frame_->duration) * av_q2d(media_.fmt->streams[media_.video_at]->time_base);
        if (at + lasts <= from_ && lasts > 0) {
            av_frame_unref(frame_);
            continue;
        }
        auto f = av_frame_alloc();
        av_frame_move_ref(f, frame_);
        shots_.push_back({f, at});
    }
}

void Player::run()
{
    std::string why;
    bool good = media_.open(!plan_.quiet, plan_.film, why);
    frame_ = av_frame_alloc();
    auto pkt = av_packet_alloc();
    if (good && media_.video_at >= 0)
        film_ = std::make_unique<Film>("play:" + plan_.id, plan_.w, plan_.h, [this] {
            std::lock_guard lock(m_);
            poked_ = true;
            wake_.notify_all();
        });
    why = good ? "" : why;
    bool looping = false;
    int empty_loops = 0;
    std::unique_lock lock(m_);
    if (good) {
        held_ = want_held_;
        audio_end_ = !media_.audio;
        video_end_ = !media_.video;
        set_clock(0);
        if (seek_ <= 0) {                // otherwise the seek below tells where it starts
            seek_ = -1;
            lock.unlock();
            tell(0);
            lock.lock();
        }
    }
    while (good && !stop_) {
        if (std::exchange(poked_, false)) {
            lock.unlock();
            film_->flush();
            lock.lock();
            continue;
        }
        if (seek_ >= 0) {
            double to = std::exchange(seek_, -1);
            if (media_.length > 0) to = std::min(to, media_.length);
            sounding_ = false;
            lock.unlock();
            clear();
            // Files that cannot jump go back to the beginning at least.
            int64_t t = int64_t((to + media_.start) * AV_TIME_BASE);
            if (avformat_seek_file(media_.fmt, -1, INT64_MIN, t, t, 0) < 0) av_seek_frame(media_.fmt, -1, t, AVSEEK_FLAG_BACKWARD);
            if (media_.audio) avcodec_flush_buffers(media_.audio);
            if (media_.video) avcodec_flush_buffers(media_.video);
            from_ = to;
            file_end_ = false;
            audio_end_ = !media_.audio;
            video_end_ = !media_.video;
            first_ = true;
            lock.lock();
            set_clock(to);
            lock.unlock();
            if (!looping) tell(to);
            looping = false;
            lock.lock();
            continue;
        }
        if (held_ != want_held_) {
            double at = clock();
            held_ = want_held_;
            set_clock(at);
            head_at_ = now_us();
            bool out = held_ && added_;
            if (out) added_ = false;
            lock.unlock();
            if (out) sound::remove(this);
            tell(at);
            lock.lock();
            continue;
        }

        // Fill up what is running low, then show what is due, then sleep.
        double sound_left = double(pcm_.size() - pcm_at_) / 2 / kRate;
        bool need_audio = media_.audio && !audio_end_ && sound_left < 0.5;
        bool need_video = media_.video && !video_end_ && shots_.size() < 3;
        lock.unlock();
        bool worked = true;
        if (need_audio && (!audio_in_.empty() || file_end_)) {
            AVPacket* p = nullptr;
            if (audio_in_.empty()) audio_end_ = true;
            else {
                p = audio_in_.front();
                audio_in_.pop_front();
                in_bytes_ -= size_t(p->size);
            }
            decode_audio(p);
            av_packet_free(&p);
        }
        else if (need_video && (!video_in_.empty() || file_end_)) {
            AVPacket* p = nullptr;
            if (video_in_.empty()) video_end_ = true;
            else {
                p = video_in_.front();
                video_in_.pop_front();
                in_bytes_ -= size_t(p->size);
            }
            decode_video(p);
            av_packet_free(&p);
        }
        else if ((need_audio || need_video) && in_bytes_ < 48 << 20) {
            int r = av_read_frame(media_.fmt, pkt);
            if (r >= 0) {
                auto q = pkt->stream_index == media_.audio_at ? &audio_in_ : pkt->stream_index == media_.video_at ? &video_in_ : nullptr;
                if (q) {
                    auto p = av_packet_alloc();
                    av_packet_move_ref(p, pkt);
                    in_bytes_ += size_t(p->size);
                    q->push_back(p);
                }
                av_packet_unref(pkt);
            }
            else {
                file_end_ = true;
                if (!media_.file_.why().empty()) why = media_.file_.why();
            }
        }
        else {
            worked = false;
            // Only one kind is wanted and the other fills all the room: a file put together badly.
            if (need_audio) audio_end_ = true;
            if (need_video) video_end_ = true;
        }
        lock.lock();
        if (sounding_ && audio_end_ && pcm_at_ == pcm_.size()) {
            set_clock(head_);
            sounding_ = false;
        }
        if (!added_ && !held_ && pcm_at_ < pcm_.size()) {
            added_ = true;
            lock.unlock();
            sound::add(shared_from_this());
            lock.lock();
        }

        double now = clock();
        AVFrame* show = nullptr;
        while (!shots_.empty() && (first_ || (!held_ && shots_.front().at <= now + 0.002))) {
            if (show) av_frame_free(&show);
            show = shots_.front().f;
            // With no sound to go by, the first picture sets the clock, and so does one long overdue.
            if (!sounding_ && !media_.audio && (first_ || now - shots_.front().at > 0.5)) {
                set_clock(shots_.front().at);
                now = clock();
            }
            shots_.pop_front();
            if (std::exchange(first_, false)) break;
        }
        if (show) {
            lock.unlock();
            film_->offer(show, media_.turned);
            av_frame_free(&show);
            lock.lock();
            continue;
        }
        if (!held_ && now_us() - told_ >= 250000) {
            lock.unlock();
            tell(now);
            lock.lock();
        }
        if (audio_end_ && video_end_ && shots_.empty() && pcm_at_ == pcm_.size() && !held_ && seek_ < 0) {
            // The last picture stays for as long as it should, if the file says how long it is.
            double rest = media_.length > 0 ? std::min(media_.length - now, 1.0) : 0;
            if (rest > 0.005) {
                wake_.wait_for(lock, std::chrono::microseconds(int64_t(rest * 1e6)));
                continue;
            }
            if (!plan_.loop || !why.empty() || (now < 0.01 && ++empty_loops > 3)) break;
            looping = true;
            seek_ = 0;
            continue;
        }
        if (worked) continue;
        int64_t wait = held_ ? 3600000000 : 250000 - (now_us() - told_);
        if (!held_ && !shots_.empty()) wait = std::min(wait, int64_t((shots_.front().at - now) * 1e6));
        if (wait > 0) wake_.wait_for(lock, std::chrono::microseconds(wait));
    }
    bool asked = stop_;
    double last = good ? clock() : 0;
    lock.unlock();
    sound::remove(this);
    clear();
    av_packet_free(&pkt);
    av_frame_free(&frame_);
    if (!asked) {
        if (good) tell(why.empty() && media_.length > 0 ? media_.length : last);
        emit(Obj().s("on", "end").s("id", plan_.id).s("why", why).done());
    }
    film_.reset();
}

// Only the main thread touches it.
std::map<std::string, std::shared_ptr<Player>> all;
std::atomic<int> sounds{0};

Player* find(const std::string& id)
{
    std::erase_if(all, [](auto& p) { return p.second->ended(); });
    auto it = all.find(id);
    return it == all.end() ? nullptr : it->second.get();
}

} // namespace

namespace players {

void play(const Json& c)
{
    Plan p{c.str("id"), c.str("url"), std::max(0.0, c.num("at")), c.flag("loop"), c.flag("quiet"), c.flag("film", true),
           c.integer("w", 0, 0, 16384), c.integer("h", 0, 0, 16384)};
    if (p.id.empty()) return;
    stop(p.id);
    if (all.size() >= 32) return trouble("Too much is playing already.");
    auto player = std::make_shared<Player>(p);
    all[p.id] = player;
    player->start();
}

void hold(const std::string& id, bool on) { if (auto p = find(id)) p->hold(on); }
void seek(const std::string& id, double to) { if (auto p = find(id)) p->seek(to); }
void loud(const std::string& id, double to) { if (auto p = find(id)) p->loud(to); }

void stop(const std::string& id)
{
    auto it = all.find(id);
    if (it == all.end()) return;
    auto p = it->second;
    all.erase(it);
    p->stop();
    // A new one of the same name must not start while the old one still has something to say.
    for (int i = 0; i < 400 && !p->ended(); ++i) sleep_us(5000);
}

void stop_all()
{
    for (auto& [id, p] : all) p->stop();
    int64_t until = now_ms() + 1000;
    for (auto& [id, p] : all)
        while (!p->ended() && now_ms() < until) sleep_us(5000);
    all.clear();
}

void sound(const std::string& url, double gain)
{
    if (sounds >= 8) return;
    ++sounds;
    std::thread([url, gain] {
        name_thread("av-sound");
        {
            Media m(url, 0);
            std::string why;
            std::vector<float> pcm;
            if (m.open(true, false, why)) {
                auto pkt = av_packet_alloc();
                auto f = av_frame_alloc();
                bool more = true;
                while (more && pcm.size() < size_t(kRate) * 2 * 30) {
                    more = av_read_frame(m.fmt, pkt) >= 0;
                    if (more && pkt->stream_index != m.audio_at) {
                        av_packet_unref(pkt);
                        continue;
                    }
                    avcodec_send_packet(m.audio, more ? pkt : nullptr);
                    av_packet_unref(pkt);
                    while (avcodec_receive_frame(m.audio, f) == 0) m.resample(f, pcm);
                }
                av_frame_free(&f);
                av_packet_free(&pkt);
                sound::play_once(std::move(pcm), slider(gain), true);
            }
            else say("sound: %s", why.c_str());
        }
        --sounds;
    }).detach();
}

} // namespace players
