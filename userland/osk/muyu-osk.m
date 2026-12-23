// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos userland/osk/erhai-osk.m
// (commit 619a2d3b81c0f02ed9cee28880305500d4e489d9).
//
// muyu-osk: event-driven LaunchAgent that shows macOS's native Accessibility
// Keyboard when neither the magnetic keyboard cover nor an external physical
// keyboard is attached, and hides it when a physical keyboard is attached.
//
// Runs in both LoginWindow and Aqua sessions via org.muyu.osk.plist.
// Event-driven, with zero polling:
//   - MuyuKeyboard's "muyu-keyboard-attached" property (kIOMessageServicePropertyChange)
//   - External keyboard IOHIDDevice arrival/termination (PrimaryUsage 0x01/0x06)
//   - Universal Access's Assistive Control settings change (also posted when closed)
//
// Optional environment overrides for pogo cover Serial exclusion:
//   MUYU_OSK_COVER_VID (hex/dec uint32, default 0 = disabled)
//   MUYU_OSK_COVER_PID (hex/dec uint32, default 0 = disabled)
//
// Diagnostics:
//   muyu-osk --probe | --once | --stderr
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "OskPolicy.h"

_Static_assert(MUYU_OSK_HID_PAGE_GENERIC_DESKTOP == kHIDPage_GenericDesktop &&
                   MUYU_OSK_HID_USAGE_GD_KEYBOARD == kHIDUsage_GD_Keyboard,
               "OskPolicy.h HID keyboard usage constants must match IOHIDUsageTables.h");

#define APP_ID "org.muyu.osk"
#define COVER_CLASS "MuyuKeyboard"
#define COVER_ATTACH_KEY "muyu-keyboard-attached"
#define UA_DOMAIN CFSTR("com.apple.universalaccess")
#define UA_CHANGED CFSTR("UniversalAccessDomainAssistiveControlSettingsDidChangeNotification")

typedef Boolean (*UABoolGetFn)(void);
typedef void (*UAVirtualKeyboardSetFn)(Boolean enabled,
                                       Boolean dwell,
                                       Boolean startStopAssistiveControl,
                                       Boolean startStopDwell);

typedef struct {
    bool ready;
    const char *library;
    UABoolGetFn isEnabled;
    UAVirtualKeyboardSetFn setEnabled;
    UABoolGetFn switchControlEnabled;
    UABoolGetFn outsideLoginWindow;
    char error[160];
} UaBackend;

typedef struct {
    uint64_t regId;
    uint32_t vendorId;
    uint32_t productId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    char ioClass[128];
    char transport[64];
    char product[128];
} ExternalKeyboard;

static os_log_t gLog;
static bool gStderr = false;
static bool gRunning = false;
static UaBackend gUa;
static MuyuOskPolicy gPolicy;
static uint32_t gCoverVendorId = 0u;
static uint32_t gCoverProductId = 0u;

static IONotificationPortRef gPort = NULL;
static io_iterator_t gCoverMatchIter = 0;
static io_service_t gCoverService = 0;
static io_object_t gCoverInterest = 0;
static bool gCoverAttached = false;

static io_iterator_t gHidMatchIter = 0;
static io_iterator_t gHidTermIter = 0;
enum { kMaxExternalKeyboards = 32 };
static ExternalKeyboard gExternals[kMaxExternalKeyboards];
static unsigned gExternalCount = 0;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "muyu-osk: %s\n", line);
}

static uint32_t readEnvUint32(const char *name) {
    const char *s = getenv(name);
    if (!s || !*s) return 0u;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 0);
    if (errno || !end || *end || v > UINT32_MAX) return 0u;
    return (uint32_t)v;
}

