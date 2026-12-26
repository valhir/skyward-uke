/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests (ASan + UBSan) for Wave Z44 GPU KMD + DCVS + Track 3 items. */
#include <assert.h>
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>

#include "ArmSmmu4K.h"
#include "ArmSmmu4KPaged.h"
#include "ArmSmmu4KProgram.h"
#include "GpuDevice.h"
#include "GpuMemory.h"
#include "GpuSpace.h"
#include "IOKit/IOBufferMemoryDescriptor.h"
#include "IOKit/IOLib.h"
#include "MuyuGpuGovernor.h"
#include "MuyuGpuTurnipBridge.h"
#include "NativeAdrenoGlBroker.h"
#include "NativeAdrenoRing.h"
#include "../../../common/power/MuyuBusArbiter.h"

/* Real diagnostic symbols referenced by NativeAdrenoRing.cpp. */
extern "C" {
volatile uint32_t native_adreno_diag = 0u;
extern volatile uint32_t native_adreno_ring_log[4][4 + 112];
extern volatile uint32_t native_adreno_ring_log_count;
}

/* Deterministic host stubs for GpuMemory / GpuSpace / GpuDevice. */
task_t kernel_task = nullptr;
static uint64_t gNowAbs = 1000000000ull;
uint64_t a830Now(void) { return gNowAbs; }
uint64_t a830NsToAbs(uint64_t ns) { return ns; }
uint64_t a830AbsToNs(uint64_t abs) { return abs; }
int a830AssertWait(void *, uint64_t, bool) { return A830WaitAwakened; }
int a830Block(void) { return A830WaitAwakened; }
void a830ClearWait(void) {}
void a830Wakeup(void *) {}
struct A830Call { A830CallFn fn; void *p0; };
A830Call *a830CallAllocate(A830CallFn fn, void *p0) { return new A830Call{fn, p0}; }
bool a830CallEnter(A830Call *) { return true; }
bool a830CallEnterDelayed(A830Call *, uint64_t) { return true; }
bool a830CallCancel(A830Call *) { return true; }
void a830SleepUs(uint32_t) {}
void a830DelayUs(uint32_t) {}

size_t GpuCpuPageBytes() { return 16384u; }
bool GpuCpuPagesFit() { return true; }
IOReturn GpuCacheMaintain(void *, size_t, GpuCacheOperation) { return kIOReturnSuccess; }
IOReturn GpuCacheMaintainPhysical(const GpuSpan *, size_t, GpuCacheOperation) { return kIOReturnSuccess; }
IOReturn GpuCacheSetWriteCombined(const GpuSpan *, size_t, bool, bool) { return kIOReturnSuccess; }
IOReturn GpuCacheReassertWriteCombined(const GpuSpan *, size_t, uint32_t *, bool) { return kIOReturnSuccess; }
IOReturn GpuCacheRestoreDefault(const GpuSpan *, size_t, bool) { return kIOReturnSuccess; }
bool GpuPagesUncached(const GpuSpan *, size_t) { return false; }

static uint64_t gNextPhys = 0x200000000ull;
struct HostMemDesc : public IOBufferMemoryDescriptor {
    uint8_t *buf = nullptr;
    size_t len = 0;
    uint64_t pa = 0;
    uint32_t refs = 1;
    IOOptionBits purge_state = kIOMemoryPurgeableNonVolatile;
    HostMemDesc(size_t bytes, size_t align) {
        len = bytes;
        const size_t a = align < 4096 ? 4096 : align;
        assert(posix_memalign(reinterpret_cast<void **>(&buf), a, bytes) == 0 && buf);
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
    addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits) override {
        if (offset >= len) return 0;
        if (length) *length = len - offset;
        return pa + offset;
    }
    IOReturn setPurgeable(IOOptionBits newState, IOOptionBits *oldState) override {
        if (oldState) *oldState = purge_state;
        if (newState != kIOMemoryPurgeableKeepCurrent) purge_state = newState;
        return kIOReturnSuccess;
    }
};
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
    task_t, IOOptionBits, size_t capacity, uint64_t mask) {
    return new HostMemDesc(capacity, (mask & 0x3fff) == 0 ? 16384 : 4096);
}
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(
    task_t, IOOptionBits, size_t capacity, size_t alignment) {
    return new HostMemDesc(capacity, alignment);
}
IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t, size_t len, IOOptionBits, task_t) {
    return new HostMemDesc(len, 16384);
}

static void checkEq(bool cond, const char *msg, int line)
{
    if (!cond) {
        fprintf(stderr, "FAIL line %d: %s\n", line, msg);
        exit(1);
    }
}
#define CHECK(expr) checkEq((expr), #expr, __LINE__)

