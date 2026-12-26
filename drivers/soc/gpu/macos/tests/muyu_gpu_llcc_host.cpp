// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests (ASan + UBSan) for SM8635 LLCC v50 configuration, activation, readback, and GBIF routing.
#include "../../package/MuyuGpuLlcc.h"
#include <cstdio>
#include <map>

using namespace muyu_gpu_llcc;

static int gFails = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++gFails; \
    } \
} while (0)

namespace {

struct FakeLlccHw {
    uint32_t hwInfo = 0x05000000u;
    uint32_t status0 = 0x404004e9u;  // banks = 4
    std::map<uint32_t, uint32_t> bcast;
    std::map<uint32_t, uint32_t> gpu;
    uint32_t bcastWrites = 0;
    uint32_t gpuWrites = 0;
    bool injectAttrMismatchOn11 = false;
    bool injectTimeoutOn9 = false;
    uint32_t delayUs = 0;

    FakeLlccHw() {
        bcast[(1u << 12) + kActStatusOff] = kStatusIdle;
        bcast[(9u << 12) + kActStatusOff] = kStatusIdle;
        bcast[(11u << 12) + kActStatusOff] = kStatusIdle;
        bcast[(12u << 12) + kActStatusOff] = kStatusIdle;
    }

    static int rdBank0(void *ctx, uint32_t off, uint32_t *out) {
        auto *s = static_cast<FakeLlccHw *>(ctx);
        if (off == kOffCommonHwInfo) { *out = s->hwInfo; return 0; }
        if (off == kOffCommonStatus0) { *out = s->status0; return 0; }
        return -1;
    }
    static int rdBcast(void *ctx, uint32_t off, uint32_t *out) {
        auto *s = static_cast<FakeLlccHw *>(ctx);
        if (s->injectAttrMismatchOn11 && off == kOffAttr0Base + 8u * 11u) {
            *out = 0xdeadbeefu;
            return 0;
        }
        auto it = s->bcast.find(off);
        *out = (it != s->bcast.end()) ? it->second : 0u;
        return 0;
    }
    static int wrBcast(void *ctx, uint32_t off, uint32_t val) {
        auto *s = static_cast<FakeLlccHw *>(ctx);
        ++s->bcastWrites;
        s->bcast[off] = val;
        for (uint32_t scid : {1u, 9u, 11u, 12u}) {
            const uint32_t base = scid << 12;
            if (off == base + kActCtrlOff && val == kActCtrlAct) {
                if (scid == 9u && s->injectTimeoutOn9) {
                    s->bcast[base + kActStatusOff] = kStatusIdle;
                } else {
                    s->bcast[base + kActStatusOff] = kStatusActComplete | kStatusActive;
                }
            }
        }
        return 0;
    }
    static int rdGpu(void *ctx, uint32_t reg, uint32_t *out) {
        auto *s = static_cast<FakeLlccHw *>(ctx);
        auto it = s->gpu.find(reg);
        *out = (it != s->gpu.end()) ? it->second : 0u;
        return 0;
    }
    static int wrGpu(void *ctx, uint32_t reg, uint32_t val) {
        auto *s = static_cast<FakeLlccHw *>(ctx);
        ++s->gpuWrites;
        s->gpu[reg] = val;
        return 0;
    }
    static void bar(void *) {}
    static void dly(void *ctx, uint32_t us) { static_cast<FakeLlccHw *>(ctx)->delayUs += us; }
};

}  // namespace

