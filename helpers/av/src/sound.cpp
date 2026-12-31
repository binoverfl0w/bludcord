#include "sound.hpp"

#include <algorithm>
#include <deque>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include <modules/audio_processing/include/audio_processing.h>
#include <opus/opus.h>
#include <rnnoise.h>

#include "json.hpp"
#include "ogg.hpp"

namespace sound {
namespace {

// What the microphone gives, kept as one in a call would get it, and then played once.
class Trial : public Talker, public Source {
  public:
    static constexpr size_t kMost = 10 * kRate;
    static constexpr int32_t kLead = kRate / 2;
    Trial()
    {
        int err;
        opus_ = opus_decoder_create(kRate, 2, &err);
    }
    ~Trial() override
    {
        if (opus_) opus_decoder_destroy(opus_);
    }
    void voice(const uint8_t* opus, size_t size, uint32_t time, int) override
    {
        std::lock_guard lock(m_);
        // The pauses count; a microphone that was changed meanwhile begins to count anew. A moment before the
        // first word gives headphones the time to wake up.
        int32_t gap = pcm_.empty() ? kLead : int32_t(time - next_);
        if (gap < 0 || gap > int32_t(kMost)) gap = 0;
        next_ = time + kFrame;
        if (!opus_ || pcm_.size() / 2 + size_t(gap) + kFrame > kMost) return;
        size_t at = pcm_.size() + 2 * size_t(gap);
        pcm_.resize(at + 2 * kFrame);
        if (opus_decode_float(opus_, opus, int(size), pcm_.data() + at, kFrame, 0) < 0) pcm_.resize(at);
    }
    void quiet(uint32_t) override {}
    bool mix(float* out, int frames, bool) override
    {
        std::lock_guard lock(m_);
        size_t n = std::min(size_t(frames) * 2, pcm_.size() - at_);
        for (size_t i = 0; i < n; ++i) out[i] += pcm_[at_ + i];
        at_ += n;
        if (at_ < pcm_.size()) return true;
        over = true;
        main_wake().ring();
        return false;
    }
    double secs()
    {
        std::lock_guard lock(m_);
        return double(pcm_.size() / 2) / kRate;
    }
    std::atomic<bool> hears{true}, over{false};
    const int64_t since = now_ms();

  private:
    std::mutex m_;
    OpusDecoder* opus_;
    std::vector<float> pcm_;
    size_t at_ = 0;
    uint32_t next_ = 0;
};

std::mutex m;  // guards the lists and settings; held for moments only
std::shared_ptr<Trial> trial;  // changed by the main thread alone
std::vector<std::shared_ptr<Source>> sources;
std::vector<std::shared_ptr<Talker>> talkers;
Input input;
std::string out_device;
float out_gain = 1;
bool mute = false, deaf = false, talk = false;
std::map<std::string, float> volumes;
std::atomic<int> loss{5};
std::atomic<int64_t> latency{60000};
std::atomic<bool> rendering{false};

// Which devices are open. Guarded by `device_m`, which the sound threads never take.
std::mutex device_m;
bool in_open = false, out_open = false;
std::string in_name, out_name;
const Trial* in_trial = nullptr;  // whom the open microphone is for, if not for the calls
int64_t in_retry = 0, out_retry = 0;
int64_t out_idle = 0, all_idle = 0;

// What a test's speakers just played, for a microphone that stands beside them.
std::mutex loop_m;
std::deque<float> looped;

// Made-up devices for tests. In a test run no real device is ever opened unless it is named.
class FakeIn {
  public:
    explicit FakeIn(const std::string& name)
    {
        // tone:440 always, beep:440 one second on and one off, quiet: nothing, wave:/path a raw
        // file (f32, mono) round and round, loop: what the speakers play, more softly and 60 ms late
        double hz = 0;
        auto colon = name.find(':');
        if (colon != std::string::npos) hz = atof(name.c_str() + colon + 1);
        bool beep = name.starts_with("beep:"), loop = name.starts_with("loop:");
        std::vector<float> wave;
        if (name.starts_with("wave:"))
            if (FILE* f = open_file(name.substr(5), "rbe")) {
                wave.resize(kRate * 60);
                wave.resize(fread(wave.data(), sizeof(float), wave.size(), f));
                fclose(f);
            }
        if (!wave.empty()) hz = 0;
        thread_ = std::thread([this, hz, beep, loop, wave = std::move(wave)] {
            name_thread("av-fake-in");
            int64_t next = now_us(), at = 0;
            while (!stop_) {
                float b[kTick];
                for (int i = 0; i < kTick; ++i, ++at)
                    b[i] = !wave.empty() ? wave[size_t(at) % wave.size()] : hz <= 0 || (beep && at / kRate % 2) ? 0.0f : 0.3f * float(sin(2 * M_PI * hz * double(at) / kRate));
                if (loop) {
                    std::lock_guard lock(loop_m);
                    for (float& v : b) {
                        if (looped.size() < 6 * kTick) break;
                        v = looped.front() * 0.5f;
                        looped.pop_front();
                    }
                }
                captured(b, kTick);
                next += 10000;
                int64_t wait = next - now_us();
                if (wait > 0) sleep_us(wait);
            }
        });
    }
    ~FakeIn()
    {
        stop_ = true;
        thread_.join();
    }

