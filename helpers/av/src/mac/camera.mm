// Cameras, by AVFoundation.
// FFmpeg and AVFoundation both have an AVMediaType; here the name is AVFoundation's.
#define AVMediaType FFmpegMediaType
#include "video.hpp"
#undef AVMediaType

#include <algorithm>
#include <chrono>
#include <cmath>
#include <tuple>

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

namespace {

const char* const kPrivacy = "macOS does not let bludcord use the camera (System Settings, Privacy & Security, Camera).";

// A camera that is already running sends many pictures a second; one over the air needs a while to begin.
constexpr auto kFirstPicture = std::chrono::seconds(15), kNextPicture = std::chrono::seconds(5);

// What the system tells us from threads of its own, perhaps after the camera is gone.
struct Link {
    std::mutex m;
    std::condition_variable wake;
    bool stop = false, over = false;
    enum class Answer { None, No, Yes } answer = Answer::None;
    std::string why;
    std::atomic<uint64_t> pictures{0};

    void fail(std::string reason)
    {
        {
            std::lock_guard lock(m);
            if (over) return;
            over = true;
            why = std::move(reason);
        }
        wake.notify_all();
    }
};

std::string reason(NSError* error, const char* other)
{
    if ([error.domain isEqualToString:AVFoundationErrorDomain]) {
        if (error.code == AVErrorApplicationIsNotAuthorizedToUseDevice) return kPrivacy;
        if (error.code == AVErrorDeviceInUseByAnotherApplication || error.code == AVErrorDeviceAlreadyUsedByAnotherSession)
            return "Another program is using the camera.";
    }
    return other;
}

void unhold(void* opaque, uint8_t*)
{
    auto pixels = static_cast<CVPixelBufferRef>(opaque);
    CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferRelease(pixels);
}

// Makes `f` a picture that reads the camera's own memory, and keeps it for as long as anybody has a reference.
bool wrap(CVPixelBufferRef pixels, AVFrame* f)
{
    OSType kind = CVPixelBufferGetPixelFormatType(pixels);
    bool full = kind == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    if (!full && kind != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) return false;
    size_t w = CVPixelBufferGetWidth(pixels), h = CVPixelBufferGetHeight(pixels);
    if (w < 16 || h < 16 || w > 8192 || h > 8192) return false;
    if (CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;
    CVPixelBufferRetain(pixels);
    for (int i = 0; i < 2; ++i) {
        f->data[i] = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pixels, size_t(i)));
        f->linesize[i] = int(CVPixelBufferGetBytesPerRowOfPlane(pixels, size_t(i)));
    }
    f->buf[0] = f->data[0] && f->data[1]
                    ? av_buffer_create(f->data[0], CVPixelBufferGetDataSize(pixels), unhold, pixels, AV_BUFFER_FLAG_READONLY)
                    : nullptr;
    if (!f->buf[0]) {
        unhold(pixels, nullptr);
        av_frame_unref(f);
        return false;
    }
    f->format = AV_PIX_FMT_NV12;
    f->width = int(w);
    f->height = int(h);
    f->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    bool hd = h >= 720;
    if (CFTypeRef matrix = CVBufferCopyAttachment(pixels, kCVImageBufferYCbCrMatrixKey, nullptr)) {
        if (CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) hd = true;
        else if (CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) hd = false;
        CFRelease(matrix);
    }
    f->colorspace = hd ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    return true;
}

// Less is better. Eight bits first, then a rate that looks like motion, then the smallest size that is large
// enough, or else the largest there is; the rest only settles what is equal.
using Worth = std::tuple<bool, bool, bool, bool, int64_t, bool, double>;
Worth worth(int w, int h, double rate, OSType kind, int want_w, int want_h, int fps)
{
    bool deep = kind == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || kind == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                || kind == kCVPixelFormatType_422YpCbCr10BiPlanarVideoRange || kind == kCVPixelFormatType_422YpCbCr10BiPlanarFullRange;
    bool small = w < want_w || h < want_h;
    int64_t area = int64_t(w) * h;
    // Cameras say 29.97 and mean 30.
    return {deep, rate + 0.5 < std::min(fps, 15), small, rate + 0.5 < fps, small ? -area : area,
            kind != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, std::abs(rate - fps)};
}

} // namespace

@interface BludCameraSink : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
- (instancetype)initWithGot:(Camera::Got)got link:(std::shared_ptr<Link>)link;
- (void)halt;
@end