static bool loadUaBackend(void) {
    static const char *const kLibs[] = {
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore",
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/UniversalAccess",
        "/usr/lib/libUniversalAccess.dylib",
    };
    memset(&gUa, 0, sizeof(gUa));
    for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); ++i) {
        void *handle = dlopen(kLibs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        UABoolGetFn isEn = (UABoolGetFn)dlsym(handle, "UAVirtualKeyboardIsEnabled");
        UAVirtualKeyboardSetFn setEn = (UAVirtualKeyboardSetFn)dlsym(handle, "UAVirtualKeyboardSetEnabled");
        if (!isEn || !setEn) continue;
        gUa.ready = true;
        gUa.library = kLibs[i];
        gUa.isEnabled = isEn;
        gUa.setEnabled = setEn;
        gUa.switchControlEnabled = (UABoolGetFn)dlsym(handle, "UASwitchControlIsEnabled");
        gUa.outsideLoginWindow = (UABoolGetFn)dlsym(handle, "UAIsRunningOutsideLoginWindowSession");
        return true;
    }
    snprintf(gUa.error, sizeof(gUa.error),
             "UniversalAccessCore symbols UAVirtualKeyboardIsEnabled/SetEnabled unavailable");
    return false;
}

static const char *sessionName(void) {
    if (!gUa.outsideLoginWindow) return "unknown";
    return gUa.outsideLoginWindow() ? "aqua" : "loginwindow";
}

static bool readBoolProperty(io_service_t service, CFStringRef key, bool *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
            *out = CFBooleanGetValue((CFBooleanRef)v) != false;
            ok = true;
        } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n)) {
                *out = (n != 0);
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static bool readUint32Property(io_service_t service, CFStringRef key, uint32_t *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) {
                *out = (uint32_t)n;
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static void readStringProperty(io_service_t service, CFStringRef key, bool searchParents, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!service) return;
    CFTypeRef v = searchParents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
        }
        CFRelease(v);
    }
}

static void hidInspectUsages(io_service_t service,
                             uint32_t *primaryPage,
                             uint32_t *primaryUsage,
                             bool *hasKeyboard) {
    *primaryPage = 0;
    *primaryUsage = 0;
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsagePageKey), primaryPage);
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsageKey), primaryUsage);
    if (!hasKeyboard) return;
    *hasKeyboard = (*primaryPage == kHIDPage_GenericDesktop && *primaryUsage == kHIDUsage_GD_Keyboard);
    if (*hasKeyboard) return;

    CFTypeRef pairs = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDDeviceUsagePairsKey), kCFAllocatorDefault, 0);
    if (!pairs) return;
    if (CFGetTypeID(pairs) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)pairs;
        CFIndex count = CFArrayGetCount(arr);
        for (CFIndex i = 0; i < count; ++i) {
            CFTypeRef item = CFArrayGetValueAtIndex(arr, i);
            if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
            CFDictionaryRef dict = (CFDictionaryRef)item;
            CFTypeRef p = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsagePageKey));
            CFTypeRef u = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsageKey));
            long pv = -1, uv = -1;
            if (p && u &&
                CFGetTypeID(p) == CFNumberGetTypeID() &&
                CFGetTypeID(u) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)p, kCFNumberLongType, &pv) &&
                CFNumberGetValue((CFNumberRef)u, kCFNumberLongType, &uv) &&
                pv == kHIDPage_GenericDesktop && uv == kHIDUsage_GD_Keyboard) {
                *hasKeyboard = true;
                break;
            }
        }
    }
    CFRelease(pairs);
}

static void inspectHidDevice(io_service_t service, ExternalKeyboard *info, bool *hasUsage, bool *isExternal) {
    memset(info, 0, sizeof(*info));
    IORegistryEntryGetRegistryEntryID(service, &info->regId);
    io_name_t cls = {};
    if (IOObjectGetClass(service, cls) == KERN_SUCCESS) {
        strlcpy(info->ioClass, cls, sizeof(info->ioClass));
    }
    readUint32Property(service, CFSTR(kIOHIDVendorIDKey), &info->vendorId);
    readUint32Property(service, CFSTR(kIOHIDProductIDKey), &info->productId);
    readStringProperty(service, CFSTR(kIOHIDTransportKey), true, info->transport, sizeof(info->transport));
    readStringProperty(service, CFSTR(kIOHIDProductKey), false, info->product, sizeof(info->product));
    hidInspectUsages(service, &info->primaryUsagePage, &info->primaryUsage, hasUsage);
    bool builtIn = false;
    readBoolProperty(service, CFSTR(kIOHIDBuiltInKey), &builtIn);
    *isExternal = muyu_osk_is_external_keyboard_ex(builtIn,
                                                   info->vendorId,
                                                   info->productId,
                                                   info->transport,
                                                   info->primaryUsagePage,
                                                   info->primaryUsage,
                                                   gCoverVendorId,
                                                   gCoverProductId);
}

