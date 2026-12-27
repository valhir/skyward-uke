// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lightweight macOS menu-bar utility (MuyuControl) for Xiaomi Pad 7 Pro (muyu, SM8635).
// Clean-room implementation using public AppKit/IOKit/CoreFoundation APIs and the
// repository's Stage 0 boot mailbox (ErhaiBootMailbox) and muyu-config CLI.
//
// Zero-polling default: refreshes on menu open, IOPS power-source events, and
// distributed preference notifications (org.muyu.rotate.prefs).
// Pass --interval <sec> (>0) to additionally update the menu-bar title on a coalesced timer.
//
// SM8635 hardware calibration notes:
// - PMIC thermal zone & Adreno 735 live OPP ceiling clamping 待对照 muyu 实时 FDT/厂商模块核实.
// - CSOT O81 backlight curve & PianoDpu shadow refresh timing 待对照 muyu 实时 FDT/厂商模块核实.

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
#include <unistd.h>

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

static BOOL readSysctlU32(const char *name, uint32_t *out) {
    int val = 0;
    size_t len = sizeof(val);
    if (!out || sysctlbyname(name, &val, &len, NULL, 0) != 0 || len != sizeof(val) || val < 0) {
        return NO;
    }
    *out = (uint32_t)val;
    return YES;
}

static MuyuDisplayInfo readDisplayInfo(void) {
    MuyuDisplayInfo d;
    memset(&d, 0, sizeof(d));
    d.brightness_code = -1;
    d.brightness_min = MUYU_BACKLIGHT_CODE_MIN;
    d.brightness_max = MUYU_BACKLIGHT_CODE_MAX;
    d.brightness_pct = -1;

    io_service_t dpu = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoDpu"));
    if (dpu) {
        CFTypeRef hz = IORegistryEntryCreateCFProperty(dpu, CFSTR("piano-dpu-refresh-hz"), kCFAllocatorDefault, 0);
        if (hz) {
            int32_t v = cfNumberI32(hz, 0);
            if (v > 0) {
                d.refresh_hz = (uint32_t)v;
                d.valid = true;
            }
            CFRelease(hz);
        }
        CFTypeRef mhz = IORegistryEntryCreateCFProperty(dpu, CFSTR("piano-dpu-refresh-mhz"), kCFAllocatorDefault, 0);
        if (mhz) {
            int64_t v = 0;
            if (CFGetTypeID(mhz) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)mhz, kCFNumberSInt64Type, &v) && v > 0) {
                d.refresh_mhz = (uint64_t)v;
                if (d.refresh_hz == 0u) {
                    d.refresh_hz = (uint32_t)((d.refresh_mhz + 500u) / 1000u);
                }
                d.valid = true;
            }
            CFRelease(mhz);
        }
        IOObjectRelease(dpu);
    }

    io_service_t bl = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiBacklight"));
    if (bl) {
        CFTypeRef params = IORegistryEntryCreateCFProperty(bl, CFSTR("IODisplayParameters"), kCFAllocatorDefault, 0);
        if (params && CFGetTypeID(params) == CFDictionaryGetTypeID()) {
            CFTypeRef bdict = CFDictionaryGetValue((CFDictionaryRef)params, CFSTR("brightness"));
            if (bdict && CFGetTypeID(bdict) == CFDictionaryGetTypeID()) {
                int32_t bmin = cfNumberI32(CFDictionaryGetValue((CFDictionaryRef)bdict, CFSTR("min")), MUYU_BACKLIGHT_CODE_MIN);
                int32_t bmax = cfNumberI32(CFDictionaryGetValue((CFDictionaryRef)bdict, CFSTR("max")), MUYU_BACKLIGHT_CODE_MAX);
                int32_t bval = cfNumberI32(CFDictionaryGetValue((CFDictionaryRef)bdict, CFSTR("value")), -1);
                if (bval >= 0 && bmax > bmin) {
                    d.brightness_min = bmin;
                    d.brightness_max = bmax;
                    d.brightness_code = bval;
                    d.brightness_pct = muyu_brightness_pct(bval, bmin, bmax);
                    d.has_brightness = true;
                    d.valid = true;
                }
            }
        }
        if (params) CFRelease(params);
        IOObjectRelease(bl);
    }
    return d;
}

