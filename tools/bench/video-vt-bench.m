// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * video-vt-bench: headless VideoToolbox 4K encode/decode benchmark CLI.
 *
 * Tests:
 *   - VTCompressionSession 4K (3840x2160) H.264 / HEVC encode (verifies large
 *     IDR keyframes complete cleanly, counts drops/errors, reports FPS + bytes).
 *   - VTDecompressionSession round-trip decode from encoded CMSampleBuffers.
 *   - Optional VP9 / AV1 hardware decode capability check (--skip-vp9 to skip).
 *   - Optional 4K120 HEVC steady-state HW decode ceiling mode (--decode-ceiling,
 *     --ceiling-10bit, --ceiling-frames N, --ceiling-warmup W, --ceiling-inflight N).
 *   - Queries AppleVideoToolboxParavirtualizationDriver (and PianoVideo for
 *     completeness) IORegistry telemetry before & after the run.
 *
 * Build on macOS / arm64e target (use --pagesize 16384 for mixed16k):
 *   clang -arch arm64e -fobjc-arc -O2 -Wall -Wextra \
 *     -framework Foundation -framework VideoToolbox -framework CoreVideo \
 *     -framework CoreMedia -framework IOKit -framework IOSurface \
 *     -o tools/bench/out/video-vt-bench tools/bench/video-vt-bench.m
 *   codesign --force --sign - --pagesize 16384 tools/bench/out/video-vt-bench
 */
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

typedef struct {
    int width;
    int height;
    int frames;
    int fps;
    int gop;
    int bitrate_mbps;
    int skip_vp9;
    int no_hw_spec;
    int require_hw;
    int json_only;
    int do_h264;
    int do_hevc;
    int decode_ceiling;
    int ceiling_10bit;
    int ceiling_frames;
    int ceiling_warmup;
    int ceiling_inflight;
    const char *encoder_id;
} vt_config_t;

@interface EncodedPacket : NSObject
@property (nonatomic, assign) CMSampleBufferRef sampleBuffer;
@property (nonatomic, assign) size_t byteSize;
@property (nonatomic, assign) BOOL isKeyframe;
@end

@implementation EncodedPacket
- (void)dealloc {
    if (_sampleBuffer) {
        CFRelease(_sampleBuffer);
        _sampleBuffer = NULL;
    }
}
@end

@interface CodecStats : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic, assign) BOOL encodeOK;
@property (nonatomic, assign) BOOL hwEncoderUsed;
@property (nonatomic, assign) BOOL hwEncoderPropOK;
@property (nonatomic, copy) NSString *encoderID;
@property (nonatomic, strong) NSArray<NSDictionary *> *matchedEncoders;
@property (nonatomic, strong) NSDictionary *encoderProps;
@property (nonatomic, assign) OSStatus encodeStatus;
@property (nonatomic, assign) NSInteger encodedFrames;
@property (nonatomic, assign) NSInteger droppedFrames;
@property (nonatomic, assign) NSInteger encodeErrors;
@property (nonatomic, assign) NSInteger keyframeCount;
@property (nonatomic, assign) size_t maxKeyframeBytes;
@property (nonatomic, assign) size_t totalEncodedBytes;
@property (nonatomic, assign) double encodeSeconds;
@property (nonatomic, assign) double encodeFps;
@property (nonatomic, assign) BOOL decodeOK;
@property (nonatomic, assign) BOOL hwDecoderUsed;
@property (nonatomic, assign) BOOL hwDecoderPropOK;
@property (nonatomic, assign) OSStatus decodeStatus;
@property (nonatomic, assign) NSInteger decodedFrames;
@property (nonatomic, assign) NSInteger decodeErrors;
@property (nonatomic, assign) double decodeSeconds;
@property (nonatomic, assign) double decodeFps;
@end

@implementation CodecStats
@end

@interface EncodeCollector : NSObject
@property (nonatomic, strong) NSMutableArray<EncodedPacket *> *packets;
@property (nonatomic, assign) NSInteger droppedFrames;
@property (nonatomic, assign) NSInteger errors;
@property (nonatomic, assign) NSInteger keyframeCount;
@property (nonatomic, assign) size_t maxKeyframeBytes;
@property (nonatomic, assign) size_t totalBytes;
@end

@implementation EncodeCollector
- (instancetype)init {
    self = [super init];
    if (self) {
        _packets = [NSMutableArray array];
    }
    return self;
}
@end

@interface DecodeCollector : NSObject {
@public
    _Atomic NSInteger decodedFrames;
    _Atomic NSInteger errors;
}
@end

@implementation DecodeCollector
@end

static uint64_t monotonic_ns(void) {
    return (uint64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "  --width W          Frame width (default: 3840)\n"
        "  --height H         Frame height (default: 2160)\n"
        "  --frames N         Frames to encode/decode per codec (default: 30)\n"
        "  --fps F            Nominal frame rate (default: 30)\n"
        "  --gop N            Max keyframe interval in frames (default: 15)\n"
        "  --bitrate-mbps N   Target average bitrate in Mbps (default: 25)\n"
        "  --codec MODE       h264 | hevc | both (default: both)\n"
        "  --no-hw-spec       Do not pass EnableHardwareAcceleratedVideo* specs\n"
        "  --require-hw       Pass RequireHardwareAcceleratedVideoEncoder\n"
        "  --encoder-id ID    Request a specific EncoderID\n"
        "  --skip-vp9         Skip VP9/AV1 decoder capability probe\n"
        "  --decode-ceiling   Run 4K120 HEVC steady-state HW decode ceiling bench\n"
        "  --ceiling-10bit    Use HEVC Main10 (x420) for --decode-ceiling\n"
        "  --ceiling-frames N Total decoded frames in --decode-ceiling (default: 300)\n"
        "  --ceiling-warmup W Warm-up frames discarded in --decode-ceiling (default: 30)\n"
        "  --ceiling-inflight N Max in-flight decode frames in --decode-ceiling (default: 6)\n"
        "  --json             Emit JSON only to stdout\n"
        "  --help, -h         Show this help\n",
        prog);
}

static int parse_int_arg(const char *s, int min_v, int *out) {
    if (!s || !*s) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < min_v || v > INT32_MAX) return -1;
    *out = (int)v;
    return 0;
}

static int parse_args(int argc, char **argv, vt_config_t *cfg) {
    cfg->width = 3840;
    cfg->height = 2160;
    cfg->frames = 30;
    cfg->fps = 30;
    cfg->gop = 15;
    cfg->bitrate_mbps = 25;
    cfg->skip_vp9 = 0;
    cfg->no_hw_spec = 0;
    cfg->require_hw = 0;
    cfg->json_only = 0;
    cfg->do_h264 = 1;
    cfg->do_hevc = 1;
    cfg->decode_ceiling = 0;
    cfg->ceiling_10bit = 0;
    cfg->ceiling_frames = 300;
    cfg->ceiling_warmup = 30;
    cfg->ceiling_inflight = 6;
    cfg->encoder_id = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(argv[0]);
            return 1;
        } else if (strcmp(arg, "--width") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 64, &cfg->width) != 0) return 2;
        } else if (strcmp(arg, "--height") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 64, &cfg->height) != 0) return 2;
        } else if (strcmp(arg, "--frames") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 1, &cfg->frames) != 0) return 2;
        } else if (strcmp(arg, "--fps") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 1, &cfg->fps) != 0) return 2;
        } else if (strcmp(arg, "--gop") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 1, &cfg->gop) != 0) return 2;
        } else if (strcmp(arg, "--bitrate-mbps") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 1, &cfg->bitrate_mbps) != 0) return 2;
        } else if (strcmp(arg, "--codec") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "h264") == 0) {
                cfg->do_h264 = 1; cfg->do_hevc = 0;
            } else if (strcmp(m, "hevc") == 0) {
                cfg->do_h264 = 0; cfg->do_hevc = 1;
            } else if (strcmp(m, "both") == 0) {
                cfg->do_h264 = 1; cfg->do_hevc = 1;
            } else {
                fprintf(stderr, "ERROR: invalid --codec '%s' (expected h264|hevc|both)\n", m);
                return 2;
            }
        } else if (strcmp(arg, "--no-hw-spec") == 0) {
            cfg->no_hw_spec = 1;
        } else if (strcmp(arg, "--require-hw") == 0) {
            cfg->require_hw = 1;
        } else if (strcmp(arg, "--encoder-id") == 0 && i + 1 < argc) {
            cfg->encoder_id = argv[++i];
        } else if (strcmp(arg, "--skip-vp9") == 0) {
            cfg->skip_vp9 = 1;
        } else if (strcmp(arg, "--decode-ceiling") == 0) {
            cfg->decode_ceiling = 1;
        } else if (strcmp(arg, "--ceiling-10bit") == 0) {
            cfg->ceiling_10bit = 1;
        } else if (strcmp(arg, "--ceiling-frames") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 2, &cfg->ceiling_frames) != 0) return 2;
        } else if (strcmp(arg, "--ceiling-warmup") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 0, &cfg->ceiling_warmup) != 0) return 2;
        } else if (strcmp(arg, "--ceiling-inflight") == 0 && i + 1 < argc) {
            if (parse_int_arg(argv[++i], 1, &cfg->ceiling_inflight) != 0) return 2;
            if (cfg->ceiling_inflight > 32) {
                fprintf(stderr, "ERROR: --ceiling-inflight (%d) must be in 1..32\n", cfg->ceiling_inflight);
                return 2;
            }
        } else if (strcmp(arg, "--json") == 0) {
            cfg->json_only = 1;
        } else {
            fprintf(stderr, "ERROR: unknown or incomplete option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }
    if (cfg->decode_ceiling && cfg->ceiling_warmup >= cfg->ceiling_frames) {
        fprintf(stderr, "ERROR: --ceiling-warmup (%d) must be less than --ceiling-frames (%d)\n",
                cfg->ceiling_warmup, cfg->ceiling_frames);
        return 2;
    }
    return 0;
}

static NSDictionary *query_service_props(const char *className, NSArray<NSString *> *keys) {
    NSMutableDictionary *out = [NSMutableDictionary dictionary];
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                   IOServiceMatching(className));
    if (svc != IO_OBJECT_NULL) {
        out[@"service_present"] = @YES;
        CFMutableDictionaryRef props = NULL;
        if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
            NSDictionary *dict = CFBridgingRelease(props);
            for (NSString *k in keys) {
                id v = dict[k];
                if (!v) continue;
                if ([v isKindOfClass:[NSNumber class]] || [v isKindOfClass:[NSString class]]) {
                    out[k] = v;
                } else {
                    out[k] = [v description];
                }
            }
        }
        IOObjectRelease(svc);
    } else {
        out[@"service_present"] = @NO;
    }
    return out;
}

