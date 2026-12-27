/* SPDX-License-Identifier: MIT */
/* Host unit tests (ASan/UBSan) for GpuTimeline, GpuScheduler, GpuDevice/GpuResidency
 * (budget + WindowServer render_reserve, RingDepth=2, rewind/hang revocation, IOSurface
 * coherent vs non-coherent vs owner-uncached, 16 KiB GpuBoNew rounding), MuyuGpuGovernor /
 * MuyuGpuTurnipDcvs (frame deadline, resume jump, slow/late guards, 4000 ms slumber, ceilings),
 * and SM8635 A735 GpuInfo constants. */
#define MUYU_GPU_CORE_HOST_TEST 1
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <vector>

#include "GpuDevice.h"
#include "MuyuGpuGovernor.h"
#include "MuyuGpuTurnipBridge.h"
#include "NativeAdrenoRing.h"
#include "IOKit/IOBufferMemoryDescriptor.h"
#include "IOKit/IOLib.h"

/* ---- Deterministic host scheduler & memory stubs ---- */

task_t kernel_task = nullptr;
static uint64_t gNowAbs = 1000000000ull; /* 1 s in ns (1:1 abs/ns in host test) */
uint64_t a830Now(void) { return gNowAbs; }
uint64_t a830NsToAbs(uint64_t ns) { return ns; }
uint64_t a830AbsToNs(uint64_t abs) { return abs; }
static void (*gOnBlockHook)() = nullptr;
int a830AssertWait(void *, uint64_t, bool) { return gOnBlockHook ? A830WaitWaiting : A830WaitAwakened; }
int a830Block(void)
{
    if (gOnBlockHook) {
        auto fn = gOnBlockHook;
        gOnBlockHook = nullptr;
        fn();
    }
    return A830WaitAwakened;
}
void a830ClearWait(void) {}
void a830Wakeup(void *) {}

struct A830Call {
    A830CallFn fn;
    void *p0;
    bool pending;
};
static std::vector<A830Call *> gCalls;
A830Call *a830CallAllocate(A830CallFn fn, void *p0)
{
    auto *c = new A830Call{fn, p0, false};
    gCalls.push_back(c);
    return c;
}
bool a830CallEnter(A830Call *c) { if (c) c->pending = true; return true; }
bool a830CallEnterDelayed(A830Call *c, uint64_t) { if (c) c->pending = true; return true; }
bool a830CallCancel(A830Call *c) { if (c) c->pending = false; return true; }
void a830SleepUs(uint32_t) {}
void a830DelayUs(uint32_t) {}

static void drainHostCalls()
{
    for (int pass = 0; pass < 8; ++pass) {
        bool ran = false;
        for (A830Call *c : gCalls) {
            if (c->pending) {
                c->pending = false;
                c->fn(c->p0, nullptr);
                ran = true;
            }
        }
        if (!ran) break;
    }
}

/* Host cache & page stubs */
static size_t gHostCpuPage = 16384;
static bool gHostSurfaceUncached = false;
static uint32_t gHostPhysCleanInv = 0;
static uint32_t gHostPhysInv = 0;
static uint32_t gHostReassertWcCalls = 0;
static uint32_t gHostRestoreDefCalls = 0;

size_t GpuCpuPageBytes() { return gHostCpuPage; }
bool GpuCpuPagesFit() { return gHostCpuPage == 4096 || gHostCpuPage == 16384; }
IOReturn GpuCacheMaintain(void *, size_t, GpuCacheOperation) { return kIOReturnSuccess; }
IOReturn GpuCacheMaintainPhysical(const GpuSpan *, size_t, GpuCacheOperation op)
{
    if (op == GpuCacheCleanInvalidate) ++gHostPhysCleanInv;
    else if (op == GpuCacheInvalidate) ++gHostPhysInv;
    return kIOReturnSuccess;
}
IOReturn GpuCacheSetWriteCombined(const GpuSpan *, size_t, bool, bool) { return kIOReturnSuccess; }
IOReturn GpuCacheReassertWriteCombined(const GpuSpan *, size_t, uint32_t *reset, bool)
{
    ++gHostReassertWcCalls;
    if (reset) *reset += 1;
    return kIOReturnSuccess;
}
IOReturn GpuCacheRestoreDefault(const GpuSpan *, size_t, bool)
{
    ++gHostRestoreDefCalls;
    return kIOReturnSuccess;
}
bool GpuPagesUncached(const GpuSpan *, size_t) { return gHostSurfaceUncached; }

static uint64_t gNextPhys = 0x200000000ull;

struct HostMemDesc : public IOBufferMemoryDescriptor {
    uint8_t *buf = nullptr;
    size_t len = 0;
    uint64_t pa = 0;
    uint32_t refs = 1;
    IOOptionBits purge_state = kIOMemoryPurgeableNonVolatile;

