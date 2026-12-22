// SPDX-License-Identifier: MIT
// Host unit tests for NativeAdrenoSmmuMemory.cpp under both 4 KiB and 16 KiB CPU page granules.
#include "NativeAdrenoSmmuMemory.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

extern "C" {
task_t kernel_task = nullptr;
extern volatile uint32_t native_adreno_walk_coherent[3];
extern volatile uint32_t native_adreno_table_pages[4];
}

namespace {
static size_t gCpuPageBytes = 16384;
static size_t gLastAllocCapacity = 0;
static uint64_t gLastAllocMask = 0;
static uint64_t gNextPa = UINT64_C(0x100000000);
static size_t gOverrideDescLen = 0;
static bool gForceCompleteFail = false;
static int gLiveDescs = 0;
static int gAllocCalls = 0;

class FakeTableDesc final : public IOBufferMemoryDescriptor {
    size_t reportedLen_;
    uint64_t pa_;
    void *buf_;
public:
    FakeTableDesc(size_t backingBytes, size_t reportedLen, uint64_t pa)
        : reportedLen_(reportedLen), pa_(pa), buf_(nullptr) {
        const int rc = ::posix_memalign(&buf_, backingBytes < 4096 ? 4096 : backingBytes, backingBytes);
        assert(rc == 0 && buf_ != nullptr);
        std::memset(buf_, 0xA5, backingBytes);
        ++gLiveDescs;
    }
    ~FakeTableDesc() override {
        ::free(buf_);
        --gLiveDescs;
    }
    IOReturn prepare() override { return kIOReturnSuccess; }
    IOReturn complete() override {
        return gForceCompleteFail ? kIOReturnIOError : kIOReturnSuccess;
    }
    void release() override { delete this; }
    size_t getLength() const override { return reportedLen_; }
    void *getBytesNoCopy() const override { return buf_; }
    addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits) override {
        if (offset >= reportedLen_) return 0;
        if (length) *length = reportedLen_ - offset;
        return pa_ + offset;
    }
};

static int gCleanCalls = 0;
static size_t gLastCleanBytes = 0;
static void resetGlobals(size_t cpuPage) {
    gCpuPageBytes = cpuPage;
    gLastAllocCapacity = 0;
    gLastAllocMask = 0;
    gNextPa = UINT64_C(0x100000000);
    gOverrideDescLen = 0;
    gForceCompleteFail = false;
    gAllocCalls = 0;
    gCleanCalls = 0;
    gLastCleanBytes = 0;
    native_adreno_walk_coherent[0] = 0;
    native_adreno_walk_coherent[1] = 0;
    native_adreno_walk_coherent[2] = 0;
    for (int i = 0; i < 4; ++i) native_adreno_table_pages[i] = 0;
}
}  // namespace

IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t, size_t, IOOptionBits, task_t) { return nullptr; }
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(task_t, IOOptionBits, size_t, size_t) { return nullptr; }
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task_t, IOOptionBits, size_t capacity, uint64_t mask) {
    ++gAllocCalls;
    gLastAllocCapacity = capacity;
    gLastAllocMask = mask;
    const uint64_t pa = gNextPa;
    gNextPa += capacity;
    const size_t reported = gOverrideDescLen ? gOverrideDescLen : capacity;
    return new FakeTableDesc(capacity, reported, pa);
}

size_t NativeAdrenoCpuPageBytes() { return gCpuPageBytes; }
void NativeAdrenoNotePhase(unsigned, size_t) {}
IOReturn NativeAdrenoMaintainOwnedPages(void *, size_t bytes, NativeAdrenoCacheOperation op) {
    assert(op == NativeAdrenoClean);
    ++gCleanCalls;
    gLastCleanBytes = bytes;
    return kIOReturnSuccess;
}

