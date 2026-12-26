// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Device.h"
#import "ArgumentBuffer.h"
#import "Buffer.h"
#import "Events.h"
#import "Heap.h"
#import "IndirectCommands.h"
#import "Queue.h"
#import "ResidencySet.h"
#import "States.h"
#include "SurfaceCache.h"
#import "Texture.h"
#include "../../../drivers/common/include/SurfacePixels.h"

#include <chrono>
#include <cstdlib>
#include <mach/mach_time.h>
#include <mutex>
#include <os/log.h>
#include <pthread.h>

namespace {

using Clock = std::chrono::steady_clock;
// A screen of RGBA16F is 65 MB, and a pass that renders outside tile memory has the kernel find and clear that.
constexpr size_t memorylessKept = 4;
constexpr std::chrono::seconds memorylessIdle(2);
constexpr std::chrono::milliseconds surfaceTrimMinDelay(250);

bool appUbwcEnabled() {
    const char *env = std::getenv("TURNIP_METAL_APP_UBWC");
    return env && env[0] == '1' && env[1] == '\0';
}

uint32_t ubwcSurfaceFourCC(MTLPixelFormat pixelFormat) {
    switch (pixelFormat) {
    case MTLPixelFormatBGRA8Unorm:
    case MTLPixelFormatBGRA8Unorm_sRGB: return '&BGA';
    case MTLPixelFormatRGBA8Unorm:
    case MTLPixelFormatRGBA8Unorm_sRGB: return '&RGA';
    case MTLPixelFormatBGR10A2Unorm: return '&w3r';
    default: return 0;
    }
}

}  // namespace

// Each reason once, and no more than a log has room for. Standard error reaches the log of a browser whose sandbox has no system log.
void logRefusal(NSString *what) {
    static NSMutableSet<NSString *> *told = [NSMutableSet set];
    @synchronized(told) {
        if (told.count == 500 || [told containsObject:what]) return;
        [told addObject:what];
    }
    os_log_error(OS_LOG_DEFAULT, "Adreno Metal: refused: %{public}@", what);
    fprintf(stderr, "Adreno Metal: refused: %s\n", what.UTF8String);
}

NSError *driverError(NSString *text) {
    return [NSError errorWithDomain:@"AdrenoMetal" code:1 userInfo:@{NSLocalizedDescriptionKey: text}];
}

void startThread(const char *name, std::function<void()> run) {
    struct Start {
        const char *name;
        std::function<void()> run;
    };
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_t thread;
    pthread_create(&thread, &attributes, [](void *argument) -> void * {
        const std::unique_ptr<Start> start(static_cast<Start *>(argument));
        pthread_setname_np(start->name);
        start->run();
        return nullptr;
    }, new Start{name, std::move(run)});
    pthread_attr_destroy(&attributes);
}

@implementation AdrenoDevice {
    MTLCompiler *_compiler;
    io_service_t _accelerator;
    id _acceleratorService;
    __weak id _wrapper;
    NSMapTable<NSNumber *, AdrenoMemory *> *_surfaces;
    SurfaceLruCache<AdrenoMemory *, Clock> _surfaceLru;
    std::mutex _surfaceLock;
    bool _trimmingSurfaces;
    dispatch_source_t _pressureSource;
    NSHashTable<AdrenoQueue *> *_queues;
    adreno::Queue *_queue;                             // for work of the driver's own
    std::mutex _queueLock;

    struct Idle {
        AdrenoMemory *memory;
        Clock::time_point since;
    };
    std::vector<Idle> _memoryless;                     // that no texture has, oldest first
    std::mutex _memorylessLock;
    bool _trimming;
}

@synthesize registryID = _registryID, noMemory = _noMemory;

