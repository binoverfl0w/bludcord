// The screens and windows there are to share on macOS, and a small picture of each for the panel.
#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "screens.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../util.hpp"

namespace {

constexpr size_t kMost = 24;

std::string text(NSString* s)
{
    const char* p = s.UTF8String;  // null when it is not proper Unicode
    return p ? p : "";
}

bool number_of(const std::string& id, char kind, uint32_t& number)
{
    if (id.size() < 3 || id[0] != kind || id[1] != ':') return false;
    char* end = nullptr;
    unsigned long long n = strtoull(id.c_str() + 2, &end, 10);
    if (*end || n < 1 || n > UINT32_MAX) return false;
    number = uint32_t(n);
    return true;
}

// The only windows a test may see.
const std::vector<CGWindowID>& test_windows()
{
    static const std::vector<CGWindowID> all = [] {
        std::vector<CGWindowID> out;
        const char* p = getenv("BLUDCORD_AV_TEST_WINDOW");
        while (p && *p) {
            char* end = nullptr;
            unsigned long n = strtoul(p, &end, 10);
            if (end != p && n) out.push_back(CGWindowID(n));
            p = end != p ? end : p + 1;
        }
        return out;
    }();
    return all;
}

bool may_see(CGWindowID id)
{
    if (!testing()) return true;
    auto& all = test_windows();
    return std::find(all.begin(), all.end(), id) != all.end();
}

double scale_of(CGDirectDisplayID display)
{
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    if (!mode) return 1;
    size_t points = CGDisplayModeGetWidth(mode), pixels = CGDisplayModeGetPixelWidth(mode);
    CGDisplayModeRelease(mode);
    return points && pixels ? double(pixels) / double(points) : 1;
}

bool pixels(CGSize size, double scale, int& w, int& h)
{
    double pw = std::round(size.width * scale), ph = std::round(size.height * scale);
    if (!(pw >= 1 && ph >= 1 && pw <= 16384 && ph <= 16384)) return false;
    w = int(pw);
    h = int(ph);
    return true;
}

NSArray<SCDisplay*>* sorted_displays(SCShareableContent* content)
{
    return [content.displays sortedArrayUsingComparator:^NSComparisonResult(SCDisplay* a, SCDisplay* b) {
        CGPoint p = a.frame.origin, q = b.frame.origin;
        if (p.x != q.x) return p.x < q.x ? NSOrderedAscending : NSOrderedDescending;
        if (p.y != q.y) return p.y < q.y ? NSOrderedAscending : NSOrderedDescending;
        return NSOrderedSame;
    }];
}

// The system's own surfaces that pass for windows.
bool system_surface(SCRunningApplication* app)
{
    static NSSet<NSString*>* const known = [NSSet setWithArray:@[
        @"com.apple.dock", @"com.apple.WindowManager", @"com.apple.controlcenter", @"com.apple.notificationcenterui",
        @"com.apple.wallpaper.agent", @"com.apple.systemuiserver", @"com.apple.screencaptureui"]];
    return app.bundleIdentifier && [known containsObject:app.bundleIdentifier];
}

// How far to the front each window is.
std::unordered_map<CGWindowID, size_t> front_to_back()
{
    std::unordered_map<CGWindowID, size_t> order;
    CFArrayRef ids = CGWindowListCreate(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (!ids) return order;
    for (CFIndex i = 0; i < CFArrayGetCount(ids); ++i)
        order.emplace(CGWindowID(uintptr_t(CFArrayGetValueAtIndex(ids, i))), size_t(i));
    CFRelease(ids);
    return order;
}

std::mutex used_m;
std::vector<std::string> used_ids;  // most recent first

size_t used_rank(const std::vector<std::string>& used, const std::string& id)
{
    return size_t(std::find(used.begin(), used.end(), id) - used.begin());
}

// The pictures are made from the list's own answer: two dozen of them would else each ask again.
std::mutex last_m;
SCShareableContent* last_content = nil;
int64_t last_at = 0;

SCShareableContent* recent_content()
{
    {
        std::lock_guard lock(last_m);
        if (last_content && now_ms() - last_at < 3000) return last_content;
    }
    NSInteger error = 0;
    return screen_content(true, {}, error);
}

// Told when the panel opens, not at every look at the list.
void tell_denied()
{
    static std::mutex m;
    static int64_t asked = 0;
    bool tell;
    {
        std::lock_guard lock(m);
        int64_t now = now_ms();
        tell = !asked || now - asked > 5000;
        asked = now;
    }
    if (tell) trouble(kScreenDenied);
}

void release_sample(void* opaque, uint8_t*)
{
    auto sample = static_cast<CMSampleBufferRef>(opaque);
    CVPixelBufferUnlockBaseAddress(CMSampleBufferGetImageBuffer(sample), kCVPixelBufferLock_ReadOnly);
    CFRelease(sample);
}

} // namespace

bool screen_allowed()
{
    // A program without an NSApplication must reach the window server before ScreenCaptureKit does.
    static const CGDirectDisplayID connected = CGMainDisplayID();
    (void)connected;
    if (CGPreflightScreenCaptureAccess()) return true;
    static std::once_flag once;
    std::call_once(once, [] {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ CGRequestScreenCaptureAccess(); });
    });
    return false;
}

