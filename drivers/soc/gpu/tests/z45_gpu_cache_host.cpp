/* SPDX-License-Identifier: MIT */
/* Host unit tests (ASan + UBSan) compiling the REAL drivers/soc/gpu/core/GpuCache.cpp
 * and GpuMemory.cpp directly to verify:
 *  1. O(N) spans_unique_cpu_pages=true fast path on 512 out-of-order 16 KiB pageable spans
 *  2. General O(N^2) dedup path (spans_unique_cpu_pages=false) on overlapping sub-CPU-page spans
 *  3. GpuCacheReassertWriteCombined skipping DC CIVAC on already-VM_WIMG_WCOMB pages and
 *     clean-invalidating ONLY pages whose pmap attribute drifted away from VM_WIMG_WCOMB
 *  4. End-to-end GpuMemory::create() + wire() + unwire() zero-churn on already-WC pages */
#define MUYU_GPU_CORE_HOST_TEST 1
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unordered_map>
#include <vector>

#include "GpuMemory.h"
#include "IOKit/IOBufferMemoryDescriptor.h"
#include "IOKit/IOLib.h"
#include "kern/cpu_data.h"
#include "vm/memory_types.h"
#include "vm/vm_map.h"

/* ---- Real XNU pmap / VM / cache hooks called by GpuCache.cpp ---- */

task_t kernel_task = nullptr;
vm_size_t page_size = 16384u;
vm_map_t kernel_map = 1u;

extern "C" size_t vm_map_page_size(vm_map_t) { return size_t(page_size); }

static uint32_t gPreemptDepth = 0;
static uint32_t gPreemptCalls = 0;
extern "C" void disable_preemption(void) { ++gPreemptDepth; ++gPreemptCalls; }
extern "C" void enable_preemption(void) { assert(gPreemptDepth > 0); --gPreemptDepth; }

static std::unordered_map<uint32_t, unsigned int> gPmapAttrs;
static std::unordered_map<uint32_t, uint32_t> gPmapSetCounts;
static uint32_t gTotalPmapSetCalls = 0;
static uint32_t gTotalPmapGetCalls = 0;
static uint32_t gTotalDcCivacCalls = 0;
static uint32_t gTotalDcCleanCalls = 0;
static std::vector<uint64_t> gCivacAddrs;

extern "C" boolean_t pmap_valid_address(uint64_t physical)
{
    return physical >= 0x100000000ull && physical < 0x400000000ull;
}

extern "C" vm_offset_t phystokv(uint64_t pa)
{
    return vm_offset_t(pa); /* identity tag for host test verification */
}

extern "C" unsigned int pmap_cache_attributes(ppnum_t pn)
{
    ++gTotalPmapGetCalls;
    auto it = gPmapAttrs.find(pn);
    return it != gPmapAttrs.end() ? it->second : VM_WIMG_DEFAULT;
}

extern "C" void pmap_set_cache_attributes(ppnum_t pn, unsigned int attr)
{
    ++gTotalPmapSetCalls;
    ++gPmapSetCounts[pn];
    gPmapAttrs[pn] = (attr == VM_WIMG_USE_DEFAULT) ? VM_WIMG_DEFAULT : attr;
}

extern "C" void gpuHostCacheLineOp(uintptr_t va, size_t bytes, GpuCacheOperation op)
{
    assert(bytes > 0 && (bytes % GpuPageSize) == 0);
    if (op == GpuCacheCleanInvalidate) {
        ++gTotalDcCivacCalls;
        gCivacAddrs.push_back(uint64_t(va));
    } else if (op == GpuCacheClean) {
        ++gTotalDcCleanCalls;
    }
}

/* ---- Host descriptor returning out-of-order 16 KiB physical pages ---- */

struct ScatteredMemDesc : public IOBufferMemoryDescriptor {
    uint8_t *buf = nullptr;
    size_t len = 0;
    std::vector<uint64_t> page_pas;
    uint32_t refs = 1;

