// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
// Adapted from TongHuaQWQ/macOS-ForUke tools/rotationsync/uke-rotationsync.m (3cbf985).
//
// 4-way auto-rotation daemon & CLI for Xiaomi Pad 7 Pro (muyu):
//   - Reads live filtered orientation from MuyuSensors (muyu-sensors-orient /
//     muyu-sensors-orient-seq), with optional IOResources fallback.
//   - Applies 0/90/180/270-degree display rotation via MonitorPanel.framework
//     (MPDisplayMgr displayWithID: / setOrientation:).
//   - Keeps kernel touch-rotation property at 0 (if present) because WindowServer
//     binds MuyuTouch via displayUUID (IOMFBUUID) and applies CGDisplayRotation.
//   - Configurable via CLI flags, environment variables, and LaunchAgent plist.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <dlfcn.h>
#import <mach/mach_time.h>
#import <objc/message.h>
#import <signal.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <unistd.h>

#include "MuyuRotateCore.h"

typedef struct {
    MuyuRotateConfig core;
    const char *lock_file;
    const char *touch_service;
    const char *touch_prop;
    int dry_run;
} RuntimeConfig;

static RuntimeConfig g_cfg;
static MuyuRotateState g_state;
static uint32_t g_last_synced_rot = 999u;
static CFRunLoopRef g_runloop = NULL;

static uint64_t monotonic_ms(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) (void)mach_timebase_info(&tb);
    const uint64_t t = mach_absolute_time();
    if (tb.denom == 0) return 0ull;
    const __uint128_t ns = ((__uint128_t)t * (__uint128_t)tb.numer) / (__uint128_t)tb.denom;
    return (uint64_t)(ns / 1000000ull);
}

static void on_signal(int sig) {
    (void)sig;
    if (g_runloop) CFRunLoopStop(g_runloop);
}

static int set_touch_rotation_zero(const RuntimeConfig *cfg) {
    /* WindowServer binds MuyuTouch to the built-in display via displayUUID (IOMFBUUID)
     * and already applies CGDisplayRotation; keep any kernel touch-rotation override at 0
     * to avoid double-rotating coordinates. */
    if (!cfg || !cfg->touch_service || !cfg->touch_prop) return -1;
    int32_t hw_deg = 0;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault,
                                     IOServiceMatching(cfg->touch_service), &it) != KERN_SUCCESS) {
        return -1;
    }
    int ok = 0;
    CFStringRef propKey = CFStringCreateWithCString(kCFAllocatorDefault,
                                                    cfg->touch_prop, kCFStringEncodingUTF8);
    if (!propKey) {
        IOObjectRelease(it);
        return -1;
    }
    io_service_t svc;
    while ((svc = IOIteratorNext(it)) != 0) {
        CFTypeRef existing = IORegistryEntryCreateCFProperty(svc, propKey, kCFAllocatorDefault, 0);
        if (existing) {
            CFRelease(existing);
            CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &hw_deg);
            if (num) {
                if (IORegistryEntrySetCFProperty(svc, propKey, num) == KERN_SUCCESS) ok = 1;
                CFRelease(num);
            }
        }
        IOObjectRelease(svc);
    }
    CFRelease(propKey);
    IOObjectRelease(it);
    return ok ? 0 : -1;
}

static uint32_t get_display_rotation(void) {
    return muyu_rotate_normalize_deg(CGDisplayRotation(CGMainDisplayID()));
}

static int set_display_rotation(uint32_t deg, const RuntimeConfig *cfg) {
    if (!muyu_rotate_valid_deg((int)deg)) return -5;
    if (cfg && cfg->dry_run) {
        fprintf(stderr, "muyu-rotate: dry-run setOrientation:%u\n", deg);
        return 0;
    }
    static void *mp = NULL;
    if (!mp) {
        mp = dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_LAZY);
    }
    if (!mp) return -1;
    @autoreleasepool {
        Class mgrCls = NSClassFromString(@"MPDisplayMgr");
        if (!mgrCls) return -2;
        id mgr = ((id (*)(id, SEL))objc_msgSend)((id)mgrCls, sel_registerName("alloc"));
        mgr = ((id (*)(id, SEL))objc_msgSend)(mgr, sel_registerName("init"));
        if (!mgr) return -3;
        CGDirectDisplayID did = CGMainDisplayID();
        id disp = ((id (*)(id, SEL, int))objc_msgSend)(mgr, sel_registerName("displayWithID:"), (int)did);
        if (!disp) return -4;
        ((void (*)(id, SEL, int))objc_msgSend)(disp, sel_registerName("setOrientation:"), (int)deg);
    }
    (void)set_touch_rotation_zero(cfg);
    return 0;
}

static int read_u32_prop(io_registry_entry_t entry, CFStringRef key, uint32_t *out) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    if (!v) return -1;
    int ok = -1;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        int64_t n = 0;
        if (CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &n) && n >= 0) {
            *out = (uint32_t)n;
            ok = 0;
        }
    }
    CFRelease(v);
    return ok;
}