@implementation BludCameraSink {
    Camera::Got _got;
    std::shared_ptr<Link> _link;
    AVFrame* _frame;
    std::atomic<bool> _halted;
}
- (instancetype)initWithGot:(Camera::Got)got link:(std::shared_ptr<Link>)link
{
    if ((self = [super init])) {
        _got = std::move(got);
        _link = std::move(link);
        _frame = av_frame_alloc();
    }
    return self;
}
- (void)dealloc
{
    av_frame_free(&_frame);
}
- (void)halt
{
    _halted = true;
}
- (void)captureOutput:(AVCaptureOutput*)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection*)connection
{
    CVImageBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
    if (_halted || !_frame || !pixels || !wrap(pixels, _frame)) return;
    ++_link->pictures;
    _got(_frame);
    av_frame_unref(_frame);
}
@end

namespace {

class MacCam : public Camera {
  public:
    MacCam(AVCaptureDevice* device, int w, int h, int fps, Got got, Gone gone)
        : device_(device), w_(w > 0 ? w : 1280), h_(h > 0 ? h : 720), fps_(std::max(fps, 1)), gone_(std::move(gone))
    {
        sink_ = [[BludCameraSink alloc] initWithGot:std::move(got) link:link_];
    }

    ~MacCam() override
    {
        {
            std::lock_guard lock(link_->m);
            link_->stop = true;
        }
        link_->wake.notify_all();
        [sink_ halt];
        if (thread_.joinable()) thread_.join();
        halt();
    }

    bool open(std::string& why)
    {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]) {
        case AVAuthorizationStatusAuthorized:
            if (!start(why)) return false;
            break;
        case AVAuthorizationStatusNotDetermined:
            // The person may take their time, or hang up first: the thread waits for them, not our caller.
            asks_ = true;
            break;
        case AVAuthorizationStatusRestricted:
            why = "This Mac is set up so that nobody may use the camera.";
            return false;
        default:
            why = kPrivacy;
            return false;
        }
        thread_ = std::thread([this] { @autoreleasepool { run(); } });
        return true;
    }

  private:
    // False when stopped while waiting; otherwise `why` says whether it went well.
    bool ask(std::string& why)
    {
        auto link = link_;
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {
            {
                std::lock_guard lock(link->m);
                link->answer = granted ? Link::Answer::Yes : Link::Answer::No;
            }
            link->wake.notify_all();
        }];
        std::unique_lock lock(link_->m);
        link_->wake.wait(lock, [this] { return link_->stop || link_->answer != Link::Answer::None; });
        if (link_->stop) return false;
        if (link_->answer == Link::Answer::No) why = kPrivacy;
        return true;
    }

    void run()
    {
        name_thread("av-camera");
        std::string why;
        if (asks_) {
            if (!ask(why)) return;
            if (!why.empty() || !start(why)) {
                gone_(std::move(why));
                return;
            }
        }
        {
            std::unique_lock lock(link_->m);
            uint64_t seen = 0;
            while (!link_->stop && !link_->over) {
                if (link_->wake.wait_for(lock, seen ? kNextPicture : kFirstPicture, [this] { return link_->stop || link_->over; })) break;
                uint64_t now = link_->pictures;
                if (now == seen) {
                    link_->over = true;
                    link_->why = "The camera stopped.";
                }
                seen = now;
            }
            if (link_->stop) return;
            why = link_->why;
        }
        halt();
        gone_(std::move(why));
    }

    // With the device locked. Cameras may refuse a rate, by an exception; they then keep their own, and Share
    // leaves out what is too much.
    void choose_format()
    {
        AVCaptureDeviceFormat* best = nil;
        AVFrameRateRange* range = nil;
        Worth least;
        for (AVCaptureDeviceFormat* format in device_.formats) {
            CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format.formatDescription);
            if (size.width < 16 || size.height < 16 || size.width > 8192 || size.height > 8192) continue;
            OSType kind = CMFormatDescriptionGetMediaSubType(format.formatDescription);
            for (AVFrameRateRange* r in format.videoSupportedFrameRateRanges) {
                // The rate this range would give us.
                double rate = std::clamp(double(fps_), r.minFrameRate, std::max(r.minFrameRate, r.maxFrameRate));
                Worth value = worth(size.width, size.height, rate, kind, w_, h_, fps_);
                if (best && !(value < least)) continue;
                best = format;
                range = r;
                least = value;
            }
        }
        if (!best) return;
        @try {
            device_.activeFormat = best;
            CMTime step = CMTimeMake(1, fps_);
            if (CMTimeCompare(step, range.minFrameDuration) < 0) step = range.minFrameDuration;
            if (CMTimeCompare(step, range.maxFrameDuration) > 0) step = range.maxFrameDuration;
            device_.activeVideoMinFrameDuration = step;
        }
        @catch (NSException* e) {
            say("camera: %s", e.name.UTF8String);
        }
    }

    void observe()
    {
        auto link = link_;
        NSString* id = device_.uniqueID;
        auto center = NSNotificationCenter.defaultCenter;
        watching_ = @[
            [center addObserverForName:AVCaptureSessionRuntimeErrorNotification object:session_ queue:nil usingBlock:^(NSNotification* n) {
                link->fail(reason(n.userInfo[AVCaptureSessionErrorKey], "The camera stopped."));
            }],
            [center addObserverForName:AVCaptureDeviceWasDisconnectedNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
                if ([((AVCaptureDevice*)n.object).uniqueID isEqualToString:id]) link->fail("The camera stopped.");
            }],
        ];
    }

    bool start(std::string& why)
    {
        @autoreleasepool {
            NSError* error = nil;
            auto input = [AVCaptureDeviceInput deviceInputWithDevice:device_ error:&error];
            if (!input) {
                why = reason(error, "The camera could not be opened.");
                return false;
            }
            session_ = [[AVCaptureSession alloc] init];
            output_ = [[AVCaptureVideoDataOutput alloc] init];
            output_.alwaysDiscardsLateVideoFrames = YES;
            output_.videoSettings = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
            queue_ = dispatch_queue_create("bludcord.camera", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
            [output_ setSampleBufferDelegate:sink_ queue:queue_];
            [session_ beginConfiguration];
            bool fits = [session_ canAddInput:input];
            if (fits) [session_ addInput:input];
            fits = fits && [session_ canAddOutput:output_];
            if (fits) [session_ addOutput:output_];
            [session_ commitConfiguration];
            if (!fits) {
                why = "The camera has no kind of picture we understand.";
                halt();
                return false;
            }
            observe();
            // The session would choose a format of its own if the device were not locked while it starts.
            bool locked = [device_ lockForConfiguration:nil];
            if (locked) choose_format();
            [session_ startRunning];
            if (locked) [device_ unlockForConfiguration];
            if (!session_.running) {
                {
                    std::lock_guard lock(link_->m);
                    why = link_->over ? link_->why : "The camera did not start.";
                }
                halt();
                return false;
            }
            CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(device_.activeFormat.formatDescription);
            say("camera: %dx%d", size.width, size.height);
            return true;
        }
    }

    // Afterwards no picture is on its way any more, and the camera's light is out.
    void halt()
    {
        if (!session_) return;
        @autoreleasepool {
            for (id one in watching_) [NSNotificationCenter.defaultCenter removeObserver:one];
            watching_ = nil;
            [sink_ halt];
            [session_ stopRunning];
            [output_ setSampleBufferDelegate:nil queue:nil];
            dispatch_sync(queue_, ^{});
            output_ = nil;
            session_ = nil;
        }
    }

    AVCaptureDevice* device_;
    int w_, h_, fps_;
    Gone gone_;
    bool asks_ = false;
    std::shared_ptr<Link> link_ = std::make_shared<Link>();
    BludCameraSink* sink_;
    AVCaptureSession* session_ = nil;
    AVCaptureVideoDataOutput* output_ = nil;
    dispatch_queue_t queue_ = nil;
    NSArray* watching_ = nil;
    std::thread thread_;
};

} // namespace