/* ---- 1. Turnip IFPC default off & idle != slumber ---- */
static void testIfpcDefaultsAndCollapsePolicy()
{
    CHECK(muyuGpuTurnipDefaultIfpc(true) == 0u);
    CHECK(muyuGpuTurnipDefaultIfpc(false) == 1u);

    MuyuGpuTurnipDcvsDecision dec{};
    dec.idle = true;
    dec.wantSlumber = false;
    dec.inputWake = false;
    /* 64 ms idle alone MUST NOT short-circuit slumberMs=4000 into collapse. */
    CHECK(!muyuGpuTurnipShouldAllowCollapse(dec, false));

    dec.wantSlumber = true;
    CHECK(muyuGpuTurnipShouldAllowCollapse(dec, false));
    CHECK(!muyuGpuTurnipShouldAllowCollapse(dec, true));

    dec.inputWake = true;
    CHECK(!muyuGpuTurnipShouldAllowCollapse(dec, false));
}

/* ---- 2. Lock-free svcAcquire() / MuyuGpuTurnipPowerGate ---- */
struct FakeIfpc {
    std::atomic<uint32_t> holdCalls{0};
    std::atomic<uint32_t> collapseCalls{0};
    static void hold(void *c) { static_cast<FakeIfpc *>(c)->holdCalls.fetch_add(1, std::memory_order_acq_rel); }
    static void collapse(void *c) { static_cast<FakeIfpc *>(c)->collapseCalls.fetch_add(1, std::memory_order_acq_rel); }
};

static void testLockFreePowerGate()
{
    FakeIfpc fx;
    MuyuGpuTurnipPowerGate gate;

    /* IFPC disabled: GxUp immediately, zero hold calls. */
    gate.init(false);
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxUp);
    for (int i = 0; i < 1000; ++i) {
        CHECK(gate.acquire(false, false, FakeIfpc::hold, &fx) == kIOReturnSuccess);
        CHECK(gate.ringUsers() == 1u);
        gate.release();
        CHECK(gate.ringUsers() == 0u);
    }
    CHECK(fx.holdCalls.load() == 0u);
    CHECK(!gate.tryCollapse(false, FakeIfpc::collapse, &fx));

    /* Rejected states. */
    CHECK(gate.acquire(true, false, FakeIfpc::hold, &fx) == kIOReturnNotResponding);
    gate.setSuspended(true);
    CHECK(gate.acquire(false, false, FakeIfpc::hold, &fx) == kIOReturnNotReady);
    gate.setSuspended(false);
    gate.setRecovering(true);
    CHECK(gate.acquire(false, false, FakeIfpc::hold, &fx) == kIOReturnNotReady);
    gate.setRecovering(false);

    /* IFPC enabled: starts GxCollapsed -> first acquire wakes once, next 999 are lock-free (0 hold calls). */
    gate.init(true);
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxCollapsed);
    CHECK(gate.acquire(false, true, FakeIfpc::hold, &fx) == kIOReturnSuccess);
    CHECK(fx.holdCalls.load() == 1u);
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxUp);

    /* While a ring user holds acquire(), tryCollapse() MUST abort! */
    CHECK(!gate.tryCollapse(true, FakeIfpc::collapse, &fx));
    CHECK(fx.collapseCalls.load() == 0u);
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxUp);
    gate.release();

    for (int i = 0; i < 999; ++i) {
        CHECK(gate.acquire(false, true, FakeIfpc::hold, &fx) == kIOReturnSuccess);
        gate.release();
    }
    CHECK(fx.holdCalls.load() == 1u); /* zero slow-path calls while GxUp! */

    /* Idle collapse succeeds with 0 ring users; next acquire wakes again. */
    CHECK(gate.tryCollapse(true, FakeIfpc::collapse, &fx));
    CHECK(fx.collapseCalls.load() == 1u);
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxCollapsed);
    CHECK(gate.acquire(false, true, FakeIfpc::hold, &fx) == kIOReturnSuccess);
    CHECK(fx.holdCalls.load() == 2u);
    gate.release();

    /* tryBeginRecovery() mutual exclusion: exactly ONE of 4 concurrent callers wins. */
    CHECK(gate.tryBeginRecovery());
    CHECK(!gate.tryBeginRecovery());
    gate.setRecovering(false);
    std::atomic<uint32_t> recoveryWinners{0};
    std::vector<std::thread> racers;
    for (int t = 0; t < 4; ++t) {
        racers.emplace_back([&]() {
            if (gate.tryBeginRecovery())
                recoveryWinners.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto &r : racers) r.join();
    CHECK(recoveryWinners.load() == 1u);
    CHECK(gate.recovering());
    gate.setRecovering(false);

    /* ensureUp() waits through GxWaking until GxUp. */
    gate.init(true);
    gate.setGxStateForTest(MuyuGpuTurnipPowerGate::GxWaking);
    std::thread waker([&]() {
        std::this_thread::yield();
        gate.setGxStateForTest(MuyuGpuTurnipPowerGate::GxUp);
    });
    CHECK(gate.ensureUp(true, FakeIfpc::hold, &fx));
    waker.join();
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxUp);

    /* ensureUp() waits through GxCollapsing -> GxCollapsed, then wakes via hold_gx to GxUp. */
    const uint32_t holdsBefore = fx.holdCalls.load();
    gate.setGxStateForTest(MuyuGpuTurnipPowerGate::GxCollapsing);
    std::thread collapser([&]() {
        std::this_thread::yield();
        gate.setGxStateForTest(MuyuGpuTurnipPowerGate::GxCollapsed);
    });
    CHECK(gate.ensureUp(true, FakeIfpc::hold, &fx));
    collapser.join();
    CHECK(gate.gxState() == MuyuGpuTurnipPowerGate::GxUp);
    CHECK(fx.holdCalls.load() == holdsBefore + 1u);

    /* Multi-threaded stress under ASan/UBSan. */
    std::atomic<bool> stop{false};
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                if (gate.acquire(false, true, FakeIfpc::hold, &fx) == kIOReturnSuccess) {
                    gate.release();
                }
            }
        });
    }
    for (int i = 0; i < 200; ++i) {
        (void)gate.tryCollapse(true, FakeIfpc::collapse, &fx);
    }
    stop.store(true, std::memory_order_relaxed);
    for (auto &w : workers) w.join();
    CHECK(gate.ringUsers() == 0u);
}