    HostMemDesc(size_t bytes, size_t align)
    {
        len = bytes;
        size_t a = align < 4096 ? 4096 : align;
        int rc = posix_memalign(reinterpret_cast<void **>(&buf), a, bytes);
        assert(rc == 0 && buf != nullptr);
        memset(buf, 0, bytes);
        pa = (gNextPhys + a - 1) & ~uint64_t(a - 1);
        gNextPhys = pa + bytes + 0x10000;
    }
    ~HostMemDesc() override { free(buf); }
    void retain() override { ++refs; }
    void release() override { if (--refs == 0) delete this; }
    IOReturn prepare(IODirection) override { return kIOReturnSuccess; }
    IOReturn complete(IODirection) override { return kIOReturnSuccess; }
    void *getBytesNoCopy() override { return buf; }
    size_t getLength() const override { return len; }
    addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits) override
    {
        if (offset >= len) return 0;
        if (length) *length = len - offset;
        return pa + offset;
    }
    IOReturn setPurgeable(IOOptionBits newState, IOOptionBits *oldState) override
    {
        if (oldState) *oldState = purge_state;
        if (newState != kIOMemoryPurgeableKeepCurrent) purge_state = newState;
        return kIOReturnSuccess;
    }
};

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
    task_t, IOOptionBits, size_t capacity, uint64_t mask)
{
    return new HostMemDesc(capacity, (mask & 0x3fff) == 0 ? 16384 : 4096);
}
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(
    task_t, IOOptionBits, size_t capacity, size_t alignment)
{
    return new HostMemDesc(capacity, alignment);
}
IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t, size_t len, IOOptionBits, task_t)
{
    return new HostMemDesc(len, gHostCpuPage);
}

/* ---- Fake SMMU + Fake Ring harness ---- */

struct FakeSmmu {
    static int rd32(void *, size_t off, uint32_t *v) { *v = (off & 0xfff) == 0x7f4 ? 0 : 0; return 0; }
    static int rd64(void *, size_t, uint64_t *v) { *v = 0; return 0; }
    static int wr32(void *, size_t, uint32_t) { return 0; }
    static int wr64(void *, size_t, uint64_t) { return 0; }
    static int bar(void *) { return 0; }
    static IOReturn verify(void *, unsigned) { return kIOReturnSuccess; }
    static IOReturn fault(void *, unsigned) { return kIOReturnSuccess; }
};

struct FakeRingHw {
    uint32_t wptr = 0;
    uint32_t rptr = 0;
    alignas(4096) uint32_t ring_buf[8192] = {};
    alignas(4096) uint32_t memptrs[1024] = {};

    static int wr32(void *c, uint32_t reg, uint32_t val)
    {
        auto *hw = static_cast<FakeRingHw *>(c);
        if (reg == 0x0807) { hw->wptr = val; hw->rptr = val; hw->memptrs[0] = val; }
        return 0;
    }
    static int rd32(void *c, uint32_t reg, uint32_t *val)
    {
        auto *hw = static_cast<FakeRingHw *>(c);
        *val = (reg == 0x0806) ? hw->rptr : 0u;
        return 0;
    }
    static int bar(void *) { return 0; }
    static int pub(void *, const volatile uint32_t *, size_t) { return 0; }
    static int acq(void *, volatile uint32_t *, size_t) { return 0; }

    void advanceFence(uint32_t seq)
    {
        __atomic_store_n(&memptrs[1], seq, __ATOMIC_RELEASE);
    }
};

struct FakeSurfaceObj {
    HostMemDesc *md;
    uint32_t id;
    uint32_t writes_marked = 0;
    bool released = false;
};

struct TestEnv {
    FakeSmmu smmu_hw;
    ArmSmmu4KIo smmu_io{&smmu_hw, 0x40000, FakeSmmu::rd32, FakeSmmu::rd64, FakeSmmu::wr32, FakeSmmu::wr64, FakeSmmu::bar};
    FakeRingHw ring_hw;
    NativeAdrenoRing ring;
    GpuSpace space;
    GpuDevice device;
    uint32_t placed_calls = 0;
    uint32_t log_calls = 0;
    FakeSurfaceObj *surf_table[4] = {};

