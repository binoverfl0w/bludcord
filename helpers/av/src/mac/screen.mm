// Our own screen or window, and the sound beside it, from ScreenCaptureKit. The two are streams of
// their own: bludcord is seen on a shared screen, but never heard.
#import <CoreAudio/CoreAudioTypes.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "screens.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include "../sound.hpp"
#include "../util.hpp"

namespace {

const char* const kNothing = "Nothing was chosen.";
const char* const kGone = "That window is not there any more.";
const char* const kFailed = "The screen could not be captured.";

// Between a stream's queues and its owner: after close() nothing is called any more.
struct Gate {
    std::mutex m;
    bool open = true, started = false;
    std::function<void(CMSampleBufferRef)> sample;
    std::function<void(NSInteger)> stopped;  // at most once

    // True if the stream runs and is now the caller's to stop.
    bool close()
    {
        std::lock_guard lock(m);
        open = false;
        return std::exchange(started, false);
    }

    // The stream is over; false if that was known, or is the owner's own doing.
    bool stop(NSInteger code)
    {
        std::lock_guard lock(m);
        if (!open || !started) return false;
        open = started = false;
        stopped(code);
        return true;
    }
};

} // namespace

@interface BludcordScreenOutput : NSObject <SCStreamOutput, SCStreamDelegate> {
  @public
    std::shared_ptr<Gate> gate;
    SCStreamOutputType wanted;
}
@end

@implementation BludcordScreenOutput
- (void)stream:(SCStream*)stream didOutputSampleBuffer:(CMSampleBufferRef)sample ofType:(SCStreamOutputType)type
{
    (void)stream;
    if (type != wanted || !CMSampleBufferIsValid(sample)) return;
    @autoreleasepool {
        std::lock_guard lock(gate->m);
        if (gate->open) gate->sample(sample);
    }
}
- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error
{
    (void)stream;
    say("screen: stopped (%ld)", long(error.code));
    gate->stop(error.code);
}
@end

namespace {

// One running stream. Both callbacks come from the system's queues.
class Tap {
  public:
    Tap(SCStreamOutputType wanted, std::function<void(CMSampleBufferRef)> sample, std::function<void(NSInteger)> stopped)
      : gate_(std::make_shared<Gate>()), output_([[BludcordScreenOutput alloc] init])
    {
        gate_->sample = std::move(sample);
        gate_->stopped = std::move(stopped);
        output_->gate = gate_;
        output_->wanted = wanted;
    }

    ~Tap() { halt(); }
    Tap(const Tap&) = delete;

    // Once this is back, neither callback runs or will. Does not wait for the system to wind down.
    void halt()
    {
        if (gate_->close()) stop(stream_, output_);
    }

    // What it showed is gone.
    void lost()
    {
        if (gate_->stop(0)) stop(stream_, output_);
    }

    bool start(SCContentFilter* filter, SCStreamConfiguration* config, const std::function<bool()>& cancelled, NSInteger& error)
    {
        error = 0;
        stream_ = [[SCStream alloc] initWithFilter:filter configuration:config delegate:output_];
        auto attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
        dispatch_queue_t queue = dispatch_queue_create("bludcord.screen", attr);
        NSError* e = nil;
        // A stream always makes pictures; for sound alone they are taken too, and dropped.
        if (![stream_ addStreamOutput:output_ type:SCStreamOutputTypeScreen sampleHandlerQueue:queue error:&e]
            || (config.capturesAudio && ![stream_ addStreamOutput:output_ type:SCStreamOutputTypeAudio sampleHandlerQueue:queue error:&e])) {
            error = e.code;
            return false;
        }
        __block NSInteger code = 0;
        __block bool good = false;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        auto gate = gate_;
        SCStream* stream = stream_;
        BludcordScreenOutput* output = output_;
        [stream startCaptureWithCompletionHandler:^(NSError* failed) {
            bool late;
            {
                std::lock_guard lock(gate->m);
                late = !gate->open;
                gate->started = !late && !failed;
            }
            if (late && !failed) stop(stream, output);  // given up meanwhile
            code = failed.code;
            good = !failed;
            dispatch_semaphore_signal(done);
        }];
        // macOS may ask the person first, now and then, whether this is still all right.
        if (!wait_signal(done, 60000, cancelled)) return false;
        error = code;
        return good;
    }

    void configure(SCStreamConfiguration* config)
    {
        [stream_ updateConfiguration:config completionHandler:^(NSError* e) {
            if (e) say("screen: resize failed (%ld)", long(e.code));
        }];
    }