    ScatteredMemDesc(size_t bytes, uint64_t base_pa, bool reverse_order)
    {
        len = bytes;
        assert(posix_memalign(reinterpret_cast<void **>(&buf), 16384, bytes) == 0 && buf);
        memset(buf, 0, bytes);
        const size_t n = bytes / 16384u;
        page_pas.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t slot = reverse_order ? (n - 1u - i) : i;
            page_pas[i] = base_pa + slot * 0x8000ull; /* 32 KiB stride so spans don't coalesce */
        }
    }
    ~ScatteredMemDesc() override { free(buf); }
    void retain() override { ++refs; }
    void release() override { if (--refs == 0) delete this; }
    IOReturn prepare(IODirection) override { return kIOReturnSuccess; }
    IOReturn complete(IODirection) override { return kIOReturnSuccess; }
    void *getBytesNoCopy() override { return buf; }
    size_t getLength() const override { return len; }
    addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits) override
    {
        if (offset >= len) return 0;
        const size_t idx = size_t(offset / 16384u);
        const size_t into = size_t(offset % 16384u);
        if (length) *length = 16384u - into;
        return page_pas[idx] + into;
    }
    IOReturn setPurgeable(IOOptionBits, IOOptionBits *oldState) override
    {
        if (oldState) *oldState = kIOMemoryPurgeableNonVolatile;
        return kIOReturnSuccess;
    }
};

static uint64_t gAllocBasePa = 0x200000000ull;
static bool gInitDescWc = true;

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
    task_t, IOOptionBits, size_t capacity, uint64_t)
{
    auto *d = new ScatteredMemDesc(capacity, gAllocBasePa, false);
    gAllocBasePa += capacity * 2u + 0x100000ull;
    return d;
}

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(
    task_t, IOOptionBits options, size_t capacity, size_t)
{
    auto *d = new ScatteredMemDesc(capacity, gAllocBasePa, true /* out-of-order pageable spans */);
    gAllocBasePa += capacity * 2u + 0x100000ull;
    if ((options & kIOMapWriteCombineCache) && gInitDescWc) {
        for (uint64_t pa : d->page_pas)
            gPmapAttrs[uint32_t(pa / 16384u)] = VM_WIMG_WCOMB;
    }
    return d;
}

IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t, size_t len, IOOptionBits, task_t)
{
    auto *d = new ScatteredMemDesc(len, gAllocBasePa, true);
    gAllocBasePa += len * 2u + 0x100000ull;
    return d;
}

static void resetCounters()
{
    gPmapSetCounts.clear();
    gTotalPmapSetCalls = 0;
    gTotalPmapGetCalls = 0;
    gTotalDcCivacCalls = 0;
    gTotalDcCleanCalls = 0;
    gPreemptCalls = 0;
    gCivacAddrs.clear();
}

static void checkEq(bool cond, const char *msg, int line)
{
    if (!cond) {
        fprintf(stderr, "FAIL z45_gpu_cache_host line %d: %s\n", line, msg);
        exit(1);
    }
}
#define CHECK(expr) checkEq((expr), #expr, __LINE__)