/* ---- 3 & 4. noteFrame() wake + counter & 900000 L8 boost ---- */
static void testGovernorBoostAndNoteFrame()
{
    CHECK(MuyuGpuGovernor::ResumeKhz == 900000u);
    MuyuGpuTurnipDcvsConfig cfg{};
    CHECK(cfg.touchBoostKhz == 900000u);

    MuyuGpuTurnipDcvs dcvs;
    uint64_t t = 1000000000ull;
    dcvs.init(cfg, 1u, t);
    CHECK(dcvs.levelAtLeast(900000u) == 8u);
    CHECK(dcvs.frameHits() == 0u);

    const uint64_t period = 8333333ull;
    /* On-time short frame: no wake, no hit. */
    CHECK(!dcvs.noteFrame(t, t + 2000000ull, t + period, period));
    CHECK(dcvs.frameHits() == 0u);

    /* Late 9 ms frame aiming for 8.33 ms deadline -> wake=true & frameHits==1. */
    const uint64_t t2 = t + 10000000ull;
    CHECK(dcvs.noteFrame(t2, t2 + 9000000ull, t2 + period, period));
    CHECK(dcvs.frameHits() == 1u);

    /* Step idle past 64 ms -> pauses governor; next submit resumes straight to L8 (900 MHz)! */
    MuyuGpuTurnipDcvsDecision dec{};
    for (int i = 0; i < 6; ++i) {
        t += 16000000ull;
        dec = dcvs.step(t, 16000000ull, 0ull, false);
        dcvs.commitVote(dec.wantLevel, t, true);
    }
    CHECK(dec.idle);
    CHECK(dec.wantLevel == 1u);
    CHECK(!dec.wantSlumber); /* 64-96 ms idle MUST NOT trigger 4000 ms slumber! */

    /* Stale frame from before current level change returns false without bumping frameHits. */
    const uint64_t prevHits = dcvs.frameHits();
    CHECK(!dcvs.noteFrame(t - 50000000ull, t - 40000000ull, t - 45000000ull, period));
    CHECK(dcvs.frameHits() == prevHits);

    /* Resume jumps straight to L8 (900 MHz)! */
    dcvs.noteSubmit(t);
    t += 1000000ull;
    dec = dcvs.step(t, 1000000ull, 500000ull, true);
    CHECK(!dec.idle);
    CHECK(dec.wantLevel == 8u);
    dcvs.commitVote(dec.wantLevel, t, true);

    /* Input boost holds L8 (900 MHz) when not thermally capped. */
    dcvs.noteInput();
    t += 1000000ull;
    dec = dcvs.step(t, 1000000ull, 100000ull, false);
    CHECK(dec.inputWake);
    CHECK(dec.wantLevel == 8u);
}