static NSDictionary *query_vtpv_counters(void) {
    NSArray<NSString *> *vtpvKeys = @[
        @"IOUserClientClass",
        @"piano-video-vt-guest-gate",
        @"piano-video-vt-opens",
        @"piano-video-vt-closes",
        @"piano-video-vt-messages",
        @"piano-video-vt-refused",
        @"piano-video-vt-sent",
        @"piano-video-vt-dropped",
        @"piano-video-vt-dec-sessions",
        @"piano-video-vt-enc-sessions",
        @"piano-video-vt-dec-frames-in",
        @"piano-video-vt-dec-frames",
        @"piano-video-vt-enc-frames",
        @"piano-video-vt-vp9-frames",
        @"piano-video-vt-av1-frames",
        @"piano-video-vt-errors",
        @"piano-video-vt-last-error",
        @"piano-video-vt-last-error-stage",
        @"piano-video-vt-quarantine",
        @"piano-video-vt-ready",
        @"piano-video-vt-enc-enabled",
        @"piano-video-vt-vp9-enabled",
        @"piano-video-vt-av1-enabled",
        @"piano-video-vt-hevc10-enabled",
        @"piano-video-vt-direct-mode",
        @"piano-video-vt-irq-active",
        @"piano-video-vt-opp-mhz",
        @"piano-video-vt-zc-hits",
        @"piano-video-vt-zc-misses",
        @"piano-video-vt-avg-ack-us",
        @"piano-video-vt-avg-ack-ms",
        @"piano-video-vt-prefetch-depth"
    ];
    NSMutableDictionary *out = [query_service_props("AppleVideoToolboxParavirtualizationDriver", vtpvKeys) mutableCopy];
    int32_t vtSysctl = 0;
    size_t vtLen = sizeof(vtSysctl);
    if (sysctlbyname("kern.piano_video_vt", &vtSysctl, &vtLen, NULL, 0) == 0 && vtLen == sizeof(vtSysctl)) {
        out[@"kern.piano_video_vt"] = @(vtSysctl);
    }
    return out;
}

static NSDictionary *query_pianovideo_counters(void) {
    NSArray<NSString *> *pvKeys = @[
        @"piano-video",
        @"piano-video-survey",
        @"piano-video-bringup",
        @"piano-video-first-error",
        @"piano-video-decode-count",
        @"piano-video-encode-count"
    ];
    NSMutableDictionary *out = [query_service_props("PianoVideo", pvKeys) mutableCopy];
    const char *sysctl_names[] = {
        "machdep.piano_video_stats",
        "machdep.piano_video_frames",
        NULL
    };
    for (int i = 0; sysctl_names[i]; i++) {
        char buf[256];
        size_t len = sizeof(buf) - 1;
        if (sysctlbyname(sysctl_names[i], buf, &len, NULL, 0) == 0 && len > 0) {
            buf[len] = '\0';
            NSString *k = [NSString stringWithUTF8String:sysctl_names[i]];
            out[k] = [NSString stringWithUTF8String:buf];
        }
    }
    return out;
}

static long long counter_delta(NSDictionary *before, NSDictionary *after, NSString *key) {
    id a = after[key];
    id b = before[key];
    if (![a isKindOfClass:[NSNumber class]] || ![b isKindOfClass:[NSNumber class]]) {
        return 0;
    }
    return [a longLongValue] - [b longLongValue];
}

static NSDictionary *compute_vtpv_delta(NSDictionary *before, NSDictionary *after) {
    return @{
        @"opens_delta": @(counter_delta(before, after, @"piano-video-vt-opens")),
        @"closes_delta": @(counter_delta(before, after, @"piano-video-vt-closes")),
        @"messages_delta": @(counter_delta(before, after, @"piano-video-vt-messages")),
        @"refused_delta": @(counter_delta(before, after, @"piano-video-vt-refused")),
        @"sent_delta": @(counter_delta(before, after, @"piano-video-vt-sent")),
        @"dropped_delta": @(counter_delta(before, after, @"piano-video-vt-dropped")),
        @"dec_sessions_delta": @(counter_delta(before, after, @"piano-video-vt-dec-sessions")),
        @"enc_sessions_delta": @(counter_delta(before, after, @"piano-video-vt-enc-sessions")),
        @"dec_frames_in_delta": @(counter_delta(before, after, @"piano-video-vt-dec-frames-in")),
        @"dec_frames_delta": @(counter_delta(before, after, @"piano-video-vt-dec-frames")),
        @"enc_frames_delta": @(counter_delta(before, after, @"piano-video-vt-enc-frames")),
        @"vp9_frames_delta": @(counter_delta(before, after, @"piano-video-vt-vp9-frames")),
        @"av1_frames_delta": @(counter_delta(before, after, @"piano-video-vt-av1-frames")),
        @"errors_delta": @(counter_delta(before, after, @"piano-video-vt-errors")),
        @"zc_hits_delta": @(counter_delta(before, after, @"piano-video-vt-zc-hits")),
        @"zc_misses_delta": @(counter_delta(before, after, @"piano-video-vt-zc-misses"))
    };
}

static id json_safe_value(id v) {
    if (!v) return nil;
    if ([v isKindOfClass:[NSString class]] || [v isKindOfClass:[NSNumber class]]) {
        return v;
    }
    if ([v isKindOfClass:[NSArray class]]) {
        NSMutableArray *arr = [NSMutableArray array];
        for (id item in (NSArray *)v) {
            id s = json_safe_value(item);
            if (s) [arr addObject:s];
        }
        return arr;
    }
    if ([v isKindOfClass:[NSDictionary class]]) {
        NSMutableDictionary *d = [NSMutableDictionary dictionary];
        [(NSDictionary *)v enumerateKeysAndObjectsUsingBlock:^(id key, id obj, BOOL *stop) {
            (void)stop;
            id s = json_safe_value(obj);
            if (s) d[[key description]] = s;
        }];
        return d;
    }
    return [v description];
}

static NSString *read_session_string_prop(VTSessionRef session, CFStringRef key) {
    if (!session || !key) return nil;
    CFTypeRef val = NULL;
    OSStatus st = VTSessionCopyProperty(session, key, kCFAllocatorDefault, &val);
    if (st != noErr || !val) {
        if (val) CFRelease(val);
        return nil;
    }
    NSString *out = nil;
    if (CFGetTypeID(val) == CFStringGetTypeID()) {
        out = [(__bridge NSString *)val copy];
    } else {
        out = [[(__bridge id)val description] copy];
    }
    CFRelease(val);
    return out;
}

static NSDictionary *copy_encoder_diagnostics(VTSessionRef session) {
    NSMutableDictionary *diag = [NSMutableDictionary dictionary];
    NSArray<NSString *> *keys = @[
        (__bridge NSString *)kVTCompressionPropertyKey_EncoderID,
        (__bridge NSString *)kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime,
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate,
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval,
        @"VTRating",
        @"IsHardwareAccelerated",
    ];
    for (NSString *k in keys) {
        CFTypeRef val = NULL;
        OSStatus st = VTSessionCopyProperty(session, (__bridge CFStringRef)k, kCFAllocatorDefault, &val);
        if (st == noErr && val) {
            id safe = json_safe_value(CFBridgingRelease(val));
            if (safe) diag[k] = safe;
        } else if (val) {
            CFRelease(val);
        }
    }
    return diag;
}

static NSArray<NSDictionary *> *list_encoders_for_codec(CMVideoCodecType codec) {
    CFArrayRef rawList = NULL;
    OSStatus st = VTCopyVideoEncoderList(NULL, &rawList);
    if (st != noErr || !rawList) {
        if (rawList) CFRelease(rawList);
        return @[];
    }
    NSArray *list = CFBridgingRelease(rawList);
    NSMutableArray<NSDictionary *> *matched = [NSMutableArray array];
    for (NSDictionary *entry in list) {
        if (![entry isKindOfClass:[NSDictionary class]]) continue;
        NSNumber *ct = entry[(__bridge NSString *)kVTVideoEncoderList_CodecType];
        if (!ct || ct.unsignedIntValue != (unsigned int)codec) continue;
        id safe = json_safe_value(entry);
        if ([safe isKindOfClass:[NSDictionary class]]) {
            [matched addObject:safe];
        }
    }
    return matched;
}