static bool addExternalKeyboard(const ExternalKeyboard *info) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == info->regId) return false;
    }
    if (gExternalCount >= kMaxExternalKeyboards) {
        note("external keyboard table full (%u), ignoring %#llx", gExternalCount, (unsigned long long)info->regId);
        return false;
    }
    gExternals[gExternalCount++] = *info;
    return true;
}

static bool removeExternalKeyboard(uint64_t regId, ExternalKeyboard *removed) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == regId) {
            if (removed) *removed = gExternals[i];
            gExternals[i] = gExternals[--gExternalCount];
            return true;
        }
    }
    return false;
}

static void refreshCoverAttached(void) {
    bool attached = false;
    if (gCoverService && readBoolProperty(gCoverService, CFSTR(COVER_ATTACH_KEY), &attached)) {
        gCoverAttached = attached;
    } else {
        gCoverAttached = false;
    }
}

static void reconcile(const char *trigger) {
    if (!gUa.ready) return;
    enum { kMaxConsecutiveFailures = 5 };
    static const uint64_t kBaseBackoffNs = 250ULL * 1000000ULL;
    static const uint64_t kMaxBackoffNs = 30ULL * 1000000000ULL;
    static unsigned gConsecutiveFailures = 0;
    static uint64_t gBackoffUntilNs = 0;

    const bool enabled = gUa.isEnabled() != false;
    const bool switchControl = gUa.switchControlEnabled ? (gUa.switchControlEnabled() != false) : false;
    const MuyuOskDecision d = muyu_osk_evaluate(&gPolicy, gCoverAttached, gExternalCount, enabled, switchControl);

    if (d.action == MUYU_OSK_SHOW || d.action == MUYU_OSK_HIDE) {
        const bool isRetry = strcmp(trigger, "ua-changed") == 0;
        const uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        if (isRetry && gConsecutiveFailures >= kMaxConsecutiveFailures && now < gBackoffUntilNs) {
            return;
        }
        const bool wanted = (d.action == MUYU_OSK_SHOW);
        gUa.setEnabled(wanted, false, true, true);
        const bool after = gUa.isEnabled() != false;
        if (after == wanted) {
            gConsecutiveFailures = 0;
            gBackoffUntilNs = 0;
        } else {
            if (gConsecutiveFailures < 64u) {
                ++gConsecutiveFailures;
            }
            if (gConsecutiveFailures >= kMaxConsecutiveFailures) {
                const unsigned shift = gConsecutiveFailures - kMaxConsecutiveFailures;
                uint64_t delayNs = shift >= 7u ? kMaxBackoffNs : (kBaseBackoffNs << shift);
                if (delayNs > kMaxBackoffNs) {
                    delayNs = kMaxBackoffNs;
                }
                gBackoffUntilNs = now + delayNs;
                note("trigger=%s %s failed consecutively (%u), backing off %llums",
                     trigger, wanted ? "SHOW" : "HIDE", gConsecutiveFailures,
                     (unsigned long long)(delayNs / 1000000ULL));
            }
        }
        note("trigger=%s cover=%d ext=%u -> %s (%s) enabled=%d->%d",
             trigger, gCoverAttached ? 1 : 0, gExternalCount,
             wanted ? "SHOW" : "HIDE", d.reason,
             enabled ? 1 : 0, after ? 1 : 0);
    } else if (strcmp(trigger, "startup") == 0 ||
               strcmp(d.reason, "switch-control-active") == 0) {
        note("trigger=%s cover=%d ext=%u -> NONE (%s) switch=%d enabled=%d",
             trigger, gCoverAttached ? 1 : 0, gExternalCount, d.reason,
             switchControl ? 1 : 0, enabled ? 1 : 0);
    }
}

