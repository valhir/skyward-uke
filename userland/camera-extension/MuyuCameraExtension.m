// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// MuyuCameraExtension.m - System-wide CoreMediaIO camera extension skeleton for
// Xiaomi Pad 7 Pro (muyu, SM8635). Bridges MuyuCamera UserClient ABI v2 into
// IOSurface-backed 420v CMSampleBuffers once live sensor streaming is enabled.
// When the MuyuCamera kernel service is disabled or not yet streaming, stream
// start fails cleanly with ENODEV rather than publishing synthetic frames.

#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CoreMediaIO.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <os/log.h>
#include <errno.h>
#include <unistd.h>

#include "MuyuCameraABI.h"

static os_log_t gLog;

enum {
    kMuyuFps            = 30,
    kMuyuTransportBuilt = 'bltn', // kIOAudioDeviceTransportTypeBuiltIn
    kMuyuTransportOther = 'othr', // kIOAudioDeviceTransportTypeOther
};

typedef struct {
    uint32_t width;
    uint32_t height;
    OSType   pixelFormat;
} MuyuFormatSpec;

static const MuyuFormatSpec kFormats[] = {
    { 1280u, 720u, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange },
    { 1280u, 960u, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange },
    {  640u, 480u, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange },
};

static const NSUInteger kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);

static io_connect_t muyuOpenCameraService(void)
{
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                   IOServiceMatching("MuyuCamera"));
    if (svc == IO_OBJECT_NULL) return IO_OBJECT_NULL;
    io_connect_t conn = IO_OBJECT_NULL;
    const kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0u, &conn);
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? conn : IO_OBJECT_NULL;
}

static CMIOExtensionStreamFormat *muyuMakeFormat(const MuyuFormatSpec *spec)
{
    CMVideoFormatDescriptionRef desc = NULL;
    const OSStatus st = CMVideoFormatDescriptionCreate(
        kCFAllocatorDefault, spec->pixelFormat,
        (int32_t)spec->width, (int32_t)spec->height,
        NULL, &desc);
    if (st != noErr || !desc) return nil;

    CMTime frameDur = CMTimeMake(1, kMuyuFps);
    CMIOExtensionStreamFormat *fmt =
        [[CMIOExtensionStreamFormat alloc] initWithFormatDescription:desc
                                                    maxFrameDuration:frameDur
                                                    minFrameDuration:frameDur
                                                  validFrameDurations:nil];
    CFRelease(desc);
    return fmt;
}

// ----------------------------------------------------------------------------- Stream Source

@interface MuyuCameraStreamSource : NSObject <CMIOExtensionStreamSource>
@property(nonatomic, strong) CMIOExtensionStream *stream;
@property(nonatomic, assign) uint32_t sensor;
@property(nonatomic, strong) NSArray<CMIOExtensionStreamFormat *> *streamFormats;
@property(nonatomic, assign) NSUInteger activeFormatIndex;
@property(nonatomic, assign) io_connect_t conn;
@property(nonatomic, assign) BOOL streaming;
- (instancetype)initWithLocalizedName:(NSString *)name
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor;
@end

@implementation MuyuCameraStreamSource

- (instancetype)initWithLocalizedName:(NSString *)name
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
{
    self = [super init];
    if (!self) return nil;
    _sensor = sensor;
    _activeFormatIndex = 0;
    _conn = IO_OBJECT_NULL;

    NSMutableArray<CMIOExtensionStreamFormat *> *fmts =
        [NSMutableArray arrayWithCapacity:kFormatCount];
    for (NSUInteger i = 0; i < kFormatCount; ++i) {
        CMIOExtensionStreamFormat *f = muyuMakeFormat(&kFormats[i]);
        if (f) [fmts addObject:f];
    }
    if (fmts.count == 0) return nil;
    _streamFormats = [fmts copy];
    _stream = [CMIOExtensionStream streamWithLocalizedName:name
                                                  streamID:streamID
                                                 direction:CMIOExtensionStreamDirectionSource
                                                 clockType:CMIOExtensionStreamClockTypeHostTime
                                                    source:self];
    return self;
}

- (void)dealloc
{
    if (_conn != IO_OBJECT_NULL) {
        IOServiceClose(_conn);
        _conn = IO_OBJECT_NULL;
    }
}

