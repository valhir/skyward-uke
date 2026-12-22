// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * video-vt-bench: headless VideoToolbox 4K encode/decode benchmark CLI.
 *
 * Tests:
 *   - VTCompressionSession 4K (3840x2160) H.264 / HEVC encode (verifies large
 *     IDR keyframes complete cleanly, counts drops/errors, reports FPS + bytes).
 *   - VTDecompressionSession round-trip decode from encoded CMSampleBuffers.
 *   - Optional VP9 / AV1 hardware decode capability check (--skip-vp9 to skip).
 *   - Queries PianoVideo IORegistry properties before & after the run.
 *
 * Build on macOS / arm64e target:
 *   clang -arch arm64e -fobjc-arc -O2 -Wall -Wextra \
 *     -framework Foundation -framework VideoToolbox -framework CoreVideo \
 *     -framework CoreMedia -framework IOKit \
 *     -o tools/bench/out/video-vt-bench tools/bench/video-vt-bench.m
 *   codesign --force --sign - --pagesize 4096 tools/bench/out/video-vt-bench
 */
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <VideoToolbox/VideoToolbox.h>
#include <mach/mach_time.h>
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
    int json_only;
    int do_h264;
    int do_hevc;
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

@interface DecodeCollector : NSObject
@property (nonatomic, assign) NSInteger decodedFrames;
@property (nonatomic, assign) NSInteger errors;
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
        "  --skip-vp9         Skip VP9/AV1 decoder capability probe\n"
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
    cfg->json_only = 0;
    cfg->do_h264 = 1;
    cfg->do_hevc = 1;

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
        } else if (strcmp(arg, "--skip-vp9") == 0) {
            cfg->skip_vp9 = 1;
        } else if (strcmp(arg, "--json") == 0) {
            cfg->json_only = 1;
        } else {
            fprintf(stderr, "ERROR: unknown or incomplete option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }
    return 0;
}

static NSDictionary *query_pianovideo_counters(void) {
    NSMutableDictionary *out = [NSMutableDictionary dictionary];
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                   IOServiceMatching("PianoVideo"));
    if (svc != IO_OBJECT_NULL) {
        CFMutableDictionaryRef props = NULL;
        if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
            NSDictionary *dict = CFBridgingRelease(props);
            NSArray<NSString *> *keys = @[
                @"piano-video",
                @"piano-video-survey",
                @"piano-video-bringup",
                @"piano-video-first-error",
                @"piano-video-decode-count",
                @"piano-video-encode-count"
            ];
            for (NSString *k in keys) {
                id v = dict[k];
                if (v) out[k] = [v description];
            }
            out[@"service_present"] = @YES;
        } else {
            out[@"service_present"] = @YES;
        }
        IOObjectRelease(svc);
    } else {
        out[@"service_present"] = @NO;
    }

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

