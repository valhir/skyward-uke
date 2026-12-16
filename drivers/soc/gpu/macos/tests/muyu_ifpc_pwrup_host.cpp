// SPDX-License-Identifier: MIT
// Host unit tests (ASan + UBSan) for A735 IFPC pwrup list, GMU AO timer, and IFPC-safe ring.
#include "AdrenoPM4.h"
#include "NativeAdrenoProfile.h"
#include "NativeAdrenoPwrup.h"
#include "NativeAdrenoPwrupRegs.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoTimer.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int gFails = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++gFails; \
    } \
} while (0)

namespace {

struct FakeGpuRegs {
    uint32_t aperture = 0;
    uint32_t br_gras = 0x11223344u;
    uint32_t bv_gras = 0x55667788u;
    uint32_t fail_read_reg = 0xffffffffu;
    uint32_t fail_when_aperture = 0xffffffffu;
    std::vector<uint32_t> aperture_writes;
    std::vector<uint32_t> reads;

    static int read(void *ctx, uint32_t reg, uint32_t *out) {
        auto *self = static_cast<FakeGpuRegs *>(ctx);
        self->reads.push_back(reg);
        if (reg == self->fail_read_reg &&
            (self->fail_when_aperture == 0xffffffffu || self->aperture == self->fail_when_aperture))
            return -1;
        if (reg == NativeAdrenoA7xxGrasNcModeCntl && self->aperture != 0u) {
            *out = self->aperture == NativeAdrenoA7xxPipeBr ? self->br_gras :
                   self->aperture == NativeAdrenoA7xxPipeBv ? self->bv_gras : 0xdead0000u;
            return 0;
        }
        *out = 0xa7000000u ^ (reg * 0x101u);
        return 0;
    }

    static int write(void *ctx, uint32_t reg, uint32_t val) {
        auto *self = static_cast<FakeGpuRegs *>(ctx);
        if (reg == NativeAdrenoA7xxApertureCntlHost) {
            self->aperture = val;
            self->aperture_writes.push_back(val);
        }
        return 0;
    }
};

struct FakeTimerIo {
    unsigned seq = 0;
    bool inject_rollover = false;
    uint32_t last_addr0 = 0;
    uint32_t last_addr1 = 0;

    static int read(void *ctx, uint32_t addr, uint32_t *out) {
        auto *self = static_cast<FakeTimerIo *>(ctx);
        if (self->seq == 0) self->last_addr0 = addr;
        else if (self->seq == 1) self->last_addr1 = addr;
        const unsigned call = self->seq++;
        if (self->inject_rollover) {
            // Attempt 0: hi=1, lo=0xffffffff, hi2=2 (mismatch); Attempt 1: hi=2, lo=0x10, hi2=2
            static const uint32_t vals[6] = {1u, 0xffffffffu, 2u, 2u, 0x10u, 2u};
            if (call < 6) {
                *out = vals[call];
                return 0;
            }
        } else {
            static const uint32_t vals[3] = {0x12u, 0x3456789au, 0x12u};
            if (call < 3) {
                *out = vals[call];
                return 0;
            }
        }
        return -1;
    }
};

struct RingStubIo {
    bool fail_read = false;
    unsigned mmio_reads = 0;
    static int wr(void *, uint32_t, uint32_t) { return 0; }
    static int rd(void *ctx, uint32_t, uint32_t *v) {
        auto *self = static_cast<RingStubIo *>(ctx);
        ++self->mmio_reads;
        if (self->fail_read) return -1;
        *v = 0;
        return 0;
    }
    static int bar(void *) { return 0; }
    static int pub(void *, const volatile uint32_t *, size_t) { return 0; }
    static int acq(void *, volatile uint32_t *, size_t) { return 0; }
};

uint32_t rd32(const uint8_t *p, size_t off) {
    uint32_t v = 0;
    std::memcpy(&v, p + off, sizeof v);
    return v;
}

}  // namespace