static BOOL read_session_bool_prop(VTSessionRef session, CFStringRef key, BOOL *outOK) {
    if (outOK) *outOK = NO;
    if (!session || !key) return NO;
    CFTypeRef val = NULL;
    OSStatus st = VTSessionCopyProperty(session, key, kCFAllocatorDefault, &val);
    if (st != noErr || !val) {
        if (val) CFRelease(val);
        return NO;
    }
    BOOL result = NO;
    if (CFGetTypeID(val) == CFBooleanGetTypeID()) {
        result = CFBooleanGetValue((CFBooleanRef)val);
        if (outOK) *outOK = YES;
    }
    CFRelease(val);
    return result;
}

static BOOL sample_buffer_is_keyframe(CMSampleBufferRef sb) {
    CFArrayRef atts = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    if (!atts || CFArrayGetCount(atts) == 0) return YES;
    CFDictionaryRef first = (CFDictionaryRef)CFArrayGetValueAtIndex(atts, 0);
    if (!first) return YES;
    CFBooleanRef notSync = (CFBooleanRef)CFDictionaryGetValue(first, kCMSampleAttachmentKey_NotSync);
    if (!notSync) return YES;
    return !CFBooleanGetValue(notSync);
}

static void encode_output_cb(void *refcon, void *frameRefcon, OSStatus status,
                             VTEncodeInfoFlags infoFlags, CMSampleBufferRef sampleBuffer) {
    (void)frameRefcon;
    EncodeCollector *col = (__bridge EncodeCollector *)refcon;
    @synchronized(col) {
        if (status != noErr) {
            col.errors += 1;
            return;
        }
        if (infoFlags & kVTEncodeInfo_FrameDropped) {
            col.droppedFrames += 1;
        }
        if (!sampleBuffer || !CMSampleBufferDataIsReady(sampleBuffer)) {
            return;
        }
        size_t sz = CMSampleBufferGetTotalSampleSize(sampleBuffer);
        BOOL isKey = sample_buffer_is_keyframe(sampleBuffer);
        CFRetain(sampleBuffer);
        EncodedPacket *pkt = [[EncodedPacket alloc] init];
        pkt.sampleBuffer = sampleBuffer;
        pkt.byteSize = sz;
        pkt.isKeyframe = isKey;
        [col.packets addObject:pkt];
        col.totalBytes += sz;
        if (isKey) {
            col.keyframeCount += 1;
            if (sz > col.maxKeyframeBytes) {
                col.maxKeyframeBytes = sz;
            }
        }
    }
}

static void decode_output_cb(void *refcon, void *frameRefcon, OSStatus status,
                             VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                             CMTime pts, CMTime duration) {
    (void)frameRefcon; (void)infoFlags; (void)imageBuffer; (void)pts; (void)duration;
    DecodeCollector *col = (__bridge DecodeCollector *)refcon;
    if (status != noErr) {
        atomic_fetch_add_explicit(&col->errors, 1, memory_order_relaxed);
        return;
    }
    atomic_fetch_add_explicit(&col->decodedFrames, 1, memory_order_relaxed);
}

static void fill_test_pixel_buffer(CVPixelBufferRef pb, int frameIdx) {
    CVPixelBufferLockBaseAddress(pb, 0);
    size_t w = CVPixelBufferGetWidth(pb);
    size_t h = CVPixelBufferGetHeight(pb);
    uint8_t *yBase = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *uvBase = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    uint8_t phase = (uint8_t)(frameIdx * 11);

    for (size_t y = 0; y < h; y++) {
        uint8_t *row = yBase + y * yStride;
        uint8_t v = (uint8_t)(((y * 2) + phase) & 0xFF);
        /* Deterministic horizontal stripes + moving bar so IDR frames are non-trivial. */
        memset(row, v, w);
        size_t barX = ((size_t)frameIdx * 97U + y) % (w > 64 ? w - 64 : 1);
        size_t barLen = w > 64 ? 64 : w;
        memset(row + barX, (uint8_t)(v ^ 0xA5), barLen);
    }
    size_t uvH = h / 2;
    for (size_t y = 0; y < uvH; y++) {
        uint8_t *row = uvBase + y * uvStride;
        uint8_t uVal = (uint8_t)(64 + ((y + frameIdx * 7) & 0x7F));
        uint8_t vVal = (uint8_t)(192 - ((y + frameIdx * 5) & 0x7F));
        for (size_t x = 0; x + 1 < w; x += 2) {
            row[x] = uVal;
            row[x + 1] = vVal;
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
}

static CodecStats *run_codec_roundtrip(NSString *name, CMVideoCodecType codec, const vt_config_t *cfg) {
    CodecStats *st = [[CodecStats alloc] init];
    st.name = name;

    st.matchedEncoders = list_encoders_for_codec(codec);

    EncodeCollector *encCol = [[EncodeCollector alloc] init];
    VTCompressionSessionRef enc = NULL;
    NSMutableDictionary *encSpec = [NSMutableDictionary dictionary];
    if (!cfg->no_hw_spec) {
        encSpec[(id)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder] = @YES;
    }
    if (cfg->require_hw) {
        encSpec[(id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder] = @YES;
    }
    if (cfg->encoder_id && cfg->encoder_id[0] != '\0') {
        encSpec[(id)kVTVideoEncoderSpecification_EncoderID] = [NSString stringWithUTF8String:cfg->encoder_id];
    }
    OSStatus err = VTCompressionSessionCreate(
        kCFAllocatorDefault, cfg->width, cfg->height, codec,
        (__bridge CFDictionaryRef)encSpec, NULL, kCFAllocatorDefault,
        encode_output_cb, (__bridge void *)encCol, &enc);
    st.encodeStatus = err;
    if (err != noErr || !enc) {
        if (enc) CFRelease(enc);
        st.encodeOK = NO;
        return st;
    }

    BOOL encHwPropOK = NO;
    st.hwEncoderUsed = read_session_bool_prop(
        enc, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, &encHwPropOK);
    st.hwEncoderPropOK = encHwPropOK;
    st.encoderID = read_session_string_prop(enc, kVTCompressionPropertyKey_EncoderID);
    st.encoderProps = copy_encoder_diagnostics(enc);

    int64_t bitrateBps = (int64_t)cfg->bitrate_mbps * 1000LL * 1000LL;
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_RealTime, kCFBooleanFalse);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFNumberRef)@(cfg->fps));
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFNumberRef)@(cfg->gop));
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_AverageBitRate, (__bridge CFNumberRef)@(bitrateBps));
    VTCompressionSessionPrepareToEncodeFrames(enc);

    NSDictionary *pbAttrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (id)kCVPixelBufferWidthKey: @(cfg->width),
        (id)kCVPixelBufferHeightKey: @(cfg->height),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(enc);
    uint64_t encT0 = monotonic_ns();

    for (int i = 0; i < cfg->frames; i++) {
        CVPixelBufferRef pb = NULL;
        CVReturn cvr = kCVReturnError;
        if (pool) {
            cvr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
        }
        if (cvr != kCVReturnSuccess || !pb) {
            cvr = CVPixelBufferCreate(kCFAllocatorDefault, (size_t)cfg->width, (size_t)cfg->height,
                                      kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                      (__bridge CFDictionaryRef)pbAttrs, &pb);
        }
        if (cvr != kCVReturnSuccess || !pb) {
            @synchronized(encCol) { encCol.errors += 1; }
            continue;
        }
        fill_test_pixel_buffer(pb, i);
        CMTime pts = CMTimeMake(i, cfg->fps);
        CMTime dur = CMTimeMake(1, cfg->fps);
        NSDictionary *frameProps = (i % cfg->gop == 0)
            ? @{ (id)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES }
            : nil;
        OSStatus er = VTCompressionSessionEncodeFrame(
            enc, pb, pts, dur, (__bridge CFDictionaryRef)frameProps, NULL, NULL);
        CVPixelBufferRelease(pb);
        if (er != noErr) {
            @synchronized(encCol) { encCol.errors += 1; }
            st.encodeStatus = er;
        }
    }
    OSStatus finErr = VTCompressionSessionCompleteFrames(enc, kCMTimeInvalid);
    uint64_t encT1 = monotonic_ns();
    if (finErr != noErr && st.encodeStatus == noErr) {
        st.encodeStatus = finErr;
    }
    BOOL postEncHwPropOK = NO;
    BOOL postEncHwUsed = read_session_bool_prop(
        enc, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, &postEncHwPropOK);
    if (postEncHwPropOK) {
        st.hwEncoderPropOK = YES;
        st.hwEncoderUsed = postEncHwUsed;
    }
    NSString *postEncID = read_session_string_prop(enc, kVTCompressionPropertyKey_EncoderID);
    if (postEncID) st.encoderID = postEncID;
    NSDictionary *postProps = copy_encoder_diagnostics(enc);
    if (postProps.count > 0) st.encoderProps = postProps;
    VTCompressionSessionInvalidate(enc);
    CFRelease(enc);

    st.encodedFrames = (NSInteger)encCol.packets.count;
    st.droppedFrames = encCol.droppedFrames;
    st.encodeErrors = encCol.errors;
    st.keyframeCount = encCol.keyframeCount;
    st.maxKeyframeBytes = encCol.maxKeyframeBytes;
    st.totalEncodedBytes = encCol.totalBytes;
    st.encodeSeconds = (double)(encT1 - encT0) / 1e9;
    st.encodeFps = st.encodeSeconds > 0.0 ? (double)st.encodedFrames / st.encodeSeconds : 0.0;
    st.encodeOK = (st.encodeStatus == noErr && st.encodeErrors == 0 &&
                   st.droppedFrames == 0 && st.encodedFrames > 0);

    if (encCol.packets.count == 0) {
        return st;
    }

    /* Decode round-trip */
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(encCol.packets[0].sampleBuffer);
    if (!fmt) {
        st.decodeOK = NO;
        st.decodeStatus = kCMFormatDescriptionError_InvalidParameter;
        return st;
    }

    DecodeCollector *decCol = [[DecodeCollector alloc] init];
    VTDecompressionOutputCallbackRecord decCB = {
        .decompressionOutputCallback = decode_output_cb,
        .decompressionOutputRefCon = (__bridge void *)decCol
    };
    NSDictionary *destAttrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    NSDictionary *decSpec = cfg->no_hw_spec
        ? nil
        : @{ (id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES };
    VTDecompressionSessionRef dec = NULL;
    OSStatus derr = VTDecompressionSessionCreate(
        kCFAllocatorDefault, fmt, (__bridge CFDictionaryRef)decSpec, (__bridge CFDictionaryRef)destAttrs, &decCB, &dec);
    st.decodeStatus = derr;
    if (derr != noErr || !dec) {
        if (dec) CFRelease(dec);
        st.decodeOK = NO;
        return st;
    }

    BOOL decHwPropOK = NO;
    st.hwDecoderUsed = read_session_bool_prop(
        dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, &decHwPropOK);
    st.hwDecoderPropOK = decHwPropOK;

    uint64_t decT0 = monotonic_ns();
    for (EncodedPacket *pkt in encCol.packets) {
        VTDecodeInfoFlags flagsOut = 0;
        OSStatus dr = VTDecompressionSessionDecodeFrame(dec, pkt.sampleBuffer, 0, NULL, &flagsOut);
        if (dr != noErr) {
            atomic_fetch_add_explicit(&decCol->errors, 1, memory_order_relaxed);
            st.decodeStatus = dr;
        }
    }
    OSStatus werr = VTDecompressionSessionWaitForAsynchronousFrames(dec);
    uint64_t decT1 = monotonic_ns();
    if (werr != noErr && st.decodeStatus == noErr) {
        st.decodeStatus = werr;
    }
    BOOL postDecHwPropOK = NO;
    BOOL postDecHwUsed = read_session_bool_prop(
        dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, &postDecHwPropOK);
    if (postDecHwPropOK) {
        st.hwDecoderPropOK = YES;
        st.hwDecoderUsed = postDecHwUsed;
    }
    VTDecompressionSessionInvalidate(dec);
    CFRelease(dec);

    st.decodedFrames = atomic_load_explicit(&decCol->decodedFrames, memory_order_relaxed);
    st.decodeErrors = atomic_load_explicit(&decCol->errors, memory_order_relaxed);
    st.decodeSeconds = (double)(decT1 - decT0) / 1e9;
    st.decodeFps = st.decodeSeconds > 0.0 ? (double)st.decodedFrames / st.decodeSeconds : 0.0;
    st.decodeOK = (st.decodeStatus == noErr && st.decodeErrors == 0 && st.decodedFrames > 0);
    return st;
}