static void decode_output_cb(void *refcon, void *frameRefcon, OSStatus status,
                             VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                             CMTime pts, CMTime duration) {
    (void)frameRefcon; (void)infoFlags; (void)imageBuffer; (void)pts; (void)duration;
    DecodeCollector *col = (__bridge DecodeCollector *)refcon;
    if (status != noErr) {
        col.errors += 1;
        return;
    }
    col.decodedFrames += 1;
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

    EncodeCollector *encCol = [[EncodeCollector alloc] init];
    VTCompressionSessionRef enc = NULL;
    NSDictionary *encSpec = @{};
    OSStatus err = VTCompressionSessionCreate(
        kCFAllocatorDefault, cfg->width, cfg->height, codec,
        (__bridge CFDictionaryRef)encSpec, NULL, kCFAllocatorDefault,
        encode_output_cb, (__bridge void *)encCol, &enc);
    st.encodeStatus = err;
    if (err != noErr || !enc) {
        st.encodeOK = NO;
        return st;
    }

    int bitrateBps = cfg->bitrate_mbps * 1000 * 1000;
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
            encCol.errors += 1;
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
            encCol.errors += 1;
            st.encodeStatus = er;
        }
    }
    OSStatus finErr = VTCompressionSessionCompleteFrames(enc, kCMTimeInvalid);
    uint64_t encT1 = monotonic_ns();
    if (finErr != noErr && st.encodeStatus == noErr) {
        st.encodeStatus = finErr;
    }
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
    VTDecompressionSessionRef dec = NULL;
    OSStatus derr = VTDecompressionSessionCreate(
        kCFAllocatorDefault, fmt, NULL, (__bridge CFDictionaryRef)destAttrs, &decCB, &dec);
    st.decodeStatus = derr;
    if (derr != noErr || !dec) {
        st.decodeOK = NO;
        return st;
    }

    uint64_t decT0 = monotonic_ns();
    for (EncodedPacket *pkt in encCol.packets) {
        VTDecodeInfoFlags flagsOut = 0;
        OSStatus dr = VTDecompressionSessionDecodeFrame(dec, pkt.sampleBuffer, 0, NULL, &flagsOut);
        if (dr != noErr) {
            decCol.errors += 1;
            st.decodeStatus = dr;
        }
    }
    OSStatus werr = VTDecompressionSessionWaitForAsynchronousFrames(dec);
    uint64_t decT1 = monotonic_ns();
    if (werr != noErr && st.decodeStatus == noErr) {
        st.decodeStatus = werr;
    }
    VTDecompressionSessionInvalidate(dec);
    CFRelease(dec);

    st.decodedFrames = decCol.decodedFrames;
    st.decodeErrors = decCol.errors;
    st.decodeSeconds = (double)(decT1 - decT0) / 1e9;
    st.decodeFps = st.decodeSeconds > 0.0 ? (double)st.decodedFrames / st.decodeSeconds : 0.0;
    st.decodeOK = (st.decodeStatus == noErr && st.decodeErrors == 0 && st.decodedFrames > 0);
    return st;
}

static NSDictionary *codec_stats_to_dict(CodecStats *s) {
    return @{
        @"codec": s.name ?: @"",
        @"encode_ok": @(s.encodeOK),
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

        NSDictionary *pvBefore = query_pianovideo_counters();
        NSMutableArray<CodecStats *> *results = [NSMutableArray array];
        BOOL allOK = YES;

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
            extraDecoders[@"vp9_hw_decode"] = @(VTIsHardwareDecodeSupported(kCMVideoCodecType_VP9));
            extraDecoders[@"av1_hw_decode"] = @(VTIsHardwareDecodeSupported(kCMVideoCodecType_AV1));
        }

        NSDictionary *pvAfter = query_pianovideo_counters();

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
            @"all_ok": @(allOK),
            @"codecs": jsonResults,
            @"extra_decoders": extraDecoders,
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
            printf("=== video-vt-bench (%dx%d, frames=%d, gop=%d, %d Mbps) ===\n",
                   cfg.width, cfg.height, cfg.frames, cfg.gop, cfg.bitrate_mbps);
            for (CodecStats *s in results) {
                printf("[%s] enc=%s(err=%d,frames=%ld,drop=%ld,kf=%ld,max_kf=%zuB,%.2ffps) "
                       "dec=%s(err=%d,frames=%ld,%.2ffps)\n",
                       s.name.UTF8String,
                       s.encodeOK ? "OK" : "FAIL", (int)s.encodeStatus,
                       (long)s.encodedFrames, (long)s.droppedFrames,
                       (long)s.keyframeCount, s.maxKeyframeBytes, s.encodeFps,
                       s.decodeOK ? "OK" : "FAIL", (int)s.decodeStatus,
                       (long)s.decodedFrames, s.decodeFps);
            }
            if (!cfg.skip_vp9) {
                printf("hw_decode_support: vp9=%s av1=%s\n",
                       [extraDecoders[@"vp9_hw_decode"] boolValue] ? "yes" : "no",
                       [extraDecoders[@"av1_hw_decode"] boolValue] ? "yes" : "no");
            }
            printf("PianoVideo present: before=%s after=%s\n",
                   [pvBefore[@"service_present"] boolValue] ? "yes" : "no",
                   [pvAfter[@"service_present"] boolValue] ? "yes" : "no");
            printf("--- JSON ---\n%s\n", jstr.UTF8String);
        }

        return allOK ? 0 : 1;
    }
}