    bool refilter(SCContentFilter* filter, const std::function<bool()>& cancelled)
    {
        __block bool good = false;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [stream_ updateContentFilter:filter completionHandler:^(NSError* e) {
            good = !e;
            dispatch_semaphore_signal(done);
        }];
        return wait_signal(done, 5000, cancelled) && good;
    }

  private:
    static void stop(SCStream* stream, BludcordScreenOutput* output)
    {
        [stream stopCaptureWithCompletionHandler:^(NSError*) { (void)output; }];  // which the stream does not keep
    }

    std::shared_ptr<Gate> gate_;
    BludcordScreenOutput* output_;
    SCStream* stream_ = nil;
};

dispatch_source_t make_timer(dispatch_queue_t queue, int ms, dispatch_block_t tick)
{
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
    uint64_t step = uint64_t(ms) * NSEC_PER_MSEC;
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, int64_t(step)), step, step / 10);
    dispatch_source_set_event_handler(timer, tick);
    dispatch_resume(timer);
    return timer;
}

// ---- pictures

SCStreamConfiguration* picture_config(int w, int h, int fps)
{
    int to_w, to_h;
    fit(w, h, 3840, 2160, to_w, to_h);
    SCStreamConfiguration* c = [[SCStreamConfiguration alloc] init];
    c.width = size_t(to_w);
    c.height = size_t(to_h);
    c.minimumFrameInterval = CMTimeMake(1, fps);
    // What the encoder wants, made by the GPU.
    c.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    c.colorMatrix = kCGDisplayStreamYCbCrMatrix_ITU_R_709_2;
    c.colorSpaceName = kCGColorSpaceSRGB;
    c.queueDepth = 7;  // the encoder, the mirror and a changing share each keep one
    c.showsCursor = YES;
    c.captureResolution = SCCaptureResolutionBest;
    c.ignoreShadowsSingleWindow = YES;
    c.ignoreGlobalClipSingleWindow = YES;
    return c;
}

bool has_picture(CMSampleBufferRef sample)
{
    auto all = (__bridge NSArray<NSDictionary*>*)CMSampleBufferGetSampleAttachmentsArray(sample, false);
    NSNumber* status = all.firstObject[SCStreamFrameInfoStatus];
    return status && (status.integerValue == SCFrameStatusComplete || status.integerValue == SCFrameStatusStarted);
}

// The bounds of a window in points; false when it was closed.
bool window_bounds(CGWindowID id, CGRect& bounds)
{
    const void* value = reinterpret_cast<const void*>(uintptr_t(id));
    CFArrayRef ids = CFArrayCreate(nullptr, &value, 1, nullptr);
    NSArray<NSDictionary*>* found = CFBridgingRelease(CGWindowListCreateDescriptionFromArray(ids));
    CFRelease(ids);
    auto dict = (__bridge CFDictionaryRef)found.firstObject[(__bridge NSString*)kCGWindowBounds];
    return dict && CGRectMakeWithDictionaryRepresentation(dict, &bounds);
}

class Cast final : public Camera {
  public:
    Cast(Got got, Gone gone, int fps) : fps_(fps)
    {
        tap_ = std::make_shared<Tap>(SCStreamOutputTypeScreen,
            [got = std::move(got)](CMSampleBufferRef sample) {
                if (!has_picture(sample)) return;
                AVFrame* f = wrap_sample(sample);
                if (!f) return;
                got(f);
                av_frame_free(&f);
            },
            [gone = std::move(gone)](NSInteger code) {
                gone(code == 0 || code == SCStreamErrorUserStopped || code == SCStreamErrorNoCaptureSource ? "" : kFailed);
            });
    }

    ~Cast() override
    {
        if (timer_) dispatch_source_cancel(timer_);
        tap_->halt();  // the watch may hold the tap a moment longer
    }