int main() {
    // 1. Profile check: A735/A732 has IFPC enabled.
    {
        const auto *p = NativeAdrenoProfileTable::find(0x43030b00u);
        CHECK(p != nullptr);
        CHECK(p->ifpc == true);
        CHECK(p->preemption == true);
        CHECK(p->acd == true);
        CHECK(p->gmu_gpu_delta == 0x68000u);
    }

    // 2. buildA7xxIfpc full packing layout + aperture writes/restoration.
    {
        FakeGpuRegs regs;
        uint8_t buf[1024] = {};
        size_t written = 0;
        const IOReturn rc = NativeAdrenoPwrupList::buildA7xxIfpc(
            FakeGpuRegs::read, FakeGpuRegs::write, &regs, buf, sizeof buf, &written);
        CHECK(rc == kIOReturnSuccess);
        CHECK(NATIVE_ADRENO_A735_IFPC_PWRUP_COUNT == 55u);
        CHECK(NATIVE_ADRENO_A740_PWRUP_COUNT == 17u);
        CHECK(written == 16u + (55u + 17u) * 8u + 2u * 12u);
        CHECK(written == 616u);

        // Lock words 0, then counts: ifpc=55, preemption=17, dynamic=2 (le16).
        CHECK(rd32(buf, 0) == 0u && rd32(buf, 4) == 0u && rd32(buf, 8) == 0u);
        CHECK(buf[12] == 55u);
        CHECK(buf[13] == 17u);
        CHECK(buf[14] == 2u && buf[15] == 0u);

        // Verify all 55 IFPC pairs, then 17 preemption pairs, then 2 dynamic triplets.
        size_t off = 16u;
        for (size_t i = 0; i < NATIVE_ADRENO_A735_IFPC_PWRUP_COUNT; ++i) {
            const uint32_t r = NativeAdrenoA735IfpcPwrupRegs[i];
            CHECK(rd32(buf, off) == r);
            CHECK(rd32(buf, off + 4) == (0xa7000000u ^ (r * 0x101u)));
            off += 8;
        }
        for (size_t i = 0; i < NATIVE_ADRENO_A740_PWRUP_COUNT; ++i) {
            const uint32_t r = NativeAdrenoA740PwrupRegs[i];
            CHECK(rd32(buf, off) == r);
            CHECK(rd32(buf, off + 4) == (0xa7000000u ^ (r * 0x101u)));
            off += 8;
        }
        CHECK(rd32(buf, off + 0) == NativeAdrenoA7xxPipeBr);
        CHECK(rd32(buf, off + 4) == NativeAdrenoA7xxGrasNcModeCntl);
        CHECK(rd32(buf, off + 8) == regs.br_gras);
        CHECK(rd32(buf, off + 12) == NativeAdrenoA7xxPipeBv);
        CHECK(rd32(buf, off + 16) == NativeAdrenoA7xxGrasNcModeCntl);
        CHECK(rd32(buf, off + 20) == regs.bv_gras);
        off += 24;
        CHECK(off == written);

        // Exact aperture sequence: BR -> BV -> PIPE_NONE.
        CHECK(regs.aperture == 0u);
        CHECK(regs.aperture_writes.size() == 3u);
        CHECK(regs.aperture_writes[0] == NativeAdrenoA7xxPipeBr);
        CHECK(regs.aperture_writes[1] == NativeAdrenoA7xxPipeBv);
        CHECK(regs.aperture_writes[2] == 0u);
    }

    // 3. Capacity check + error aperture restoration.
    {
        FakeGpuRegs regs;
        uint8_t small[615] = {};
        size_t written = 123u;
        IOReturn rc = NativeAdrenoPwrupList::buildA7xxIfpc(
            FakeGpuRegs::read, FakeGpuRegs::write, &regs, small, sizeof small, &written);
        CHECK(rc == kIOReturnNoResources);
        CHECK(written == 0u);
        CHECK(regs.aperture == 0u);

        regs = FakeGpuRegs{};
        regs.aperture = 0u;
        regs.fail_read_reg = NativeAdrenoA7xxGrasNcModeCntl;
        regs.fail_when_aperture = NativeAdrenoA7xxPipeBr;
        uint8_t buf[616] = {};
        rc = NativeAdrenoPwrupList::buildA7xxIfpc(
            FakeGpuRegs::read, FakeGpuRegs::write, &regs, buf, sizeof buf, &written);
        CHECK(rc == kIOReturnIOError);
        CHECK(written == 0u);
        // Must restore CP_APERTURE_CNTL_HOST to 0 even when dynamic read fails!
        CHECK(regs.aperture == 0u);
        CHECK(regs.aperture_writes.size() == 2u);
        if (regs.aperture_writes.size() == 2u) {
            CHECK(regs.aperture_writes[0] == NativeAdrenoA7xxPipeBr);
            CHECK(regs.aperture_writes[1] == 0u);
        }
    }

    // 4. NativeAdrenoTimer GMU AO domain byte offset + rollover retry.
    {
        NativeAdrenoTimer::setGmuBaseDelta(0x68000u);
        CHECK(NativeAdrenoTimer::gmuLowOffset() == 0x16220u);
        CHECK(NativeAdrenoTimer::gmuHighOffset() == 0x16224u);

        FakeTimerIo io{};
        io.inject_rollover = true;
        NativeAdrenoTimer t;
        const NativeAdrenoTimeIo tio{&io, FakeTimerIo::read};
        CHECK(t.attach(&tio, NativeAdrenoTimeGmu) == kIOReturnSuccess);
        uint64_t ticks = 0;
        CHECK(t.read(&ticks) == kIOReturnSuccess);
        CHECK(io.last_addr0 == 0x16224u);
        CHECK(io.last_addr1 == 0x16220u);
        CHECK(ticks == ((uint64_t(2u) << 32) | 0x10u));
        CHECK(t.detach() == kIOReturnSuccess);
    }

    // 5. NativeAdrenoRing setRptrShadowOnly avoids GX MMIO RPTR reads and stallState doesn't poison.
    {
        RingStubIo sio{};
        static uint32_t ring_buf[2048];
        static uint32_t fence_buf[256];
        const NativeAdrenoRingIo rio{&sio, RingStubIo::wr, RingStubIo::rd, RingStubIo::bar, nullptr, nullptr};
        const NativeAdrenoRingCache rcache{&sio, RingStubIo::pub, RingStubIo::acq};
        NativeAdrenoRing ring;
        CHECK(ring.attach(&rio, &rcache, ring_buf, sizeof ring_buf, 0x100000u, fence_buf, sizeof fence_buf, 0x200000u) == kIOReturnSuccess);
        ring.setRptrShadowOnly(true);
        sio.mmio_reads = 0;

        uint32_t nop = 0;
        CHECK(AdrenoPM4Type7(0x10, 0, &nop) == AdrenoPM4Success);
        uint32_t fence = 0;
        CHECK(ring.submit(&nop, 1, &fence) == kIOReturnSuccess);
        CHECK(sio.mmio_reads == 0u);  // Zero GX MMIO reads on submit when rptr_shadow_only_!

        sio.fail_read = true;
        uint32_t stall[NativeAdrenoRingStallWords] = {};
        CHECK(ring.stallState(stall) == kIOReturnIOError);
        CHECK(!ring.poisoned());
    }

    if (gFails) {
        std::fprintf(stderr, "TOTAL FAILURES: %d\n", gFails);
        return 1;
    }
    std::printf("muyu_ifpc_pwrup_host: ALL PASSED\n");
    return 0;
}