static void coverInterestCallback(void *ctx, io_service_t service, natural_t messageType, void *argument) {
    (void)ctx;
    (void)service;
    (void)argument;
    if (messageType == kIOMessageServiceIsTerminated) {
        note("%s terminated", COVER_CLASS);
        if (gCoverInterest) IOObjectRelease(gCoverInterest);
        if (gCoverService) IOObjectRelease(gCoverService);
        gCoverInterest = 0;
        gCoverService = 0;
        gCoverAttached = false;
        if (gRunning) reconcile("cover-terminated");
        return;
    }
    if (messageType == kIOMessageServicePropertyChange) {
        const bool prev = gCoverAttached;
        refreshCoverAttached();
        if (prev != gCoverAttached) {
            note("%s %s=%d", COVER_CLASS, COVER_ATTACH_KEY, gCoverAttached ? 1 : 0);
        }
        if (gRunning) reconcile("cover-property");
    }
}

static void uaChangedCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                              const void *object, CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)name;
    (void)object;
    CFNumberRef pid = userInfo ? CFDictionaryGetValue(userInfo, CFSTR("pid")) : NULL;
    int poster = 0;
    if (pid && CFGetTypeID(pid) == CFNumberGetTypeID() && CFNumberGetValue(pid, kCFNumberIntType, &poster) &&
        poster == getpid()) {
        return;
    }
    CFPreferencesAppSynchronize(UA_DOMAIN);
    if (gRunning) reconcile("ua-changed");
}

static void drainCoverIterator(io_iterator_t iter, bool notify) {
    for (io_service_t service; (service = IOIteratorNext(iter));) {
        if (gCoverService) {
            IOObjectRelease(service);
            continue;
        }
        gCoverService = service;
        if (IOServiceAddInterestNotification(gPort, gCoverService, kIOGeneralInterest,
                                             coverInterestCallback, NULL, &gCoverInterest) != KERN_SUCCESS) {
            note("IOServiceAddInterestNotification failed for %s", COVER_CLASS);
        }
        refreshCoverAttached();
        note("%s matched (%s=%d)", COVER_CLASS, COVER_ATTACH_KEY, gCoverAttached ? 1 : 0);
        if (notify && gRunning) reconcile("cover-matched");
    }
}

static void coverMatchedCallback(void *ctx, io_iterator_t iter) {
    (void)ctx;
    drainCoverIterator(iter, true);
}

static void drainHidMatched(io_iterator_t iter, bool notify) {
    bool changed = false;
    for (io_service_t service; (service = IOIteratorNext(iter));) {
        ExternalKeyboard info;
        bool isExternal = false;
        inspectHidDevice(service, &info, NULL, &isExternal);
        IOObjectRelease(service);
        if (!isExternal) continue;
        if (addExternalKeyboard(&info)) {
            changed = true;
            if (notify) {
                note("external keyboard added: reg=%#llx vid=%#06x pid=%#06x transport=%s product=\"%s\"",
                     (unsigned long long)info.regId, info.vendorId, info.productId,
                     info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-");
            }
        }
    }
    if (changed && notify && gRunning) reconcile("hid-added");
}

static void hidMatchedCallback(void *ctx, io_iterator_t iter) {
    (void)ctx;
    drainHidMatched(iter, true);
}

static void hidTerminatedCallback(void *ctx, io_iterator_t iter) {
    (void)ctx;
    bool changed = false;
    for (io_service_t service; (service = IOIteratorNext(iter));) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(service, &regId);
        IOObjectRelease(service);
        ExternalKeyboard removed;
        if (removeExternalKeyboard(regId, &removed)) {
            changed = true;
            note("external keyboard removed: reg=%#llx vid=%#06x pid=%#06x transport=%s product=\"%s\"",
                 (unsigned long long)removed.regId, removed.vendorId, removed.productId,
                 removed.transport[0] ? removed.transport : "-", removed.product[0] ? removed.product : "-");
        }
    }
    if (changed && gRunning) reconcile("hid-removed");
}