    static IOReturn svcAcquire(void *) { return kIOReturnSuccess; }
    static void svcRelease(void *) {}
    static bool svcAwake(void *) { return true; }
    static void svcPlaced(void *c) { ++static_cast<TestEnv *>(c)->placed_calls; }
    static bool svcPolled(void *) { return false; }
    static void svcRingFailed(void *) {}
    static void svcLog(const char *) {}
    static bool svcSurface(void *, uint32_t id, void **surf, IOMemoryDescriptor **md, uint64_t *off, uint64_t *bytes)
    {
        for (FakeSurfaceObj *s : gActiveEnv->surf_table) {
            if (s && s->id == id) {
                *surf = s;
                *md = s->md;
                *off = 0;
                *bytes = s->md->getLength();
                return true;
            }
        }
        return false;
    }
    static void *svcWatch(void *surf) { return surf; }
    static void svcWritten(void *watch) { ++static_cast<FakeSurfaceObj *>(watch)->writes_marked; }
    static void svcDone(void *surf, void *) { static_cast<FakeSurfaceObj *>(surf)->released = true; }
    static IOMemoryMap *svcMap(IOMemoryDescriptor *, void *, bool, uint64_t *addr)
    {
        *addr = 0x700000000ull;
        return reinterpret_cast<IOMemoryMap *>(uintptr_t(0x1234));
    }
    static void svcUnmap(IOMemoryMap *) {}
    static void svcPageDone(void *p) { delete static_cast<GpuPage *>(p); }

    static TestEnv *gActiveEnv;

    void init(uint64_t budget_bytes, uint64_t render_reserve, bool surface_coherent)
    {
        gActiveEnv = this;
        const NativeAdrenoRingIo rio{&ring_hw, FakeRingHw::wr32, FakeRingHw::rd32, FakeRingHw::bar, nullptr, nullptr};
        const NativeAdrenoRingCache rcache{&ring_hw, FakeRingHw::pub, FakeRingHw::acq};
        assert(ring.attach(&rio, &rcache, ring_hw.ring_buf, sizeof(ring_hw.ring_buf), 0x200000,
                           ring_hw.memptrs, sizeof(ring_hw.memptrs), 0x300000) == kIOReturnSuccess);

        GpuSpaceConfig sc{39, 40, UINT64_C(1) << 39, 0x100000000ull, UINT64_C(1) << 39, true};
        uint64_t root = 0;
        assert(space.prepare(sc, &root) == kIOReturnSuccess);
        GpuSmmuBinding binding{{&smmu_hw, &smmu_io, FakeSmmu::verify, FakeSmmu::fault}, 0, 2, 0x20000};
        assert(space.attach(binding) == kIOReturnSuccess);

        MuyuGpuTurnipInfoParams ip{true, true, surface_coherent, UINT64_C(12) << 30};
        GpuInfo info = muyuGpuBuildA735Info(ip);
        info.budget_bytes = budget_bytes;

        GpuDeviceConfig dc{};
        dc.ring = &ring;
        dc.space = &space;
        dc.info = info;
        dc.output_bits = 40;
        dc.render_reserve = render_reserve;
        dc.surface_coherent = surface_coherent;
        dc.services = {this, svcAcquire, svcRelease, svcAwake, svcPlaced, svcPolled, svcRingFailed, svcLog,
                       svcSurface, svcWatch, svcWritten, svcDone, svcMap, svcUnmap, svcPageDone};
        assert(device.start(dc) == kIOReturnSuccess);
    }
};
TestEnv *TestEnv::gActiveEnv = nullptr;

/* ---- Test 1: GpuInfo SM8635 A735 constants ---- */

static void testA735GpuInfo()
{
    static_assert(sizeof(GpuInfo) == 72, "GpuInfo ABI size");
    static_assert(sizeof(GpuPage) == 16384, "GpuPage 16K size");

    gHostCpuPage = 16384;
    uint64_t reserve = 0;
    MuyuGpuTurnipInfoParams p{true, true, false, UINT64_C(12) << 30};
    GpuInfo info = muyuGpuBuildA735Info(p, &reserve);
    assert(info.chip_id == 0x43030b00u);
    assert(info.flags == GpuInfoCached);
    assert(info.gmem_base == 0x1000000ull);
    assert(info.uche_trap_base == 0x1fffffffff000ull);
    assert(info.gmem_bytes == 0x180000u);
    assert(info.highest_bank_bit == 16u);
    assert(info.ubwc_swizzle == 6u);
    assert(info.ubwc_version == 4u);
    assert(info.macrotile_mode == 1u);
    assert(info.max_bo_bytes == 0xFFFFC000ull);
    assert(info.max_bo_bytes % GpuCpuPageBytes() == 0);
    assert(info.budget_bytes == (UINT64_C(9) << 30));  /* 75% of 12 GiB */
    assert(reserve == (UINT64_C(1536) << 20));         /* 1.5 GiB WindowServer reserve */

    /* On 4 KiB page size, max_bo_bytes stays 0xFFFFF000 (4 KiB aligned). */
    gHostCpuPage = 4096;
    GpuInfo info_4k = muyuGpuBuildA735Info(p, &reserve);
    assert(info_4k.max_bo_bytes == 0xFFFFF000ull);
    assert(info_4k.max_bo_bytes % GpuCpuPageBytes() == 0);
    gHostCpuPage = 16384;

    /* Without IO coherence, GpuInfoCached must be 0. */
    MuyuGpuTurnipInfoParams nc{false, true, false, UINT64_C(16) << 30};
    GpuInfo info_nc = muyuGpuBuildA735Info(nc, &reserve);
    assert(info_nc.flags == 0u);
    assert(info_nc.budget_bytes == (UINT64_C(12) << 30)); /* 75% of 16 GiB */
    assert(reserve == (UINT64_C(1536) << 20));
}