/* ---- 5. HFI abQuantize ---- */
static void testAbQuantize()
{
    const uint32_t top = MuyuGpuTurnipDcvs::kBwKbps[MuyuGpuTurnipDcvs::kBwLevels - 1u];
    CHECK(top == 16500000u);
    CHECK(muyuGpuAbQuantize(0u, top) == (1u << 8));
    CHECK(muyuGpuAbQuantize(1u, top) == ((1u << 16) | (1u << 8)));
    CHECK(muyuGpuAbQuantize(top, top) == ((0x4000u << 16) | (1u << 8)));
    CHECK(muyuGpuAbQuantize(top * 4u, top) == ((0xFFFEu << 16) | (1u << 8)));
    CHECK(muyuGpuAbQuantize(5u, 0u) == kMuyuGpuHfiBwNoAb);

    /* abSupported=false keeps raw bus index for backward compatibility. */
    CHECK(muyuGpuHfiBwWord(6u, false, 500u, MuyuGpuTurnipDcvs::kBwKbps, MuyuGpuTurnipDcvs::kBwLevels) == 6u);

    /* abSupported=true encodes quantized AB in [31:16], valid bit in [8], IB index in [7:0]. */
    const uint32_t half = muyuGpuHfiBwWord(6u, true, 500u, MuyuGpuTurnipDcvs::kBwKbps, MuyuGpuTurnipDcvs::kBwLevels);
    CHECK((half & 0xFFu) == 6u);
    CHECK((half & (1u << 8)) != 0u);
    CHECK((half >> 16) == 0x8000u);
}

/* ---- 6. surface-coherent default on probe pass ---- */
static void testSurfaceCoherentDefault()
{
    CHECK(muyuGpuTurnipDefaultSurfaceCoherent(true, false, 0u) == 1u);
    CHECK(muyuGpuTurnipDefaultSurfaceCoherent(true, true, 0u) == 0u);
    CHECK(muyuGpuTurnipDefaultSurfaceCoherent(true, true, 1u) == 1u);
    CHECK(muyuGpuTurnipDefaultSurfaceCoherent(false, false, 1u) == 0u);
    CHECK(muyuGpuTurnipDefaultSurfaceCoherent(false, true, 1u) == 0u);
}

/* ---- 7. Contiguous bit 52 mapping/unmapping/audit in ArmSmmu4KPaged.c ---- */
struct Pool4K {
    static constexpr size_t kCap = 64;
    alignas(4096) uint64_t pages[kCap][512];
    bool used[kCap] = {};
    static constexpr uint64_t kBase = 0x80000000ull;

    static int alloc(void *c, uint64_t *pa, volatile uint64_t **cpu) {
        auto *p = static_cast<Pool4K *>(c);
        for (size_t i = 0; i < kCap; ++i) {
            if (!p->used[i]) {
                p->used[i] = true;
                *pa = kBase + i * 4096ull;
                *cpu = p->pages[i];
                return 0;
            }
        }
        return 1;
    }
    static void rel(void *c, uint64_t pa, volatile uint64_t *) {
        auto *p = static_cast<Pool4K *>(c);
        p->used[(pa - kBase) / 4096ull] = false;
    }
    static volatile uint64_t *cpuOf(void *c, uint64_t pa) {
        auto *p = static_cast<Pool4K *>(c);
        if (pa < kBase || pa >= kBase + kCap * 4096ull || (pa & 4095ull)) return nullptr;
        return p->pages[(pa - kBase) / 4096ull];
    }
    static int pub(void *, volatile uint64_t *, size_t) { return 0; }
    static int owns(void *, uint64_t pa, uint64_t bytes) {
        return pa < kBase + kCap * 4096ull && pa + bytes > kBase;
    }
};

struct SegRuns {
    const uint64_t *pas;
    const uint64_t *lens;
    size_t count;
    static int next(void *c, uint64_t off, uint64_t *pa, uint64_t *bytes) {
        auto *s = static_cast<SegRuns *>(c);
        uint64_t at = 0;
        for (size_t i = 0; i < s->count; ++i) {
            if (off < at + s->lens[i]) {
                *pa = s->pas[i] + (off - at);
                *bytes = s->lens[i] - (off - at);
                return 0;
            }
            at += s->lens[i];
        }
        return 1;
    }
};