  private:
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

class FakeOut {
  public:
    explicit FakeOut(const std::string& name)
    {
        if (name.starts_with("raw:")) f_ = open_file(name.substr(4), "abe");
        thread_ = std::thread([this] {
            name_thread("av-fake-out");
            set_latency(0);
            int64_t next = now_us();
            while (!stop_) {
                float b[2 * kTick];
                render(b, kTick);
                if (f_) fwrite(b, sizeof b, 1, f_);
                {
                    std::lock_guard lock(loop_m);
                    for (int i = 0; i < kTick; ++i) looped.push_back(b[2 * i]);
                    while (looped.size() > 12 * kTick) looped.pop_front();
                }
                next += 10000;
                int64_t wait = next - now_us();
                if (wait > 0) sleep_us(wait);
            }
        });
    }
    ~FakeOut()
    {
        stop_ = true;
        thread_.join();
        if (f_) fclose(f_);
    }

  private:
    std::atomic<bool> stop_{false};
    FILE* f_ = nullptr;
    std::thread thread_;
};

std::unique_ptr<FakeIn> fake_in;
std::unique_ptr<FakeOut> fake_out;

bool fake(const std::string& name)
{
    return testing() && (name.empty() || name.find(':') != std::string::npos);
}

float db_of(const float* p, int n)
{
    double sum = 1e-12;
    for (int i = 0; i < n; ++i) sum += double(p[i]) * p[i];
    return float(10 * log10(sum / n));
}

// The slider's scale: 0 is -60 dB, 100 is full.
int percent_of(float db) { return std::clamp(int(100 + db * 100 / 60), 0, 100); }

struct Recording {
    std::string path;
    OggOpus file;
    OpusEncoder* opus = nullptr;
    std::vector<float> rest;
    std::vector<uint8_t> loud;  // one for each 100 ms
    float peak = 0;
    int peak_ticks = 0;
    int64_t samples = 0;
    ~Recording()
    {
        if (opus) opus_encoder_destroy(opus);
    }
};

// Everything between the microphone and the packets. Lives while the microphone is open.
class Mic {
  public:
    Mic()
    {
        noise_ = rnnoise_create(nullptr);
        int err;
        opus_ = opus_encoder_create(kRate, 2, OPUS_APPLICATION_VOIP, &err);
        opus_encoder_ctl(opus_, OPUS_SET_BITRATE(64000));
        opus_encoder_ctl(opus_, OPUS_SET_FORCE_CHANNELS(1));
        opus_encoder_ctl(opus_, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(opus_, OPUS_SET_COMPLEXITY(8));
        time_ = uint32_t(now_us() * 48 / 1000);
    }
    ~Mic()
    {
        rnnoise_destroy(noise_);
        opus_encoder_destroy(opus_);
    }

    void treat(bool echo, bool gentle)
    {
        if (echo == echo_ && gentle == gentle_) return;
        echo_ = echo;
        gentle_ = gentle;
        apm_ = nullptr;
        if (!echo && !gentle) return;
        apm_ = webrtc::AudioProcessingBuilder().Create();
        webrtc::AudioProcessing::Config c;
        c.echo_canceller.enabled = echo;
        c.high_pass_filter.enabled = true;
        c.noise_suppression.enabled = gentle;
        c.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kLow;
        apm_->ApplyConfig(c);
    }

    // Takes the noise out, and tells how surely somebody speaks. By itself it takes much of the high
    // tones of a voice along, the more the louder the noise is; so while somebody speaks, some of what
    // came in is put back, where the voice covers its noise. In the pauses nothing is.
    float strong(float* pcm)
    {
        float big[kTick];
        for (int i = 0; i < kTick; ++i) big[i] = pcm[i] * 32768;
        float voice = rnnoise_process_frame(noise_, big, big);
        for (int i = 0; i < kTick; ++i) {
            float want = voice > 0.5f ? kBack : 0;
            back_ += (want - back_) * (want > back_ ? 0.004f : 0.0005f);
            float was = std::exchange(came_[came_at_], pcm[i]);
            came_at_ = (came_at_ + 1) % kLate;
            pcm[i] = big[i] / 32768 * (1 - back_) + was * back_;
        }
        return voice;
    }

    // How surely somebody speaks, with nothing changed.
    float speaks(const float* pcm)
    {
        float big[kTick], none[kTick];
        for (int i = 0; i < kTick; ++i) big[i] = pcm[i] * 32768;
        return rnnoise_process_frame(noise_, none, big);
    }

    void far(const float* stereo)
    {
        if (!echo_) return;
        float l[kTick], r[kTick];
        for (int i = 0; i < kTick; ++i) {
            l[i] = stereo[2 * i];
            r[i] = stereo[2 * i + 1];
        }
        const float* in[2] = {l, r};
        float* out[2] = {l, r};
        webrtc::StreamConfig c(kRate, 2);
        apm_->ProcessReverseStream(in, c, c, out);
    }

    rtc::scoped_refptr<webrtc::AudioProcessing> apm_;
    bool echo_ = false, gentle_ = false;
    DenoiseState* noise_;
    static constexpr float kBack = 0.35f;
    static constexpr int kLate = 2 * kTick;  // how far rnnoise runs behind
    float came_[kLate] = {};
    int came_at_ = 0;
    float back_ = 0;
    OpusEncoder* opus_;
    std::vector<float> rest_;
    uint32_t time_;
    float floor_ = -70;
    float frame_[kFrame];
    int filled_ = 0;
    bool wanted_ = false;       // a tick of this frame was voice
    int hang_ = 0;              // ticks until the gate falls shut
    bool open_ = false;
    float before_[2][kFrame];   // what was said just before the gate opened
    int before_n_ = 0;
    int level_ = 0, level_ticks_ = 0;
    int loss_ = -1;
    std::vector<Talker*> talking_;
    const Trial* trial_ = nullptr;
};

std::mutex mic_m;  // the microphone's own state; render() takes it too, for the echo canceller
std::unique_ptr<Mic> mic;
std::unique_ptr<Recording> recording;

void write_recording(const float* pcm)
{
    auto& r = *recording;
    r.rest.insert(r.rest.end(), pcm, pcm + kTick);
    r.samples += kTick;
    for (int i = 0; i < kTick; ++i) r.peak = std::max(r.peak, std::abs(pcm[i]));
    if (++r.peak_ticks == 10) {
        r.loud.push_back(uint8_t(std::min(255.0f, r.peak * 255)));
        r.peak = 0;
        r.peak_ticks = 0;
    }
    if (r.rest.size() >= kFrame) {
        uint8_t b[1500];
        int n = opus_encode_float(r.opus, r.rest.data(), kFrame, b, sizeof b);
        if (n > 0) r.file.packet(b, size_t(n), kFrame);
        r.rest.clear();
    }
}

void send_frame(Mic& k, const std::vector<std::shared_ptr<Talker>>& to, const float* mono, uint32_t time)
{
    float stereo[2 * kFrame];
    for (int i = 0; i < kFrame; ++i) stereo[2 * i] = stereo[2 * i + 1] = mono[i];
    if (int l = loss; l != k.loss_) {
        k.loss_ = l;
        opus_encoder_ctl(k.opus_, OPUS_SET_PACKET_LOSS_PERC(l));
    }
    uint8_t b[1275];
    int n = opus_encode_float(k.opus_, stereo, kFrame, b, sizeof b);
    if (n <= 0) return;
    int level = std::clamp(int(-db_of(mono, kFrame)), 0, 127);
    for (auto& t : to) t->voice(b, size_t(n), time, level);
}

void tick_mic(Mic& k, float* pcm)
{
    Input in;
    bool muted, hot;
    std::vector<std::shared_ptr<Talker>> to;
    {
        std::lock_guard lock(m);
        in = input;
        muted = mute || deaf;
        hot = talk;
        const Trial* now = trial && trial->hears ? trial.get() : nullptr;
        // Only until tick() has opened it anew for the other.
        if (now != k.trial_) return;
        if (now) {
            to.push_back(trial);
            muted = false;
        }
        else to = talkers;
    }
    k.treat(in.echo && rendering, in.noise == Noise::Gentle);
    if (k.apm_) {
        const float* i[1] = {pcm};
        float* o[1] = {pcm};
        webrtc::StreamConfig c(kRate, 1);
        k.apm_->set_stream_delay_ms(int(latency / 1000));
        k.apm_->ProcessStream(i, c, c, o);
    }
    float voice = 0;
    if (in.noise == Noise::Strong) voice = k.strong(pcm);
    else if (!in.hold && !in.open && in.gate <= 0) voice = k.speaks(pcm);
    float gain = slider(in.gain);
    for (int i = 0; i < kTick; ++i) pcm[i] = std::clamp(pcm[i] * gain, -1.0f, 1.0f);

    float db = db_of(pcm, kTick);
    int level = percent_of(db);
    k.level_ = std::max(k.level_, level);
    if (++k.level_ticks_ == 10) {
        emit(Obj().s("on", "level").i("to", k.level_).done());
        k.level_ = k.level_ticks_ = 0;
    }
    if (recording) write_recording(pcm);

    // The floor falls at once and rises slowly, so it follows the room and not the voice.
    k.floor_ = db < k.floor_ ? std::max(db, -80.0f) : std::min(k.floor_ + 0.02f, -30.0f);
    bool on;
    if (in.hold) on = hot;
    else if (in.open) on = db > -75;  // all but silence
    else if (in.gate > 0) on = level >= in.gate;
    // A voice counts however quiet its microphone is; other sounds only when they are loud.
    else on = (voice > 0.6f && db > -72) || (in.noise != Noise::Strong && db > -55 && db > k.floor_ + 10);
    if (on) k.hang_ = in.hold ? 1 : 25;
    else if (k.hang_ > 0) --k.hang_;
    if (k.hang_ > 0 && !muted && !to.empty()) k.wanted_ = true;

    memcpy(k.frame_ + k.filled_, pcm, sizeof(float) * kTick);
    k.filled_ += kTick;
    if (k.filled_ < kFrame) return;
    k.filled_ = 0;
    bool open = k.wanted_;
    k.wanted_ = false;
    if (open) {
        if (!k.open_)
            for (int i = 0; i < k.before_n_; ++i) send_frame(k, to, k.before_[i], k.time_ - uint32_t(k.before_n_ - i) * kFrame);
        send_frame(k, to, k.frame_, k.time_);
        k.before_n_ = 0;
    }
    else {
        if (k.open_)
            for (auto& t : to) t->quiet(k.time_);
        if (k.before_n_ == 2) memcpy(k.before_[0], k.before_[1], sizeof k.frame_);
        else ++k.before_n_;
        memcpy(k.before_[k.before_n_ - 1], k.frame_, sizeof k.frame_);
    }
    k.open_ = open;
    k.time_ += kFrame;
}

// Tones for joining, leaving and the like.
class Chime : public Source {
  public:
    struct Note {
        float hz, start, length;
    };
    Chime(std::vector<Note> notes, float gain, float again) : notes_(std::move(notes)), gain_(gain), again_(again) {}
    void stop() { stop_ = true; }
    bool mix(float* out, int frames, bool) override
    {
        if (stop_) return false;
        bool more = again_ > 0;
        for (int i = 0; i < frames; ++i, ++at_) {
            float t = float(at_) / kRate, v = 0;
            if (again_ > 0 && t >= again_) at_ = 0, t = 0;
            for (auto& n : notes_) {
                float s = t - n.start;
                if (s < 0 || s > n.length) {
                    more |= s < 0;
                    continue;
                }
                more = true;
                float shape = std::min(1.0f, s / 0.008f) * std::exp(-5 * s / n.length) * std::min(1.0f, (n.length - s) / 0.02f);
                float p = 2 * float(M_PI) * n.hz * s;
                v += shape * (sinf(p) + 0.25f * sinf(2 * p) + 0.08f * sinf(3 * p));
            }
            out[2 * i] += v * gain_;
            out[2 * i + 1] += v * gain_;
        }
        return more;
    }