/* ---- Test 2: GpuResidency budget + WindowServer reserve + 16K rounding + memoryless ---- */

static void testResidencyBudgetAndReserve()
{
    gHostCpuPage = 16384;
    TestEnv env;
    const uint64_t budget = 128ull << 20;
    const uint64_t reserve = 32ull << 20;
    env.init(budget, reserve, false);

    auto *app_page = new GpuPage{};
    auto *ws_page = new GpuPage{};
    GpuConnection *app = env.device.open(app_page, app_page, 100, "TestApp", false);
    GpuConnection *ws = env.device.open(ws_page, ws_page, 2, "WindowServer", true);
    assert(app && ws);

    GpuInfo app_info{}, ws_info{};
    env.device.info(app, &app_info);
    env.device.info(ws, &ws_info);
    /* 6b597dda: non-render-server apps hear budget - 2*render_reserve; render_server hears full budget. */
    assert(app_info.budget_bytes == 64ull << 20);
    assert(ws_info.budget_bytes == 128ull << 20);

    /* 16 KiB rounding for GpuBoNew: requesting 4096 B returns 16384 B. */
    GpuBoCreate req{0, 4096, GpuBoNew, GpuBoCached};
    GpuBoCreated small{};
    assert(env.device.createBo(app, reinterpret_cast<void *>(1), req, &small) == kIOReturnSuccess);
    assert(small.bytes == 16384);
    assert((small.iova & 0xffff) == 0);
    assert(env.device.closeHandle(app, small.handle) == kIOReturnSuccess);
    drainHostCalls();
    assert(env.device.wiredBytes() == 0);

    /* WindowServer holds 16 MiB out of its 32 MiB reserve -> keptLocked() is 16 MiB (not double-counted!). */
    GpuBoCreate ws_half_req{0, 16ull << 20, GpuBoNew, GpuBoNoCpu};
    GpuBoCreated ws_half{};
    assert(env.device.createBo(ws, reinterpret_cast<void *>(2), ws_half_req, &ws_half) == kIOReturnSuccess);
    /* Non-WS app can still allocate the full 96 MiB (128 - 32), then 16 KiB more must fail. */
    GpuBoCreate big_req{0, 96ull << 20, GpuBoNew, GpuBoNoCpu};
    GpuBoCreated big{};
    assert(env.device.createBo(app, reinterpret_cast<void *>(1), big_req, &big) == kIOReturnSuccess);
    GpuBoCreated over{};
    assert(env.device.createBo(app, reinterpret_cast<void *>(1), req, &over) == kIOReturnNoResources);

    /* WindowServer CAN allocate the remaining 16 MiB of its 32 MiB render_reserve! */
    GpuBoCreated ws_bo{};
    assert(env.device.createBo(ws, reinterpret_cast<void *>(2), ws_half_req, &ws_bo) == kIOReturnSuccess);
    assert(env.device.wiredBytes() == 128ull << 20);

    /* Unbacked (memoryless) BO charges 0 bytes even when budget is full! */
    GpuBoCreate lazy_req{0, 32768, GpuBoNew, GpuBoUnbacked | GpuBoNoCpu};
    GpuBoCreated lazy{};
    assert(env.device.createBo(app, reinterpret_cast<void *>(1), lazy_req, &lazy) == kIOReturnSuccess);
    assert(lazy.bytes == 32768);

    /* Budget is full (app 96 MiB + ws 32 MiB == 128 MiB): backing lazy must fail with kIOReturnNoResources. */
    uint32_t prev = 99;
    GpuBoState keep{lazy.handle, GpuBoKeep, 0};
    assert(env.device.setBoState(app, keep, &prev) == kIOReturnNoResources);

    /* Free app's 96 MiB; ws still holds its full 32 MiB reserve (keptLocked() == 0, no double-count!),
     * so app CAN back the lazy BO immediately without waiting for ws to release! */
    assert(env.device.closeHandle(app, big.handle) == kIOReturnSuccess);
    drainHostCalls();
    assert(env.device.setBoState(app, keep, &prev) == kIOReturnSuccess);
    assert(prev == GpuBoEmpty);
    assert(env.device.wiredBytes() == (32ull << 20) + 32768);

    assert(env.device.closeHandle(ws, ws_half.handle) == kIOReturnSuccess);
    assert(env.device.closeHandle(ws, ws_bo.handle) == kIOReturnSuccess);
    drainHostCalls();
    assert(env.device.wiredBytes() == 32768);

    env.device.close(app);
    env.device.forget(app);
    env.device.close(ws);
    env.device.forget(ws);
    drainHostCalls();
    assert(env.device.wiredBytes() == 0);
}