static MuyuPersistInfo readPersistInfo(void) {
    MuyuPersistInfo p;
    memset(&p, 0, sizeof(p));

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NativeRamBlock"));
    if (!svc) {
        return p;
    }
    CFTypeRef directRef = IORegistryEntryCreateCFProperty(svc, CFSTR("DataStoreDirect"), kCFAllocatorDefault, 0);
    if (directRef) {
        int32_t dv = -1;
        if (CFGetTypeID(directRef) == CFBooleanGetTypeID()) {
            dv = CFBooleanGetValue((CFBooleanRef)directRef) ? 1 : 0;
        } else if (CFGetTypeID(directRef) == CFNumberGetTypeID()) {
            dv = cfNumberI32(directRef, -1);
        }
        if (dv == 0 || dv == 1) {
            p.has_direct = true;
            p.direct = (dv == 1);
            p.valid = true;
        }
        CFRelease(directRef);
    }
    CFTypeRef stateRef = IORegistryEntryCreateCFProperty(svc, CFSTR("DataStoreState"), kCFAllocatorDefault, 0);
    if (stateRef && CFGetTypeID(stateRef) == CFNumberGetTypeID()) {
        int32_t st = cfNumberI32(stateRef, -1);
        if (st >= 0) {
            p.has_state = true;
            p.state = (uint32_t)st;
            p.valid = true;
        }
    }
    if (stateRef) CFRelease(stateRef);

    CFTypeRef reqRef = IORegistryEntryCreateCFProperty(svc, CFSTR("DataStoreRequiredBlocks"), kCFAllocatorDefault, 0);
    if (reqRef && CFGetTypeID(reqRef) == CFNumberGetTypeID()) {
        int64_t rq = 0;
        if (CFNumberGetValue((CFNumberRef)reqRef, kCFNumberSInt64Type, &rq) && rq >= 0) {
            p.required_blocks = (uint64_t)rq;
            p.valid = true;
        }
    }
    if (reqRef) CFRelease(reqRef);

    CFTypeRef unavailRef = IORegistryEntryCreateCFProperty(svc, CFSTR("DataStoreUnavailable"), kCFAllocatorDefault, 0);
    if (unavailRef && CFGetTypeID(unavailRef) == CFStringGetTypeID()) {
        if (CFStringGetCString((CFStringRef)unavailRef, p.unavailable, (CFIndex)sizeof(p.unavailable),
                               kCFStringEncodingUTF8) && p.unavailable[0] != '\0') {
            p.valid = true;
        }
    }
    if (unavailRef) CFRelease(unavailRef);

    IOObjectRelease(svc);
    return p;
}

static BOOL readRotateLockedPref(void) {
    CFStringRef domain = CFSTR(MUYU_ROTATE_PREFS_DOMAIN);
    CFStringRef key = CFSTR(MUYU_ROTATE_PREFS_LOCK_KEY);
    (void)CFPreferencesAppSynchronize(domain);
    CFPropertyListRef val = CFPreferencesCopyAppValue(key, domain);
    if (!val) {
        return NO;
    }
    BOOL locked = NO;
    if (CFGetTypeID(val) == CFBooleanGetTypeID()) {
        locked = CFBooleanGetValue((CFBooleanRef)val) ? YES : NO;
    } else if (CFGetTypeID(val) == CFNumberGetTypeID()) {
        locked = (cfNumberI32(val, 0) != 0) ? YES : NO;
    }
    CFRelease(val);
    return locked;
}

static void writeRotateLockedPref(BOOL locked) {
    CFStringRef domain = CFSTR(MUYU_ROTATE_PREFS_DOMAIN);
    CFStringRef key = CFSTR(MUYU_ROTATE_PREFS_LOCK_KEY);
    CFPreferencesSetAppValue(key, locked ? kCFBooleanTrue : kCFBooleanFalse, domain);
    (void)CFPreferencesAppSynchronize(domain);
    CFNotificationCenterRef dc = CFNotificationCenterGetDistributedCenter();
    if (dc) {
        CFNotificationCenterPostNotification(dc, CFSTR(MUYU_ROTATE_PREFS_NOTIFY), NULL, NULL, true);
    }
}

static void postTouchKeyboardToggle(void) {
    CFNotificationCenterRef dc = CFNotificationCenterGetDistributedCenter();
    if (dc) {
        CFNotificationCenterPostNotification(dc, CFSTR(MUYU_TOUCH_KEYBOARD_TOGGLE_NOTIFY), NULL, NULL, true);
    }
}