static int read_orient_from_service(const char *service_name, CFStringRef state_key,
                                    CFStringRef seq_key, uint32_t *state_out, uint32_t *seq_out) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(service_name));
    if (!svc) return -1;
    const int ok = read_u32_prop(svc, state_key, state_out);
    if (seq_out && seq_key) {
        uint32_t seq = 0u;
        if (read_u32_prop(svc, seq_key, &seq) == 0) *seq_out = seq;
    }
    IOObjectRelease(svc);
    return ok;
}

static int read_orient_state(const RuntimeConfig *cfg, uint32_t *state_out,
                             uint32_t *seq_out, const char **src_out) {
    if (state_out) *state_out = 0u;
    if (seq_out) *seq_out = 0u;
    if (src_out) *src_out = "none";

    if (cfg->core.orient_map == MUYU_ROTATE_MAP_UKE) {
        if (read_orient_from_service("IOResources", CFSTR("UkeOrientState"),
                                     CFSTR("UkeOrientSeq"), state_out, seq_out) == 0) {
            if (src_out) *src_out = "IOResources:UkeOrientState";
            return 0;
        }
        return -1;
    }

    if (read_orient_from_service("MuyuSensors", CFSTR("muyu-sensors-orient"),
                                 CFSTR("muyu-sensors-orient-seq"), state_out, seq_out) == 0) {
        if (src_out) *src_out = "MuyuSensors";
        return 0;
    }
    if (read_orient_from_service("IOResources", CFSTR("MuyuOrientState"),
                                 CFSTR("MuyuOrientSeq"), state_out, seq_out) == 0) {
        if (src_out) *src_out = "IOResources:MuyuOrientState";
        return 0;
    }
    return -1;
}

static int is_rotation_locked(const RuntimeConfig *cfg) {
    return (cfg && cfg->lock_file && cfg->lock_file[0] && access(cfg->lock_file, F_OK) == 0) ? 1 : 0;
}

static void sync_touch_only(void) {
    const uint32_t rot = get_display_rotation();
    if (rot != g_last_synced_rot) {
        if (set_touch_rotation_zero(&g_cfg) == 0) g_last_synced_rot = rot;
    }
}

static void on_reconfig(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *userInfo) {
    (void)display;
    (void)flags;
    (void)userInfo;
    sync_touch_only();
}

static void on_timer(CFRunLoopTimerRef timer, void *info) {
    (void)timer;
    (void)info;
    sync_touch_only();
    const int locked = is_rotation_locked(&g_cfg);
    uint32_t ori = 0u, seq = 0u;
    if (read_orient_state(&g_cfg, &ori, &seq, NULL) != 0) return;
    const uint32_t cur = get_display_rotation();
    const uint64_t now = monotonic_ms();
    uint32_t want = 0u;
    if (muyu_rotate_step(&g_state, &g_cfg.core, cur, ori, locked, now, &want)) {
        if (set_display_rotation(want, &g_cfg) == 0) {
            muyu_rotate_commit(&g_state, now);
            g_last_synced_rot = want;
        }
    }
}

static void apply_env_defaults(RuntimeConfig *cfg) {
    muyu_rotate_config_init(&cfg->core);
    cfg->lock_file = MUYU_ROTATE_DEFAULT_LOCK_FILE;
    cfg->touch_service = "MuyuTouch";
    cfg->touch_prop = "muyu-touch-rotation";
    cfg->dry_run = 0;

    uint32_t v = 0u;
    const char *env = NULL;
    if ((env = getenv("MUYU_ROTATE_POLL_MS")) != NULL && muyu_rotate_parse_u32(env, &v)) {
        cfg->core.poll_ms = muyu_rotate_clamp_poll_ms(v);
    }
    if ((env = getenv("MUYU_ROTATE_DWELL_MS")) != NULL && muyu_rotate_parse_u32(env, &v)) {
        cfg->core.dwell_ms = muyu_rotate_clamp_dwell_ms(v);
    }
    if ((env = getenv("MUYU_ROTATE_COOLDOWN_MS")) != NULL && muyu_rotate_parse_u32(env, &v)) {
        cfg->core.cooldown_ms = muyu_rotate_clamp_cooldown_ms(v);
    }
    if ((env = getenv("MUYU_ROTATE_OFFSET")) != NULL && muyu_rotate_parse_deg(env, &v)) {
        cfg->core.offset_deg = v;
    }
    if ((env = getenv("MUYU_ROTATE_ORIENT_MAP")) != NULL) {
        (void)muyu_rotate_parse_map(env, &cfg->core.orient_map);
    }
    if ((env = getenv("MUYU_ROTATE_LOCK_FILE")) != NULL && env[0]) {
        cfg->lock_file = env;
    }
}