- (instancetype)initWithAccelerator:(io_service_t)accelerator {
    if (!(self = [super init]) || !(_gpu = adreno::open(accelerator)) || !(_queue = adreno::makeQueue(_gpu))) return nil;
    if (!(_compiler = [self newCompiler])) return nil;
    _surfaces = [NSMapTable strongToWeakObjectsMapTable];
    _surfaceLru.configure(SurfaceLruCache<AdrenoMemory *, Clock>::policyForWorkingSet(_gpu->limits.workingSetBytes));
    _queues = [NSHashTable weakObjectsHashTable];
    _noMemory = [AdrenoMemory noneYetOn:self];
    IOObjectRetain(accelerator);
    _accelerator = accelerator;
    IORegistryEntryGetRegistryEntryID(accelerator, &_registryID);
    _pressureSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
                                             DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
                                             dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (_pressureSource) {
        __weak AdrenoDevice *weakSelf = self;
        dispatch_source_set_event_handler(_pressureSource, ^{
            AdrenoDevice *strongSelf = weakSelf;
            if (!strongSelf) return;
            const unsigned long flags = dispatch_source_get_data(strongSelf->_pressureSource);
            std::vector<AdrenoMemory *> evicted;
            {
                std::lock_guard lock(strongSelf->_surfaceLock);
                if (flags & DISPATCH_MEMORYPRESSURE_CRITICAL)
                    evicted = strongSelf->_surfaceLru.clear();
                else if (flags & DISPATCH_MEMORYPRESSURE_WARN)
                    evicted = strongSelf->_surfaceLru.trimToBytes(strongSelf->_surfaceLru.totalBytes() / 2);
            }
            if (flags & (DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL))
                adreno::drainBoCache(strongSelf->_gpu);
            if (flags & DISPATCH_MEMORYPRESSURE_CRITICAL)
                adreno::drainCommandPools(strongSelf->_gpu);
        });
        dispatch_resume(_pressureSource);
    }
    return self;
}

- (void)dealloc {
    if (_pressureSource) dispatch_source_cancel(_pressureSource);
    if (_accelerator) IOObjectRelease(_accelerator);
}

- (MTLCompiler *)compiler { return _compiler; }

// ---- what the system registers and wraps a device by

- (io_service_t)acceleratorPort { return _accelerator; }      // the compositor draws in software for a device without one
- (void)_setAcceleratorService:(id)service { _acceleratorService = service; }
- (id)_deviceWrapper { return _wrapper ?: self; }
- (void)_setDeviceWrapper:(id)wrapper { _wrapper = wrapper; }

// ---- work of its own

- (bool)run:(const std::function<void(VkCommandBuffer)> &)record on:(AdrenoMemory *)memory {
    VkCommandBuffer commands = adreno::begin(_gpu, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    if (!commands) return false;
    record(commands);
    const bool recorded = vkEndCommandBuffer(commands) == VK_SUCCESS;
    const adreno::SurfaceUse surface = {memory->_allocation.memory, true};
    std::lock_guard lock(_queueLock);
    const uint64_t value = recorded ? adreno::submit(_gpu, _queue, {&commands, 1}, {&surface, memory->_surface ? 1u : 0u}, {}, {}) : 0;
    const bool done = value && adreno::wait(_gpu, _queue, value, UINT64_MAX) && adreno::newestFault(_queue) != value;
    adreno::recycle(_gpu, commands);
    return done;
}

- (AdrenoMemory *)memoryOfSurface:(IOSurfaceRef)surface {
    if (!surface) return nil;
    const IOSurfaceID surfaceID = IOSurfaceGetID(surface);
    // Local/unshared IOSurfaces all report ID 0: never deduplicate or cache them under @(0).
    if (!surfaceID) return [AdrenoMemory importSurface:surface device:self];
    const Clock::time_point now = Clock::now();
    std::vector<AdrenoMemory *> evicted;
    AdrenoMemory *known = nil;
    {
        std::lock_guard lock(_surfaceLock);
        known = _surfaceLru.lookup(surfaceID, now);
        if (!known) {
            NSNumber *name = @(surfaceID);
            known = [_surfaces objectForKey:name];
            if (!known && (known = [AdrenoMemory importSurface:surface device:self])) [_surfaces setObject:known forKey:name];
            if (known) {
                evicted = _surfaceLru.touch(surfaceID, known, known->_allocation.bytes, now);
                if (!_trimmingSurfaces && !_surfaceLru.empty()) [self trimSurfaces];
            }
        }
    }
    return known;
}

// Drops idle IOSurface strong LRU entries once their idle timeout elapses so dead surfaces and SMMU mappings are bounded. Caller holds _surfaceLock.
- (void)trimSurfaces {
    _trimmingSurfaces = true;
    const auto delay = _surfaceLru.nextTrimDelay(Clock::now(), std::chrono::duration_cast<Clock::duration>(surfaceTrimMinDelay));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count()),
                   dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        std::vector<AdrenoMemory *> evicted;
        {
            std::lock_guard lock(self->_surfaceLock);
            bool stillNonEmpty = false;
            evicted = self->_surfaceLru.trim(Clock::now(), &stillNonEmpty);
            self->_trimmingSurfaces = false;
            if (stillNonEmpty) [self trimSurfaces];
        }
    });
}

