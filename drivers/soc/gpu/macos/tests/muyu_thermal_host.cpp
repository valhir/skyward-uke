// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adversarial host unit tests for SM8635 MuyuThermalGuard (ASan + UBSan).
#include "../MuyuThermalGuard.h"
#include <cstdio>
#include <cstdlib>

using namespace muyu_thermal;

static int gFails = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++gFails; \
    } \
} while (0)

static uint32_t makeStatus(int32_t deci, bool valid = true) {
    uint32_t raw = static_cast<uint32_t>(deci) & kTsensTempMask;
    if (valid) raw |= kTsensValidBit;
    return raw;
}

int main() {
    // 1. Sign extension and plausible bounds
    {
        int32_t t = 0;
        CHECK(decodeTsensStatus(makeStatus(315, true), t) && t == 315);
        CHECK(decodeTsensStatus(makeStatus(-105, true), t) && t == -105);
        CHECK(!decodeTsensStatus(makeStatus(315, false), t));
        CHECK(!decodeTsensStatus(makeStatus(-250, true), t)); // below -20.0 C
        CHECK(!decodeTsensStatus(makeStatus(1450, true), t)); // above 140.0 C
    }

    // 2. Linux tsens-v2 3-read retry (VALID clear, identical pair fallback, transient glitch)
    {
        unsigned calls = 0;
        int32_t t = 0;
        // Read 0 invalid (500), read 1 valid (512) -> accepts 512
        bool ok = readTsensSensor([&](uint32_t off) {
            CHECK(off == kTsensStatusBase + 12u);
            return calls++ == 0 ? makeStatus(500, false) : makeStatus(512, true);
        }, 3u, t);
        CHECK(ok && t == 512 && calls == 2u);

        // All 3 invalid, reads[0] == reads[1] == 640 -> accepts 640
        calls = 0;
        ok = readTsensSensor([&](uint32_t) {
            ++calls;
            return makeStatus(640, false);
        }, 0u, t);
        CHECK(ok && t == 640 && calls == 3u);

        // All 3 invalid and distinct -> rejected
        calls = 0;
        ok = readTsensSensor([&](uint32_t) {
            return makeStatus(400 + int32_t(calls++) * 10, false);
        }, 1u, t);
        CHECK(!ok && calls == 3u);
    }

    // 3. SM8635 sensor mapping (tsens0 CPU P/Prime, tsens1 CPU E + GPU s8..11)
    {
        uint32_t r0[kTsens0Count] = {};
        uint32_t r1[kTsens1Count] = {};
        for (unsigned i = 0; i < kTsens0Count; ++i) r0[i] = makeStatus(450);
        for (unsigned i = 0; i < kTsens1Count; ++i) r1[i] = makeStatus(420);
        r0[12] = makeStatus(835);  // cpu-2-0-1 (Prime-X4)
        r1[9] = makeStatus(790);   // gpuss-1
        auto s = sampleSm8635Tsens(
            true, [&](uint32_t off) { return r0[(off - kTsensStatusBase) / 4u]; },
            true, [&](uint32_t off) { return r1[(off - kTsensStatusBase) / 4u]; });
        CHECK(s.validCount == kTsens0Count + kTsens1Count);
        CHECK(s.socMaxDeci == 835 && s.hottestCtrl == 0 && s.hottestSensor == 12);
        CHECK(s.cpuMaxDeci == 835);
        CHECK(s.gpuMaxDeci == 790);
    }

    // 4. Full 4-stage escalation + hysteresis cooldown
    {
        ThermalGuardState g{};
        auto mk = [](int32_t soc, int32_t gpu) {
            ThermalSample s{};
            s.socMaxDeci = soc;
            s.cpuMaxDeci = soc;
            s.gpuMaxDeci = gpu;
            s.validCount = 30;
            return s;
        };

        auto d = g.update(mk(500, 480), 85);
        CHECK(d.stage == 0 && d.cpuPct == 85 && d.gpuCapLevel == 0 && !d.changed);

        // 84 C is still Nominal (no unnecessary throttle during brief bursts)
        d = g.update(mk(840, 790), 85);
        CHECK(d.stage == 0 && d.cpuPct == 85 && d.gpuCapLevel == 0 && !d.changed);

        // GPU triggers Warm (86.0 C) while SoC is 88.0 C
        d = g.update(mk(880, 860), 85);
        CHECK(d.stage == 1 && d.cpuPct == kWarmCpuCapPct && d.gpuCapLevel == kWarmGpuCapLevel && d.changed);

        // Hysteresis holds Warm at 85.0 / 79.0 C
        d = g.update(mk(850, 790), 85);
        CHECK(d.stage == 1 && !d.changed);

        // Sudden spike straight to Emergency (105.5 C)
        d = g.update(mk(1055, 940), 85);
        CHECK(d.stage == 3 && d.cpuPct == kEmergCpuPct && d.gpuCapLevel == kEmergGpuCapLevel && d.changed);

        // Holds Emergency at 99.0 C
        d = g.update(mk(990, 910), 85);
        CHECK(d.stage == 3 && !d.changed);

        // Drops to Hot at 97.5 / 89.5 C
        d = g.update(mk(975, 895), 85);
        CHECK(d.stage == 2 && d.cpuPct == kHotCpuCapPct && d.gpuCapLevel == kHotGpuCapLevel && d.changed);

        // Drops to Warm at 91.0 / 84.0 C
        d = g.update(mk(910, 840), 85);
        CHECK(d.stage == 1 && d.cpuPct == kWarmCpuCapPct && d.gpuCapLevel == kWarmGpuCapLevel && d.changed);

        // Returns to Nominal at 83.0 / 77.0 C
        d = g.update(mk(830, 770), 85);
        CHECK(d.stage == 0 && d.cpuPct == 85 && d.gpuCapLevel == 0 && d.changed);
        CHECK(g.peakDeci == 1055);
    }

    // 5. Unreadable sensor fallback & recovery
    {
        ThermalGuardState g{};
        ThermalSample empty{};
        CHECK(g.update(empty, 85).stage == 0);
        CHECK(g.update(empty, 85).stage == 0);
        auto d = g.update(empty, 85); // 3rd failed poll before everValid -> fallback stage 1
        CHECK(d.stage == 1 && d.unreadableFallback && d.changed && d.cpuPct == kWarmCpuCapPct && d.gpuCapLevel == kWarmGpuCapLevel);

        // Recovers cleanly when sensors return cool readings
        ThermalSample ok{};
        ok.socMaxDeci = 450;
        ok.cpuMaxDeci = 450;
        ok.gpuMaxDeci = 420;
        ok.validCount = 20;
        d = g.update(ok, 85);
        CHECK(d.stage == 0 && !d.unreadableFallback && d.changed && d.cpuPct == 85 && d.gpuCapLevel == 0);
    }

    // 6. targetLutIndex boundary checks (including Emergency -> LUT[0])
    {
        CHECK(targetLutIndex(20, kEmergCpuPct) == 0u);
        CHECK(targetLutIndex(20, 75u) == 14u);
        CHECK(targetLutIndex(15, 75u) == 10u);
        CHECK(targetLutIndex(18, 75u) == 12u);
        CHECK(targetLutIndex(20, 30u) == 5u);
        CHECK(targetLutIndex(2, 50u) == 1u);
        CHECK(targetLutIndex(1, 75u) == 0u);
    }

    if (gFails) {
        std::fprintf(stderr, "muyu_thermal_host: %d failure(s)\n", gFails);
        return 1;
    }
    std::printf("muyu_thermal_host: ALL PASSED\n");
    return 0;
}
