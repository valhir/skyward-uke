// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "CounterHeap.h"
#include "../../backend/coded_rows.h"

#include <algorithm>

constexpr NSUInteger entryBytes = sizeof(MTL4TimestampHeapEntry);
// Turnip max_workgroup_count[0] = 65535; batch dispatches at 65535 * adreno::conversionThreads entries (Open PR #767).
constexpr NSUInteger maxEntriesPerDispatch = 65535u * adreno::conversionThreads;

@implementation AdrenoCounterHeap

@synthesize label = _label, count = _count, type = _type;

- (instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTL4CounterHeapDescriptor *)descriptor {
    if (!descriptor || !(self = [super init])) return nil;
    _count = descriptor.count;
    _type = descriptor.type;
    if (!_count || _count > device->_gpu->limits.maxBufferBytes / entryBytes) return nil;
    const MTLResourceOptions options = MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked;
    _entries = (AdrenoBuffer *)[device newBufferWithLength:_count * entryBytes options:options];
    return _entries ? self : nil;
}

- (BOOL)has:(NSRange)range { return range.location <= _count && range.length <= _count - range.location; }
- (uint64_t)addressOf:(NSUInteger)index { return _entries->_address + index * entryBytes; }

- (NSData *)resolveCounterRange:(NSRange)range {
    if (![self has:range]) return nil;
    NSMutableData *resolved = [NSMutableData dataWithLength:range.length * entryBytes];
    const auto *entries = static_cast<const uint64_t *>(_entries.contents) + range.location;
    std::transform(entries, entries + range.length, static_cast<uint64_t *>(resolved.mutableBytes), adreno::nanoseconds);
    return resolved;
}

- (void)invalidateCounterRange:(NSRange)range {
    if (![self has:range] || !range.length) return;
    memset(static_cast<char *>(_entries.contents) + range.location * entryBytes, 0, range.length * entryBytes);
}

- (void)resolve:(NSRange)range to:(uint64_t)address in:(Recording &)recording {
    if (!range.length) return;
    adreno::Device *gpu = recording.device->_gpu;
    if (!adreno::canConvert(gpu)) return recording.failWithoutMemoryFor(@"a pipeline");
    recording.upkeep.retain(_entries);
    recording.hazards.wait(bit(UnitCompute), bit(UnitCompute));        // for caches without older entries
    recording.recordBarrier();
    VkCommandBuffer commands = recording.commands();
    adreno::waitForTimestamps(commands);
    for (NSUInteger done = 0; done < range.length;) {
        const NSUInteger chunk = std::min(range.length - done, maxEntriesPerDispatch);
        const adreno::CopiedRows rows = {
            .from = [self addressOf:range.location + done],
            .to = address + done * entryBytes,
        };
        recording.conversions++;
        adreno::convert(gpu, commands, adreno::Conversion::Nanoseconds, recording.upkeep.copy(&rows, sizeof rows).address, uint32_t(chunk), 1);
        done += chunk;
    }
}

@end
