// What the panel's list and the capture share on macOS. Needs ARC.
#pragma once
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <functional>
#include <string>

// FFmpeg and AVFoundation, which ScreenCaptureKit brings, both have an AVMediaType.
#define AVMediaType FFmpegMediaType
#include "../video.hpp"
#undef AVMediaType

inline constexpr const char* kScreenDenied =
    "macOS does not let bludcord see the screen. Allow it in System Settings, Privacy & Security, "
    "Screen & System Audio Recording, then start bludcord again.";

// Whether the screen may be seen. If not, the person is asked, once for each run of the helper.
bool screen_allowed();
// Waits until `done` is signalled; false after `ms`, or once `stopped` (may be empty) says so.
bool wait_signal(dispatch_semaphore_t done, int ms, const std::function<bool()>& stopped);
// What there is to capture; nil, with the code in `error`, if it cannot be had in time.
SCShareableContent* screen_content(bool visible, const std::function<bool()>& stopped, NSInteger& error);
// The display or window with that id; nil when it is not there, or a test may not see it.
SCDisplay* screen_display(SCShareableContent* content, const std::string& id);
SCWindow* screen_window(SCShareableContent* content, const std::string& id);
// The size in pixels, of a display and of a window with these bounds. False when it has none.
bool display_pixels(CGDirectDisplayID display, int& w, int& h);
bool window_pixels(CGRect bounds, int& w, int& h);
// bludcord itself and its helper.
bool own_app(SCRunningApplication* app);
// The picture in `sample` without a copy; the frame keeps the sample. Null if it holds none we know.
AVFrame* wrap_sample(CMSampleBufferRef sample);