static NSDictionary *probe_hw_decoder(NSString *label, CMVideoCodecType codec, const char *atomKey,
                                      const uint8_t *atomBytes, size_t atomLen, int width, int height,
                                      int noHwSpec) {
    BOOL hwSupported = VTIsHardwareDecodeSupported(codec);
    NSMutableDictionary *info = [@{
        @"codec": label,
        @"hw_decode_supported": @(hwSupported),
        @"session_attempted": @NO,
        @"session_ok": @NO,
        @"session_status": @(0),
        @"hw_decoder_used": @NO,
        @"hw_decoder_prop_ok": @NO
    } mutableCopy];

    NSData *extData = [NSData dataWithBytes:atomBytes length:atomLen];
    NSDictionary *extAtoms = @{ [NSString stringWithUTF8String:atomKey]: extData };
    NSDictionary *exts = @{ (id)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms: extAtoms };
    CMVideoFormatDescriptionRef fmt = NULL;
    OSStatus ferr = CMVideoFormatDescriptionCreate(
        kCFAllocatorDefault, codec, width, height, (__bridge CFDictionaryRef)exts, &fmt);
    info[@"format_desc_status"] = @(ferr);
    if (ferr != noErr || !fmt) {
        return info;
    }

    info[@"session_attempted"] = @YES;
    DecodeCollector *decCol = [[DecodeCollector alloc] init];
    VTDecompressionOutputCallbackRecord decCB = {
        .decompressionOutputCallback = decode_output_cb,
        .decompressionOutputRefCon = (__bridge void *)decCol
    };
    NSDictionary *decSpec = noHwSpec
        ? nil
        : @{ (id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES };
    NSDictionary *destAttrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    VTDecompressionSessionRef dec = NULL;
    OSStatus derr = VTDecompressionSessionCreate(
        kCFAllocatorDefault, fmt, (__bridge CFDictionaryRef)decSpec, (__bridge CFDictionaryRef)destAttrs, &decCB, &dec);
    info[@"session_status"] = @(derr);
    if (derr == noErr && dec) {
        info[@"session_ok"] = @YES;
        BOOL propOK = NO;
        BOOL hwUsed = read_session_bool_prop(
            dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, &propOK);
        info[@"hw_decoder_used"] = @(hwUsed);
        info[@"hw_decoder_prop_ok"] = @(propOK);
        VTDecompressionSessionInvalidate(dec);
        CFRelease(dec);
    } else if (dec) {
        CFRelease(dec);
    }
    CFRelease(fmt);
    return info;
}

@interface CeilingCollector : NSObject {
@public
    _Atomic NSInteger decodedFrames;
    _Atomic NSInteger droppedFrames;
    _Atomic NSInteger errors;
    _Atomic int32_t firstCbError;
    _Atomic uint8_t surfaceInspected;
    _Atomic uint8_t *slotSignaled;
}
@property (nonatomic, assign) NSInteger totalExpected;
@property (nonatomic, assign) NSInteger warmupFrames;
@property (nonatomic, assign) uint64_t *submitNs;
@property (nonatomic, assign) uint64_t *completeNs;
@property (nonatomic, strong) dispatch_semaphore_t inflightSem;
@property (nonatomic, assign) OSType surfaceFormat;
@property (nonatomic, assign) size_t surfacePlanes;
@property (nonatomic, assign) size_t surfaceP0Stride;
@property (nonatomic, assign) size_t surfaceP0Align;
@property (nonatomic, assign) size_t surfaceUvOffset;
@property (nonatomic, assign) BOOL hasIOSurface;
@end

@implementation CeilingCollector
@end

static void ceiling_release_slot(CeilingCollector *col, NSInteger idx) {
    if (!col || !col->slotSignaled || !col.inflightSem) return;
    if (idx >= 0 && idx < col.totalExpected) {
        if (atomic_exchange_explicit(&col->slotSignaled[idx], 1, memory_order_acq_rel) == 0) {
            dispatch_semaphore_signal(col.inflightSem);
        }
    }
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static double percentile_sorted(const double *vals, size_t n, double p) {
    if (!vals || n == 0) return 0.0;
    size_t idx = (size_t)((double)(n - 1) * p + 0.5);
    if (idx >= n) idx = n - 1;
    return vals[idx];
}

static void fill_test_pixel_buffer_x420(CVPixelBufferRef pb, int frameIdx) {
    CVPixelBufferLockBaseAddress(pb, 0);
    size_t w = CVPixelBufferGetWidth(pb);
    size_t h = CVPixelBufferGetHeight(pb);
    uint16_t *yBase = (uint16_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t yStrideBytes = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint16_t *uvBase = (uint16_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t uvStrideBytes = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    uint16_t phase = (uint16_t)((frameIdx * 29) & 0x1FF);

    for (size_t y = 0; y < h; y++) {
        uint16_t *row = (uint16_t *)((uint8_t *)yBase + y * yStrideBytes);
        uint16_t y10 = (uint16_t)(64 + ((y * 3 + phase) % 876));
        uint16_t yVal = (uint16_t)(y10 << 6);
        size_t barX = ((size_t)frameIdx * 97U + y) % (w > 64 ? w - 64 : 1);
        size_t barEnd = barX + (w > 64 ? 64 : w);
        for (size_t x = 0; x < w; x++) {
            row[x] = (x >= barX && x < barEnd) ? (uint16_t)((y10 ^ 0x155) << 6) : yVal;
        }
    }
    size_t uvH = h / 2;
    for (size_t y = 0; y < uvH; y++) {
        uint16_t *row = (uint16_t *)((uint8_t *)uvBase + y * uvStrideBytes);
        uint16_t uVal = (uint16_t)((256 + ((y + frameIdx * 13) & 0x1FF)) << 6);
        uint16_t vVal = (uint16_t)((768 - ((y + frameIdx * 11) & 0x1FF)) << 6);
        for (size_t x = 0; x + 1 < w; x += 2) {
            row[x] = uVal;
            row[x + 1] = vVal;
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
}

static void ceiling_output_cb(void *refcon, void *frameRefcon, OSStatus status,
                              VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                              CMTime pts, CMTime duration) {
    (void)pts; (void)duration;
    uint64_t now = monotonic_ns();
    CeilingCollector *col = (__bridge CeilingCollector *)refcon;
    NSInteger idx = (NSInteger)(uintptr_t)frameRefcon;
    if (status != noErr) {
        int32_t expected = 0;
        atomic_compare_exchange_strong_explicit(&col->firstCbError, &expected, (int32_t)status,
                                                memory_order_relaxed, memory_order_relaxed);
        atomic_fetch_add_explicit(&col->errors, 1, memory_order_relaxed);
        ceiling_release_slot(col, idx);
        return;
    }
    if (infoFlags & kVTDecodeInfo_FrameDropped) {
        atomic_fetch_add_explicit(&col->droppedFrames, 1, memory_order_relaxed);
    }
    if (idx >= 0 && idx < col.totalExpected && col.completeNs) {
        col.completeNs[idx] = now;
    }
    if (idx >= col.warmupFrames && imageBuffer &&
        atomic_exchange_explicit(&col->surfaceInspected, 1, memory_order_acq_rel) == 0) {
        IOSurfaceRef surf = CVPixelBufferGetIOSurface(imageBuffer);
        if (surf) {
            col.hasIOSurface = YES;
            col.surfaceFormat = IOSurfaceGetPixelFormat(surf);
            col.surfacePlanes = IOSurfaceGetPlaneCount(surf);
            if (col.surfacePlanes >= 2) {
                col.surfaceP0Stride = IOSurfaceGetBytesPerRowOfPlane(surf, 0);
                if (IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess) {
                    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
                    uint8_t *p0 = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, 0);
                    uint8_t *p1 = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, 1);
                    if (p0 && base) col.surfaceP0Align = ((size_t)(p0 - base)) & 4095u;
                    if (p0 && p1 && p1 > p0) col.surfaceUvOffset = (size_t)(p1 - p0);
                    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
                }
            }
        } else {
            col.hasIOSurface = NO;
            col.surfaceFormat = CVPixelBufferGetPixelFormatType(imageBuffer);
        }
    }
    atomic_fetch_add_explicit(&col->decodedFrames, 1, memory_order_relaxed);
    ceiling_release_slot(col, idx);
}

static NSString *fourcc_string(OSType fc) {
    char s[5] = {
        (char)((fc >> 24) & 0xFF), (char)((fc >> 16) & 0xFF),
        (char)((fc >> 8) & 0xFF), (char)(fc & 0xFF), '\0'
    };
    return [NSString stringWithUTF8String:s];
}

static NSDictionary *run_decode_ceiling(const vt_config_t *cfg, NSDictionary *vtpvBefore,
                                        NSDictionary **outMid, BOOL *outOK) {
    const int width = cfg->width;
    const int height = cfg->height;
    const int fps = 120;
    const int encFps = 30;
    const int total = cfg->ceiling_frames;
    const int warmup = cfg->ceiling_warmup < total ? cfg->ceiling_warmup : (total - 1);
    const int measured = total - warmup;
    const int maxInflight = cfg->ceiling_inflight > 0 ? cfg->ceiling_inflight : 6;
    const int tenBit = cfg->ceiling_10bit ? 1 : 0;
    const int gopMax = (cfg->gop > 0 && cfg->gop <= 30) ? cfg->gop : 15;
    const int gopLen = total < gopMax ? total : gopMax;
    NSString *modeName = [NSString stringWithFormat:@"%dx%d@120-hevc-%s",
                          width, height, tenBit ? "10bit" : "8bit"];
    NSString *gopEncoderID = (cfg->encoder_id && cfg->encoder_id[0] != '\0')
        ? [NSString stringWithUTF8String:cfg->encoder_id]
        : @"com.apple.videotoolbox.videoencoder.hevc.vcp";
    if (outOK) *outOK = NO;

    /* Step 1: Pre-encode a closed GOP at nominal 30 fps (SW HEVC encoder by default so 4K
     * succeeds without hitting Iris 3.0's 4K120 encode cap), then re-time decode to 120 fps. */
    EncodeCollector *encCol = [[EncodeCollector alloc] init];
    VTCompressionSessionRef enc = NULL;
    NSMutableDictionary *encSpec = [NSMutableDictionary dictionary];
    encSpec[(id)kVTVideoEncoderSpecification_EncoderID] = gopEncoderID;
    OSStatus err = VTCompressionSessionCreate(
        kCFAllocatorDefault, width, height, kCMVideoCodecType_HEVC,
        encSpec.count ? (__bridge CFDictionaryRef)encSpec : NULL, NULL, kCFAllocatorDefault,
        encode_output_cb, (__bridge void *)encCol, &enc);
    if (err != noErr || !enc) {
        if (enc) CFRelease(enc);
        return @{
            @"mode": modeName, @"ok": @NO, @"stage": @"encode_create",
            @"status": @(err), @"gop_encoder_id": gopEncoderID,
            @"frames": @(total), @"warmup": @(warmup), @"measured": @(measured)
        };
    }

    int64_t bitrateBps = (int64_t)cfg->bitrate_mbps * 1000LL * 1000LL;
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_RealTime, kCFBooleanFalse);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFNumberRef)@(encFps));
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFNumberRef)@(gopLen));
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_AverageBitRate, (__bridge CFNumberRef)@(bitrateBps));
    if (tenBit) {
        VTSessionSetProperty(enc, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main10_AutoLevel);
    }
    VTCompressionSessionPrepareToEncodeFrames(enc);

    OSType encPixFmt = tenBit
        ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
        : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    NSDictionary *encPbAttrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(encPixFmt),
        (id)kCVPixelBufferWidthKey: @(width),
        (id)kCVPixelBufferHeightKey: @(height),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(enc);
    uint64_t encT0 = monotonic_ns();
    for (int i = 0; i < gopLen; i++) {
        CVPixelBufferRef pb = NULL;
        CVReturn cvr = (!tenBit && pool)
            ? CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb)
            : kCVReturnError;
        if (cvr != kCVReturnSuccess || !pb) {
            cvr = CVPixelBufferCreate(kCFAllocatorDefault, (size_t)width, (size_t)height,
                                      encPixFmt, (__bridge CFDictionaryRef)encPbAttrs, &pb);
        }
        if (cvr != kCVReturnSuccess || !pb) {
            @synchronized(encCol) { encCol.errors += 1; }
            continue;
        }
        if (tenBit) fill_test_pixel_buffer_x420(pb, i);
        else fill_test_pixel_buffer(pb, i);
        CMTime pts = CMTimeMake(i, encFps);
        CMTime dur = CMTimeMake(1, encFps);
        NSDictionary *fProps = (i == 0)
            ? @{ (id)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES }
            : nil;
        OSStatus er = VTCompressionSessionEncodeFrame(
            enc, pb, pts, dur, (__bridge CFDictionaryRef)fProps, NULL, NULL);
        CVPixelBufferRelease(pb);
        if (er != noErr) {
            @synchronized(encCol) { encCol.errors += 1; }
        }
    }
    OSStatus finErr = VTCompressionSessionCompleteFrames(enc, kCMTimeInvalid);
    uint64_t encT1 = monotonic_ns();
    VTCompressionSessionInvalidate(enc);
    CFRelease(enc);

    if (finErr != noErr || encCol.errors > 0 || encCol.packets.count == 0) {
        return @{
            @"mode": modeName, @"ok": @NO, @"stage": @"encode_gop",
            @"status": @(finErr), @"gop_encoded": @(encCol.packets.count),
            @"encode_errors": @(encCol.errors)
        };
    }

    NSArray<EncodedPacket *> *gop = encCol.packets;
    const NSUInteger gopCount = gop.count;
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(gop[0].sampleBuffer);
    if (!fmt) {
        return @{ @"mode": modeName, @"ok": @NO, @"stage": @"format_desc" };
    }

    /* Step 2: Create HW decode session with Dpba-aligned IOSurface destination attributes
     * (must include ExtendedPixelsBottom to match VideoDirectAttributes.h uvOffset/rawBytes). */
    uint64_t *submitNs = (uint64_t *)calloc((size_t)total, sizeof(uint64_t));
    uint64_t *completeNs = (uint64_t *)calloc((size_t)total, sizeof(uint64_t));
    _Atomic uint8_t *slotSignaled = (_Atomic uint8_t *)calloc((size_t)total, sizeof(_Atomic uint8_t));
    if (!submitNs || !completeNs || !slotSignaled) {
        free(submitNs); free(completeNs); free(slotSignaled);
        return @{ @"mode": modeName, @"ok": @NO, @"stage": @"alloc" };
    }

    CeilingCollector *col = [[CeilingCollector alloc] init];
    col.totalExpected = total;
    col.warmupFrames = warmup;
    col.submitNs = submitNs;
    col.completeNs = completeNs;
    col->slotSignaled = slotSignaled;
    col.inflightSem = dispatch_semaphore_create(maxInflight);

    VTDecompressionOutputCallbackRecord decCB = {
        .decompressionOutputCallback = ceiling_output_cb,
        .decompressionOutputRefCon = (__bridge void *)col
    };
    OSType decPixFmt = tenBit
        ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
        : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    int rowAlign = tenBit ? 256 : 128;
    int extBottom = ((height + 31) & ~31) - height;
    NSMutableDictionary *destAttrs = [@{
        (id)kCVPixelBufferPixelFormatTypeKey: @(decPixFmt),
        (id)kCVPixelBufferBytesPerRowAlignmentKey: @(rowAlign),
        (id)kCVPixelBufferPlaneAlignmentKey: @(4096),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    } mutableCopy];
    if (extBottom > 0) {
        destAttrs[(id)kCVPixelBufferExtendedPixelsBottomKey] = @(extBottom);
    }
    NSDictionary *decSpec = cfg->no_hw_spec
        ? nil
        : @{ (id)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES };
    VTDecompressionSessionRef dec = NULL;
    OSStatus derr = VTDecompressionSessionCreate(
        kCFAllocatorDefault, fmt, (__bridge CFDictionaryRef)decSpec,
        (__bridge CFDictionaryRef)destAttrs, &decCB, &dec);
    if (derr != noErr || !dec) {
        if (dec) CFRelease(dec);
        free(slotSignaled); free(submitNs); free(completeNs);
        return @{
            @"mode": modeName, @"ok": @NO, @"stage": @"decode_create",
            @"status": @(derr)
        };
    }

    BOOL decHwPropOK = NO;
    BOOL decHwUsed = read_session_bool_prop(
        dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, &decHwPropOK);

    /* Step 3: Decode total frames continuously looping the pre-encoded IDR-aligned GOP,
     * paced by inflightSem so we saturate prefetch=6 without overflowing Credits=8. */
    const int midIdx = warmup + measured / 2;
    NSDictionary *vtpvMid = nil;
    OSStatus decodeStatus = noErr;
    OSStatus firstSyncError = noErr;
    NSInteger syncErrors = 0;
    NSInteger syncDrops = 0;
    int submittedCount = 0;
    VTDecodeFrameFlags decFlags = kVTDecodeFrame_EnableAsynchronousDecompression;

    for (int i = 0; i < total; i++) {
        if (dispatch_semaphore_wait(col.inflightSem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC)) != 0) {
            syncErrors += 1;
            if (firstSyncError == noErr) firstSyncError = -12911;
            if (decodeStatus == noErr) decodeStatus = -12911;
            break;
        }
        submittedCount = i + 1;
        EncodedPacket *src = gop[(NSUInteger)i % gopCount];
        CMSampleTimingInfo timing = {
            .duration = CMTimeMake(1, fps),
            .presentationTimeStamp = CMTimeMake(i, fps),
            .decodeTimeStamp = CMTimeMake(i, fps)
        };
        CMSampleBufferRef sb = NULL;
        OSStatus cr = CMSampleBufferCreateCopyWithNewTiming(
            kCFAllocatorDefault, src.sampleBuffer, 1, &timing, &sb);
        if (cr != noErr || !sb) {
            syncErrors += 1;
            if (firstSyncError == noErr) firstSyncError = cr;
            if (decodeStatus == noErr) decodeStatus = cr;
            ceiling_release_slot(col, i);
            continue;
        }
        submitNs[i] = monotonic_ns();
        VTDecodeInfoFlags flagsOut = 0;
        OSStatus dr = VTDecompressionSessionDecodeFrame(
            dec, sb, decFlags, (void *)(uintptr_t)i, &flagsOut);
        CFRelease(sb);
        if (dr != noErr) {
            syncErrors += 1;
            if (firstSyncError == noErr) firstSyncError = dr;
            if (decodeStatus == noErr) decodeStatus = dr;
            ceiling_release_slot(col, i);
        } else if (flagsOut & kVTDecodeInfo_FrameDropped) {
            syncDrops += 1;
        }
        if (i == midIdx) {
            vtpvMid = query_vtpv_counters();
        }
    }
    OSStatus werr = VTDecompressionSessionWaitForAsynchronousFrames(dec);
    if (werr != noErr && decodeStatus == noErr) decodeStatus = werr;
    NSInteger cbDecoded = atomic_load_explicit(&col->decodedFrames, memory_order_relaxed);
    NSInteger cbDrops = atomic_load_explicit(&col->droppedFrames, memory_order_relaxed);
    NSInteger cbErrors = atomic_load_explicit(&col->errors, memory_order_relaxed);
    int32_t firstCbError = atomic_load_explicit(&col->firstCbError, memory_order_relaxed);
    NSInteger totalErrors = cbErrors + syncErrors;
    NSInteger totalDrops = cbDrops + syncDrops;

    BOOL postHwPropOK = NO;
    BOOL postHwUsed = read_session_bool_prop(
        dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, &postHwPropOK);
    if (postHwPropOK) {
        decHwPropOK = YES;
        decHwUsed = postHwUsed;
    }
    if (!vtpvMid) vtpvMid = query_vtpv_counters();
    if (outMid) *outMid = vtpvMid;

    VTDecompressionSessionInvalidate(dec);
    CFRelease(dec);
    for (int j = 0; j < submittedCount; j++) {
        ceiling_release_slot(col, j);
    }

    /* Step 4: Compute steady-state FPS and p50/p95/max over indices [warmup .. total-1]. */
    uint64_t steadyT0 = (warmup > 0 && completeNs[warmup - 1] > 0)
        ? completeNs[warmup - 1]
        : submitNs[warmup];
    uint64_t steadyT1 = completeNs[total - 1];
    double steadySec = (steadyT1 > steadyT0) ? (double)(steadyT1 - steadyT0) / 1e9 : 0.0;

    double *frameMs = (double *)calloc((size_t)measured, sizeof(double));
    double *latMs = (double *)calloc((size_t)measured, sizeof(double));
    if (!frameMs || !latMs) {
        free(frameMs); free(latMs);
        col->slotSignaled = NULL;
        free(slotSignaled); free(submitNs); free(completeNs);
        return @{ @"mode": modeName, @"ok": @NO, @"stage": @"alloc_stats" };
    }
    size_t nFrame = 0, nLat = 0;
    for (int i = warmup; i < total; i++) {
        if (completeNs[i] == 0) continue;
        if (i > 0 && completeNs[i - 1] > 0 && completeNs[i] >= completeNs[i - 1]) {
            frameMs[nFrame++] = (double)(completeNs[i] - completeNs[i - 1]) / 1e6;
        } else if (submitNs[i] > 0 && completeNs[i] >= submitNs[i]) {
            frameMs[nFrame++] = (double)(completeNs[i] - submitNs[i]) / 1e6;
        }
        if (submitNs[i] > 0 && completeNs[i] >= submitNs[i]) {
            latMs[nLat++] = (double)(completeNs[i] - submitNs[i]) / 1e6;
        }
    }
    qsort(frameMs, nFrame, sizeof(double), cmp_double);
    qsort(latMs, nLat, sizeof(double), cmp_double);

    double steadyFps = (steadySec > 0.0) ? (double)nFrame / steadySec : 0.0;
    double fP50 = percentile_sorted(frameMs, nFrame, 0.50);
    double fP95 = percentile_sorted(frameMs, nFrame, 0.95);
    double fMax = nFrame ? frameMs[nFrame - 1] : 0.0;
    double lP50 = percentile_sorted(latMs, nLat, 0.50);
    double lP95 = percentile_sorted(latMs, nLat, 0.95);
    double lMax = nLat ? latMs[nLat - 1] : 0.0;

    free(frameMs);
    free(latMs);
    col->slotSignaled = NULL;
    free(slotSignaled);
    free(submitNs);
    free(completeNs);

    NSDictionary *vtpvAfter = query_vtpv_counters();
    long long zcHitsDelta = counter_delta(vtpvBefore, vtpvAfter, @"piano-video-vt-zc-hits");
    long long zcMissesDelta = counter_delta(vtpvBefore, vtpvAfter, @"piano-video-vt-zc-misses");
    long long vtpvDropDelta = counter_delta(vtpvBefore, vtpvAfter, @"piano-video-vt-dropped");
    long long vtpvErrDelta = counter_delta(vtpvBefore, vtpvAfter, @"piano-video-vt-errors");
    id oppMid = vtpvMid[@"piano-video-vt-opp-mhz"];
    id oppAfter = vtpvAfter[@"piano-video-vt-opp-mhz"];
    id oppVal = ([oppMid isKindOfClass:[NSNumber class]] && [oppMid intValue] > 0) ? oppMid : oppAfter;
    id ackUsVal = vtpvAfter[@"piano-video-vt-avg-ack-us"];
    id ackMsVal = vtpvAfter[@"piano-video-vt-avg-ack-ms"];
    id prefetchVal = vtpvMid[@"piano-video-vt-prefetch-depth"] ?: vtpvAfter[@"piano-video-vt-prefetch-depth"];

    BOOL ok = (decodeStatus == noErr && totalErrors == 0 && totalDrops == 0 &&
               cbDecoded == total && vtpvErrDelta == 0);
    if (outOK) *outOK = ok;

    NSMutableDictionary *res = [@{
        @"mode": modeName,
        @"ok": @(ok),
        @"width": @(width),
        @"height": @(height),
        @"fps_metadata": @(fps),
        @"gop_encode_fps": @(encFps),
        @"gop_encoder_id": gopEncoderID,
        @"ceiling_inflight": @(maxInflight),
        @"ten_bit": @(tenBit != 0),
        @"gop_frames": @(gopCount),
        @"gop_encode_seconds": @((double)(encT1 - encT0) / 1e9),
        @"hw_decoder_used": @(decHwUsed),
        @"hw_decoder_prop_ok": @(decHwPropOK),
        @"decode_status": @(decodeStatus),
        @"first_sync_error": @(firstSyncError),
        @"first_cb_error": @(firstCbError),
        @"frames_requested": @(total),
        @"warmup_frames": @(warmup),
        @"measured_frames": @(nFrame),
        @"decoded_frames": @(cbDecoded),
        @"dropped_frames": @(totalDrops),
        @"decode_errors": @(totalErrors),
        @"vtpv_dropped_delta": @(vtpvDropDelta),
        @"vtpv_errors_delta": @(vtpvErrDelta),
        @"steady_seconds": @(steadySec),
        @"steady_fps": @(steadyFps),
        @"frame_p50_ms": @(fP50),
        @"frame_p95_ms": @(fP95),
        @"frame_max_ms": @(fMax),
        @"latency_p50_ms": @(lP50),
        @"latency_p95_ms": @(lP95),
        @"latency_max_ms": @(lMax),
        @"zc_hits_delta": @(zcHitsDelta),
        @"zc_misses_delta": @(zcMissesDelta),
        @"surface_is_iosurface": @(col.hasIOSurface),
        @"surface_format": fourcc_string(col.surfaceFormat),
        @"surface_planes": @(col.surfacePlanes),
        @"surface_p0_stride": @(col.surfaceP0Stride),
        @"surface_p0_align_mod_4k": @(col.surfaceP0Align),
        @"surface_uv_offset": @(col.surfaceUvOffset)
    } mutableCopy];
    if (oppVal) res[@"opp_mhz"] = oppVal;
    if (ackUsVal) res[@"avg_ack_us"] = ackUsVal;
    if (ackMsVal) res[@"avg_ack_ms"] = ackMsVal;
    if (prefetchVal) res[@"prefetch_depth"] = prefetchVal;
    return res;
}