  private:
    std::vector<Note> notes_;
    float gain_, again_;
    int at_ = 0;
    std::atomic<bool> stop_{false};
};

class Clip : public Source {
  public:
    Clip(std::vector<float> pcm, float gain, bool deafens) : pcm_(std::move(pcm)), gain_(gain), deafens_(deafens) {}
    bool mix(float* out, int frames, bool is_deaf) override
    {
        size_t n = std::min(size_t(frames) * 2, pcm_.size() - at_);
        if (!(is_deaf && deafens_))
            for (size_t i = 0; i < n; ++i) out[i] += pcm_[at_ + i] * gain_;
        at_ += n;
        return at_ < pcm_.size();
    }

  private:
    std::vector<float> pcm_;
    size_t at_ = 0;
    float gain_;
    bool deafens_;
};

std::shared_ptr<Chime> ringing;
float squeeze = 1;  // the limiter's gain
std::vector<float> far_rest;

} // namespace

void add(std::shared_ptr<Source> source)
{
    {
        std::lock_guard lock(m);
        sources.push_back(std::move(source));
    }
    tick();
    main_wake().ring();  // to go on calling tick()
}

void remove(const Source* source)
{
    std::lock_guard lock(m);
    std::erase_if(sources, [&](auto& s) { return s.get() == source; });
}

void add_talker(std::shared_ptr<Talker> talker)
{
    {
        std::lock_guard lock(m);
        talkers.push_back(std::move(talker));
    }
    tick();
    main_wake().ring();
}

void remove_talker(const Talker* talker)
{
    std::lock_guard lock(m);
    std::erase_if(talkers, [&](auto& t) { return t.get() == talker; });
}

void set_input(const Input& i)
{
    {
        std::lock_guard lock(m);
        input = i;
    }
    tick();
}

void set_output(const std::string& device, double gain)
{
    {
        std::lock_guard lock(m);
        out_device = device;
        out_gain = slider(gain);
    }
    tick();
}

std::string output_device()
{
    std::lock_guard lock(m);
    return out_device;
}

void set_mute(bool on)
{
    {
        std::lock_guard lock(m);
        mute = on;
    }
    tick();
}

void set_deaf(bool on)
{
    {
        std::lock_guard lock(m);
        deaf = on;
    }
    tick();
}

void set_talk(bool on)
{
    std::lock_guard lock(m);
    talk = on;
}

void set_volume(const std::string& user, double percent)
{
    std::lock_guard lock(m);
    if (percent == 100) volumes.erase(user);
    else if (volumes.size() < 10000) volumes[user] = slider(std::clamp(percent, 0.0, 200.0));
}

float volume(const std::string& user)
{
    std::lock_guard lock(m);
    auto it = volumes.find(user);
    return it == volumes.end() ? 1 : it->second;
}

void set_loss(int percent) { loss = std::clamp(percent, 2, 30); }

void set_latency(int64_t us) { latency = us; }
int64_t latency_us() { return latency; }

namespace {

void end_try()
{
    std::shared_ptr<Trial> t;
    {
        std::lock_guard lock(m);
        t = std::move(trial);
    }
    if (!t) return;
    remove(t.get());
    tick();
    emit(Obj().s("on", "try").s("what", "over").b("heard", t->secs() > 0).done());
}

} // namespace

void try_mic(const std::string& what)
{
    if (what == "hear") {
        if (trial) remove(trial.get());
        {
            std::lock_guard lock(m);
            trial = std::make_shared<Trial>();
        }
        tick();
    }
    else if (what == "play") {
        if (!trial || !trial->hears) return;
        trial->hears = false;
        if (trial->secs() <= 0) return end_try();
        {
            std::lock_guard device(device_m);
            out_retry = 0;
        }
        emit(Obj().s("on", "try").s("what", "plays").f("secs", trial->secs()).done());
        add(trial);
    }
    else end_try();
}

void tend_try()
{
    if (!trial) return;
    if (trial->over) end_try();
    else if (trial->hears && now_ms() - trial->since > int64_t(Trial::kMost) * 1000 / kRate) try_mic("play");
}

void record(const std::string& path)
{
    auto r = std::make_unique<Recording>();
    int err, skip = 312;
    r->opus = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
    if (!r->opus) return trouble("Could not start recording.");
    opus_encoder_ctl(r->opus, OPUS_SET_BITRATE(48000));
    opus_encoder_ctl(r->opus, OPUS_GET_LOOKAHEAD(&skip));
    r->path = path;
    if (!r->file.open(path, skip)) return trouble("Could not write the recording.");
    {
        std::lock_guard lock(mic_m);
        recording = std::move(r);
    }
    tick();
}

void recorded(bool keep)
{
    std::unique_ptr<Recording> r;
    {
        std::lock_guard lock(mic_m);
        r = std::move(recording);
    }
    tick();
    if (!r) return;
    // The encoder runs a little behind; silence pushes the last words out.
    while (r->rest.size() < kFrame) r->rest.push_back(0);
    for (int i = 0; i < 2; ++i) {
        uint8_t b[1500];
        int n = opus_encode_float(r->opus, r->rest.data(), kFrame, b, sizeof b);
        if (n > 0) r->file.packet(b, size_t(n), kFrame);
        std::fill(r->rest.begin(), r->rest.end(), 0.0f);
    }
    bool ok = r->file.finish(r->samples);
    if (!keep) {
        remove_file(r->path);
        return;
    }
    if (!ok) return trouble("Could not write the recording.");
    if (r->loud.empty() || r->peak_ticks > 0) r->loud.push_back(uint8_t(std::min(255.0f, r->peak * 255)));
    Bytes wave;
    size_t want = std::min<size_t>(256, r->loud.size());
    for (size_t i = 0; i < want; ++i) {
        size_t from = i * r->loud.size() / want, to = std::max(from + 1, (i + 1) * r->loud.size() / want);
        wave.push_back(*std::max_element(r->loud.begin() + ptrdiff_t(from), r->loud.begin() + ptrdiff_t(to)));
    }
    emit(Obj().s("on", "recorded").s("path", r->path).f("secs", double(r->samples) / kRate)
             .s("wave", base64(wave.data(), wave.size())).done());
}

void chime(const std::string& what)
{
    std::shared_ptr<Chime> c;
    if (what == "join") c = std::make_shared<Chime>(std::vector<Chime::Note>{{523, 0, 0.18f}, {784, 0.09f, 0.28f}}, 0.16f, 0.0f);
    else if (what == "leave") c = std::make_shared<Chime>(std::vector<Chime::Note>{{659, 0, 0.18f}, {440, 0.09f, 0.28f}}, 0.16f, 0.0f);
    else if (what == "mute") c = std::make_shared<Chime>(std::vector<Chime::Note>{{480, 0, 0.08f}, {360, 0.06f, 0.1f}}, 0.14f, 0.0f);
    else if (what == "unmute") c = std::make_shared<Chime>(std::vector<Chime::Note>{{360, 0, 0.08f}, {480, 0.06f, 0.1f}}, 0.14f, 0.0f);
    std::shared_ptr<Chime> old;
    if (what == "ring" || what == "off") {
        if (what == "ring")
            c = std::make_shared<Chime>(std::vector<Chime::Note>{{587, 0, 0.3f}, {740, 0.18f, 0.3f}, {880, 0.36f, 0.5f},
                                                                 {740, 0.72f, 0.3f}, {880, 0.9f, 0.6f}}, 0.16f, 2.8f);
        std::lock_guard lock(m);
        old = std::exchange(ringing, c);
    }
    if (old) old->stop();
    if (c) add(c);
}

void play_once(std::vector<float> stereo, float gain, bool deafens)
{
    {
        std::lock_guard lock(m);
        if (sources.size() > 64) return;
    }
    if (!stereo.empty()) add(std::make_shared<Clip>(std::move(stereo), gain, deafens));
}

void captured(const float* mono, int frames)
{
    std::lock_guard lock(mic_m);
    if (!mic) return;
    mic->rest_.insert(mic->rest_.end(), mono, mono + frames);
    size_t at = 0;
    for (; mic->rest_.size() - at >= kTick; at += kTick) tick_mic(*mic, mic->rest_.data() + at);
    mic->rest_.erase(mic->rest_.begin(), mic->rest_.begin() + ptrdiff_t(at));
}

void render(float* out, int frames)
{
    std::fill(out, out + 2 * frames, 0.0f);
    std::vector<std::shared_ptr<Source>> now;
    bool is_deaf;
    float gain;
    {
        std::lock_guard lock(m);
        now = sources;
        is_deaf = deaf;
        gain = out_gain;
    }
    for (auto& s : now)
        if (!s->mix(out, frames, is_deaf)) remove(s.get());
    for (int i = 0; i < 2 * frames; i += 2) {
        out[i] *= gain;
        out[i + 1] *= gain;
        float peak = std::max(std::abs(out[i]), std::abs(out[i + 1]));
        squeeze = std::min(1.0f, squeeze + 0.00002f);
        if (peak * squeeze > 0.98f) squeeze = 0.98f / peak;
        out[i] *= squeeze;
        out[i + 1] *= squeeze;
    }
    std::lock_guard lock(mic_m);
    if (!mic || !mic->echo_) {
        far_rest.clear();
        return;
    }
    far_rest.insert(far_rest.end(), out, out + 2 * frames);
    size_t at = 0;
    for (; far_rest.size() - at >= 2 * kTick; at += 2 * kTick) mic->far(far_rest.data() + at);
    far_rest.erase(far_rest.begin(), far_rest.begin() + ptrdiff_t(at));
}

// Without a microphone, or speakers, there is nothing to wait for in a trial; tend_try() ends it.
static void give_up(bool in)
{
    std::lock_guard lock(m);
    if (!trial || trial->hears != in) return;
    trial->over = true;
    main_wake().ring();
}

bool tick()
{
    std::lock_guard device(device_m);
    bool want_in, want_out, rec;
    const Trial* for_trial;
    std::string in_want, out_want;
    {
        std::lock_guard lock(mic_m);
        rec = bool(recording);
    }
    {
        std::lock_guard lock(m);
        // Both stay open all through a trial: headphones that sleep would swallow the first words, and those
        // whose microphone is let go of change their ways in the middle of it.
        for_trial = trial.get();
        want_in = rec || for_trial || (!talkers.empty() && !mute && !deaf);
        want_out = for_trial || !sources.empty();
        in_want = input.device;
        out_want = out_device;
    }
    int64_t now = now_ms();

    if (in_open && (!want_in || in_want != in_name || for_trial != in_trial || (!fake_in && !pulse::in_good()))) {
        fake_in.reset();
        pulse::close_in();
        std::vector<std::shared_ptr<Talker>> to;
        uint32_t time = 0;
        bool was_open = false;
        {
            std::lock_guard lock(mic_m);
            was_open = mic && mic->open_ && !mic->trial_;
            time = mic ? mic->time_ : 0;
            mic.reset();
        }
        {
            std::lock_guard lock(m);
            to = talkers;
        }
        if (was_open)
            for (auto& t : to) t->quiet(time);
        emit(Obj().s("on", "level").i("to", 0).done());
        in_open = false;
    }
    // One that cannot be opened is left alone for a while, but another is tried at once.
    if (want_in && !in_open && (now >= in_retry || in_want != in_name)) {
        {
            std::lock_guard lock(mic_m);
            mic = std::make_unique<Mic>();
            mic->trial_ = for_trial;
        }
        in_name = in_want;
        in_trial = for_trial;
        if (fake(in_want)) fake_in = std::make_unique<FakeIn>(in_want);
        in_open = fake_in || pulse::open_in(in_want);
        if (!in_open) {
            in_retry = now + 5000;
            trouble("The microphone could not be opened.");
            give_up(true);
        }
    }

    // The output stays open for a moment, so that chimes and clips in a row do not click.
    if (want_out) out_idle = now;
    if (out_open && (out_want != out_name || now - out_idle > 1500 || (!fake_out && !pulse::out_good()))) {
        fake_out.reset();
        pulse::close_out();
        out_open = false;
        rendering = false;
    }
    if (want_out && !out_open && (now >= out_retry || out_want != out_name)) {
        out_name = out_want;
        if (fake(out_want)) fake_out = std::make_unique<FakeOut>(out_want);
        out_open = fake_out || pulse::open_out(out_want);
        rendering = out_open;
        if (!out_open) {
            out_retry = now + 5000;
            trouble("The speakers could not be opened.");
            give_up(false);
        }
    }
    if (in_open || out_open || want_in || want_out) {
        all_idle = now;
        return true;
    }
    if (now - all_idle < 3000) return true;
    pulse::close();
    return false;
}

void stop()
{
    {
        std::lock_guard lock(m);
        sources.clear();
        talkers.clear();
        trial = nullptr;
    }
    {
        std::lock_guard lock(mic_m);
        recording.reset();
    }
    std::lock_guard device(device_m);
    fake_in.reset();
    fake_out.reset();
    pulse::close_in();
    pulse::close_out();
    pulse::close_desktop();
    pulse::close();
    in_open = out_open = false;
}

} // namespace sound
