// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lightweight macOS menu-bar utility (MuyuControl) for Xiaomi Pad 7 Pro (muyu, SM8635).
// Clean-room implementation using public AppKit/IOKit/CoreFoundation APIs and the
// repository's Stage 0 boot mailbox (ErhaiBootMailbox) and muyu-config CLI.
//
// Zero-polling default: refreshes on menu open and IOPS power-source events.
// Pass --interval <sec> (>0) to additionally update the menu-bar title on a coalesced timer.

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>

#include "MuyuControlCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

static NSString *readSysctlString(const char *name) {
    size_t len = 0;
    if (sysctlbyname(name, NULL, &len, NULL, 0) != 0 || len == 0 || len > 16384) {
        return nil;
    }
    char *buf = (char *)calloc(1, len + 1);
    if (!buf) {
        return nil;
    }
    if (sysctlbyname(name, buf, &len, NULL, 0) != 0) {
        free(buf);
        return nil;
    }
    buf[len] = '\0';
    NSString *s = [NSString stringWithUTF8String:buf];
    free(buf);
    return s;
}

static int32_t cfNumberI32(CFTypeRef ref, int32_t fallback) {
    int64_t v = fallback;
    if (ref && CFGetTypeID(ref) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt64Type, &v);
    }
    return (int32_t)v;
}

static int32_t cfBoolI32(CFTypeRef ref, int32_t fallback) {
    if (ref && CFGetTypeID(ref) == CFBooleanGetTypeID()) {
        return CFBooleanGetValue((CFBooleanRef)ref) ? 1 : 0;
    }
    return fallback;
}

static MuyuBatteryInfo readAppleSmartBattery(void) {
    MuyuBatteryInfo b;
    memset(&b, 0, sizeof(b));
    b.percent = -1;
    b.voltage_mv = -1;
    b.ac = -1;
    b.charging = -1;
    b.system_load_mw = -1;

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!svc) {
        return b;
    }
    CFMutableDictionaryRef props = NULL;
    if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
        b.valid = true;
        b.percent = cfNumberI32(CFDictionaryGetValue(props, CFSTR("CurrentCapacity")), -1);
        b.voltage_mv = cfNumberI32(CFDictionaryGetValue(props, CFSTR("Voltage")), -1);
        b.ac = cfBoolI32(CFDictionaryGetValue(props, CFSTR("ExternalConnected")), -1);
        b.charging = cfBoolI32(CFDictionaryGetValue(props, CFSTR("IsCharging")), -1);
        CFTypeRef tel = CFDictionaryGetValue(props, CFSTR("PowerTelemetryData"));
        if (tel && CFGetTypeID(tel) == CFDictionaryGetTypeID()) {
            b.system_load_mw = cfNumberI32(CFDictionaryGetValue((CFDictionaryRef)tel, CFSTR("SystemLoad")), -1);
        }
        CFRelease(props);
    }
    IOObjectRelease(svc);
    return b;
}

static void collectTelemetry(MuyuCpuidleSample *prevIdle, MuyuTelemetry *out) {
    MuyuThermalInfo th;
    MuyuCpuidleSample curIdle;
    MuyuWifiIrqInfo wi;
    memset(&th, 0, sizeof(th));
    memset(&curIdle, 0, sizeof(curIdle));
    memset(&wi, 0, sizeof(wi));

    NSString *thText = readSysctlString("machdep.muyu_thermal");
    if (thText) {
        muyu_parse_thermal(thText.UTF8String, &th);
    }
    NSString *idleText = readSysctlString("machdep.piano_cpuidle_raw");
    if (!idleText) {
        idleText = readSysctlString("machdep.piano_cpuidle");
    }
    if (idleText && muyu_parse_cpuidle(idleText.UTF8String, prevIdle, &curIdle)) {
        if (prevIdle) {
            *prevIdle = curIdle;
        }
    }
    NSString *wifiText = readSysctlString("machdep.piano_wifi_irq_stats");
    if (wifiText) {
        muyu_parse_wifi_irq_stats(wifiText.UTF8String, &wi);
    }
    MuyuBatteryInfo bt = readAppleSmartBattery();
    muyu_telemetry_build(&th, &bt, &curIdle, &wi, out);
}

static OSStatus sendLoginWindowRestart(void) {
    ProcessSerialNumber psn = { 0, kSystemProcess };
    AEAddressDesc targetDesc;
    OSStatus err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &targetDesc);
    if (err != noErr) {
        return err;
    }
    AppleEvent event = { typeNull, NULL };
    err = AECreateAppleEvent(kCoreEventClass, kAERestart, &targetDesc,
                             kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEDisposeDesc(&targetDesc);
    if (err != noErr) {
        return err;
    }
    err = AESendMessage(&event, NULL, kAENoReply, kAEDefaultTimeout);
    AEDisposeDesc(&event);
    return err;
}