static BOOL setGpuMaxMhzSysctl(uint32_t mhz, NSString **errOut) {
    if (!muyu_is_valid_gpu_cap_mhz(mhz)) {
        if (errOut) *errOut = @"invalid GPU frequency cap";
        return NO;
    }
    if (geteuid() == 0) {
        int val = (int)mhz;
        if (sysctlbyname(MUYU_GPU_MAX_MHZ_SYSCTL, NULL, NULL, &val, sizeof(val)) == 0) {
            return YES;
        }
        if (errOut) {
            *errOut = [NSString stringWithFormat:@"sysctl %s failed", MUYU_GPU_MAX_MHZ_SYSCTL];
        }
        return NO;
    }
    /* Non-root Aqua session: ask macOS for admin authorization to write validated integer. */
    NSString *script = [NSString stringWithFormat:
        @"do shell script \"/usr/sbin/sysctl -w %s=%u\" with administrator privileges",
        MUYU_GPU_MAX_MHZ_SYSCTL, mhz];
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/osascript"];
    task.arguments = @[@"-e", script];
    NSError *err = nil;
    if (![task launchAndReturnError:&err]) {
        if (errOut) *errOut = err.localizedDescription ?: @"osascript failed";
        return NO;
    }
    [task waitUntilExit];
    if (task.terminationStatus != 0) {
        if (errOut) *errOut = @"GPU cap change cancelled or failed";
        return NO;
    }
    return YES;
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

    uint32_t gpuMax = 0u;
    BOOL hasGpuMax = readSysctlU32(MUYU_GPU_MAX_MHZ_SYSCTL, &gpuMax);
    MuyuDisplayInfo disp = readDisplayInfo();
    MuyuPersistInfo persist = readPersistInfo();
    BOOL rotLocked = readRotateLockedPref();
    muyu_telemetry_set_extras(out, hasGpuMax ? true : false, gpuMax,
                              &disp, &persist, true, rotLocked ? true : false);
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
@property (nonatomic, strong) NSMenuItem *infoCpu;
@property (nonatomic, strong) NSMenuItem *infoTemps;
@property (nonatomic, strong) NSMenuItem *infoGpu;
@property (nonatomic, strong) NSMenuItem *infoDisplay;
@property (nonatomic, strong) NSMenuItem *infoLoad;
@property (nonatomic, strong) NSMenuItem *infoBatt;
@property (nonatomic, strong) NSMenuItem *infoL3;
@property (nonatomic, strong) NSMenuItem *infoWifi;
@property (nonatomic, strong) NSMenuItem *infoPersist;
@property (nonatomic, strong) NSMenuItem *infoProfile;
@property (nonatomic, strong) NSMenuItem *statusNotice;
@property (nonatomic, strong) NSMenuItem *rotateLockItem;
@property (nonatomic, strong) NSMenu *gpuCapMenu;
@property (nonatomic, strong) NSTimer *pollTimer;
@property (nonatomic, assign) CFRunLoopSourceRef powerSource;
@property (nonatomic, assign) MuyuCpuidleSample prevIdle;
@property (nonatomic, copy) NSString *muyuConfigPath;
@property (nonatomic, assign) double intervalSec;
@property (nonatomic, assign) BOOL rotateObserverAdded;
- (void)refresh;
@end

static void onPowerSourceChanged(void *ctx) {
    MuyuControlApp *app = (__bridge MuyuControlApp *)ctx;
    dispatch_async(dispatch_get_main_queue(), ^{
        [app refresh];
    });
}

static void onRotatePrefsChanged(CFNotificationCenterRef center, void *observer,
                                 CFNotificationName name, const void *object,
                                 CFDictionaryRef userInfo) {
    (void)center;
    (void)name;
    (void)object;
    (void)userInfo;
    MuyuControlApp *app = (__bridge MuyuControlApp *)observer;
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
    self.infoCpu = [self makeInfoItem:@"CPU 3E/4P/1S: --"];
    self.infoTemps = [self makeInfoItem:@"Temps: --"];
    self.infoGpu = [self makeInfoItem:@"GPU Adreno 735: --"];
    self.infoDisplay = [self makeInfoItem:@"Display: --"];
    self.infoLoad = [self makeInfoItem:@"SystemLoad: --"];
    self.infoBatt = [self makeInfoItem:@"Battery: --"];
    self.infoL3 = [self makeInfoItem:@"l3-off: --"];
    self.infoWifi = [self makeInfoItem:@"Wi-Fi MBI: --"];
    self.infoPersist = [self makeInfoItem:@"Persistence: unknown"];
    self.infoProfile = [self makeInfoItem:@"Profile: Unknown"];
    self.statusNotice = [self makeInfoItem:@""];
    self.statusNotice.hidden = YES;

    [self.menu addItem:self.infoSoc];
    [self.menu addItem:self.infoCpu];
    [self.menu addItem:self.infoTemps];
    [self.menu addItem:self.infoGpu];
    [self.menu addItem:self.infoDisplay];
    [self.menu addItem:self.infoLoad];
    [self.menu addItem:self.infoBatt];
    [self.menu addItem:self.infoL3];
    [self.menu addItem:self.infoWifi];
    [self.menu addItem:self.infoPersist];
    [self.menu addItem:self.infoProfile];
    [self.menu addItem:self.statusNotice];
    [self.menu addItem:[NSMenuItem separatorItem]];

    /* GPU frequency cap submenu */
    NSMenuItem *gpuCapRoot = [[NSMenuItem alloc] initWithTitle:@"GPU Freq Cap" action:nil keyEquivalent:@""];
    self.gpuCapMenu = [[NSMenu alloc] initWithTitle:@"GPU Freq Cap"];
    size_t presetCount = 0u;
    const uint32_t *presets = muyu_gpu_cap_presets(&presetCount);
    for (size_t i = 0u; i < presetCount; ++i) {
        uint32_t mhz = presets[i];
        NSString *title = (mhz == 0u)
            ? [NSString stringWithFormat:@"Uncapped (%u MHz)", MUYU_GPU_TOP_OPP_MHZ]
            : [NSString stringWithFormat:@"%u MHz", mhz];
        NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                      action:@selector(handleGpuCap:)
                                               keyEquivalent:@""];
        item.target = self;
        item.tag = (NSInteger)mhz;
        [self.gpuCapMenu addItem:item];
    }
    gpuCapRoot.submenu = self.gpuCapMenu;
    [self.menu addItem:gpuCapRoot];

    /* Auto-rotation lock toggle + manual rotation submenu */
    self.rotateLockItem = [[NSMenuItem alloc] initWithTitle:@"Lock Auto-Rotation"
                                                     action:@selector(handleToggleRotateLock:)
                                              keyEquivalent:@""];
    self.rotateLockItem.target = self;
    [self.menu addItem:self.rotateLockItem];

    NSMenuItem *rotManualRoot = [[NSMenuItem alloc] initWithTitle:@"Rotate Manually" action:nil keyEquivalent:@""];
    NSMenu *rotManualMenu = [[NSMenu alloc] initWithTitle:@"Rotate Manually"];
    const int degs[4] = {0, 90, 180, 270};
    for (int i = 0; i < 4; ++i) {
        NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"%d\xc2\xb0", degs[i]]
                                                      action:@selector(handleManualRotate:)
                                               keyEquivalent:@""];
        item.target = self;
        item.tag = degs[i];
        [rotManualMenu addItem:item];
    }
    rotManualRoot.submenu = rotManualMenu;
    [self.menu addItem:rotManualRoot];

    [self.menu addItem:[self makeActionItem:@"Toggle Touch Keyboard" tag:MUYU_ACTION_TOGGLE_OSK]];
    [self.menu addItem:[NSMenuItem separatorItem]];

    [self.menu addItem:[self makeActionItem:@"Profile: Performance" tag:MUYU_ACTION_PROFILE_PERFORMANCE]];
    [self.menu addItem:[self makeActionItem:@"Profile: Balanced" tag:MUYU_ACTION_PROFILE_BALANCED]];
    [self.menu addItem:[self makeActionItem:@"Profile: Battery" tag:MUYU_ACTION_PROFILE_BATTERY]];
    [self.menu addItem:[NSMenuItem separatorItem]];

    [self.menu addItem:[self makeActionItem:@"Sleep Now (s2idle)" tag:MUYU_ACTION_SLEEP_NOW]];
    [self.menu addItem:[self makeActionItem:@"Reboot to Boot Menu" tag:MUYU_ACTION_REBOOT_MENU]];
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
    CFNotificationCenterRef dc = CFNotificationCenterGetDistributedCenter();
    if (dc) {
        CFNotificationCenterAddObserver(dc, (__bridge const void *)self, onRotatePrefsChanged,
                                        CFSTR(MUYU_ROTATE_PREFS_NOTIFY), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
        self.rotateObserverAdded = YES;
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
    if (self.rotateObserverAdded) {
        CFNotificationCenterRef dc = CFNotificationCenterGetDistributedCenter();
        if (dc) {
            CFNotificationCenterRemoveObserver(dc, (__bridge const void *)self,
                                               CFSTR(MUYU_ROTATE_PREFS_NOTIFY), NULL);
        }
        self.rotateObserverAdded = NO;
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

    char title[80];
    if (muyu_format_menubar_title(&t, title, sizeof(title)) > 0) {
        self.statusItem.button.title = [NSString stringWithUTF8String:title];
    }

    self.infoSoc.title = t.has_soc
        ? [NSString stringWithFormat:@"SoC: %.1f C", t.soc_c]
        : @"SoC: --";

    if (t.has_cpu_mhz && t.has_cpu_busy) {
        self.infoCpu.title = [NSString stringWithFormat:@"CPU 3E/4P/1S: %u/%u/%u MHz (busy %u/%u/%u%%)",
                              t.cpu_live_mhz[0], t.cpu_live_mhz[1], t.cpu_live_mhz[2],
                              t.cpu_busy_pct[0], t.cpu_busy_pct[1], t.cpu_busy_pct[2]];
    } else if (t.has_cpu_mhz) {
        self.infoCpu.title = [NSString stringWithFormat:@"CPU 3E/4P/1S: %u/%u/%u MHz",
                              t.cpu_live_mhz[0], t.cpu_live_mhz[1], t.cpu_live_mhz[2]];
    } else if (t.has_cpu_busy) {
        self.infoCpu.title = [NSString stringWithFormat:@"CPU 3E/4P/1S: busy %u/%u/%u%%",
                              t.cpu_busy_pct[0], t.cpu_busy_pct[1], t.cpu_busy_pct[2]];
    } else {
        self.infoCpu.title = @"CPU 3E/4P/1S: --";
    }

    if (t.has_cpu_temp || t.has_gpu_temp || t.has_ddr_temp || t.has_pmic_temp) {
        NSString *cs = t.has_cpu_temp ? [NSString stringWithFormat:@"%.1f", t.cpu_c] : @"--";
        NSString *gs = t.has_gpu_temp ? [NSString stringWithFormat:@"%.1f", t.gpu_c] : @"--";
        NSString *ds = t.has_ddr_temp ? [NSString stringWithFormat:@"%.1f", t.ddr_c] : @"--";
        NSString *ps = t.has_pmic_temp ? [NSString stringWithFormat:@"%.1f", t.pmic_c] : @"--";
        self.infoTemps.title = [NSString stringWithFormat:@"Temps: CPU %@ / GPU %@ / DDR %@ / PMIC %@ C",
                                cs, gs, ds, ps];
    } else {
        self.infoTemps.title = @"Temps: --";
    }

    NSString *gpuTemp = t.has_gpu_temp ? [NSString stringWithFormat:@"%.1f C", t.gpu_c] : @"--";
    NSString *gpuCap = t.has_gpu_max_mhz
        ? (t.gpu_max_mhz == 0u
           ? [NSString stringWithFormat:@"uncapped (%u MHz)", MUYU_GPU_TOP_OPP_MHZ]
           : [NSString stringWithFormat:@"%u MHz", t.gpu_max_mhz])
        : @"--";
    NSString *gpuLvl = t.has_gpu_cap ? [NSString stringWithFormat:@"L%u", t.gpu_cap_level] : @"--";
    self.infoGpu.title = [NSString stringWithFormat:@"GPU Adreno 735: %@ (cap %@ / %@)", gpuTemp, gpuCap, gpuLvl];
    for (NSMenuItem *item in self.gpuCapMenu.itemArray) {
        item.state = (t.has_gpu_max_mhz && (uint32_t)item.tag == t.gpu_max_mhz)
            ? NSControlStateValueOn : NSControlStateValueOff;
    }

    if (t.display.valid) {
        NSString *hzStr = (t.display.refresh_hz > 0u)
            ? [NSString stringWithFormat:@"%u Hz", t.display.refresh_hz]
            : @"--";
        NSString *blStr = t.display.has_brightness
            ? [NSString stringWithFormat:@"%d%% (%d/%d)",
               t.display.brightness_pct, t.display.brightness_code, t.display.brightness_max]
            : @"--";
        self.infoDisplay.title = [NSString stringWithFormat:@"Display: %@ \xc2\xb7 Brightness %@", hzStr, blStr];
    } else {
        self.infoDisplay.title = @"Display: --";
    }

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

    char pbuf[192];
    (void)muyu_format_persist_status(&t.persist, pbuf, sizeof(pbuf));
    self.infoPersist.title = [NSString stringWithFormat:@"Persistence: %s", pbuf];

    self.rotateLockItem.state = (t.has_rotate_locked && t.rotate_locked)
        ? NSControlStateValueOn : NSControlStateValueOff;
    self.infoProfile.title = [NSString stringWithFormat:@"Profile: %s", muyu_profile_name(t.profile)];
}

- (void)showNotice:(NSString *)msg {
    self.statusNotice.title = msg ?: @"";
    self.statusNotice.hidden = (msg.length == 0);
}

- (void)handleGpuCap:(NSMenuItem *)sender {
    uint32_t mhz = (uint32_t)sender.tag;
    NSString *err = nil;
    if (setGpuMaxMhzSysctl(mhz, &err)) {
        [self showNotice:(mhz == 0u)
            ? @"OK: GPU cap uncapped (1100 MHz)"
            : [NSString stringWithFormat:@"OK: GPU cap set to %u MHz", mhz]];
    } else {
        [self showNotice:[NSString stringWithFormat:@"Error: %@", err ?: @"failed"]];
    }
    [self refresh];
}

- (void)handleToggleRotateLock:(NSMenuItem *)sender {
    (void)sender;
    BOOL next = !readRotateLockedPref();
    writeRotateLockedPref(next);
    [self showNotice:next ? @"Auto-rotation locked" : @"Auto-rotation unlocked"];
    [self refresh];
}

- (void)handleManualRotate:(NSMenuItem *)sender {
    int deg = (int)sender.tag;
    if (deg != 0 && deg != 90 && deg != 180 && deg != 270) {
        [self showNotice:@"Invalid rotation angle"];
        return;
    }
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@MUYU_CONTROL_ROTATE_BIN];
    task.arguments = @[@"--rotate", [NSString stringWithFormat:@"%d", deg]];
    NSError *err = nil;
    if (![task launchAndReturnError:&err]) {
        [self showNotice:[NSString stringWithFormat:@"Error: %@", err.localizedDescription ?: @"launch failed"]];
        return;
    }
    [task waitUntilExit];
    if (task.terminationStatus == 0) {
        [self showNotice:[NSString stringWithFormat:@"Rotated to %d\xc2\xb0", deg]];
    } else {
        [self showNotice:[NSString stringWithFormat:@"Rotate exited %d", task.terminationStatus]];
    }
}

- (void)handleAction:(NSMenuItem *)sender {
    MuyuActionPlan plan;
    const char *cfg = self.muyuConfigPath ? self.muyuConfigPath.UTF8String : NULL;
    if (!muyu_build_action((MuyuAction)sender.tag, cfg, NULL, &plan)) {
        [self showNotice:@"Invalid action"];
        return;
    }

    if (plan.uses_notification) {
        if (strcmp(plan.notification_name, MUYU_TOUCH_KEYBOARD_TOGGLE_NOTIFY) == 0) {
            postTouchKeyboardToggle();
            [self showNotice:@"Toggled Touch Keyboard"];
        }
        return;
    }

    if (plan.requires_confirm) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = [NSString stringWithUTF8String:plan.summary];
        alert.informativeText = plan.confirm_detail
            ? [NSString stringWithUTF8String:plan.confirm_detail]
            : @"Stage 0 will write a one-shot request to PMIC SDAM2 and restart macOS.";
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
            "  actions: android | fastboot | menu | osk | sleep | gpu-cap:<mhz> | "
            "profile:<Performance|Balanced|Battery>\n");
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
            uint32_t gpuMhz = 0u;
            char argBuf[64];
            char out[512];
            BOOL built = NO;
            if (muyu_parse_gpu_cap_arg(dryRunArg, &gpuMhz)) {
                built = muyu_build_gpu_cap_action(gpuMhz, argBuf, sizeof(argBuf), &plan);
            } else if (muyu_parse_action_arg(dryRunArg, &action)) {
                built = muyu_build_action(action, muyuConfigPath, NULL, &plan);
            }
            if (!built || muyu_format_action_plan(&plan, out, sizeof(out)) <= 0) {
                fprintf(stderr, "MuyuControl: invalid --dry-run action '%s'\n", dryRunArg);
                return 2;
            }
            fputs(out, stdout);
            return 0;
        }

        if (dumpOnly) {
            MuyuTelemetry t;
            char out[1024];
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
