// macOS: the icon in the menu bar, and what else asks for the window: the Dock, and a click on a notification.
#include "desk.h"
#import <AppKit/AppKit.h>
#include <stdatomic.h>

#if !__has_feature(objc_arc)
#error "tray_mac.m must be compiled with -fobjc-arc"
#endif

// What `desk_tray_take` answers, as in `desk.blood`. Each waits in a bit of its own, so none is lost to another.
enum { SHOW = 1, MUTE = 2, LEAVE = 3, QUIT = 4, SMALL = 5 };
static _Atomic uint64_t asked;

extern uint64_t desk_wake(void);
// `ui.desktop`'s own. A call of the first also makes this program the one that hears of clicks.
extern int32_t blood_ui_desktop_poll_notification_click(uint64_t *token, uint64_t *len);
extern void    blood_ui_desktop_result_free(uint64_t token);
// Posted by `desktop_mac.m`, from any thread.
static NSString *const CLICKED = @"BloodDesktopNotificationClicked";

static void request(uint64_t what) {
    atomic_fetch_or(&asked, 1ull << what);
    desk_wake();
}

/// Which notification it was does not matter here; they are taken so that they do not pile up.
static void drop_clicks(void) {
    uint64_t token = 0, len = 0;
    while (blood_ui_desktop_poll_notification_click(&token, &len) == 0 && token != 0) blood_ui_desktop_result_free(token);
}

@interface BludTray : NSObject
@property (nonatomic, strong) NSStatusItem *item;
@end

@implementation BludTray
/// The window itself is shown by the program; out of the Dock and from under “Hide” only AppKit gets it.
- (void)show {
    [NSApp unhide:nil];
    for (NSWindow *w in NSApp.windows) if (w.miniaturized) [w deminiaturize:nil];
    request(SHOW);
}
- (void)chosen:(NSMenuItem *)line {
    if (line.tag == SHOW) [self show]; else request((uint64_t)line.tag);
}
- (void)clicked:(NSNotification *)n {
    (void)n;
    dispatch_async(dispatch_get_main_queue(), ^{
        drop_clicks();
        [self show];
    });
}
- (void)small:(NSNotification *)n {
    (void)n;
    request(SMALL);
}
- (void)reopen:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply {
    (void)event; (void)reply;
    [self show];
}
@end

static BludTray *tray;

static NSString *words(const uint8_t *at, uint64_t len) {
    return at && len ? [[NSString alloc] initWithBytes:at length:(NSUInteger)len encoding:NSUTF8StringEncoding] : nil;
}

static void tell(NSString *tip, NSString *text) {
    NSStatusBarButton *button = tray.item.button;
    button.toolTip = tip;
    button.accessibilityLabel = tip;
    NSMenu               *menu = tray.item.menu;
    NSArray<NSString *>  *lines = [text componentsSeparatedByString:@"\n"];
    const NSUInteger      last = lines.count - 1;
    [menu removeAllItems];
    // As on Windows: the first line shows the window, the last quits; in between are the call's.
    for (NSUInteger i = 0; i <= last; i++) {
        if (i == 1 || (i == last && i > 1)) [menu addItem:NSMenuItem.separatorItem];
        NSMenuItem *line = [menu addItemWithTitle:lines[i] action:@selector(chosen:) keyEquivalent:@""];
        line.target = tray;
        line.tag = i == 0 ? SHOW : i == last ? QUIT : i == 1 ? MUTE : LEAVE;
    }
}

uint64_t desk_tray_start(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    // The menu bar belongs to the main thread, and to a program that has a window.
    if (!NSThread.isMainThread || !NSApp) return 0;
    @autoreleasepool {
        NSString *t = words(tip, tip_len), *m = words(menu, menu_len);
        if (!t || !m) return 0;
        if (!tray) {
            NSImage *drop = [NSImage imageWithSystemSymbolName:@"drop.fill" accessibilityDescription:nil];
            if (!drop) return 0;
            drop.template = YES;
            tray = [BludTray new];
            tray.item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
            tray.item.autosaveName = @"bludcord";
            tray.item.button.image = drop;
            tray.item.menu = [NSMenu new];
            NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
            [center addObserver:tray selector:@selector(clicked:) name:CLICKED object:nil];
            [center addObserver:tray selector:@selector(small:) name:NSWindowDidExitFullScreenNotification object:nil];
            // A click in the Dock, and starting the app once more. AppKit alone cannot bring back a window that was hidden.
            [NSAppleEventManager.sharedAppleEventManager setEventHandler:tray andSelector:@selector(reopen:reply:)
                                                           forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
            drop_clicks();
        }
        tell(t, m);
    }
    return 1;
}

uint64_t desk_tray_set(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    if (!tray) return 0;
    @autoreleasepool {
        NSString *t = words(tip, tip_len), *m = words(menu, menu_len);
        if (!t || !m) return 0;
        tell(t, m);
    }
    return 1;
}

uint64_t desk_tray_take(void) {
    const uint64_t all = atomic_load(&asked);
    if (all == 0) return 0;
    const uint64_t what = (uint64_t)__builtin_ctzll(all);
    // The rest is for the next turn, which has to come.
    if (atomic_fetch_and(&asked, ~(1ull << what)) & ~(1ull << what)) desk_wake();
    return what;
}

uint64_t desk_tray_stop(void) {
    if (tray) {
        @autoreleasepool {
            [NSNotificationCenter.defaultCenter removeObserver:tray];
            [NSAppleEventManager.sharedAppleEventManager removeEventHandlerForEventClass:kCoreEventClass andEventID:kAEReopenApplication];
            [NSStatusBar.systemStatusBar removeStatusItem:tray.item];
            tray = nil;
        }
    }
    atomic_store(&asked, 0);
    return 1;
}

/// macOS starts an app only once, and asks the one that runs to show itself.
uint64_t desk_one_start(void) { return 1; }