std::vector<CameraName> cameras()
{
    @autoreleasepool {
        // The system tells of plugged and unplugged cameras by the main run loop, which nobody else runs here.
        if (NSThread.isMainThread)
            for (int i = 0; i < 32 && CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) == kCFRunLoopRunHandledSource; ++i) {}
        auto found = [AVCaptureDeviceDiscoverySession
            discoverySessionWithDeviceTypes:@[AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal,
                                              AVCaptureDeviceTypeContinuityCamera, AVCaptureDeviceTypeDeskViewCamera]
                                  mediaType:AVMediaTypeVideo
                                   position:AVCaptureDevicePositionUnspecified];
        std::vector<CameraName> out;
        for (AVCaptureDevice* d in found.devices) out.push_back({d.uniqueID.UTF8String, d.localizedName.UTF8String});
        return out;
    }
}

std::unique_ptr<Camera> open_camera(const std::string& device, int w, int h, int fps, Camera::Got got, Camera::Gone gone, std::string& why)
{
    if (testing() && device.empty()) return open_pattern(w, h, fps, std::move(got), std::move(gone));
    @autoreleasepool {
        AVCaptureDevice* chosen = nil;
        if (device.empty()) chosen = AVCaptureDevice.systemPreferredCamera ?: [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
        else if (NSString* id = @(device.c_str())) chosen = [AVCaptureDevice deviceWithUniqueID:id];
        // Microphones have such ids too.
        if (![chosen hasMediaType:AVMediaTypeVideo]) {
            why = device.empty() ? "There is no camera." : "There is no such camera.";
            return nullptr;
        }
        if (chosen.suspended) {
            why = "The camera is covered, or the lid is closed.";
            return nullptr;
        }
        auto cam = std::make_unique<MacCam>(chosen, w, h, fps, std::move(got), std::move(gone));
        if (!cam->open(why)) return nullptr;
        return cam;
    }
}