static void testContiguousBit52()
{
    Pool4K pool{};
    ArmSmmu4KPagedSpace sp{};
    const ArmSmmu4KPagedConfig cfg{39u, 40u, 0x100000000ull, UINT64_C(1) << 39};
    const ArmSmmu4KPagedPages ops{&pool, Pool4K::alloc, Pool4K::rel, Pool4K::cpuOf, Pool4K::pub, Pool4K::owns};
    CHECK(ArmSmmu4KPagedInit(&sp, &cfg, &ops) == ArmSmmu4KSuccess);
    const ArmSmmu4KPagedAttrs attrs{ArmSmmu4KRead | ArmSmmu4KWrite, 1u, 3u};

    /* Case A: 4 physically contiguous 16 KiB XNU pages -> 64 KiB aligned run gets bit 52 on all 16 PTEs. */
    const uint64_t pasA[4] = {0x90000000ull, 0x90004000ull, 0x90008000ull, 0x9000c000ull};
    const uint64_t lensA[4] = {16384ull, 16384ull, 16384ull, 16384ull};
    SegRuns srA{pasA, lensA, 4};
    ArmSmmu4KPagedRuns runsA{&srA, SegRuns::next};
    const uint64_t vaA = 0x100000000ull;
    size_t need = 0;
    CHECK(ArmSmmu4KPagedNeed(&sp, vaA, 65536ull, &need) == ArmSmmu4KSuccess);
    ArmSmmu4KPagedReservation res{};
    CHECK(ArmSmmu4KPagedReserve(&sp, need, &res) == ArmSmmu4KSuccess);
    ArmSmmu4KPagedPlan plan{};
    CHECK(ArmSmmu4KPagedMap(&sp, &res, vaA, 65536ull, &runsA, &attrs, &plan) == ArmSmmu4KSuccess);
    for (unsigned i = 0; i < 16; ++i) {
        uint64_t desc = 0;
        CHECK(ArmSmmu4KPagedLookup(&sp, vaA + i * 4096ull, &desc) == ArmSmmu4KSuccess);
        CHECK((desc & ARM_SMMU_4K_PTE_CONTIGUOUS) != 0ull);
        CHECK((desc & ~ARM_SMMU_4K_PTE_CONTIGUOUS) == ArmSmmu4KPagedLeaf(&attrs, 0x90000000ull + i * 4096ull));
    }
    ArmSmmu4KPagedRecord recA{vaA, 65536ull, attrs, &runsA};
    ArmSmmu4KPagedAuditResult ar{};
    CHECK(ArmSmmu4KPagedAudit(&sp, &recA, 1, &ar) == ArmSmmu4KSuccess);

    /* Partial unmap of middle 16 KiB [4..7]: surviving peers MUST drop bit 52 & plan MUST be ASID. */
    uint64_t retired[4] = {};
    ArmSmmu4KPagedPlan uplan{};
    CHECK(ArmSmmu4KPagedUnmap(&sp, vaA + 16384ull, 16384ull, &attrs, retired, 4, &uplan) == ArmSmmu4KSuccess);
    CHECK(uplan.kind == ArmSmmu4KPagedTlbAsid);
    for (unsigned i = 0; i < 16; ++i) {
        uint64_t desc = 0;
        CHECK(ArmSmmu4KPagedLookup(&sp, vaA + i * 4096ull, &desc) == ArmSmmu4KSuccess);
        if (i >= 4 && i < 8) {
            CHECK(desc == 0ull);
        } else {
            CHECK((desc & ARM_SMMU_4K_PTE_CONTIGUOUS) == 0ull);
            CHECK(desc == ArmSmmu4KPagedLeaf(&attrs, 0x90000000ull + i * 4096ull));
        }
    }

    /* Case B: Unaligned 64 KiB PA must NOT set bit 52. */
    const uint64_t pasB[1] = {0x91004000ull};
    const uint64_t lensB[1] = {65536ull};
    SegRuns srB{pasB, lensB, 1};
    ArmSmmu4KPagedRuns runsB{&srB, SegRuns::next};
    const uint64_t vaB = 0x100020000ull;
    CHECK(ArmSmmu4KPagedNeed(&sp, vaB, 65536ull, &need) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedReserve(&sp, need, &res) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedMap(&sp, &res, vaB, 65536ull, &runsB, &attrs, &plan) == ArmSmmu4KSuccess);
    for (unsigned i = 0; i < 16; ++i) {
        uint64_t desc = 0;
        CHECK(ArmSmmu4KPagedLookup(&sp, vaB + i * 4096ull, &desc) == ArmSmmu4KSuccess);
        CHECK((desc & ARM_SMMU_4K_PTE_CONTIGUOUS) == 0ull);
    }

    /* Case C: Audit catches a single corrupted bit 52 entry. */
    const uint64_t pasC[1] = {0x92000000ull};
    const uint64_t lensC[1] = {65536ull};
    SegRuns srC{pasC, lensC, 1};
    ArmSmmu4KPagedRuns runsC{&srC, SegRuns::next};
    const uint64_t vaC = 0x100040000ull;
    CHECK(ArmSmmu4KPagedNeed(&sp, vaC, 65536ull, &need) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedReserve(&sp, need, &res) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedMap(&sp, &res, vaC, 65536ull, &runsC, &attrs, &plan) == ArmSmmu4KSuccess);
    /* Corrupt entry 3 by clearing bit 52 via direct L3 table pointer. */
    const volatile uint64_t *l2 = Pool4K::cpuOf(&pool, sp.root[(vaC >> 30) & 511] & 0x0000fffffffff000ull);
    volatile uint64_t *l3 = const_cast<volatile uint64_t *>(Pool4K::cpuOf(&pool, l2[(vaC >> 21) & 511] & 0x0000fffffffff000ull));
    l3[((vaC >> 12) & 511) + 3] &= ~ARM_SMMU_4K_PTE_CONTIGUOUS;
    const uint64_t pasA0[1] = {0x90000000ull}, lensA0[1] = {16384ull};
    const uint64_t pasA1[1] = {0x90008000ull}, lensA1[1] = {32768ull};
    SegRuns srA0{pasA0, lensA0, 1}, srA1{pasA1, lensA1, 1};
    ArmSmmu4KPagedRuns runsA0{&srA0, SegRuns::next}, runsA1{&srA1, SegRuns::next};
    ArmSmmu4KPagedRecord recs[4] = {
        {vaA, 16384ull, attrs, &runsA0},
        {vaA + 32768ull, 32768ull, attrs, &runsA1},
        {vaB, 65536ull, attrs, &runsB},
        {vaC, 65536ull, attrs, &runsC},
    };
    CHECK(ArmSmmu4KPagedAudit(&sp, recs, 4, &ar) == ArmSmmu4KStateMismatch);
    /* Restore bit 52 -> Audit passes again. */
    l3[((vaC >> 12) & 511) + 3] |= ARM_SMMU_4K_PTE_CONTIGUOUS;
    CHECK(ArmSmmu4KPagedAudit(&sp, recs, 4, &ar) == ArmSmmu4KSuccess);

    /* Full unmap of vaC clears cleanly. */
    CHECK(ArmSmmu4KPagedUnmap(&sp, vaC, 65536ull, &attrs, retired, 4, &uplan) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedUnmap(&sp, vaB, 65536ull, &attrs, retired, 4, &uplan) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedUnmap(&sp, vaA, 16384ull, &attrs, retired, 4, &uplan) == ArmSmmu4KSuccess);
    CHECK(ArmSmmu4KPagedUnmap(&sp, vaA + 32768ull, 32768ull, &attrs, retired, 4, &uplan) == ArmSmmu4KSuccess);
    ArmSmmu4KPagedTeardown(&sp);
}