static NSDictionary *codec_stats_to_dict(CodecStats *s) {
    return @{
        @"codec": s.name ?: @"",
        @"encode_ok": @(s.encodeOK),
        @"hw_encoder_used": @(s.hwEncoderUsed),
        @"hw_encoder_prop_ok": @(s.hwEncoderPropOK),
        @"encoder_id": s.encoderID ?: @"",
        @"matched_encoders": s.matchedEncoders ?: @[],
        @"encoder_props": s.encoderProps ?: @{},
        @"encode_status": @(s.encodeStatus),
        @"encoded_frames": @(s.encodedFrames),
        @"dropped_frames": @(s.droppedFrames),
        @"encode_errors": @(s.encodeErrors),
        @"keyframe_count": @(s.keyframeCount),
        @"max_keyframe_bytes": @(s.maxKeyframeBytes),
        @"total_encoded_bytes": @(s.totalEncodedBytes),
        @"encode_seconds": @(s.encodeSeconds),
        @"encode_fps": @(s.encodeFps),
        @"decode_ok": @(s.decodeOK),
        @"hw_decoder_used": @(s.hwDecoderUsed),
        @"hw_decoder_prop_ok": @(s.hwDecoderPropOK),
        @"decode_status": @(s.decodeStatus),
        @"decoded_frames": @(s.decodedFrames),
        @"decode_errors": @(s.decodeErrors),
        @"decode_seconds": @(s.decodeSeconds),
        @"decode_fps": @(s.decodeFps)
    };
}