bool wait_signal(dispatch_semaphore_t done, int ms, const std::function<bool()>& stopped)
{
    for (int64_t end = now_ms() + ms;;) {
        int64_t left = end - now_ms();
        if (left <= 0) return dispatch_semaphore_wait(done, DISPATCH_TIME_NOW) == 0;
        if (stopped) left = std::min<int64_t>(left, 50);
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, left * int64_t(NSEC_PER_MSEC))) == 0) return true;
        if (stopped && stopped()) return false;
    }
}

SCShareableContent* screen_content(bool visible, const std::function<bool()>& stopped, NSInteger& error)
{
    __block SCShareableContent* found = nil;
    __block NSInteger code = 0;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES
                                               onScreenWindowsOnly:visible
                                                 completionHandler:^(SCShareableContent* content, NSError* e) {
        found = content;
        code = e.code;
        dispatch_semaphore_signal(done);
    }];
    // Too late an answer goes to the block's own variables, which nobody reads any more.
    if (!wait_signal(done, 5000, stopped)) {
        error = 0;
        return nil;
    }
    error = code;
    if (!found) say("screen: no list (%ld)", long(code));
    return found;
}

SCDisplay* screen_display(SCShareableContent* content, const std::string& id)
{
    uint32_t number = 0;
    if (testing() || !number_of(id, 'm', number)) return nil;
    NSArray<SCDisplay*>* all = sorted_displays(content);
    return number <= all.count ? all[number - 1] : nil;
}

SCWindow* screen_window(SCShareableContent* content, const std::string& id)
{
    uint32_t number = 0;
    if (!number_of(id, 'w', number) || !may_see(number)) return nil;
    for (SCWindow* window in content.windows)
        if (window.windowID == number) return window;
    return nil;
}

bool display_pixels(CGDirectDisplayID display, int& w, int& h)
{
    return pixels(CGDisplayBounds(display).size, scale_of(display), w, h);  // the bounds are turned with the screen
}

bool window_pixels(CGRect bounds, int& w, int& h)
{
    // Drawn for the display that shows the most of it.
    CGDirectDisplayID displays[16], best = CGMainDisplayID();
    uint32_t count = 0;
    double most = 0;
    if (CGGetDisplaysWithRect(bounds, 16, displays, &count) == kCGErrorSuccess)
        for (uint32_t i = 0; i < count; ++i) {
            CGRect part = CGRectIntersection(bounds, CGDisplayBounds(displays[i]));
            double area = CGRectIsNull(part) ? 0 : part.size.width * part.size.height;
            if (area > most) {
                most = area;
                best = displays[i];
            }
        }
    return pixels(bounds.size, scale_of(best), w, h);
}

bool own_app(SCRunningApplication* app)
{
    static const pid_t parent = getppid();
    return app.processID == getpid() || app.processID == parent;
}

AVFrame* wrap_sample(CMSampleBufferRef sample)
{
    CVImageBufferRef image = CMSampleBufferGetImageBuffer(sample);
    if (!image) return nullptr;
    OSType type = CVPixelBufferGetPixelFormatType(image);
    bool yuv = type == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    if (!yuv && type != kCVPixelFormatType_32BGRA) return nullptr;
    size_t w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image);
    if (w < 1 || h < 1 || w > 16384 || h > 16384) return nullptr;
    AVFrame* f = av_frame_alloc();
    if (!f) return nullptr;
    if (CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        av_frame_free(&f);
        return nullptr;
    }
    f->width = int(w);
    f->height = int(h);
    if (yuv) {
        f->format = AV_PIX_FMT_NV12;
        f->colorspace = AVCOL_SPC_BT709;
        f->color_range = AVCOL_RANGE_MPEG;
        for (size_t i = 0; i < 2; ++i) {
            f->data[i] = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, i));
            f->linesize[i] = int(CVPixelBufferGetBytesPerRowOfPlane(image, i));
        }
    }
    else {
        f->format = AV_PIX_FMT_BGR0;
        f->data[0] = static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(image));
        f->linesize[0] = int(CVPixelBufferGetBytesPerRow(image));
    }
    CFRetain(sample);
    // While the sample is held its surface does not go back to the stream to be drawn on again.
    if (f->data[0] && (!yuv || f->data[1]))
        f->buf[0] = av_buffer_create(f->data[0], size_t(f->linesize[0]) * h, release_sample, sample, AV_BUFFER_FLAG_READONLY);
    if (!f->buf[0]) {
        release_sample(sample, nullptr);
        av_frame_free(&f);
    }
    return f;
}