/* ---- 8. GpuSpace::invalidate() runs WITHOUT holding GpuSpace::lock_ ---- */
struct FakeSmmuTlbi {
    GpuSpace *space = nullptr;
    std::atomic<uint32_t> tlbiCalls{0};
    std::atomic<bool> reenteredOk{false};
    uint32_t regs[0x1000] = {};

    static int wr32(void *c, size_t off, uint32_t v) {
        auto *f = static_cast<FakeSmmuTlbi *>(c);
        if (off < sizeof(f->regs)) f->regs[off / 4] = v;
        /* TLBSYNC write triggers re-entrant readable()/ownerAt() on GpuSpace:
         * would DEADLOCK immediately if GpuSpace::lock_ were held during invalidate()! */
        if ((off & 0xFFFu) == 0x7F0u) {
            f->tlbiCalls.fetch_add(1, std::memory_order_relaxed);
            if (f->space) {
                (void)f->space->ownerAt(0x100000000ull);
                f->reenteredOk.store(true, std::memory_order_release);
            }
        }
        return 0;
    }
    static int rd32(void *, size_t, uint32_t *v) { *v = 0u; return 0; } /* TLBSTATUS idle immediately */
    static int wr64(void *, size_t, uint64_t) { return 0; }
    static int rd64(void *, size_t, uint64_t *v) { *v = 0u; return 0; }
    static int bar(void *) { return 0; }
    static IOReturn verify(void *, unsigned) { return kIOReturnSuccess; }
    static IOReturn fault(void *, unsigned) { return kIOReturnSuccess; }
};