/* ---- Test 3: GpuTimeline + GpuScheduler RingDepth=2 + Rewind/Hang Revocation + Surface Sync ---- */

static void testSchedulerRewindAndSurfaceSync()
{
    gHostCpuPage = 16384;
    gHostSurfaceUncached = false;
    gHostPhysCleanInv = 0;
    gHostPhysInv = 0;

    TestEnv env;
    env.init(256ull << 20, 64ull << 20, false /* non-coherent IOSurface default */);

    FakeSurfaceObj surf{new HostMemDesc(65536, 16384), 42, 0, false};
    env.surf_table[0] = &surf;

    auto *p1 = new GpuPage{};
    auto *p2 = new GpuPage{};
    GpuConnection *c1 = env.device.open(p1, p1, 101, "BadApp", false);
    GpuConnection *c2 = env.device.open(p2, p2, 2, "WindowServer", true);

    /* Import IOSurface (id=42), drain async worker so pages wire & clean. */
    GpuBoCreate sreq{42, 0, GpuBoSurface, 0};
    GpuBoCreated sbo{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1), sreq, &sbo) == kIOReturnSuccess);
    drainHostCalls();
    assert(gHostPhysCleanInv >= 1); /* non-coherent surface cleaned on pin() */

    /* Allocate an IB BO for c1 and c2. */
    GpuBoCreate ib_req{0, 16384, GpuBoNew, GpuBoNoCpu};
    GpuBoCreated ib1{}, ib2{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1), ib_req, &ib1) == kIOReturnSuccess);
    assert(env.device.createBo(c2, reinterpret_cast<void *>(2), ib_req, &ib2) == kIOReturnSuccess);

    GpuQueueCreated q1{}, q2{};
    assert(env.device.createQueue(c1, &q1) == kIOReturnSuccess);
    assert(env.device.createQueue(c2, &q2) == kIOReturnSuccess);

    /* Submit 3 jobs on q1: RingDepth=2 puts 2 on ring, holds 3rd in software until 1st completes. */
    struct Submit1Ib1Surf { GpuSubmit h; GpuIb ib; GpuSurfaceUse su; };
    Submit1Ib1Surf s{};
    s.h = {q1.handle, 1, 1, 0, 0};
    s.ib = {ib1.iova, 4, 0};
    s.su = {sbo.handle, GpuSurfaceWrite, 0};

    uint64_t v1 = 0, v2 = 0, v3 = 0;
    assert(env.device.submit(c1, &s, sizeof(s), &v1) == kIOReturnSuccess && v1 == 1);
    assert(env.device.submit(c1, &s, sizeof(s), &v2) == kIOReturnSuccess && v2 == 2);
    assert(env.device.submit(c1, &s, sizeof(s), &v3) == kIOReturnSuccess && v3 == 3);
    assert(surf.writes_marked == 3);
    assert(env.ring.lastSubmitted() == 2); /* RingDepth=2! */

    /* Complete fence 1 -> 3rd job gets placed on ring (seq 3). */
    env.ring_hw.advanceFence(1);
    env.device.completed();
    env.device.retired();
    assert(p1->slots[q1.value_slot] == 1);
    assert(env.ring.lastSubmitted() == 3);

    /* Complete fences 2 and 3, verify waitSurface() returns immediately and invalidates CPU cache. */
    env.ring_hw.advanceFence(3);
    env.device.completed();
    env.device.retired();
    assert(p1->slots[q1.value_slot] == 3);
    GpuRun run{};
    const uint32_t inv_before = gHostPhysInv;
    assert(env.device.waitSurface(&surf, UINT64_MAX, &run) == kIOReturnSuccess);
    assert(run.seq == 3 && run.done > 0);
    assert(gHostPhysInv == inv_before + 1); /* invalidated CPU cache for non-coherent surface */

    /* Async Asked -> Wired waitSurface(): surface is imported and submitted BEFORE worker wires it;
     * waitSurface() starts while s->pages == Asked, worker wires & GPU completes during waitMoment(),
     * and waitSurface() MUST STILL invalidate CPU cache when surface_coherent=false! */
    FakeSurfaceObj surf2{new HostMemDesc(65536, 16384), 43, 0, false};
    env.surf_table[1] = &surf2;
    GpuBoCreate sreq2{43, 0, GpuBoSurface, 0};
    GpuBoCreated sbo2{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1), sreq2, &sbo2) == kIOReturnSuccess);
    /* Do NOT drainHostCalls() yet: surf2 is still in GpuSurfacePages::Asked! */
    Submit1Ib1Surf s2{};
    s2.h = {q1.handle, 1, 1, 0, 0};
    s2.ib = {ib1.iova, 4, 0};
    s2.su = {sbo2.handle, GpuSurfaceWrite, 0};
    uint64_t v4 = 0;
    assert(env.device.submit(c1, &s2, sizeof(s2), &v4) == kIOReturnSuccess && v4 == 4);
    assert(env.ring.lastSubmitted() == 3); /* held in holding_ while surf2 is Asked */

    static TestEnv *sHookEnv = nullptr;
    sHookEnv = &env;
    gOnBlockHook = []() {
        drainHostCalls(); /* transitions surf2 Asked -> Wired and pushes seq 4 onto ring */
        assert(sHookEnv->ring.lastSubmitted() == 4);
        sHookEnv->ring_hw.advanceFence(4);
        sHookEnv->device.completed();
        sHookEnv->device.retired();
    };
    GpuRun run2{};
    const uint32_t inv_before2 = gHostPhysInv;
    assert(env.device.waitSurface(&surf2, UINT64_MAX, &run2) == kIOReturnSuccess);
    assert(run2.seq == 4 && run2.done > 0);
    assert(gHostPhysInv == inv_before2 + 1); /* invalidated CPU cache after Asked -> Wired transition! */
    assert(gOnBlockHook == nullptr);
    sHookEnv = nullptr;

    /* Hang recovery & revocation: c1 hangs 3 times -> 4th submit returns kIOReturnNotPermitted;
     * c2 (WindowServer) job is replayed cleanly! */
    struct Submit1Ib { GpuSubmit h; GpuIb ib; };
    Submit1Ib j1{{q1.handle, 1, 0, 0, 0}, {ib1.iova, 4, 0}};
    Submit1Ib j2{{q2.handle, 1, 0, 0, 0}, {ib2.iova, 4, 0}};
    for (int hang = 0; hang < 3; ++hang) {
        uint64_t a = 0, b = 0;
        assert(env.device.submit(c1, &j1, sizeof(j1), &a) == kIOReturnSuccess);
        assert(env.device.submit(c2, &j2, sizeof(j2), &b) == kIOReturnSuccess);
        env.device.halt(true);
        uint32_t replayed = 0;
        assert(env.device.rewind(true, &replayed) == 1);
        assert(replayed == 1); /* c2's job replayed */
        assert(p1->slots[q1.fault_slot] == a);
        assert(p1->slots[q1.value_slot] == a);
        env.device.halt(false);
        env.device.retired();
        /* Complete the replayed c2 job. */
        env.ring_hw.advanceFence(env.ring.lastSubmitted());
        env.device.completed();
        env.device.retired();
        assert(p2->slots[q2.value_slot] == b);
    }
    uint64_t refused_val = 0;
    assert(env.device.submit(c1, &j1, sizeof(j1), &refused_val) == kIOReturnNotPermitted);

    /* 2-tick idle unwire of IOSurface. */
    env.device.tick();
    drainHostCalls();
    env.device.tick();
    drainHostCalls();
    env.device.tick();
    drainHostCalls();

    env.device.close(c1);
    env.device.forget(c1);
    env.device.close(c2);
    env.device.forget(c2);
    drainHostCalls();
    surf2.md->release();
    surf.md->release();
}