bool screen_asks() { return false; }

std::vector<ScreenItem> screen_items()
{
    std::vector<ScreenItem> out;
    if (testing() && test_windows().empty()) return out;
    @autoreleasepool {
        if (!screen_allowed()) {
            tell_denied();
            return out;
        }
        NSInteger error = 0;
        SCShareableContent* content = screen_content(true, {}, error);
        if (!content) {
            if (error == SCStreamErrorUserDeclined) tell_denied();
            return out;
        }
        {
            std::lock_guard lock(last_m);
            last_content = content;
            last_at = now_ms();
        }
        if (!testing()) {
            size_t number = 0;
            for (SCDisplay* display in sorted_displays(content)) {
                ++number;
                ScreenItem item;
                if (out.size() >= kMost || !display_pixels(display.displayID, item.w, item.h)) continue;
                item.id = "m:" + std::to_string(number);
                item.kind = "screen";
                item.name = "Screen " + std::to_string(number);
                out.push_back(std::move(item));
            }
        }
        std::vector<std::string> used;
        {
            std::lock_guard lock(used_m);
            used = used_ids;
        }
        auto order = front_to_back();
        struct Found {
            ScreenItem item;
            size_t used, depth;
        };
        std::vector<Found> windows;
        for (SCWindow* window in content.windows) {
            SCRunningApplication* app = window.owningApplication;
            if (!may_see(window.windowID)) continue;
            if (!testing() && (window.windowLayer != 0 || !app || own_app(app) || system_surface(app))) continue;
            ScreenItem item;
            item.name = text(window.title);
            if (item.name.empty() || !window_pixels(window.frame, item.w, item.h)) continue;
            item.id = "w:" + std::to_string(window.windowID);
            item.kind = "window";
            item.app = text(app.applicationName);
            auto at = order.find(window.windowID);
            size_t rank = used_rank(used, item.id);
            windows.push_back({std::move(item), rank, at == order.end() ? order.size() : at->second});
        }
        std::stable_sort(windows.begin(), windows.end(), [](const Found& a, const Found& b) {
            return a.used != b.used ? a.used < b.used : a.depth < b.depth;
        });
        for (auto& w : windows) {
            if (out.size() >= kMost) break;
            out.push_back(std::move(w.item));
        }
    }
    return out;
}

void screen_used(const std::string& id)
{
    if (id.rfind("w:", 0) != 0) return;
    std::lock_guard lock(used_m);
    std::erase(used_ids, id);
    used_ids.insert(used_ids.begin(), id);
    if (used_ids.size() > 64) used_ids.resize(64);
}

bool screen_size(const std::string& id, int& w, int& h)
{
    for (auto& item : screen_items())
        if (item.id == id) {
            w = item.w;
            h = item.h;
            return true;
        }
    return false;
}

AVFrame* screen_picture(const ScreenItem& item, int box_w, int box_h)
{
    if (testing() && (item.kind != "window" || test_windows().empty())) return nullptr;
    @autoreleasepool {
        if (!screen_allowed()) return nullptr;
        SCShareableContent* content = recent_content();
        if (!content) return nullptr;
        SCContentFilter* filter = nil;
        if (item.kind == "screen") {
            if (SCDisplay* display = screen_display(content, item.id))
                filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
        }
        else if (SCWindow* window = screen_window(content, item.id))
            filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
        if (!filter) return nullptr;
        int w, h;
        fit(item.w, item.h, box_w, box_h, w, h);
        SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
        config.width = size_t(w);
        config.height = size_t(h);
        config.pixelFormat = kCVPixelFormatType_32BGRA;
        config.colorSpaceName = kCGColorSpaceSRGB;
        config.showsCursor = NO;
        config.ignoreShadowsSingleWindow = YES;
        config.ignoreGlobalClipSingleWindow = YES;
        // Released by whoever is last: an answer that comes too late frees its picture with the box.
        struct Box {
            AVFrame* frame = nullptr;
            ~Box() { av_frame_free(&frame); }
        };
        auto box = std::make_shared<Box>();
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [SCScreenshotManager captureSampleBufferWithFilter:filter
                                             configuration:config
                                         completionHandler:^(CMSampleBufferRef sample, NSError* e) {
            if (sample) box->frame = wrap_sample(sample);
            else say("screen: no small picture (%ld)", long(e.code));
            dispatch_semaphore_signal(done);
        }];
        return wait_signal(done, 3000, {}) ? std::exchange(box->frame, nullptr) : nullptr;
    }
}