int main(int argc, char **argv) {
    @autoreleasepool {
        vt_config_t cfg;
        int parse_rc = parse_args(argc, argv, &cfg);
        if (parse_rc != 0) {
            return parse_rc == 1 ? 0 : parse_rc;
        }

        NSDictionary *vtpvBefore = query_vtpv_counters();
        NSDictionary *pvBefore = query_pianovideo_counters();
        NSMutableArray<CodecStats *> *results = [NSMutableArray array];
        BOOL allOK = YES;

        if (cfg.decode_ceiling) {
            NSDictionary *vtpvMid = nil;
            BOOL ceilOK = NO;
            NSDictionary *ceil = run_decode_ceiling(&cfg, vtpvBefore, &vtpvMid, &ceilOK);
            NSDictionary *vtpvAfter = query_vtpv_counters();
            NSDictionary *pvAfter = query_pianovideo_counters();
            NSDictionary *vtpvDelta = compute_vtpv_delta(vtpvBefore, vtpvAfter);
            NSDictionary *report = @{
                @"tool": @"video-vt-bench",
                @"mode": @"decode-ceiling",
                @"all_ok": @(ceilOK),
                @"ceiling": ceil,
                @"vtpv_delta": vtpvDelta,
                @"vtpv_before": vtpvBefore,
                @"vtpv_mid": vtpvMid ?: @{},
                @"vtpv_after": vtpvAfter,
                @"pianovideo_before": pvBefore,
                @"pianovideo_after": pvAfter
            };
            NSError *jerr = nil;
            NSData *jdata = [NSJSONSerialization dataWithJSONObject:report
                                                          options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                            error:&jerr];
            NSString *jstr = jdata ? [[NSString alloc] initWithData:jdata encoding:NSUTF8StringEncoding] : @"{}";
            if (cfg.json_only) {
                printf("%s\n", jstr.UTF8String);
            } else {
                NSString *oppStr = ceil[@"opp_mhz"] ? [ceil[@"opp_mhz"] description] : @"n/a";
                NSString *ackStr = ceil[@"avg_ack_us"] ? [ceil[@"avg_ack_us"] description] : @"n/a";
                NSString *pfStr = ceil[@"prefetch_depth"] ? [ceil[@"prefetch_depth"] description] : @"n/a";
                printf("[ceiling] mode=%s ok=%s hw=%s inflight=%d frames=%d warmup=%d measured=%d fps=%.2f "
                       "frame_ms(p50=%.2f p95=%.2f max=%.2f) lat_ms(p50=%.2f p95=%.2f max=%.2f) "
                       "zc=%lld/%lld opp_mhz=%s avg_ack_us=%s prefetch=%s dropped=%d errors=%d "
                       "err(st=%d sync=%d cb=%d) "
                       "surf(ios=%s fmt=%s planes=%lu p0_stride=%lu p0_mod4k=%lu uv_off=%lu)\n",
                       [ceil[@"mode"] ?: @"?" description].UTF8String,
                       ceilOK ? "yes" : "no",
                       [ceil[@"hw_decoder_prop_ok"] boolValue]
                           ? ([ceil[@"hw_decoder_used"] boolValue] ? "yes" : "no") : "?",
                       [ceil[@"ceiling_inflight"] intValue],
                       [ceil[@"frames_requested"] intValue],
                       [ceil[@"warmup_frames"] intValue],
                       [ceil[@"measured_frames"] intValue],
                       [ceil[@"steady_fps"] doubleValue],
                       [ceil[@"frame_p50_ms"] doubleValue],
                       [ceil[@"frame_p95_ms"] doubleValue],
                       [ceil[@"frame_max_ms"] doubleValue],
                       [ceil[@"latency_p50_ms"] doubleValue],
                       [ceil[@"latency_p95_ms"] doubleValue],
                       [ceil[@"latency_max_ms"] doubleValue],
                       [ceil[@"zc_hits_delta"] longLongValue],
                       [ceil[@"zc_misses_delta"] longLongValue],
                       oppStr.UTF8String,
                       ackStr.UTF8String,
                       pfStr.UTF8String,
                       [ceil[@"dropped_frames"] intValue],
                       [ceil[@"decode_errors"] intValue],
                       [ceil[@"decode_status"] intValue],
                       [ceil[@"first_sync_error"] intValue],
                       [ceil[@"first_cb_error"] intValue],
                       [ceil[@"surface_is_iosurface"] boolValue] ? "yes" : "no",
                       [ceil[@"surface_format"] ?: @"?" description].UTF8String,
                       (unsigned long)[ceil[@"surface_planes"] unsignedLongValue],
                       (unsigned long)[ceil[@"surface_p0_stride"] unsignedLongValue],
                       (unsigned long)[ceil[@"surface_p0_align_mod_4k"] unsignedLongValue],
                       (unsigned long)[ceil[@"surface_uv_offset"] unsignedLongValue]);
                printf("[vtpv_mid] opp_mhz=%s zc_hits=%s zc_misses=%s avg_ack_us=%s prefetch_depth=%s refused=%s\n",
                       [vtpvMid[@"piano-video-vt-opp-mhz"] ?: @"n/a" description].UTF8String,
                       [vtpvMid[@"piano-video-vt-zc-hits"] ?: @"n/a" description].UTF8String,
                       [vtpvMid[@"piano-video-vt-zc-misses"] ?: @"n/a" description].UTF8String,
                       [vtpvMid[@"piano-video-vt-avg-ack-us"] ?: @"n/a" description].UTF8String,
                       [vtpvMid[@"piano-video-vt-prefetch-depth"] ?: @"n/a" description].UTF8String,
                       [vtpvMid[@"piano-video-vt-refused"] ?: @"n/a" description].UTF8String);
                printf("[vtpv_delta] dec_frames_delta=%lld dec_frames_in_delta=%lld dec_sessions_delta=%lld "
                       "refused_delta=%lld zc_hits_delta=%lld zc_misses_delta=%lld\n",
                       [vtpvDelta[@"dec_frames_delta"] longLongValue],
                       [vtpvDelta[@"dec_frames_in_delta"] longLongValue],
                       [vtpvDelta[@"dec_sessions_delta"] longLongValue],
                       [vtpvDelta[@"refused_delta"] longLongValue],
                       [vtpvDelta[@"zc_hits_delta"] longLongValue],
                       [vtpvDelta[@"zc_misses_delta"] longLongValue]);
                printf("[vtpv_after] opp_mhz=%s zc_hits=%s zc_misses=%s avg_ack_us=%s prefetch_depth=%s refused=%s\n",
                       [vtpvAfter[@"piano-video-vt-opp-mhz"] ?: @"n/a" description].UTF8String,
                       [vtpvAfter[@"piano-video-vt-zc-hits"] ?: @"n/a" description].UTF8String,
                       [vtpvAfter[@"piano-video-vt-zc-misses"] ?: @"n/a" description].UTF8String,
                       [vtpvAfter[@"piano-video-vt-avg-ack-us"] ?: @"n/a" description].UTF8String,
                       [vtpvAfter[@"piano-video-vt-prefetch-depth"] ?: @"n/a" description].UTF8String,
                       [vtpvAfter[@"piano-video-vt-refused"] ?: @"n/a" description].UTF8String);
                printf("--- JSON ---\n%s\n", jstr.UTF8String);
            }
            return ceilOK ? 0 : 1;
        }

        if (cfg.do_h264) {
            CodecStats *s = run_codec_roundtrip(@"h264", kCMVideoCodecType_H264, &cfg);
            [results addObject:s];
            if (!s.encodeOK || !s.decodeOK) allOK = NO;
        }
        if (cfg.do_hevc) {
            CodecStats *s = run_codec_roundtrip(@"hevc", kCMVideoCodecType_HEVC, &cfg);
            [results addObject:s];
            if (!s.encodeOK || !s.decodeOK) allOK = NO;
        }

        NSMutableDictionary *extraDecoders = [NSMutableDictionary dictionary];
        if (!cfg.skip_vp9) {
            /* Register supplemental VP9/AV1 decoders per-process so macOS exposes HW decoders instead of -12906. */
            VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
            VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_AV1);
            /* Minimal valid MP4 vpcC FullBox (Profile 0, Level 5.0, 8-bit 4:2:0) and av1C (Main, Level 5.0, 8-bit 4:2:0). */
            static const uint8_t kVpcc[12] = {
                0x01, 0x00, 0x00, 0x00,
                0x00, 0x32, 0x80,
                0x01, 0x01, 0x01, 0x00, 0x00
            };
            static const uint8_t kAv1c[4] = {
                0x81, 0x0C, 0x0C, 0x00
            };
            int probeW = cfg.width > 4096 ? 3840 : cfg.width;
            int probeH = cfg.height > 2176 ? 2160 : cfg.height;
            NSDictionary *vp9Probe = probe_hw_decoder(@"vp9", kCMVideoCodecType_VP9, "vpcC",
                                                      kVpcc, sizeof(kVpcc), probeW, probeH, cfg.no_hw_spec);
            NSDictionary *av1Probe = probe_hw_decoder(@"av1", kCMVideoCodecType_AV1, "av1C",
                                                      kAv1c, sizeof(kAv1c), probeW, probeH, cfg.no_hw_spec);
            extraDecoders[@"supplemental_registered"] = @YES;
            extraDecoders[@"vp9_hw_decode"] = vp9Probe[@"hw_decode_supported"];
            extraDecoders[@"av1_hw_decode"] = av1Probe[@"hw_decode_supported"];
            extraDecoders[@"vp9_probe"] = vp9Probe;
            extraDecoders[@"av1_probe"] = av1Probe;
        }

        NSDictionary *vtpvAfter = query_vtpv_counters();
        NSDictionary *pvAfter = query_pianovideo_counters();
        NSDictionary *vtpvDelta = compute_vtpv_delta(vtpvBefore, vtpvAfter);

        NSMutableArray *jsonResults = [NSMutableArray array];
        for (CodecStats *s in results) {
            [jsonResults addObject:codec_stats_to_dict(s)];
        }
        NSDictionary *report = @{
            @"tool": @"video-vt-bench",
            @"width": @(cfg.width),
            @"height": @(cfg.height),
            @"frames_requested": @(cfg.frames),
            @"fps": @(cfg.fps),
            @"gop": @(cfg.gop),
            @"bitrate_mbps": @(cfg.bitrate_mbps),
            @"hw_spec_requested": @(!cfg.no_hw_spec),
            @"require_hw_requested": @(cfg.require_hw != 0),
            @"encoder_id_requested": cfg.encoder_id ? [NSString stringWithUTF8String:cfg.encoder_id] : @"",
            @"all_ok": @(allOK),
            @"codecs": jsonResults,
            @"extra_decoders": extraDecoders,
            @"vtpv_messages_delta": vtpvDelta[@"messages_delta"],
            @"vtpv_delta": vtpvDelta,
            @"vtpv_before": vtpvBefore,
            @"vtpv_after": vtpvAfter,
            @"pianovideo_before": pvBefore,
            @"pianovideo_after": pvAfter
        };

        NSError *jerr = nil;
        NSData *jdata = [NSJSONSerialization dataWithJSONObject:report
                                                      options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                        error:&jerr];
        NSString *jstr = jdata ? [[NSString alloc] initWithData:jdata encoding:NSUTF8StringEncoding] : @"{}";

        if (cfg.json_only) {
            printf("%s\n", jstr.UTF8String);
        } else {
            printf("=== video-vt-bench (%dx%d, frames=%d, gop=%d, %d Mbps, hw_spec=%s) ===\n",
                   cfg.width, cfg.height, cfg.frames, cfg.gop, cfg.bitrate_mbps,
                   cfg.no_hw_spec ? "no" : "yes");
            for (CodecStats *s in results) {
                printf("[%s] enc=%s(hw=%s,id=%s,err=%d,frames=%ld,drop=%ld,kf=%ld,max_kf=%zuB,%.2ffps) "
                       "dec=%s(hw=%s,err=%d,frames=%ld,%.2ffps)\n",
                       s.name.UTF8String,
                       s.encodeOK ? "OK" : "FAIL",
                       s.hwEncoderPropOK ? (s.hwEncoderUsed ? "yes" : "no") : "?",
                       (s.encoderID.length ? s.encoderID.UTF8String : "?"),
                       (int)s.encodeStatus,
                       (long)s.encodedFrames, (long)s.droppedFrames,
                       (long)s.keyframeCount, s.maxKeyframeBytes, s.encodeFps,
                       s.decodeOK ? "OK" : "FAIL",
                       s.hwDecoderPropOK ? (s.hwDecoderUsed ? "yes" : "no") : "?",
                       (int)s.decodeStatus,
                       (long)s.decodedFrames, s.decodeFps);
                for (NSDictionary *me in s.matchedEncoders) {
                    printf("  encoder_list: id=%s hw=%s name=%s rating=%s\n",
                           [me[@"EncoderID"] ?: @"?" description].UTF8String,
                           [me[@"IsHardwareAccelerated"] ?: @"?" description].UTF8String,
                           [me[@"EncoderName"] ?: me[@"DisplayName"] ?: @"?" description].UTF8String,
                           [me[@"VTRating"] ?: @"?" description].UTF8String);
                }
            }
            if (!cfg.skip_vp9) {
                NSDictionary *vp9P = extraDecoders[@"vp9_probe"];
                NSDictionary *av1P = extraDecoders[@"av1_probe"];
                printf("hw_decode_support: vp9=%s(sess=%s,st=%d,hw=%s) av1=%s(sess=%s,st=%d,hw=%s)\n",
                       [vp9P[@"hw_decode_supported"] boolValue] ? "yes" : "no",
                       [vp9P[@"session_ok"] boolValue] ? "OK" : "FAIL",
                       [vp9P[@"session_status"] intValue],
                       [vp9P[@"hw_decoder_prop_ok"] boolValue] ? ([vp9P[@"hw_decoder_used"] boolValue] ? "yes" : "no") : "?",
                       [av1P[@"hw_decode_supported"] boolValue] ? "yes" : "no",
                       [av1P[@"session_ok"] boolValue] ? "OK" : "FAIL",
                       [av1P[@"session_status"] intValue],
                       [av1P[@"hw_decoder_prop_ok"] boolValue] ? ([av1P[@"hw_decoder_used"] boolValue] ? "yes" : "no") : "?");
            }
            printf("VTPV present: before=%s after=%s msgs=+%lld opens=+%lld dec=+%lld enc=+%lld vp9=+%lld av1=+%lld err=+%lld last_err=%d quar=%d\n",
                   [vtpvBefore[@"service_present"] boolValue] ? "yes" : "no",
                   [vtpvAfter[@"service_present"] boolValue] ? "yes" : "no",
                   [vtpvDelta[@"messages_delta"] longLongValue],
                   [vtpvDelta[@"opens_delta"] longLongValue],
                   [vtpvDelta[@"dec_frames_delta"] longLongValue],
                   [vtpvDelta[@"enc_frames_delta"] longLongValue],
                   [vtpvDelta[@"vp9_frames_delta"] longLongValue],
                   [vtpvDelta[@"av1_frames_delta"] longLongValue],
                   [vtpvDelta[@"errors_delta"] longLongValue],
                   [vtpvAfter[@"piano-video-vt-last-error"] intValue],
                   [vtpvAfter[@"piano-video-vt-quarantine"] intValue]);
            printf("PianoVideo present: before=%s after=%s\n",
                   [pvBefore[@"service_present"] boolValue] ? "yes" : "no",
                   [pvAfter[@"service_present"] boolValue] ? "yes" : "no");
            printf("--- JSON ---\n%s\n", jstr.UTF8String);
        }

        return allOK ? 0 : 1;
    }
}