int main() {
    const Ops ops{
        FakeLlccHw::rdBank0, FakeLlccHw::rdBcast, FakeLlccHw::wrBcast,
        FakeLlccHw::rdGpu, FakeLlccHw::wrGpu, FakeLlccHw::bar, FakeLlccHw::dly,
    };

    // 1. Mode 0 (rollback): touches zero MMIO registers.
    {
        FakeLlccHw hw{};
        Telemetry tel{};
        CHECK(initAndActivate(0u, &ops, &hw, &tel) == true);
        CHECK(hw.bcastWrites == 0u && tel.mode == 0u);
    }

    // 2. Mode 2 (read-only probe): captures live metadata, writes nothing.
    {
        FakeLlccHw hw{};
        Telemetry tel{};
        CHECK(initAndActivate(2u, &ops, &hw, &tel) == true);
        CHECK(hw.bcastWrites == 0u);
        CHECK(tel.hwInfo == 0x05000000u && tel.numBanks == 4u);
        CHECK(tel.scidBefore[1] == kStatusIdle && !tel.scid9Ok);
    }

    // 3. Mode 3 (full SM8635 v50 init + activate + readback verify + GBIF SCACHE).
    {
        FakeLlccHw hw{};
        Telemetry tel{};
        CHECK(initAndActivate(3u, &ops, &hw, &tel) == true);
        CHECK(tel.numBanks == 4u);
        CHECK(tel.attrReadbackOk && tel.wrReadbackOk);
        CHECK(tel.scid1Ok && tel.scid9Ok && tel.scid11Ok);
        CHECK(tel.wrAfter == (1u << 9) && tel.wrCacheAfter == (1u << 9));
        CHECK(tel.scid12Attr[0] == 0x1fffu);
        CHECK(tel.scid12Attr[1] == computeAttr1(kSlices[3], 4u));
        // SCID 12 (ISLAND1) must NEVER be activated by GPU init.
        CHECK(hw.bcast[(12u << 12) + kActStatusOff] == kStatusIdle);

        CHECK(applyGbifScache(&ops, &hw, &tel) == true);
        CHECK(tel.gbifOk && tel.gbifCntl0Rb == kGbifScacheCntl0Gpu && tel.gbifCntl1Rb == kGbifScacheCntl1Gpu);

        volatile uint32_t words[16] = {};
        exportTelemetryWords(tel, words);
        CHECK(words[0] == 3u && words[3] == 4u);
        CHECK(words[12] == 0x3fu);
        CHECK(words[13] == kGbifScacheCntl0Gpu && words[14] == kGbifScacheCntl1Gpu);
    }

    // 4. Invalid numBanks (0 or >4) must fail before any broadcast writes.
    {
        FakeLlccHw hw{};
        hw.status0 = 0x004004e9u;  // banks = 0
        Telemetry tel{};
        CHECK(initAndActivate(3u, &ops, &hw, &tel) == false);
        CHECK(hw.bcastWrites == 0u);
    }

    // 5. Attribute readback mismatch is flagged cleanly.
    {
        FakeLlccHw hw{};
        hw.injectAttrMismatchOn11 = true;
        Telemetry tel{};
        CHECK(initAndActivate(3u, &ops, &hw, &tel) == true);
        CHECK(!tel.attrReadbackOk && tel.wrReadbackOk);
    }

    // 6. Mode 1 & Mode 3 activation timeout on SCID 9 returns false cleanly.
    {
        FakeLlccHw hw{};
        hw.injectTimeoutOn9 = true;
        Telemetry tel{};
        CHECK(initAndActivate(1u, &ops, &hw, &tel) == false);
        CHECK(!tel.scid9Ok && hw.delayUs > 0u);
    }

    // 7. Post-s2idle reverifyAndReactivate(): intact slices -> zero MMIO writes; cleared slices -> re-activated.
    {
        FakeLlccHw hw{};
        Telemetry tel{};
        CHECK(initAndActivate(3u, &ops, &hw, &tel) == true);
        hw.bcastWrites = 0u;
        bool reactivated = true;
        Telemetry tel2{};
        CHECK(reverifyAndReactivate(3u, &ops, &hw, &tel2, &reactivated) == true);
        CHECK(!reactivated);
        CHECK(hw.bcastWrites == 0u);
        CHECK(tel2.scid1Ok && tel2.scid9Ok && tel2.scid11Ok && tel2.attrReadbackOk && tel2.wrReadbackOk);

        // Simulate llcc-off s2idle wiping SCID 9 & 11 back to idle + zeroing attrs.
        hw.bcast[(9u << 12) + kActStatusOff] = kStatusIdle;
        hw.bcast[(11u << 12) + kActStatusOff] = kStatusIdle;
        hw.bcast[kOffWrScidEn] = 0u;
        Telemetry tel3{};
        CHECK(reverifyAndReactivate(3u, &ops, &hw, &tel3, &reactivated) == true);
        CHECK(reactivated);
        CHECK(hw.bcastWrites > 0u);
        CHECK(tel3.scid1Ok && tel3.scid9Ok && tel3.scid11Ok && tel3.attrReadbackOk && tel3.wrReadbackOk);
    }

    if (gFails) {
        std::fprintf(stderr, "muyu_gpu_llcc_host: %d failure(s)\n", gFails);
        return 1;
    }
    std::printf("muyu_gpu_llcc_host: ALL PASSED\n");
    return 0;
}