static void testGpuSpaceInvalidateOffLock()
{
    GpuSpace space;
    uint64_t root = 0;
    GpuSpaceConfig sc{39u, 40u, UINT64_C(1) << 39, 0x100000000ull, UINT64_C(1) << 39, true};
    CHECK(space.prepare(sc, &root) == kIOReturnSuccess);

    FakeSmmuTlbi smmu;
    smmu.space = &space;
    ArmSmmu4KIo io{&smmu, 0x10000u, FakeSmmuTlbi::rd32, FakeSmmuTlbi::rd64, FakeSmmuTlbi::wr32, FakeSmmuTlbi::wr64, FakeSmmuTlbi::bar};
    GpuSmmuBinding bind{{&smmu, &io, FakeSmmuTlbi::verify, FakeSmmuTlbi::fault}, 0u, 2u, 0x4000u};
    CHECK(space.attach(bind) == kIOReturnSuccess);

    GpuMemory mem;
    GpuRange range{};
    CHECK(mem.allocate(65536ull, 40u, false) == kIOReturnSuccess);
    CHECK(space.reserve(&range, 65536ull) == kIOReturnSuccess);
    CHECK(space.map(&range, mem, {ArmSmmu4KRead | ArmSmmu4KWrite, true}) == kIOReturnSuccess);

    space.unmap(&range);
    CHECK(smmu.tlbiCalls.load() >= 1u);
    CHECK(smmu.reenteredOk.load());
    space.release(&range);
    mem.release();
}

/* ---- 9. GpuDevice::describe() read-only snapshot ---- */
struct FakeRingHw {
    static int wr32(void *, uint32_t, uint32_t) { return 0; }
    static int rd32(void *, uint32_t, uint32_t *v) { *v = 0u; return 0; }
    static int bar(void *) { return 0; }
    static int pub(void *, const volatile uint32_t *, size_t) { return 0; }
    static int acq(void *, volatile uint32_t *, size_t) { return 0; }
};

static IOReturn noopAcquire(void *) { return kIOReturnSuccess; }
static void noopVoid(void *) {}
static bool noopTrue(void *) { return true; }
static bool noopFalse(void *) { return false; }
static void noopLog(const char *) {}