- (AdrenoMemory *)takeMemoryless:(MTLSizeAndAlign)size {
    {
        std::lock_guard lock(_memorylessLock);
        auto best = _memoryless.end();
        for (auto one = _memoryless.begin(); one != _memoryless.end(); ++one) {
            const uint64_t bytes = one->memory->_allocation.bytes;
            if (bytes >= size.size && bytes <= 2 * size.size && (best == _memoryless.end() || bytes < best->memory->_allocation.bytes)) best = one;
        }
        if (best != _memoryless.end()) {
            AdrenoMemory *memory = best->memory;
            _memoryless.erase(best);
            return memory;
        }
    }
    return [AdrenoMemory allocate:size.size alignment:size.align options:MTLResourceStorageModeMemoryless tracked:true device:self];
}

- (void)giveMemoryless:(AdrenoMemory *)memory {
    std::lock_guard lock(_memorylessLock);
    _memoryless.push_back({memory, Clock::now()});
    if (_memoryless.size() > memorylessKept) _memoryless.erase(_memoryless.begin());
    if (!_trimming) [self trimMemoryless];
}

// Lets go of what has been idle for long, and looks again as long as there is any. The caller has the lock.
- (void)trimMemoryless {
    _trimming = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, std::chrono::nanoseconds(memorylessIdle).count()),
                   dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        std::lock_guard lock(self->_memorylessLock);
        std::erase_if(self->_memoryless, [now = Clock::now()](const Idle &one) { return now - one.since >= memorylessIdle; });
        self->_trimming = false;
        if (!self->_memoryless.empty()) [self trimMemoryless];
    });
}

- (void)add:(AdrenoQueue *)queue {
    @synchronized(_queues) { [_queues addObject:queue]; }
}
- (NSArray<AdrenoQueue *> *)queues {
    @synchronized(_queues) { return _queues.allObjects; }
}
- (bool)isUsing:(AdrenoMemory *)memory {
    for (AdrenoQueue *queue in self.queues)
        if ([queue newestValueUsing:memory]) return true;
    return false;
}
- (void)waitForUseOf:(AdrenoMemory *)memory {
    for (AdrenoQueue *queue in self.queues)
        if (const uint64_t value = [queue newestValueUsing:memory]) [queue waitForValue:value];
}

// ---- buffers

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return [[AdrenoBuffer alloc] initWithDevice:self length:length options:options];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
    if (length && !bytes) return nil;
    AdrenoBuffer *buffer = [[AdrenoBuffer alloc] initWithDevice:self length:length options:options];
    if (!buffer.contents) return nil;
    if (length) memcpy(buffer.contents, bytes, length);
    return buffer;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)bytes
                                   length:(NSUInteger)length
                                  options:(MTLResourceOptions)options
                              deallocator:(void (^)(void *, NSUInteger))deallocator {
    return [[AdrenoBuffer alloc] initWithDevice:self bytes:bytes length:length options:options deallocator:deallocator];
}
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)surface {
    AdrenoMemory *memory = [self memoryOfSurface:surface];
    return memory ? [[AdrenoBuffer alloc] initWithSurface:memory] : nil;
}