- (NSArray<CMIOExtensionStreamFormat *> *)formats
{
    return _streamFormats;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:
        CMIOExtensionPropertyStreamActiveFormatIndex,
        CMIOExtensionPropertyStreamFrameDuration,
        nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                           error:(NSError **)outError
{
    (void)outError;
    CMIOExtensionStreamProperties *p = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) {
        p.activeFormatIndex = @(_activeFormatIndex);
    }
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) {
        CFDictionaryRef durDict = CMTimeCopyAsDictionary(CMTimeMake(1, kMuyuFps), kCFAllocatorDefault);
        if (durDict) {
            p.frameDuration = CFBridgingRelease(durDict);
        }
    }
    return p;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)streamProperties error:(NSError **)outError
{
    if (streamProperties.activeFormatIndex) {
        const NSUInteger idx = streamProperties.activeFormatIndex.unsignedIntegerValue;
        if (idx >= _streamFormats.count) {
            if (outError) {
                *outError = [NSError errorWithDomain:NSPOSIXErrorDomain code:EINVAL userInfo:nil];
            }
            return NO;
        }
        _activeFormatIndex = idx;
    }
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client
{
    (void)client;
    return YES;
}

- (BOOL)startStreamAndReturnError:(NSError **)outError
{
    if (_streaming) return YES;
    _conn = muyuOpenCameraService();
    if (_conn == IO_OBJECT_NULL) {
        os_log_error(gLog, "MuyuCamera service unavailable for sensor %u", _sensor);
        if (outError) {
            *outError = [NSError errorWithDomain:NSPOSIXErrorDomain code:ENODEV userInfo:nil];
        }
        return NO;
    }

    MuyuCameraLiveStartArgs args = {
        .version = kMuyuCameraLiveVersion,
        .sensor  = _sensor,
    };
    const kern_return_t kr = IOConnectCallStructMethod(
        _conn, kMuyuCameraLiveStart, &args, sizeof(args), NULL, NULL);
    if (kr != KERN_SUCCESS) {
        os_log_error(gLog, "kMuyuCameraLiveStart(sensor=%u) failed: 0x%x", _sensor, kr);
        IOServiceClose(_conn);
        _conn = IO_OBJECT_NULL;
        if (outError) {
            *outError = [NSError errorWithDomain:NSPOSIXErrorDomain code:EIO userInfo:nil];
        }
        return NO;
    }
    _streaming = YES;
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)outError
{
    (void)outError;
    if (_conn != IO_OBJECT_NULL) {
        if (_streaming) {
            (void)IOConnectCallScalarMethod(_conn, kMuyuCameraLiveStop, NULL, 0u, NULL, NULL);
        }
        IOServiceClose(_conn);
        _conn = IO_OBJECT_NULL;
    }
    _streaming = NO;
    return YES;
}

@end

// ----------------------------------------------------------------------------- Device Source

@interface MuyuCameraDeviceSource : NSObject <CMIOExtensionDeviceSource>
@property(nonatomic, strong) CMIOExtensionDevice *device;
@property(nonatomic, strong) MuyuCameraStreamSource *streamSource;
@property(nonatomic, assign) uint32_t transportType;
@property(nonatomic, assign) BOOL canBeDefaultInput;
- (instancetype)initWithLocalizedName:(NSString *)name
                             deviceID:(NSUUID *)deviceID
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
                        transportType:(uint32_t)transportType
                    canBeDefaultInput:(BOOL)canBeDefaultInput;
@end

@implementation MuyuCameraDeviceSource

- (instancetype)initWithLocalizedName:(NSString *)name
                             deviceID:(NSUUID *)deviceID
                             streamID:(NSUUID *)streamID
                               sensor:(uint32_t)sensor
                        transportType:(uint32_t)transportType
                    canBeDefaultInput:(BOOL)canBeDefaultInput
{
    self = [super init];
    if (!self) return nil;
    _transportType = transportType;
    _canBeDefaultInput = canBeDefaultInput;
    _device = [CMIOExtensionDevice deviceWithLocalizedName:name
                                                  deviceID:deviceID
                                                 legacyDeviceID:deviceID.UUIDString
                                                    source:self];
    _streamSource = [[MuyuCameraStreamSource alloc] initWithLocalizedName:name
                                                                 streamID:streamID
                                                                   sensor:sensor];
    if (!_device || !_streamSource) return nil;

    NSError *err = nil;
    if (![_device addStream:_streamSource.stream error:&err]) {
        os_log_error(gLog, "addStream(%{public}@) failed: %{public}@", name, err);
        return nil;
    }
    return self;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:
        CMIOExtensionPropertyDeviceTransportType,
        CMIOExtensionPropertyDeviceModel,
        CMIOExtensionPropertyDeviceCanBeDefaultInputDevice,
        nil];
}

- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                           error:(NSError **)outError
{
    (void)outError;
    CMIOExtensionDeviceProperties *p = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType]) {
        p.transportType = @(_transportType);
    }
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) {
        p.model = (_streamSource.sensor == kMuyuCameraFront) ? @"OV32D40" : @"S5KJN1SQ03";
    }
    if ([properties containsObject:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice]) {
        [p setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:@(_canBeDefaultInput)]
                forProperty:CMIOExtensionPropertyDeviceCanBeDefaultInputDevice];
    }
    return p;
}

- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)deviceProperties error:(NSError **)outError
{
    (void)deviceProperties;
    (void)outError;
    return YES;
}

@end

// ----------------------------------------------------------------------------- Provider Source

typedef struct {
    NSString *__unsafe_unretained name;
    NSString *__unsafe_unretained deviceUUID;
    NSString *__unsafe_unretained streamUUID;
    uint32_t sensor;
    uint32_t transportType;
    BOOL     canBeDefaultInput;
} MuyuDeviceSpec;

static const MuyuDeviceSpec kDevices[] = {
    { @"Front Camera", @"4D555955-5C82-40C5-9001-000000000001", @"4D555955-5C82-40C5-9002-000000000001",
      kMuyuCameraFront, kMuyuTransportBuilt, YES },
    { @"Back Camera",  @"4D555955-5C82-40C5-9001-000000000002", @"4D555955-5C82-40C5-9002-000000000002",
      kMuyuCameraRear,  kMuyuTransportOther, NO },
};

@interface MuyuCameraProviderSource : NSObject <CMIOExtensionProviderSource>
@property(nonatomic, strong) CMIOExtensionProvider *provider;
@property(nonatomic, strong) NSArray<MuyuCameraDeviceSource *> *deviceSources;
- (instancetype)initWithClientQueue:(dispatch_queue_t)clientQueue;
@end

@implementation MuyuCameraProviderSource

- (instancetype)initWithClientQueue:(dispatch_queue_t)clientQueue
{
    self = [super init];
    if (!self) return nil;
    _provider = [CMIOExtensionProvider providerWithSource:self clientQueue:clientQueue];

    const NSUInteger count = sizeof(kDevices) / sizeof(kDevices[0]);
    NSMutableArray<MuyuCameraDeviceSource *> *devs = [NSMutableArray arrayWithCapacity:count];
    for (NSUInteger i = 0; i < count; ++i) {
        const MuyuDeviceSpec *spec = &kDevices[i];
        NSUUID *devId = [[NSUUID alloc] initWithUUIDString:spec->deviceUUID];
        NSUUID *strId = [[NSUUID alloc] initWithUUIDString:spec->streamUUID];
        MuyuCameraDeviceSource *dev =
            [[MuyuCameraDeviceSource alloc] initWithLocalizedName:spec->name
                                                         deviceID:devId
                                                         streamID:strId
                                                           sensor:spec->sensor
                                                    transportType:spec->transportType
                                                canBeDefaultInput:spec->canBeDefaultInput];
        if (!dev) return nil;
        NSError *err = nil;
        if (![_provider addDevice:dev.device error:&err]) {
            os_log_error(gLog, "addDevice(%{public}@) failed: %{public}@", spec->name, err);
            return nil;
        }
        [devs addObject:dev];
    }
    _deviceSources = [devs copy];
    return self;
}

- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)outError
{
    (void)outError;
    os_log(gLog, "client connected: %{public}@", client.clientID);
    return YES;
}

- (void)disconnectClient:(CMIOExtensionClient *)client
{
    os_log(gLog, "client disconnected: %{public}@", client.clientID);
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:
        CMIOExtensionPropertyProviderName,
        CMIOExtensionPropertyProviderManufacturer,
        nil];
}

- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                               error:(NSError **)outError
{
    (void)outError;
    CMIOExtensionProviderProperties *p = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderName]) p.name = @"Muyu Camera";
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) p.manufacturer = @"Xiaomi Pad 7 Pro";
    return p;
}

- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)providerProperties error:(NSError **)outError
{
    (void)providerProperties;
    (void)outError;
    return YES;
}

@end

static MuyuCameraProviderSource *gProviderSource;

int main(void)
{
    @autoreleasepool {
        gLog = os_log_create("org.muyu.camera.extension", "provider");
        os_log(gLog, "MuyuCameraExtension starting (uid=%u euid=%u)", (unsigned)getuid(), (unsigned)geteuid());
        // CMIOExtensionProvider.source is weak; hold a static global so ARC keeps it alive.
        gProviderSource = [[MuyuCameraProviderSource alloc] initWithClientQueue:nil];
        if (!gProviderSource) {
            os_log_error(gLog, "failed to initialize MuyuCameraProviderSource");
            return 1;
        }
        [CMIOExtensionProvider startServiceWithProvider:gProviderSource.provider];
        CFRunLoopRun();
    }
    return 0;
}