/* ---- Test 4: MuyuGpuGovernor + MuyuGpuTurnipDcvs frame deadline, resume jump, slumber, ceilings ---- */

static void testGovernorAndTurnipDcvs()
{
    MuyuGpuTurnipDcvs dcvs;
    MuyuGpuTurnipDcvsConfig cfg{};
    cfg.floorLevel = 1;
    cfg.topLevel = 11;
    cfg.windowMs = 16;
    cfg.idleMs = 64;
    cfg.slumberMs = 4000;
    cfg.touchBoostKhz = 736000;
    cfg.touchHoldMs = 300;

    uint64_t t = 1000000000ull; /* 1.0 s */
    dcvs.init(cfg, 1, t);
    assert(dcvs.level() == 1);

    /* Frame deadline test: running at L1 (255 MHz), a 9 ms frame aiming for an 8.33 ms (120 Hz) deadline
     * must boost well above L1 even though window busy was only 60%. */
    const uint64_t period = 8333333ull;
    dcvs.noteSubmit(t);
    dcvs.noteFrame(t, t + 9000000ull, t + period, period);
    t += 16000000ull;
    auto dec = dcvs.step(t, 16000000ull, 9600000ull /* 60% busy */, false);
    assert(dec.governorKhz >= 300000);
    assert(dec.wantLevel == 2); /* > 255 MHz -> needs ~303 MHz -> L2 (353 MHz), vs L1 without frame feedback */
    dcvs.commitVote(dec.wantLevel, t, true);

    /* Pause + Resume jump test: go idle for >= 64 ms -> governor pauses and clock drops to floor (L1).
     * Next submit wakes immediately with ResumeKhz=700000 -> SM8635 L6 (736 MHz)! */
    for (int i = 0; i < 6; ++i) {
        t += 16000000ull;
        dec = dcvs.step(t, 16000000ull, 0, false);
        dcvs.commitVote(dec.wantLevel, t, true);
    }
    assert(dec.idle);
    assert(dec.wantLevel == 1);
    assert(dcvs.governor().resuming());
    assert(dcvs.governor().khz() >= MuyuGpuGovernor::ResumeKhz);

    /* Next submit jumps straight to >= L6 (736 MHz)! */
    dcvs.noteSubmit(t);
    t += 1000000ull;
    dec = dcvs.step(t, 1000000ull, 500000ull, true);
    assert(!dec.idle);
    assert(dec.wantLevel >= 6); /* 736 MHz */
    dcvs.commitVote(dec.wantLevel, t, true);

    /* Thermal ceiling test: cap slot 0 at L4 (633 MHz) -> must clamp BOTH governor and input boost! */
    dcvs.setCeilingSlot(0, 4);
    dcvs.noteInput();
    t += 1000000ull;
    dec = dcvs.step(t, 1000000ull, 1000000ull, true);
    assert(dec.inputWake);
    assert(dec.wantLevel == 4); /* thermal cap wins over 736 MHz touch boost! */
    dcvs.setCeilingSlot(0, 0);  /* clear thermal cap */

    /* Slumber test: idle past touch hold (300 ms) + 4000 ms -> wantSlumber becomes true. */
    for (int i = 0; i < 10; ++i) {
        t += 500000000ull;
        dec = dcvs.step(t, 500000000ull, 0, false);
        dcvs.commitVote(dec.wantLevel, t, true);
    }
    assert(dec.idle);
    assert(dec.wantSlumber);

    /* Wave Z56 F6: below-ceiling or CPU-late frames NEVER trigger 1 s deaf guard. */
    MuyuGpuGovernor gov;
    uint64_t gt = 1000000000ull;
    for (int i = 0; i < int(MuyuGpuGovernor::LateFrames); ++i) {
        gov.frame(500000, 1100000, gt, gt + 12000000ull, gt + period, period);
        gt += period;
    }
    gov.window(gt, 500000, 800);
    assert(!gov.deaf());

    /* CPU-late submission (done-since < period) at ceiling also never triggers deaf guard. */
    for (int i = 0; i < int(MuyuGpuGovernor::LateFrames); ++i) {
        gov.frame(1100000, 1100000, gt, gt + 5000000ull, gt + 4000000ull, period);
        gt += period;
    }
    gov.window(gt, 1100000, 800);
    assert(!gov.deaf());

    /* Ceiling-bound GPU-slow frames (khz >= top_khz && done-since >= period) DO trigger 1 s deaf guard. */
    for (int i = 0; i < int(MuyuGpuGovernor::LateFrames); ++i) {
        gov.frame(1100000, 1100000, gt, gt + 12000000ull, gt + period, period);
        gt += period;
    }
    gov.window(gt, 1100000, 800);
    assert(gov.deaf());
    gov.window(gt + MuyuGpuGovernor::GiveUpNs, 1100000, 800);
    assert(!gov.deaf());

    /* Touch-active window suppresses unhurried_ even when frames are far apart. */
    for (int i = 0; i <= int(MuyuGpuGovernor::SlowFrames); ++i) {
        gov.frame(900000, 1100000, gt, gt + 5000000ull, gt + period, period);
        gt += period * 2;
    }
    gov.window(gt, 900000, 300, /*touch_active=*/true);
    assert(!gov.unhurried());
    gov.window(gt + period, 900000, 300, /*touch_active=*/false);
    assert(gov.unhurried());

    /* Rapid synchronous submit burst (e.g. waitUntilCompleted loop with 60% busy, >=4 submits/16ms)
     * ramps directly to top OPP (L11 1100 MHz), preserves real busyPermille for AB BW quantization,
     * and drops cleanly back to floor after idleMs. */
    MuyuGpuTurnipDcvs syncDcvs;
    MuyuGpuTurnipDcvsConfig scfg{};
    scfg.floorLevel = 1;
    scfg.topLevel = 11;
    scfg.windowMs = 16;
    scfg.idleMs = 64;
    uint64_t st = 1000000000ull;
    syncDcvs.init(scfg, 5u, st); // start at L5 (684 MHz)
    for (int i = 0; i < 6; ++i) syncDcvs.noteSubmit(st + uint64_t(i) * 2000000ull);
    const auto sd1 = syncDcvs.step(st + 16000000ull, 16000000ull, 9600000ull, true); // 600 permille, 6 submits
    assert(sd1.windowClosed && sd1.busyPermille == 600u);
    assert(sd1.wantLevel == 11u && sd1.voteChanged);
    syncDcvs.commitVote(sd1.wantLevel, st + 16000000ull, true);

    /* Light 60 Hz UI (1 submit in 16 ms at 600 permille) does NOT trigger sync-burst ramp to L11. */
    MuyuGpuTurnipDcvs lightDcvs;
    lightDcvs.init(scfg, 5u, st);
    lightDcvs.noteSubmit(st + 1000000ull);
    const auto ld1 = lightDcvs.step(st + 16000000ull, 16000000ull, 9600000ull, true);
    assert(ld1.windowClosed && ld1.busyPermille == 600u);
    assert(ld1.wantLevel < 11u);
}