    bool open(SCContentFilter* filter, bool window, uint32_t id, int w, int h, const std::function<bool()>& stopped, NSInteger& error)
    {
        if (!tap_->start(filter, picture_config(w, h, fps_), stopped, error)) return false;
        // ScreenCaptureKit scales into the size it was given, and does not say when a window was closed.
        auto attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
        std::weak_ptr<Tap> weak = tap_;
        int fps = fps_;
        __block int now_w = w, now_h = h;
        timer_ = make_timer(dispatch_queue_create("bludcord.screen.watch", attr), 500, ^{
            auto tap = weak.lock();
            if (!tap) return;
            @autoreleasepool {
                CGRect bounds;
                if (window ? !window_bounds(id, bounds) : !CGDisplayIsOnline(id)) {
                    tap->lost();
                    return;
                }
                int new_w, new_h;
                if (!(window ? window_pixels(bounds, new_w, new_h) : display_pixels(id, new_w, new_h))) return;
                if (new_w == now_w && new_h == now_h) return;
                now_w = new_w;
                now_h = new_h;
                say("screen: size %dx%d", new_w, new_h);
                tap->configure(picture_config(new_w, new_h, fps));
            }
        });
        return true;
    }

  private:
    int fps_;
    std::shared_ptr<Tap> tap_;
    dispatch_source_t timer_ = nil;
};

// ---- sound

// What was heard and not yet taken: interleaved stereo, and no more than a fifth of a second of it.
class Heard {
  public:
    void clear()
    {
        std::lock_guard lock(m_);
        size_ = 0;
        primed_ = false;
    }

    void push(const float* left, const float* right, size_t stride, size_t frames)
    {
        std::lock_guard lock(m_);
        if (frames > kRoom) {
            left += (frames - kRoom) * stride;
            right += (frames - kRoom) * stride;
            frames = kRoom;
        }
        if (size_ + frames > kRoom) drop(size_ - std::min(kLead, kRoom - frames));
        size_t at = (from_ + size_) % kRoom;
        for (size_t i = 0; i < frames; ++i) {
            pcm_[2 * at] = left[i * stride];
            pcm_[2 * at + 1] = right[i * stride];
            if (++at == kRoom) at = 0;
        }
        size_ += frames;
    }

    // Adds up to `frames`; comes and goes over 5 ms, so that neither clicks.
    void read(float* out, size_t frames)
    {
        std::lock_guard lock(m_);
        if (!primed_) {
            if (size_ < kLead) return;
            primed_ = true;
            gain_ = 0;
        }
        constexpr float step = 1.0f / float(kRate / 200);
        size_t n = std::min(size_, frames);
        bool dry = n < frames;
        for (size_t i = 0; i < n; ++i) {
            gain_ = std::min(1.0f, gain_ + step);
            float g = dry ? gain_ * std::min(1.0f, float(n - i) * step) : gain_;
            const float* p = &pcm_[2 * ((from_ + i) % kRoom)];
            out[2 * i] = std::clamp(p[0] * g, -1.0f, 1.0f);
            out[2 * i + 1] = std::clamp(p[1] * g, -1.0f, 1.0f);
        }
        drop(n);
        if (dry) primed_ = false;  // gathers a fresh lead
    }

  private:
    static constexpr size_t kRoom = size_t(kRate) / 5, kLead = size_t(kRate) / 20;

    void drop(size_t n)
    {
        from_ = (from_ + n) % kRoom;
        size_ -= n;
    }

    std::mutex m_;
    std::vector<float> pcm_ = std::vector<float>(2 * kRoom);
    size_t from_ = 0, size_ = 0;
    bool primed_ = false;
    float gain_ = 0;
};

void take_sound(CMSampleBufferRef sample, Heard& heard)
{
    auto format = CMSampleBufferGetFormatDescription(sample);
    auto about = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : nullptr;
    if (!about || about->mFormatID != kAudioFormatLinearPCM || !(about->mFormatFlags & kAudioFormatFlagIsFloat)
        || about->mBitsPerChannel != 32 || int(about->mSampleRate) != kRate)
        return;
    struct {
        AudioBufferList list;
        AudioBuffer more[7];
    } buffers;
    // The size must be just what is needed: more is refused like less.
    size_t size = 0;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, &size, nullptr, 0, nullptr, nullptr, 0, nullptr) != noErr
        || size > sizeof buffers)
        return;
    CMBlockBufferRef block = nullptr;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, nullptr, &buffers.list, size, nullptr, nullptr,
            kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &block) != noErr)
        return;
    const AudioBuffer& a = buffers.list.mBuffers[0];
    if (buffers.list.mNumberBuffers > 0 && a.mData && a.mNumberChannels > 0) {
        auto left = static_cast<const float*>(a.mData), right = left;
        size_t stride = a.mNumberChannels, frames = a.mDataByteSize / sizeof(float) / stride;
        if (stride > 1) right = left + 1;
        else if (buffers.list.mNumberBuffers > 1) {
            const AudioBuffer& b = buffers.list.mBuffers[1];
            if (b.mData && b.mNumberChannels == 1 && b.mDataByteSize >= a.mDataByteSize) right = static_cast<const float*>(b.mData);
        }
        heard.push(left, right, stride, frames);
    }
    CFRelease(block);
}

