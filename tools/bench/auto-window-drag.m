// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reconstructed auto-window-drag benchmark for Xiaomi Pad 7 Pro (muyu).
// Parameters match winF-phase1-12g exact0: 960x680 window, r=130.1, center=(320.0,222.5), 13s at 120 Hz.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static double gDuration = 13.0;
static const double gRadius = 130.1;
static const CGFloat gWinW = 960.0;
static const CGFloat gWinH = 680.0;
static const double gCenterX = 320.0;
static const double gCenterY = 222.5;

@interface DragDelegate : NSObject <NSApplicationDelegate>
@property (strong) NSWindow *win;
@property (strong) NSTimer *timer;
@property double startTime;
@property uint64_t ticks;
@property uint64_t commits;
@end

@implementation DragDelegate
- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    NSRect frame = NSMakeRect(gCenterX + gRadius, gCenterY, gWinW, gWinH);
    self.win = [[NSWindow alloc] initWithContentRect:frame
                                           styleMask:(NSWindowStyleMaskTitled |
                                                      NSWindowStyleMaskClosable |
                                                      NSWindowStyleMaskResizable)
                                             backing:NSBackingStoreBuffered
                                               defer:NO];
    [self.win setTitle:@"auto-window-drag"];
    NSView *v = self.win.contentView;
    [v setWantsLayer:YES];
    v.layer.backgroundColor = [NSColor colorWithRed:0.12 green:0.18 blue:0.28 alpha:1.0].CGColor;
    [self.win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    self.startTime = CACurrentMediaTime();
    self.ticks = 0;
    self.commits = 0;
    fprintf(stdout, "AUTO_DRAG_START dur=%.2f radius=%.1f size=%.0fx%.0f center=%.1f,%.1f t=%.6f\n",
            gDuration, gRadius, gWinW, gWinH, gCenterX, gCenterY, self.startTime);
    fflush(stdout);

    __weak typeof(self) ws = self;
    self.timer = [NSTimer timerWithTimeInterval:(1.0 / 120.0) repeats:YES block:^(NSTimer *t) {
        (void)t;
        typeof(self) s = ws;
        if (!s) return;
        double now = CACurrentMediaTime();
        double elapsed = now - s.startTime;
        if (elapsed >= gDuration) {
            [s.timer invalidate];
            fprintf(stdout, "AUTO_DRAG_DONE elapsed=%.4f ticks=%llu commits=%llu hz=%.2f\n",
                    elapsed, (unsigned long long)s.ticks, (unsigned long long)s.commits,
                    elapsed > 0 ? (double)s.ticks / elapsed : 0.0);
            fflush(stdout);
            [NSApp terminate:nil];
            return;
        }
        double angle = elapsed * 2.0 * M_PI * 0.65;
        CGFloat x = gCenterX + cos(angle) * gRadius;
        CGFloat y = gCenterY + sin(angle) * gRadius;
        [s.win setFrameOrigin:NSMakePoint(x, y)];
        s.ticks++;
        s.commits++;
    }];
    [[NSRunLoop mainRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
}
@end

int main(int argc, const char *argv[]) {
    if (argc > 1) {
        double d = atof(argv[1]);
        if (d > 0.5 && d < 600.0) gDuration = d;
    }
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        DragDelegate *del = [[DragDelegate alloc] init];
        [app setDelegate:del];
        [app run];
    }
    return 0;
}