static void testHybrid16kTablePages() {
    resetGlobals(16384);
    NativeAdrenoTablePages tables;
    // Budget smaller than one CPU backing page must fail cleanly.
    assert(tables.begin(40, 4096) == kIOReturnNoResources);
    // Invalid CPU page size rejected.
    gCpuPageBytes = 8192;
    assert(tables.begin(40) == kIOReturnUnsupported);
    gCpuPageBytes = 16384;

    // Allow exactly 1 backing CPU page (16 KiB).
    assert(tables.begin(40, 16384) == kIOReturnSuccess);
    const ArmSmmu4KTablePages *prov = tables.provider();
    assert(prov != nullptr);

    uint64_t rootPa = 0;
    volatile uint64_t *rootMap = nullptr;
    assert(prov->allocate(prov->cookie, &rootPa, &rootMap) == 0);
    assert(gLastAllocCapacity == 16384);
    assert((gLastAllocMask & 16383) == 0);
    assert(rootPa == UINT64_C(0x100000000));
    assert(tables.pageCount() == 1);
    assert(tables.backingBytes() == 16384);
    // Entire 16 KiB backing page must be zeroed.
    for (size_t i = 0; i < 16384 / sizeof(uint64_t); ++i) {
        assert(rootMap[i] == 0);
    }

    // All four 4 KiB subpages inside the 16 KiB backing page must report overlap!
    for (uint64_t sub : {0x0000ull, 0x1000ull, 0x2000ull, 0x3000ull}) {
        assert(tables.overlaps(rootPa + sub, 4096));
        assert(prov->overlaps(prov->cookie, rootPa + sub, 4096) == 1);
    }
    // Just past the 16 KiB backing page must NOT overlap.
    assert(!tables.overlaps(rootPa + 16384, 4096));
    assert(prov->overlaps(prov->cookie, rootPa + 16384, 4096) == 0);

    // Budget prevents allocating a second table page without touching IOBufferMemoryDescriptor.
    uint64_t p2 = 123;
    volatile uint64_t *m2 = reinterpret_cast<volatile uint64_t *>(0x1);
    const int callsBefore = gAllocCalls;
    assert(prov->allocate(prov->cookie, &p2, &m2) != 0);
    assert(p2 == 0 && m2 == nullptr && gAllocCalls == callsBefore);

    // publish_table_page strictly enforces 4 KiB SMMU table granule even on 16 KiB CPU pages.
    ArmSmmu4KLiveVisibility vis{};
    assert(NativeAdrenoBindSmmuVisibility(&tables, &vis) == kIOReturnSuccess);
    assert(vis.publish_table_page(vis.cookie, rootMap, 16384) != 0);
    assert(vis.publish_table_page(vis.cookie, rootMap, 4096) == 0);
    assert(gCleanCalls == 1 && gLastCleanBytes == 4096);

    assert(tables.release() == kIOReturnSuccess);
    assert(tables.pageCount() == 0 && tables.backingBytes() == 0);
    assert(gLiveDescs == 0);

    // End-to-end NativeAdrenoPrepareSmmuMemory on 16 KiB CPU pages (4 KiB SMMU root table).
    resetGlobals(16384);
    NativeAdrenoTablePages prepTables;
    ArmSmmu4KLiveArena arena{};
    ArmSmmu4KLiveState state{};
    ArmSmmu4KLiveVisibility prepVis{};
    assert(NativeAdrenoPrepareSmmuMemory(&prepTables, 44, 40, 0, UINT64_C(1) << 40, 0,
                                         size_t((UINT64_C(1) << 40) / 4096),
                                         &arena, &state, &prepVis) == kIOReturnSuccess);
    assert(prepTables.pageCount() == 1 && prepTables.backingBytes() == 16384);
    assert(gCleanCalls == 1 && gLastCleanBytes == 4096);
    assert(prepTables.overlaps(prepTables.pagePhysical(0) + 12288, 4096));
    assert(!prepTables.overlaps(prepTables.pagePhysical(0) + 16384, 4096));
    assert(prepTables.release() == kIOReturnSuccess);
    assert(gLiveDescs == 0);
}