static BOOL setMailboxRequestNext(const MuyuActionPlan *plan, NSString **errOut) {
    io_service_t svc = IOServiceGetMatchingService(
        kIOMainPortDefault, IOServiceMatching(plan->mailbox_service));
    if (!svc) {
        if (errOut) {
            *errOut = [NSString stringWithFormat:@"%s service unavailable", plan->mailbox_service];
        }
        return NO;
    }
    NSDictionary *props = @{
        [NSString stringWithUTF8String:plan->mailbox_key]:
            [NSString stringWithUTF8String:plan->mailbox_value]
    };
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, (__bridge CFDictionaryRef)props);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        if (errOut) {
            *errOut = [NSString stringWithFormat:@"%s rejected %s=%s (0x%x)",
                                                 plan->mailbox_service, plan->mailbox_key,
                                                 plan->mailbox_value, kr];
        }
        return NO;
    }
    return YES;
}

static BOOL spawnArgv(const MuyuActionPlan *plan, NSString **errOut) {
    if (plan->argc == 0 || !plan->argv[0]) {
        if (errOut) *errOut = @"empty command";
        return NO;
    }
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:plan->argv[0]]];
    NSMutableArray<NSString *> *args = [NSMutableArray arrayWithCapacity:plan->argc];
    for (size_t i = 1; i < plan->argc; ++i) {
        [args addObject:[NSString stringWithUTF8String:plan->argv[i]]];
    }
    task.arguments = args;
    NSError *err = nil;
    if (![task launchAndReturnError:&err]) {
        if (errOut) *errOut = err.localizedDescription ?: @"launch failed";
        return NO;
    }
    [task waitUntilExit];
    if (task.terminationStatus != 0) {
        if (errOut) {
            *errOut = [NSString stringWithFormat:@"command exited with status %d", task.terminationStatus];
        }
        return NO;
    }
    return YES;
}

@interface MuyuControlApp : NSObject <NSApplicationDelegate, NSMenuDelegate>
@property (nonatomic, strong) NSStatusItem *statusItem;
@property (nonatomic, strong) NSMenu *menu;
@property (nonatomic, strong) NSMenuItem *infoSoc;
@property (nonatomic, strong) NSMenuItem *infoLoad;
@property (nonatomic, strong) NSMenuItem *infoBatt;
@property (nonatomic, strong) NSMenuItem *infoL3;
@property (nonatomic, strong) NSMenuItem *infoWifi;
@property (nonatomic, strong) NSMenuItem *infoProfile;
@property (nonatomic, strong) NSMenuItem *statusNotice;
@property (nonatomic, strong) NSTimer *pollTimer;
@property (nonatomic, assign) CFRunLoopSourceRef powerSource;
@property (nonatomic, assign) MuyuCpuidleSample prevIdle;
@property (nonatomic, copy) NSString *muyuConfigPath;
@property (nonatomic, assign) double intervalSec;
- (void)refresh;
@end

static void onPowerSourceChanged(void *ctx) {
    MuyuControlApp *app = (__bridge MuyuControlApp *)ctx;
    dispatch_async(dispatch_get_main_queue(), ^{
        [app refresh];
    });
}

@implementation MuyuControlApp

- (NSMenuItem *)makeInfoItem:(NSString *)title {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    item.enabled = NO;
    return item;
}

