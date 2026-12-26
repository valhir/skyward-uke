// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "CounterSamples.h"

namespace {

constexpr NSUInteger maxPassSampleAttachments = 4;

}  // namespace

NSArray<id<MTLCounterSet>> *counterSets() {
    static NSArray<id<MTLCounterSet>> *const sets = @[[[MTLCounterSetInternal alloc]
        initWithName:MTLCommonCounterSetTimestamp
         description:@"Timestamps"
            counters:@[[[MTLCounterInternal alloc] initWithName:MTLCommonCounterTimestamp description:@"A timestamp in nanoseconds on the GPU."]]]];
    return sets;
}

@implementation AdrenoCounterSampleBuffer {
    AdrenoDevice *__unsafe_unretained _device;
    MTLStorageMode _storageMode;
}

- (instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTLCounterSampleBufferDescriptor *)descriptor {
    if (!descriptor || !(self = [super init])) return nil;
    _device = device;
    _storageMode = descriptor.storageMode;
    self.label = descriptor.label;
    MTL4CounterHeapDescriptor *heap = [MTL4CounterHeapDescriptor new];
    heap.type = MTL4CounterHeapTypeTimestamp;
    heap.count = descriptor.sampleCount;
    _heap = [[AdrenoCounterHeap alloc] initWithDevice:device descriptor:heap];
    if (!_heap) return nil;
    static_assert(MTLCounterErrorValue == ~0ull);      // which stays so in nanoseconds
    memset(_heap->_entries.contents, 0xff, _heap->_entries.length);
    return self;
}

- (id<MTLDevice>)device { return _device; }
- (NSUInteger)sampleCount { return _heap.count; }
- (NSData *)resolveCounterRange:(NSRange)range {
    return _storageMode == MTLStorageModeShared ? [_heap resolveCounterRange:range] : nil;
}

@end

void PassSamples::add(Recording &recording, std::vector<Sample> &samples, id<MTLCounterSampleBuffer> buffer, NSUInteger index) {
    if (!buffer || index == MTLCounterDontSample) return;
    AdrenoCounterSampleBuffer *one = (AdrenoCounterSampleBuffer *)buffer;
    if (index >= one->_heap.count) return recording.fail(@"a counter sample index out of range");
    samples.push_back({one->_heap, index});
}

void PassSamples::write(Recording &recording, const std::vector<Sample> &samples) {
    if (samples.empty() || recording.failure()) return;
    VkCommandBuffer commands = recording.commands();
    for (const Sample &one : samples) {
        recording.upkeep.retain(one.heap->_entries);
        adreno::writeTimestamp(commands, [one.heap addressOf:one.index], true);
    }
}

PassSamples::PassSamples(Recording &recording, MTLBlitPassDescriptor *descriptor) {
    if (!descriptor) return;
    for (NSUInteger i = 0; i < maxPassSampleAttachments; i++) {
        MTLBlitPassSampleBufferAttachmentDescriptor *one = [descriptor.sampleBufferAttachments _descriptorAtIndex:i];
        if (!one) continue;
        add(recording, _starts, one.sampleBuffer, one.startOfEncoderSampleIndex);
        add(recording, _ends, one.sampleBuffer, one.endOfEncoderSampleIndex);
    }
}

PassSamples::PassSamples(Recording &recording, MTLComputePassDescriptor *descriptor) {
    if (!descriptor) return;
    for (NSUInteger i = 0; i < maxPassSampleAttachments; i++) {
        MTLComputePassSampleBufferAttachmentDescriptor *one = [descriptor.sampleBufferAttachments _descriptorAtIndex:i];
        if (!one) continue;
        add(recording, _starts, one.sampleBuffer, one.startOfEncoderSampleIndex);
        add(recording, _ends, one.sampleBuffer, one.endOfEncoderSampleIndex);
    }
}

PassSamples::PassSamples(Recording &recording, MTLRenderPassDescriptor *descriptor) {
    if (!descriptor) return;
    // Tile-based rendering processes vertices per tile, so both vertex and fragment stages report the full pass boundaries.
    for (NSUInteger i = 0; i < maxPassSampleAttachments; i++) {
        MTLRenderPassSampleBufferAttachmentDescriptor *one = [descriptor.sampleBufferAttachments _descriptorAtIndex:i];
        if (!one) continue;
        add(recording, _starts, one.sampleBuffer, one.startOfVertexSampleIndex);
        add(recording, _starts, one.sampleBuffer, one.startOfFragmentSampleIndex);
        add(recording, _ends, one.sampleBuffer, one.endOfVertexSampleIndex);
        add(recording, _ends, one.sampleBuffer, one.endOfFragmentSampleIndex);
    }
}