// bludcord, and the official Discord: the people of a call are not sent back to themselves.
bool left_out(SCRunningApplication* app)
{
    static NSSet<NSString*>* const calls =
        [NSSet setWithArray:@[@"com.hnc.Discord", @"com.hnc.DiscordPTB", @"com.hnc.DiscordCanary"]];
    return own_app(app) || (app.bundleIdentifier && [calls containsObject:app.bundleIdentifier]);
}

// Everything that may take long happens on a queue of its own; the call and its sound never wait for it.
class Desktop : public std::enable_shared_from_this<Desktop> {
  public:
    void open(const pulse::DesktopWish& wish)
    {
        want(wish);
        std::weak_ptr<Desktop> weak = shared_from_this();
        timer_ = make_timer(queue_, 3000, ^{
            if (auto d = weak.lock()) d->look();
        });
    }

    void want(const pulse::DesktopWish& wish)
    {
        {
            std::lock_guard lock(m_);
            source_ = wish.source;
            ++wishes_;
        }
        auto self = shared_from_this();
        dispatch_async(queue_, ^{ self->look(); });
    }

    void close()
    {
        closed_ = true;
        dispatch_source_cancel(timer_);
        auto self = shared_from_this();
        dispatch_async(queue_, ^{ self->tap_.reset(); });
    }

    void read(float* pcm, int frames) { heard_->read(pcm, size_t(frames)); }

  private:
    void look()
    {
        @autoreleasepool {
            look_now();
        }
    }

    // Takes what is wished for, and again leaves out a Discord that was started since.
    void look_now()
    {
        if (closed_) return;
        std::string source;
        uint64_t wish;
        {
            std::lock_guard lock(m_);
            source = source_;
            wish = wishes_;
        }
        bool anew = std::exchange(served_, wish) != wish;
        if (anew) failures_ = 0;
        if (tap_ && ended_->load()) {
            bool lived = now_ms() - since_ > 60000;
            failed(ended_->load());
            if (lived && failures_ < kTries) failures_ = 0;
            drop();
        }
        bool window = source.rfind("w:", 0) == 0;
        if (failures_ >= kTries || (window && tap_ && !anew)) return;

        auto cancelled = [this] { return closed_.load(); };
        NSInteger error = 0;
        SCShareableContent* content = screen_content(false, cancelled, error);
        if (!content) {
            if (error) failed(error);
            return;
        }
        SCContentFilter* filter = nil;
        std::vector<int64_t> shape;
        if (window) {
            SCWindow* w = screen_window(content, source);
            if (w && w.owningApplication && !left_out(w.owningApplication)) {
                filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:w];
                shape = {0, w.windowID};
            }
        }
        else if (!testing()) {
            // The sound is the same whichever the screen is.
            SCDisplay* display = screen_display(content, source) ?: content.displays.firstObject;
            NSMutableArray<SCRunningApplication*>* out = [NSMutableArray array];
            for (SCRunningApplication* app in content.applications)
                if (left_out(app)) {
                    [out addObject:app];
                    shape.push_back(app.processID);
                }
            std::sort(shape.begin(), shape.end());
            shape.insert(shape.begin(), {1, int64_t(display.displayID)});
            if (display) filter = [[SCContentFilter alloc] initWithDisplay:display excludingApplications:out exceptingWindows:@[]];
        }
        if (!filter) {
            drop();
            return;
        }
        if (tap_ && shape == shape_) return;
        if (tap_ && tap_->refilter(filter, cancelled)) {
            shape_ = std::move(shape);
            if (anew) heard_->clear();
            return;
        }
        drop();
        if (closed_) return;
        SCStreamConfiguration* c = [[SCStreamConfiguration alloc] init];
        c.width = c.height = 2;
        c.minimumFrameInterval = CMTimeMake(1, 1);
        c.showsCursor = NO;
        c.capturesAudio = YES;
        c.sampleRate = kRate;
        c.channelCount = 2;
        c.excludesCurrentProcessAudio = YES;
        ended_->store(0);
        tap_ = std::make_unique<Tap>(SCStreamOutputTypeAudio,
            [heard = heard_](CMSampleBufferRef sample) { take_sound(sample, *heard); },
            [ended = ended_](NSInteger code) { ended->store(code ? code : -1); });
        if (!tap_->start(filter, c, cancelled, error)) {
            drop();
            if (!closed_) failed(error);
            return;
        }
        shape_ = std::move(shape);
        since_ = now_ms();
    }

    void drop()
    {
        tap_.reset();
        shape_.clear();
        heard_->clear();
    }

    void failed(NSInteger code)
    {
        say("desktop sound: failed (%ld)", long(code));
        // What the person stopped or forbade stays so until something else is wished for.
        if (code == SCStreamErrorUserStopped || code == SCStreamErrorUserDeclined) failures_ = kTries;
        else ++failures_;
    }

    static constexpr int kTries = 3;
    dispatch_queue_t queue_ = dispatch_queue_create("bludcord.desktop", DISPATCH_QUEUE_SERIAL);
    dispatch_source_t timer_ = nil;
    std::atomic<bool> closed_{false};
    std::mutex m_;
    std::string source_;
    uint64_t wishes_ = 0;
    std::shared_ptr<Heard> heard_ = std::make_shared<Heard>();
    std::shared_ptr<std::atomic<NSInteger>> ended_ = std::make_shared<std::atomic<NSInteger>>(0);
    // The queue's alone.
    std::unique_ptr<Tap> tap_;
    std::vector<int64_t> shape_;  // what tap_ takes: the source and the programs left out
    uint64_t served_ = 0;
    int failures_ = 0;
    int64_t since_ = 0;
};