- (NSMenuItem *)makeActionItem:(NSString *)title tag:(MuyuAction)action {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:@selector(handleAction:) keyEquivalent:@""];
    item.target = self;
    item.tag = (NSInteger)action;
    return item;
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    self.statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    self.statusItem.button.title = @"Muyu";

    self.menu = [[NSMenu alloc] initWithTitle:@"MuyuControl"];
    self.menu.delegate = self;

    self.infoSoc = [self makeInfoItem:@"SoC: --"];
    self.infoLoad = [self makeInfoItem:@"SystemLoad: --"];
    self.infoBatt = [self makeInfoItem:@"Battery: --"];
    self.infoL3 = [self makeInfoItem:@"l3-off: --"];
    self.infoWifi = [self makeInfoItem:@"Wi-Fi MBI: --"];
    self.infoProfile = [self makeInfoItem:@"Profile: Unknown"];
    self.statusNotice = [self makeInfoItem:@""];
    self.statusNotice.hidden = YES;

    [self.menu addItem:self.infoSoc];
    [self.menu addItem:self.infoLoad];
    [self.menu addItem:self.infoBatt];
    [self.menu addItem:self.infoL3];
    [self.menu addItem:self.infoWifi];
    [self.menu addItem:self.infoProfile];
    [self.menu addItem:self.statusNotice];
    [self.menu addItem:[NSMenuItem separatorItem]];

    [self.menu addItem:[self makeActionItem:@"Profile: Performance" tag:MUYU_ACTION_PROFILE_PERFORMANCE]];
    [self.menu addItem:[self makeActionItem:@"Profile: Balanced" tag:MUYU_ACTION_PROFILE_BALANCED]];
    [self.menu addItem:[self makeActionItem:@"Profile: Battery" tag:MUYU_ACTION_PROFILE_BATTERY]];
    [self.menu addItem:[NSMenuItem separatorItem]];

    [self.menu addItem:[self makeActionItem:@"Sleep Now (s2idle)" tag:MUYU_ACTION_SLEEP_NOW]];
    [self.menu addItem:[self makeActionItem:@"Reboot to Android" tag:MUYU_ACTION_REBOOT_ANDROID]];
    [self.menu addItem:[self makeActionItem:@"Reboot to Fastboot" tag:MUYU_ACTION_REBOOT_FASTBOOT]];
    [self.menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *quit = [[NSMenuItem alloc] initWithTitle:@"Quit MuyuControl"
                                                  action:@selector(terminate:)
                                           keyEquivalent:@"q"];
    [self.menu addItem:quit];
    self.statusItem.menu = self.menu;

    self.powerSource = IOPSNotificationCreateRunLoopSource(onPowerSourceChanged, (__bridge void *)self);
    if (self.powerSource) {
        CFRunLoopAddSource(CFRunLoopGetMain(), self.powerSource, kCFRunLoopCommonModes);
    }
    if (self.intervalSec > 0.0) {
        self.pollTimer = [NSTimer scheduledTimerWithTimeInterval:self.intervalSec
                                                          target:self
                                                        selector:@selector(refresh)
                                                        userInfo:nil
                                                         repeats:YES];
        self.pollTimer.tolerance = self.intervalSec * 0.25;
    }
    [self refresh];
}

- (void)applicationWillTerminate:(NSNotification *)note {
    (void)note;
    if (self.pollTimer) {
        [self.pollTimer invalidate];
        self.pollTimer = nil;
    }
    if (self.powerSource) {
        CFRunLoopRemoveSource(CFRunLoopGetMain(), self.powerSource, kCFRunLoopCommonModes);
        CFRelease(self.powerSource);
        self.powerSource = NULL;
    }
}

- (void)menuWillOpen:(NSMenu *)menu {
    (void)menu;
    [self refresh];
}

- (void)refresh {
    MuyuTelemetry t;
    collectTelemetry(&_prevIdle, &t);

    char title[64];
    if (muyu_format_menubar_title(&t, title, sizeof(title)) > 0) {
        self.statusItem.button.title = [NSString stringWithUTF8String:title];
    }

    self.infoSoc.title = t.has_soc
        ? [NSString stringWithFormat:@"SoC: %.1f C", t.soc_c]
        : @"SoC: --";
    self.infoLoad.title = t.has_load_mw
        ? [NSString stringWithFormat:@"SystemLoad: %d mW", t.load_mw]
        : @"SystemLoad: --";

    NSString *acStr = (t.ac == 1) ? @"AC" : (t.ac == 0) ? @"Battery" : @"Unknown";
    NSString *pctStr = t.has_battery_pct ? [NSString stringWithFormat:@"%d%%", t.battery_pct] : @"--";
    NSString *mvStr = t.has_voltage_mv ? [NSString stringWithFormat:@"%d mV", t.voltage_mv] : @"--";
    self.infoBatt.title = [NSString stringWithFormat:@"Battery: %@ / %@ / %@", pctStr, mvStr, acStr];

    self.infoL3.title = t.has_l3_off
        ? [NSString stringWithFormat:@"l3-off: %.1f%%", t.l3_off_pct]
        : @"l3-off: --";
    self.infoWifi.title = t.has_wifi
        ? [NSString stringWithFormat:@"Wi-Fi MBI: irqs=%llu empty=%llu mode=%u",
                                     (unsigned long long)t.wifi_irqs,
                                     (unsigned long long)t.wifi_empty,
                                     t.wifi_mode]
        : @"Wi-Fi MBI: --";
    self.infoProfile.title = [NSString stringWithFormat:@"Profile: %s", muyu_profile_name(t.profile)];
}