/* ---- Test 5: Wave Z53 B3-KMD (GpuBoNoCpu coherent WB-IS, Volatile skip restore) + B5 surface hash ---- */

static void testZ53PrivateBoCoherentAndSurfaceHash()
{
    gHostCpuPage = 16384;
    TestEnv env;
    env.init(256ull << 20, 64ull << 20, true);
    auto *p1 = new GpuPage{};
    GpuConnection *c1 = env.device.open(p1, p1, 501, "Z53App", false);
    assert(c1 != nullptr);

    /* Private BO (GpuBoNew | GpuBoNoCpu) under GpuInfoCached (hw_cached=1):
     * routed through WB-IS + VM_WIMG_DEFAULT -> ZERO GpuCacheReassertWriteCombined, ZERO GpuCacheRestoreDefault! */
    gHostReassertWcCalls = gHostRestoreDefCalls = 0;
    GpuBoCreated priv{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1),
                               {0, 64ull << 10, GpuBoNew, GpuBoNoCpu}, &priv) == kIOReturnSuccess);
    assert(gHostReassertWcCalls == 0u);
    assert(env.device.closeHandle(c1, priv.handle) == kIOReturnSuccess);
    drainHostCalls();
    assert(gHostRestoreDefCalls == 0u);

    /* Real CPU-mapped WC BO (GpuBoNew, flags=0): ALWAYS restores default pmap attributes on unwire
     * (including Volatile) so VM_WIMG_WCOMB is never leaked back to XNU VM! */
    gHostReassertWcCalls = gHostRestoreDefCalls = 0;
    GpuBoCreated wc{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1),
                               {0, 64ull << 10, GpuBoNew, 0u}, &wc) == kIOReturnSuccess);
    assert(gHostReassertWcCalls == 1u);
    uint32_t before = 0;
    assert(env.device.setBoState(c1, {wc.handle, GpuBoVolatile, 0u}, &before) == kIOReturnSuccess);
    drainHostCalls();
    assert(gHostRestoreDefCalls == 1u); /* Volatile restores VM_WIMG_USE_DEFAULT before handing pages to XNU VM */
    assert(env.device.setBoState(c1, {wc.handle, GpuBoKeep, 0u}, &before) == kIOReturnSuccess);
    assert(gHostReassertWcCalls == 2u);
    assert(env.device.closeHandle(c1, wc.handle) == kIOReturnSuccess);
    drainHostCalls();
    assert(gHostRestoreDefCalls == 2u); /* Destroy restores default attributes cleanly! */

    /* Surface hash table: verify distinct surface vs watch pointers in importSurface() & waitSurface(). */
    FakeSurfaceObj s0{new HostMemDesc(65536, 16384), 700, 0, false};
    env.surf_table[0] = &s0;
    GpuBoCreated imp1{}, imp2{};
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1), {700, 0, GpuBoSurface, 0}, &imp1) == kIOReturnSuccess);
    assert(env.device.createBo(c1, reinterpret_cast<void *>(1), {700, 0, GpuBoSurface, 0}, &imp2) == kIOReturnSuccess);
    assert(imp1.iova == imp2.iova); /* fast-path hash hit */
    GpuRun run{};
    assert(env.device.waitSurface(&s0, UINT64_MAX, &run) == kIOReturnSuccess);
    assert(env.device.closeHandle(c1, imp1.handle) == kIOReturnSuccess);
    assert(env.device.closeHandle(c1, imp2.handle) == kIOReturnSuccess);
    env.device.close(c1);
    env.device.forget(c1);
    drainHostCalls();
    s0.md->release();
    env.surf_table[0] = nullptr;
}

int main()
{
    testA735GpuInfo();
    testResidencyBudgetAndReserve();
    testSchedulerRewindAndSurfaceSync();
    testGovernorAndTurnipDcvs();
    testZ53PrivateBoCoherentAndSurfaceHash();
    for (A830Call *c : gCalls) delete c;
    printf("muyu_turnip_core_governor_host: ALL PASSED\n");
    return 0;
}