/* ---- Test 1: O(N) unique path on 512 out-of-order 16 KiB spans + selective DC CIVAC ---- */
static void testUniquePathAndSelectiveCivac()
{
    constexpr size_t kPages = 512; /* 8 MiB WC BO */
    std::vector<GpuSpan> spans(kPages);
    const uint64_t base = 0x120000000ull;
    gPmapAttrs.clear();
    for (size_t i = 0; i < kPages; ++i) {
        const size_t rev = kPages - 1u - i;
        const uint64_t pa = base + rev * 0x8000ull;
        spans[i] = {i * 16384ull, pa, 16384ull};
        gPmapAttrs[uint32_t(pa / 16384u)] = VM_WIMG_WCOMB;
    }

    /* Case A: All 512 pages already VM_WIMG_WCOMB -> ZERO pmap_set, ZERO DC CIVAC! */
    resetCounters();
    uint32_t reset = 0;
    CHECK(GpuCacheReassertWriteCombined(spans.data(), spans.size(), &reset, true) == kIOReturnSuccess);
    CHECK(reset == 0u);
    CHECK(gTotalPmapGetCalls == kPages);
    CHECK(gTotalPmapSetCalls == 0u);
    CHECK(gTotalDcCivacCalls == 0u);
    CHECK(gPreemptDepth == 0u);

    /* Case B: 3 pages drifted to VM_WIMG_DEFAULT -> ONLY those 3 get pmap_set + DC CIVAC! */
    const uint64_t drifted[3] = {
        spans[7].physical,
        spans[211].physical,
        spans[509].physical,
    };
    for (uint64_t pa : drifted)
        gPmapAttrs[uint32_t(pa / 16384u)] = VM_WIMG_DEFAULT;

    resetCounters();
    reset = 0;
    CHECK(GpuCacheReassertWriteCombined(spans.data(), spans.size(), &reset, true) == kIOReturnSuccess);
    CHECK(reset == 3u);
    CHECK(gTotalPmapGetCalls == kPages);
    CHECK(gTotalPmapSetCalls == 3u);
    CHECK(gTotalDcCivacCalls == 3u);
    CHECK(gCivacAddrs.size() == 3u);
    CHECK(gCivacAddrs[0] == drifted[0] && gCivacAddrs[1] == drifted[1] && gCivacAddrs[2] == drifted[2]);
    for (uint64_t pa : drifted)
        CHECK(gPmapAttrs[uint32_t(pa / 16384u)] == VM_WIMG_WCOMB);
    CHECK(gPreemptDepth == 0u);
}

/* ---- Test 2: General path (spans_unique_cpu_pages=false) deduplicates overlapping 4K sub-spans ---- */
static void testGeneralDedupPath()
{
    gPmapAttrs.clear();
    const uint64_t pA = 0x150000000ull; /* CPU page A */
    const uint64_t pB = 0x150010000ull; /* CPU page B */
    gPmapAttrs[uint32_t(pA / 16384u)] = VM_WIMG_DEFAULT;
    gPmapAttrs[uint32_t(pB / 16384u)] = VM_WIMG_DEFAULT;

    /* Out-of-order overlapping sub-CPU-page spans: pB+0, pA+0, pB+4096, pA+8192 -> only 2 unique CPU pages! */
    const GpuSpan spans[4] = {
        {0, pB, 4096},
        {4096, pA, 4096},
        {8192, pB + 4096, 4096},
        {12288, pA + 8192, 4096},
    };
    resetCounters();
    uint32_t reset = 0;
    CHECK(GpuCacheReassertWriteCombined(spans, 4, &reset, false) == kIOReturnSuccess);
    CHECK(reset == 2u);
    CHECK(gTotalPmapSetCalls == 2u);
    CHECK(gTotalDcCivacCalls == 2u);
    CHECK(gPmapSetCounts[uint32_t(pA / 16384u)] == 1u);
    CHECK(gPmapSetCounts[uint32_t(pB / 16384u)] == 1u);
}