static void test4kTablePagesAndRefusalQuarantine() {
    resetGlobals(4096);
    NativeAdrenoTablePages tables;
    assert(tables.begin(40) == kIOReturnSuccess);
    const ArmSmmu4KTablePages *prov = tables.provider();
    uint64_t rootPa = 0;
    volatile uint64_t *rootMap = nullptr;
    assert(prov->allocate(prov->cookie, &rootPa, &rootMap) == 0);
    assert(gLastAllocCapacity == 4096);
    assert((gLastAllocMask & 4095) == 0);
    assert(tables.backingBytes() == 4096);
    assert(tables.overlaps(rootPa, 4096));
    assert(!tables.overlaps(rootPa + 4096, 4096));

    // Overlapping backing descriptor returned by allocator is rejected cleanly.
    gNextPa = rootPa;
    uint64_t dupPa = 0;
    volatile uint64_t *dupMap = nullptr;
    assert(prov->allocate(prov->cookie, &dupPa, &dupMap) != 0);
    assert(tables.pageCount() == 1 && tables.backingBytes() == 4096);

    // Wrong-length descriptor whose complete() fails must quarantine the table set.
    gNextPa = UINT64_C(0x100004000);
    gOverrideDescLen = 8192;
    gForceCompleteFail = true;
    assert(prov->allocate(prov->cookie, &dupPa, &dupMap) != 0);
    assert(tables.quarantined());
    assert(tables.release() == kIOReturnBusy);

    // Releasing valid descriptors after clearing fault flag in test teardown leaves 0 leaks.
    gForceCompleteFail = false;
    assert(gLiveDescs == 2);
}

static void testPublishTableValidatesEvenWhenWalkCoherent() {
    resetGlobals(16384);
    NativeAdrenoTablePages tables;
    assert(tables.begin(40) == kIOReturnSuccess);
    const ArmSmmu4KTablePages *prov = tables.provider();
    uint64_t rootPa = 0;
    volatile uint64_t *rootMap = nullptr;
    assert(prov->allocate(prov->cookie, &rootPa, &rootMap) == 0);
    ArmSmmu4KLiveVisibility vis{};
    assert(NativeAdrenoBindSmmuVisibility(&tables, &vis) == kIOReturnSuccess);

    native_adreno_walk_coherent[0] = 1;
    // Valid owned 4 KiB page succeeds with dsb st only (no cache clean).
    assert(vis.publish_table_page(vis.cookie, rootMap, 4096) == 0);
    assert(native_adreno_walk_coherent[1] == 1);
    assert(gCleanCalls == 0);
    // Invalid cookie, null page, wrong size, unaligned pointer must all fail even when walk_coherent=1.
    assert(vis.publish_table_page(nullptr, rootMap, 4096) != 0);
    assert(vis.publish_table_page(vis.cookie, nullptr, 4096) != 0);
    assert(vis.publish_table_page(vis.cookie, rootMap, 16384) != 0);
    assert(vis.publish_table_page(vis.cookie, reinterpret_cast<volatile uint64_t *>(reinterpret_cast<uintptr_t>(rootMap) + 8), 4096) != 0);
    assert(native_adreno_walk_coherent[1] == 1);

    // Quarantined table set must fail publish_table_page even when walk_coherent=1.
    gForceCompleteFail = true;
    assert(tables.release() == kIOReturnIOError);
    assert(tables.quarantined());
    assert(vis.publish_table_page(vis.cookie, rootMap, 4096) != 0);
    assert(native_adreno_walk_coherent[1] == 1);
    gForceCompleteFail = false;
    native_adreno_walk_coherent[0] = 0;
}

int main() {
    testHybrid16kTablePages();
    test4kTablePagesAndRefusalQuarantine();
    testPublishTableValidatesEvenWhenWalkCoherent();
    std::printf("muyu_smmu_table_pages_host: OK\n");
    return 0;
}