- (void)showNotice:(NSString *)msg {
    self.statusNotice.title = msg ?: @"";
    self.statusNotice.hidden = (msg.length == 0);
}

- (void)handleAction:(NSMenuItem *)sender {
    MuyuActionPlan plan;
    const char *cfg = self.muyuConfigPath ? self.muyuConfigPath.UTF8String : NULL;
    if (!muyu_build_action((MuyuAction)sender.tag, cfg, NULL, &plan)) {
        [self showNotice:@"Invalid action"];
        return;
    }

    if (plan.requires_confirm) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = [NSString stringWithUTF8String:plan.summary];
        alert.informativeText = @"Stage 0 will write a one-shot request to PMIC SDAM2 and restart macOS.";
        [alert addButtonWithTitle:@"Restart"];
        [alert addButtonWithTitle:@"Cancel"];
        if ([alert runModal] != NSAlertFirstButtonReturn) {
            return;
        }
    }

    NSString *err = nil;
    BOOL ok = NO;
    if (plan.uses_mailbox) {
        ok = setMailboxRequestNext(&plan, &err);
        if (ok && plan.requires_reboot) {
            OSStatus st = sendLoginWindowRestart();
            if (st != noErr) {
                ok = NO;
                err = [NSString stringWithFormat:@"loginwindow restart failed (%d)", (int)st];
            }
        }
    } else {
        ok = spawnArgv(&plan, &err);
    }

    if (ok) {
        [self showNotice:[NSString stringWithFormat:@"OK: %s", plan.summary]];
    } else {
        [self showNotice:[NSString stringWithFormat:@"Error: %@", err ?: @"failed"]];
    }
    [self refresh];
}

@end

static void printUsage(FILE *out) {
    fprintf(out,
            "usage: MuyuControl [--self-test] [--dump] [--dry-run <action>] "
            "[--muyu-config <path>] [--interval <sec>]\n"
            "  actions: android | fastboot | sleep | profile:<Performance|Balanced|Battery>\n");
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        BOOL selfTest = NO;
        BOOL dumpOnly = NO;
        const char *dryRunArg = NULL;
        const char *muyuConfigPath = NULL;
        double intervalSec = 0.0;

        for (int i = 1; i < argc; ++i) {
            const char *a = argv[i];
            if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
                printUsage(stdout);
                return 0;
            } else if (strcmp(a, "--self-test") == 0) {
                selfTest = YES;
            } else if (strcmp(a, "--dump") == 0) {
                dumpOnly = YES;
            } else if (strcmp(a, "--dry-run") == 0 && i + 1 < argc) {
                dryRunArg = argv[++i];
            } else if (strcmp(a, "--muyu-config") == 0 && i + 1 < argc) {
                muyuConfigPath = argv[++i];
            } else if (strcmp(a, "--interval") == 0 && i + 1 < argc) {
                intervalSec = atof(argv[++i]);
                if (intervalSec < 0.0) intervalSec = 0.0;
            } else {
                fprintf(stderr, "MuyuControl: unknown argument '%s'\n", a);
                printUsage(stderr);
                return 2;
            }
        }

        if (selfTest) {
            char err[128] = {0};
            int rc = muyu_selftest(err, sizeof(err));
            if (rc != 0) {
                fprintf(stderr, "MuyuControl self-test FAILED (%d): %s\n", rc, err);
                return 1;
            }
            puts("MuyuControl self-test: PASS");
            return 0;
        }

        if (dryRunArg) {
            MuyuAction action;
            MuyuActionPlan plan;
            char out[512];
            if (!muyu_parse_action_arg(dryRunArg, &action) ||
                !muyu_build_action(action, muyuConfigPath, NULL, &plan) ||
                muyu_format_action_plan(&plan, out, sizeof(out)) <= 0) {
                fprintf(stderr, "MuyuControl: invalid --dry-run action '%s'\n", dryRunArg);
                return 2;
            }
            fputs(out, stdout);
            return 0;
        }

        if (dumpOnly) {
            MuyuTelemetry t;
            char out[512];
            collectTelemetry(NULL, &t);
            if (muyu_format_telemetry_report(&t, out, sizeof(out)) > 0) {
                fputs(out, stdout);
            }
            return 0;
        }

        NSApplication *app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        MuyuControlApp *delegate = [[MuyuControlApp alloc] init];
        delegate.muyuConfigPath = muyuConfigPath ? [NSString stringWithUTF8String:muyuConfigPath] : nil;
        delegate.intervalSec = intervalSec;
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