static void testGpuDeviceDescribeAndRingLogGate()
{
    alignas(4096) static uint8_t ring_buf[32768];
    alignas(4096) static uint8_t fence_buf[4096];
    memset(ring_buf, 0, sizeof ring_buf);
    memset(fence_buf, 0, sizeof fence_buf);
    NativeAdrenoRingIo rio{nullptr, FakeRingHw::wr32, FakeRingHw::rd32, FakeRingHw::bar, nullptr, nullptr};
    NativeAdrenoRingCache rcache{nullptr, FakeRingHw::pub, FakeRingHw::acq};
    NativeAdrenoRing ring;
    CHECK(ring.attach(&rio, &rcache, ring_buf, sizeof ring_buf, 0x10000ull, fence_buf, sizeof fence_buf, 0x20000ull) == kIOReturnSuccess);

    /* Non-diag mode (native_adreno_diag == 0): 112-dword log copy MUST be skipped. */
    const uint32_t nop = 0x70000000u;
    uint32_t f1 = 0, f2 = 0;
    __atomic_store_n(&native_adreno_diag, 0u, __ATOMIC_RELEASE);
    const uint32_t log0 = native_adreno_ring_log_count;
    CHECK(ring.submitFramed(&nop, 1, 5u, &f1) == kIOReturnSuccess);
    CHECK(native_adreno_ring_log_count == log0);

    /* Diag mode (native_adreno_diag == 1): logs record[0] == number. */
    __atomic_store_n(&native_adreno_diag, 1u, __ATOMIC_RELEASE);
    CHECK(ring.submitFramed(&nop, 1, 9u, &f2) == kIOReturnSuccess);
    CHECK(native_adreno_ring_log_count == log0 + 1u);
    CHECK(native_adreno_ring_log[log0 & 3u][0] == 9u);

    /* GpuDevice::describe() produces structured status text. */
    GpuSpace space;
    uint64_t root = 0;
    GpuSpaceConfig sc{39u, 40u, UINT64_C(1) << 39, 0x100000000ull, UINT64_C(1) << 39, true};
    CHECK(space.prepare(sc, &root) == kIOReturnSuccess);

    MuyuGpuTurnipInfoParams params{};
    params.io_coherent = true;
    params.turnip_coherent = true;
    params.surface_coherent = true;
    params.ram_bytes = UINT64_C(8) << 30;
    uint64_t reserve = 0;
    GpuInfo info = muyuGpuBuildA735Info(params, &reserve);

    GpuDeviceConfig dc{};
    dc.ring = &ring;
    dc.space = &space;
    dc.info = info;
    dc.output_bits = 40u;
    dc.render_reserve = reserve;
    dc.surface_coherent = true;
    dc.services = {nullptr, noopAcquire, noopVoid, noopTrue, noopVoid, noopFalse, noopVoid, noopLog,
                   nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

    GpuDevice dev;
    CHECK(dev.start(dc) == kIOReturnSuccess);
    char desc[1024] = {};
    const size_t len = dev.describe(desc, sizeof desc);
    CHECK(len > 0u);
    CHECK(strstr(desc, "wired ") != nullptr);
    CHECK(strstr(desc, "surfaces ") != nullptr);
    CHECK(strstr(desc, "tables ") != nullptr);
    CHECK(strstr(desc, "clocks:") != nullptr);
    CHECK(strstr(desc, "submissions:") != nullptr);
}

/* ---- 10. Wave Z53 B15: mid-window frame_ upscale, nextWindowSleepNs, AB!=0, 0ms bus up-hyst ---- */
static void testZ53DcvsAndBusArbiter()
{
    MuyuGpuTurnipDcvs dcvs;
    MuyuGpuTurnipDcvsConfig cfg{};
    cfg.floorLevel = 1u;
    cfg.topLevel = 11u;
    cfg.windowMs = 16u;
    cfg.idleMs = 64u;
    uint64_t t = 1000000000ull;
    dcvs.init(cfg, 1u, t);

    /* Mid-window noteFrame() at t+5ms must immediately ramp governorKhz/wantLevel WITHOUT waiting 16ms! */
    const uint64_t period = 8333333ull;
    dcvs.noteSubmit(t);
    CHECK(dcvs.noteFrame(t, t + 9000000ull, t + period, period));
    CHECK(dcvs.governor().khz() >= 300000u);
    const auto midDec = dcvs.step(t + 5000000ull, 5000000ull, 4000000ull, true);
    CHECK(!midDec.windowClosed);
    CHECK(midDec.voteChanged && midDec.wantLevel >= 2u);
    /* Non-window active vote MUST NOT emit AB=0 (must pass kMuyuGpuBusyNoAb -> 0xFFFF0000|bw)! */
    CHECK(midDec.busyPermille == kMuyuGpuBusyNoAb);
    const uint32_t bwWord = muyuGpuHfiBwWord(6u, true, midDec.busyPermille,
                                             MuyuGpuTurnipDcvs::kBwKbps, MuyuGpuTurnipDcvs::kBwLevels);
    CHECK(bwWord == (kMuyuGpuHfiBwNoAb | 6u));
    /* Remaining sleep deadline is lastWindowNs_ + 16ms -> 11ms, NOT a fresh 16ms! */
    CHECK(dcvs.nextWindowSleepNs(t + 5000000ull) == 11000000ull);

    /* MuyuBusArbiter: MUYU_BUS_HYST_UP_MS == 0 ramps up on FIRST call; DOWN still waits 64ms. */
    CHECK(MUYU_BUS_HYST_UP_MS == 0u);
    CHECK(MUYU_BUS_HYST_DOWN_MS == 64u);
    struct muyu_bus_hysteresis hyst = MUYU_BUS_HYST_INIT;
    struct muyu_bus_decision dec = MUYU_BUS_DECISION_INIT;
    dec.ddr_idx = 0u; dec.llcc_idx = 1u;
    CHECK(muyu_bus_hyst_update(&hyst, &dec, 1000ull));
    CHECK(hyst.cur_ddr_idx == 0u && hyst.cur_llcc_idx == 1u);
    /* Immediate ramp up on first call (0 ms up-hysteresis). */
    dec.ddr_idx = 7u; dec.llcc_idx = 5u;
    CHECK(muyu_bus_hyst_update(&hyst, &dec, 1001ull));
    CHECK(hyst.cur_ddr_idx == 7u && hyst.cur_llcc_idx == 5u && !hyst.up_pending);
    /* Down ramp still held for 64 ms. */
    dec.ddr_idx = 0u; dec.llcc_idx = 1u;
    CHECK(!muyu_bus_hyst_update(&hyst, &dec, 1010ull));
    CHECK(!muyu_bus_hyst_update(&hyst, &dec, 1073ull));
    CHECK(hyst.cur_ddr_idx == 7u && hyst.cur_llcc_idx == 5u);
    CHECK(muyu_bus_hyst_update(&hyst, &dec, 1074ull));
    CHECK(hyst.cur_ddr_idx == 0u && hyst.cur_llcc_idx == 1u);
}

int main()
{
    testIfpcDefaultsAndCollapsePolicy();
    testLockFreePowerGate();
    testGovernorBoostAndNoteFrame();
    testAbQuantize();
    testSurfaceCoherentDefault();
    testContiguousBit52();
    testGpuSpaceInvalidateOffLock();
    testGpuDeviceDescribeAndRingLogGate();
    testZ53DcvsAndBusArbiter();
    /* Compile-time sanity check on GL broker open types referenced in NativeAdrenoPublish.cpp. */
    CHECK(uint32_t(NativeAdrenoGlSurfaceOpenType0) != uint32_t(GpuOpenType));
    CHECK(uint32_t(NativeAdrenoGlSurfaceOpenType2) != uint32_t(GpuOpenType));
    printf("z44_kmd_dcvs_host: PASS (all 10 groups)\n");
    return 0;
}