// ---- textures

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    if (!descriptor) return nil;
    if (descriptor.textureType != MTLTextureTypeTextureBuffer) return [[AdrenoTexture alloc] initWithDevice:self descriptor:descriptor];
    const NSUInteger bytes = descriptor.width * format::info(descriptor.pixelFormat).blockBytes;
    return [[self newBufferWithLength:bytes options:descriptor.resourceOptions] newTextureWithDescriptor:descriptor offset:0 bytesPerRow:bytes];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
    if (!descriptor || !surface) return nil;
    AdrenoMemory *memory = [self memoryOfSurface:surface];
    return memory ? [[AdrenoTexture alloc] initWithSurface:memory plane:plane descriptor:descriptor] : nil;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                 iosurface:(IOSurfaceRef)surface
                                     plane:(NSUInteger)plane
                                     slice:(NSUInteger)slice {
    if (slice) logRefusal(@"a slice of an IOSurface");
    return slice ? nil : [self newTextureWithDescriptor:descriptor iosurface:surface plane:plane];
}
// The surface behind a texture that another process can open; Metal adds what the texture is.
- (NSDictionary *)copyIOSurfaceSharedTextureProperties:(MTLTextureDescriptor *)descriptor {
    if (!descriptor) return nil;
    const format::Info &info = format::info(descriptor.pixelFormat);
    if (descriptor.textureType != MTLTextureType2D || descriptor.mipmapLevelCount != 1 || info.blockWidth != 1 || !info.blockBytes) return nil;
    // Opt-in UBWC 4.0 layout for single-sample framebufferOnly (RenderTarget-only) 4 Bpp swapchain drawables
    // (gated by TURNIP_METAL_APP_UBWC=1). Enforce SM8635 A735 / DPU 10.0.1 macrotile and 16-bit stride bounds.
    if (appUbwcEnabled() && descriptor.usage == MTLTextureUsageRenderTarget && descriptor.sampleCount == 1 &&
        descriptor.width >= 64 && descriptor.width <= 8192 &&
        descriptor.height >= 16 && descriptor.height <= 8192 && info.blockBytes == 4) {
        if (const uint32_t fourCC = ubwcSurfaceFourCC(descriptor.pixelFormat)) {
            const uint64_t width = descriptor.width, height = descriptor.height;
            const uint64_t flagsRow = surfaceAlign(surfaceAlign(width, 16) / 16, 64);
            const uint64_t flagsBytes = surfaceAlign(flagsRow * surfaceAlign(surfaceAlign(height, 4) / 4, 16), 4096);
            const uint64_t row = surfaceAlign(width * 4, 256);
            const uint64_t tilesBytes = surfaceAlign(row * surfaceAlign(height, 16), 4096);
            const uint64_t allocSize = flagsBytes + tilesBytes;
            if (row <= 0xffff && flagsRow <= 0xffff && flagsBytes > 0 && tilesBytes > 0) {
                const SurfacePixels check = surfacePixels({
                    .offset = 0,
                    .width = width,
                    .height = height,
                    .bytesPerRow = row,
                    .bytesPerElement = 4,
                    .elementPixels = 1,
                    .compressionType = SurfaceCompressionAgx,
                    .planes = 1,
                    .surfaceBytes = allocSize,
                });
                if (check.flagsBytesPerRow == flagsRow && check.flagsBytes == flagsBytes &&
                    check.bytesPerRow == row && check.offset == flagsBytes) {
                    NSDictionary *plane = @{
                        (__bridge NSString *)kIOSurfacePlaneWidth: @(width),
                        (__bridge NSString *)kIOSurfacePlaneHeight: @(height),
                        (__bridge NSString *)kIOSurfacePlaneBytesPerElement: @(4),
                        (__bridge NSString *)kIOSurfacePlaneBytesPerRow: @(row),
                        (__bridge NSString *)kIOSurfacePlaneOffset: @(0),
                        (__bridge NSString *)kIOSurfacePlaneSize: @(allocSize),
                        @"IOSurfacePlaneCompressionType": @(SurfaceCompressionAgx),
                    };
                    return @{
                        (__bridge NSString *)kIOSurfaceWidth: @(width),
                        (__bridge NSString *)kIOSurfaceHeight: @(height),
                        (__bridge NSString *)kIOSurfacePixelFormat: @(fourCC),
                        (__bridge NSString *)kIOSurfaceBytesPerElement: @(4),
                        (__bridge NSString *)kIOSurfaceBytesPerRow: @(row),
                        (__bridge NSString *)kIOSurfaceAllocSize: @(allocSize),
                        (__bridge NSString *)kIOSurfacePlaneInfo: @[plane],
                    };
                }
            }
        }
    }
    const NSUInteger alignment = _gpu->limits.linearTextureAlignment;
    const NSUInteger bytesPerRow = (descriptor.width * info.blockBytes + alignment - 1) / alignment * alignment;
    return @{
        (__bridge NSString *)kIOSurfaceWidth: @(descriptor.width),
        (__bridge NSString *)kIOSurfaceHeight: @(descriptor.height),
        (__bridge NSString *)kIOSurfaceBytesPerElement: @(info.blockBytes),
        (__bridge NSString *)kIOSurfaceBytesPerRow: @(bytesPerRow),
        (__bridge NSString *)kIOSurfaceAllocSize: @(bytesPerRow * descriptor.height),
    };
}

- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type pixelFormat:(MTLPixelFormat)format sampleCount:(NSUInteger)samples { return {}; }
- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type
                             pixelFormat:(MTLPixelFormat)format
                             sampleCount:(NSUInteger)samples
                          sparsePageSize:(MTLSparsePageSize)page {
    return {};
}

// ---- heaps

- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor { return [[AdrenoHeap alloc] initWithDevice:self descriptor:descriptor]; }
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return {(length + bufferAlignment - 1) / bufferAlignment * bufferAlignment, bufferAlignment};
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return [AdrenoTexture imageSizeOf:descriptor device:self];
}
- (NSUInteger)currentAllocatedSize { return _allocatedBytes; }

// ---- state, order and commands

- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    return [[AdrenoSampler alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor {
    return [[AdrenoDepthStencil alloc] initWithDevice:self descriptor:descriptor];
}

- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(MTLCommandQueueDescriptor *)descriptor {
    return [[AdrenoQueue alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTLFence>)newFence { return [[AdrenoFence alloc] initWithDevice:self]; }

- (id<MTLEvent>)newEvent { return [[AdrenoEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEvent { return [[AdrenoEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEventWithOptions:(NSInteger)options { return self.newSharedEvent; }
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)handle {
    return [[AdrenoEvent alloc] initWithDevice:self port:handle.eventPort label:handle.label];
}
- (id<MTLSharedEvent>)newSharedEventWithMachPort:(mach_port_t)port { return [[AdrenoEvent alloc] initWithDevice:self port:port label:nil]; }

- (void)sampleTimestamps:(MTLTimestamp *)cpu gpuTimestamp:(MTLTimestamp *)gpu {
    *cpu = *gpu = mach_absolute_time();                // command buffers give their GPU times on the CPU's clock
}

- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                                       maxCommandCount:(NSUInteger)count
                                                               options:(MTLResourceOptions)options {
    return [[AdrenoIndirectCommands alloc] initWithDevice:self descriptor:descriptor count:count options:options];
}
- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                                              maxCount:(NSUInteger)count
                                                               options:(MTLResourceOptions)options {
    return [self newIndirectCommandBufferWithDescriptor:descriptor maxCommandCount:count options:options];
}
- (AdrenoResidencySet *)allocResidencySet { return [AdrenoResidencySet alloc]; }

// ---- argument buffers

- (_MTLIndirectArgumentBufferLayout *)newIndirectArgumentBufferLayoutWithStructType:(MTLStructType *)type {
    return [[AdrenoArgumentLayout alloc] initWithDevice:self structType:type alignment:1];
}
- (id<MTLArgumentEncoder>)newIndirectArgumentEncoderWithLayout:(_MTLIndirectArgumentBufferLayout *)layout {
    return [[AdrenoArgumentEncoder alloc] initWithDevice:self layout:(AdrenoArgumentLayout *)layout];
}

- (MTLAccelerationStructureSizes)accelerationStructureSizesWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor { return {}; }
- (MTLSizeAndAlign)heapAccelerationStructureSizeAndAlignWithSize:(NSUInteger)size { return {}; }
- (BOOL)isCompatibleWithAccelerationStructure:(MTLAccelerationStructureVersion)version { return NO; }

- (void)refuse:(SEL)method { logRefusal(NSStringFromSelector(method)); }

// Apple's tiled layout, in which Core Animation and RenderBox have compressed images ready; they do without when it is refused.
REFUSED_OBJECT(newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)descriptor
                             deallocator:(void (^)(void *, NSUInteger))deallocator)
REFUSED_OBJECT(newTiledTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length deallocator:(void (^)(void *, NSUInteger))deallocator
                                   descriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow)
REFUSED_OBJECT(newTiledTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)descriptor
                                       offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow)

REFUSED_OBJECT(newIndirectRenderCommandEncoderWithBuffer:(id<MTLBuffer>)buffer)
REFUSED_OBJECT(newIndirectComputeCommandEncoderWithBuffer:(id<MTLBuffer>)buffer)

// Function pointers and ray tracing.
REFUSED_OBJECT(newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor)
REFUSED_OBJECT(newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor)
REFUSED_OBJECT(functionHandleWithFunction:(id<MTLFunction>)function)
REFUSED_OBJECT(functionHandleWithFunction:(id<MTLFunction>)function resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size withDescriptor:(MTLAccelerationStructureDescriptor *)descriptor)
REFUSED_OBJECT(newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor)
REFUSED_OBJECT(newAccelerationStructureWithBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset)
REFUSED_OBJECT(newAccelerationStructureWithBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(deserializePrimitiveAccelerationStructureFromBytes:(void *)bytes withDescriptor:(id)descriptor)
REFUSED_OBJECT(deserializeInstanceAccelerationStructureFromBytes:(void *)bytes primitiveAccelerationStructures:(NSArray *)structures
                                                  withDescriptor:(id)descriptor)
REFUSED(deserializePrimitiveAccelerationStructure:(id)structure fromBytes:(const void *)bytes withDescriptor:(id)descriptor)
REFUSED(deserializeInstanceAccelerationStructure:(id)structure fromBytes:(const void *)bytes
                 primitiveAccelerationStructures:(NSArray *)structures withDescriptor:(id)descriptor)

@end