static void scanSnapshot(bool verboseProbe) {
    gCoverAttached = false;
    gExternalCount = 0;

    bool coverFound = false;
    io_service_t cover = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(COVER_CLASS));
    if (cover) {
        coverFound = true;
        readBoolProperty(cover, CFSTR(COVER_ATTACH_KEY), &gCoverAttached);
        IOObjectRelease(cover);
    }

    if (verboseProbe) {
        printf("muyu-osk probe:\n");
        printf("  session: %s\n", sessionName());
        if (gUa.ready) {
            printf("  backend: %s\n", gUa.library);
            printf("  osk-enabled: %d\n", gUa.isEnabled() ? 1 : 0);
            if (gUa.switchControlEnabled) {
                printf("  switch-control: %d\n", gUa.switchControlEnabled() ? 1 : 0);
            }
        } else {
            printf("  backend: unavailable (%s)\n", gUa.error);
        }
        printf("  cover: %s %s=%d (serial-filter vid=%#06x pid=%#06x)\n",
               coverFound ? "found" : "absent", COVER_ATTACH_KEY, gCoverAttached ? 1 : 0,
               gCoverVendorId, gCoverProductId);
        printf("  keyboard HID devices:\n");
    }

    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it) == KERN_SUCCESS) {
        for (io_service_t s; (s = IOIteratorNext(it));) {
            ExternalKeyboard info;
            bool hasUsage = false, isExternal = false;
            inspectHidDevice(s, &info, verboseProbe ? &hasUsage : NULL, &isExternal);
            IOObjectRelease(s);
            if (isExternal) addExternalKeyboard(&info);
            if (verboseProbe && hasUsage) {
                printf("    reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=\"%s\" external=%s\n",
                       (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                       info.primaryUsagePage, info.primaryUsage,
                       info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-",
                       isExternal ? "yes" : "no");
            }
        }
        IOObjectRelease(it);
    }

    if (verboseProbe) {
        MuyuOskPolicy preview;
        muyu_osk_init(&preview);
        const bool enabled = gUa.ready ? (gUa.isEnabled() != false) : false;
        const bool switchControl = (gUa.ready && gUa.switchControlEnabled) ? (gUa.switchControlEnabled() != false) : false;
        const MuyuOskDecision d = muyu_osk_evaluate(&preview, gCoverAttached, gExternalCount, enabled, switchControl);
        const char *act = d.action == MUYU_OSK_SHOW ? "show" : d.action == MUYU_OSK_HIDE ? "hide" : "none";
        printf("  external-keyboards: %u\n", gExternalCount);
        printf("  decision: %s (reason=%s has-keyboard=%d)\n",
               act, d.reason, d.hasKeyboard ? 1 : 0);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doProbe = false, doOnce = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = true;
            else if (strcmp(argv[i], "--once") == 0) doOnce = true;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = true;
            else {
                fprintf(stderr, "usage: muyu-osk [--probe | --once] [--stderr]\n");
                return 2;
            }
        }

        gCoverVendorId = readEnvUint32("MUYU_OSK_COVER_VID");
        gCoverProductId = readEnvUint32("MUYU_OSK_COVER_PID");
        gLog = os_log_create(APP_ID, "daemon");
        loadUaBackend();

        if (doProbe) {
            scanSnapshot(true);
            return gUa.ready ? 0 : 1;
        }

        if (!gUa.ready) {
            note("%s; exiting cleanly", gUa.error);
            return doOnce ? 1 : 0;
        }

        muyu_osk_init(&gPolicy);
        if (doOnce) {
            scanSnapshot(false);
            reconcile("startup");
            return 0;
        }

        gPort = IONotificationPortCreate(kIOMainPortDefault);
        if (!gPort) {
            note("IONotificationPortCreate failed");
            return 1;
        }
        IONotificationPortSetDispatchQueue(gPort, dispatch_get_main_queue());

        if (IOServiceAddMatchingNotification(gPort, kIOTerminatedNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidTerminatedCallback, NULL, &gHidTermIter) == KERN_SUCCESS) {
            for (io_service_t s; (s = IOIteratorNext(gHidTermIter));) IOObjectRelease(s);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching(COVER_CLASS),
                                             coverMatchedCallback, NULL, &gCoverMatchIter) == KERN_SUCCESS) {
            drainCoverIterator(gCoverMatchIter, false);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidMatchedCallback, NULL, &gHidMatchIter) == KERN_SUCCESS) {
            drainHidMatched(gHidMatchIter, false);
        }

        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, uaChangedCallback, UA_CHANGED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);

        gRunning = true;
        note("started (session=%s cover=%d ext=%u)",
             sessionName(), gCoverAttached ? 1 : 0, gExternalCount);
        reconcile("startup");
        CFRunLoopRun();
    }
    return 0;
}