std::mutex desktop_m;
std::shared_ptr<Desktop> desktop;

} // namespace

std::unique_ptr<Camera> open_screen(const std::string& source, int fps, Camera::Got got, Camera::Gone gone, std::string& why,
                                    std::function<bool()> stopped)
{
    if (source.empty()) {
        // Tests get a made-up screen and never the person's.
        if (testing()) return open_pattern(1280, 720, fps, std::move(got), std::move(gone));
        why = kNothing;
        return nullptr;
    }
    if (testing() && !getenv("BLUDCORD_AV_TEST_WINDOW")) {
        why = kGone;
        return nullptr;
    }
    @autoreleasepool {
        if (!screen_allowed()) {
            why = kScreenDenied;
            return nullptr;
        }
        NSInteger error = 0;
        SCShareableContent* content = screen_content(false, stopped, error);
        if (!content) {
            why = error == SCStreamErrorUserDeclined ? kScreenDenied : kFailed;
            return nullptr;
        }
        SCContentFilter* filter = nil;
        bool window = false;
        uint32_t id = 0;
        int w = 0, h = 0;
        if (SCWindow* found = screen_window(content, source)) {
            window = true;
            id = found.windowID;
            if (window_pixels(found.frame, w, h)) filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:found];
        }
        else if (SCDisplay* display = screen_display(content, source)) {
            id = display.displayID;
            if (display_pixels(id, w, h)) filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
        }
        if (!filter) {
            why = kGone;
            return nullptr;
        }
        auto cast = std::make_unique<Cast>(std::move(got), std::move(gone), std::clamp(fps, 1, 60));
        if (!cast->open(filter, window, id, w, h, stopped, error)) {
            say("screen: not started (%ld)", long(error));
            why = error == SCStreamErrorUserDeclined ? kScreenDenied : kFailed;
            return nullptr;
        }
        screen_used(source);
        return cast;
    }
}

namespace pulse {

bool open_desktop(const DesktopWish& wish)
{
    // A test hears at most the program of a window it made.
    if (testing() && (!getenv("BLUDCORD_AV_TEST_WINDOW") || wish.source.rfind("w:", 0) != 0)) return false;
    if (!screen_allowed()) return false;
    std::lock_guard lock(desktop_m);
    if (desktop) desktop->want(wish);
    else {
        desktop = std::make_shared<Desktop>();
        desktop->open(wish);
    }
    return true;
}

void read_desktop(float* pcm, int frames)
{
    std::fill(pcm, pcm + 2 * frames, 0.0f);
    std::shared_ptr<Desktop> d;
    {
        std::lock_guard lock(desktop_m);
        d = desktop;
    }
    if (d) d->read(pcm, frames);
}

void close_desktop()
{
    std::shared_ptr<Desktop> d;
    {
        std::lock_guard lock(desktop_m);
        d = std::exchange(desktop, nullptr);
    }
    if (d) d->close();
}

} // namespace pulse