static void print_usage(FILE *fp) {
    fprintf(fp,
            "Usage: muyu-rotate [options]\n"
            "  --rotate <0|90|180|270>   Apply display rotation once and exit\n"
            "  --status                  Print current display/sensor rotation status and exit\n"
            "  --dry-run                 Evaluate daemon loop without applying display rotation\n"
            "  --poll-ms <50..5000>      Poll interval in ms (default: %u)\n"
            "  --dwell-ms <0..5000>      Orientation dwell debounce in ms (default: %u)\n"
            "  --cooldown-ms <0..10000>  Minimum interval between rotations in ms (default: %u)\n"
            "  --offset <0|90|180|270>   Calibration rotation offset in degrees (default: 0)\n"
            "  --orient-map <muyu|uke>   Orientation enum map (default: muyu)\n"
            "  --lock-file <path>        Auto-rotate lock file path (default: %s)\n"
            "  --help                    Show this message\n",
            MUYU_ROTATE_DEFAULT_POLL_MS, MUYU_ROTATE_DEFAULT_DWELL_MS,
            MUYU_ROTATE_DEFAULT_COOLDOWN_MS, MUYU_ROTATE_DEFAULT_LOCK_FILE);
}

int main(int argc, char **argv) {
    apply_env_defaults(&g_cfg);
    muyu_rotate_state_init(&g_state);

    int do_rotate = 0;
    uint32_t rotate_deg = 0u;
    int do_status = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--status") == 0) {
            do_status = 1;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            g_cfg.dry_run = 1;
        } else if (strcmp(argv[i], "--rotate") == 0 && i + 1 < argc) {
            if (!muyu_rotate_parse_deg(argv[++i], &rotate_deg)) {
                fprintf(stderr, "muyu-rotate: invalid --rotate angle (expected 0|90|180|270)\n");
                return 2;
            }
            do_rotate = 1;
        } else if (strcmp(argv[i], "--poll-ms") == 0 && i + 1 < argc) {
            uint32_t v = 0u;
            if (!muyu_rotate_parse_u32(argv[++i], &v)) return 2;
            g_cfg.core.poll_ms = muyu_rotate_clamp_poll_ms(v);
        } else if (strcmp(argv[i], "--dwell-ms") == 0 && i + 1 < argc) {
            uint32_t v = 0u;
            if (!muyu_rotate_parse_u32(argv[++i], &v)) return 2;
            g_cfg.core.dwell_ms = muyu_rotate_clamp_dwell_ms(v);
        } else if (strcmp(argv[i], "--cooldown-ms") == 0 && i + 1 < argc) {
            uint32_t v = 0u;
            if (!muyu_rotate_parse_u32(argv[++i], &v)) return 2;
            g_cfg.core.cooldown_ms = muyu_rotate_clamp_cooldown_ms(v);
        } else if (strcmp(argv[i], "--offset") == 0 && i + 1 < argc) {
            uint32_t v = 0u;
            if (!muyu_rotate_parse_deg(argv[++i], &v)) return 2;
            g_cfg.core.offset_deg = v;
        } else if (strcmp(argv[i], "--orient-map") == 0 && i + 1 < argc) {
            if (!muyu_rotate_parse_map(argv[++i], &g_cfg.core.orient_map)) return 2;
        } else if (strcmp(argv[i], "--lock-file") == 0 && i + 1 < argc) {
            g_cfg.lock_file = argv[++i];
        } else {
            fprintf(stderr, "muyu-rotate: unknown or incomplete option: %s\n", argv[i]);
            print_usage(stderr);
            return 2;
        }
    }

    if (do_rotate) {
        const int rc = set_display_rotation(rotate_deg, &g_cfg);
        printf("display_rot=%u requested=%u rc=%d\n", get_display_rotation(), rotate_deg, rc);
        return rc == 0 ? 0 : 1;
    }

    if (do_status) {
        uint32_t ori = 0u, seq = 0u;
        const char *src = "none";
        const int has_ori = (read_orient_state(&g_cfg, &ori, &seq, &src) == 0);
        const int mapped = has_ori ? muyu_rotate_orient_to_deg(ori, g_cfg.core.orient_map, g_cfg.core.offset_deg) : -1;
        printf("display_rot=%u src=%s ori=%u seq=%u mapped=%d locked=%d offset=%u\n",
               get_display_rotation(), src, ori, seq, mapped,
               is_rotation_locked(&g_cfg), g_cfg.core.offset_deg);
        return 0;
    }

    g_runloop = CFRunLoopGetCurrent();
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    sync_touch_only();
    CGDisplayRegisterReconfigurationCallback(on_reconfig, NULL);
    const double period_s = (double)g_cfg.core.poll_ms / 1000.0;
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(kCFAllocatorDefault,
                                               CFAbsoluteTimeGetCurrent() + period_s,
                                               period_s, 0, 0, on_timer, NULL);
    if (!t) return 1;
    CFRunLoopAddTimer(g_runloop, t, kCFRunLoopCommonModes);
    CFRunLoopRun();
    CFRunLoopTimerInvalidate(t);
    CFRelease(t);
    CGDisplayRemoveReconfigurationCallback(on_reconfig, NULL);
    return 0;
}