/* ---- Test 3: End-to-end GpuMemory::create() + wire() + unwire() on 1 MiB pageable WC BO ---- */
static void testGpuMemoryWireZeroChurn()
{
    constexpr size_t kBytes = 64u * 16384u; /* 1 MiB */

    /* All pages already VM_WIMG_WCOMB -> zero pmap_set, zero DC CIVAC on wire(), zero restore on unwire()! */
    gInitDescWc = true;
    resetCounters();
    GpuMemory bo_wc;
    CHECK(bo_wc.create(kBytes, 40u, false) == kIOReturnSuccess);
    CHECK(bo_wc.wire() == kIOReturnSuccess);
    CHECK(bo_wc.spanCount() == 64u);
    CHECK(gTotalPmapGetCalls == 64u);
    CHECK(gTotalPmapSetCalls == 0u);
    CHECK(gTotalDcCivacCalls == 0u);
    bo_wc.unwire();
    CHECK(gTotalPmapSetCalls == 0u);
    bo_wc.release();

    /* 2 of 64 pages not yet VM_WIMG_WCOMB -> wire() reasserts & DC CIVACs ONLY those 2 pages! */
    gInitDescWc = true;
    GpuMemory bo_partial;
    CHECK(bo_partial.create(kBytes, 40u, false) == kIOReturnSuccess);
    auto *desc = static_cast<ScatteredMemDesc *>(bo_partial.descriptor());
    gPmapAttrs[uint32_t(desc->page_pas[10] / 16384u)] = VM_WIMG_DEFAULT;
    gPmapAttrs[uint32_t(desc->page_pas[55] / 16384u)] = VM_WIMG_DEFAULT;

    resetCounters();
    CHECK(bo_partial.wire() == kIOReturnSuccess);
    CHECK(gTotalPmapGetCalls == 64u);
    CHECK(gTotalPmapSetCalls == 2u);
    CHECK(gTotalDcCivacCalls == 2u);
    CHECK(gCivacAddrs.size() == 2u);
    CHECK(gCivacAddrs[0] == desc->page_pas[10] && gCivacAddrs[1] == desc->page_pas[55]);
    bo_partial.unwire();
    CHECK(gTotalPmapSetCalls == 2u + 64u); /* restored default for all 64 WC pages before unwire */
    bo_partial.release();

    /* unwire(false) (Volatile purge) skips GpuCacheRestoreDefault(), avoiding redundant TLBI storm! */
    gInitDescWc = true;
    GpuMemory bo_vol;
    CHECK(bo_vol.create(kBytes, 40u, false) == kIOReturnSuccess);
    auto *vdesc = static_cast<ScatteredMemDesc *>(bo_vol.descriptor());
    gPmapAttrs[uint32_t(vdesc->page_pas[3] / 16384u)] = VM_WIMG_DEFAULT;
    resetCounters();
    CHECK(bo_vol.wire() == kIOReturnSuccess);
    CHECK(gTotalPmapSetCalls == 1u && gTotalDcCivacCalls == 1u);
    bo_vol.unwire(false);
    CHECK(gTotalPmapSetCalls == 1u); /* zero restore calls on Volatile unwire! */
    bo_vol.release();
}

/* ---- Test 4: 64-page batching in GpuCacheReassertWriteCombined (B3-KMD) ---- */
static void testBatchedReassert64Pages()
{
    constexpr size_t kPages = 130; /* 64 + 64 + 2 = 3 preemption batches instead of 130 */
    std::vector<GpuSpan> spans(kPages);
    const uint64_t base = 0x180000000ull;
    gPmapAttrs.clear();
    for (size_t i = 0; i < kPages; ++i) {
        const uint64_t pa = base + i * 0x8000ull;
        spans[i] = {i * 16384ull, pa, 16384ull};
        gPmapAttrs[uint32_t(pa / 16384u)] = VM_WIMG_DEFAULT;
    }
    resetCounters();
    uint32_t reset = 0;
    CHECK(GpuCacheReassertWriteCombined(spans.data(), spans.size(), &reset, true) == kIOReturnSuccess);
    CHECK(reset == kPages);
    CHECK(gTotalDcCivacCalls == kPages);
    CHECK(gPreemptCalls == 3u); /* 64 + 64 + 2 batches! */
    CHECK(gPreemptDepth == 0u);
}

int main()
{
    testUniquePathAndSelectiveCivac();
    testGeneralDedupPath();
    testGpuMemoryWireZeroChurn();
    testBatchedReassert64Pages();
    printf("z45_gpu_cache_host: PASS (all 4 groups)\n");
    return 0;
}
