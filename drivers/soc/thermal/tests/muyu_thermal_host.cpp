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
        r0[5] = makeStatus(612);   // cpu-1-* (P-A720)
        r0[12] = makeStatus(835);  // cpu-2-0-1 (Prime-X4)
        r1[2] = makeStatus(534);   // cpu-0-1 (E-A520)
        r1[9] = makeStatus(790);   // gpuss-1
        auto s = sampleSm8635Tsens(
            true, [&](uint32_t off) { return r0[(off - kTsensStatusBase) / 4u]; },
            true, [&](uint32_t off) { return r1[(off - kTsensStatusBase) / 4u]; },
            false, [](uint32_t) { CHECK(false); return 0u; });
        CHECK(s.validCount == kTsens0Count + kTsens1Count);
        CHECK(s.socMaxDeci == 835 && s.hottestCtrl == 0 && s.hottestSensor == 12);
        CHECK(s.cpuMaxDeci == 835);
        CHECK(s.cpu0Deci == 534);
        CHECK(s.cpu1Deci == 612);
        CHECK(s.cpu2Deci == 835);
        CHECK(s.gpuMaxDeci == 790);
    }

    // All 35 channels, including the last TSENS2 status word. A local hot spot
    // must clamp all CPU domains and the GPU even under compositor demand.
    {
        static_assert(kTsens0Base == 0x0c228000 && kTsens1Base == 0x0c229000 && kTsens2Base == 0x0c22a000);
        static_assert(kTsens0Count == 14 && kTsens1Count == 16 && kTsens2Count == 5);
        unsigned reads = 0;
        auto s = sampleSm8635Tsens(
            true, [](uint32_t) { return makeStatus(420); },
            true, [](uint32_t) { return makeStatus(450); },
            true, [&](uint32_t off) {
                CHECK(off == 0xa0u + 4u * reads);
                ++reads;
                return makeStatus(off == 0xb0u ? 1050 : 410);
            });
        CHECK(reads == 5 && s.validCount == 35);
        CHECK(s.hottestCtrl == 2 && s.hottestSensor == 4 && s.socMaxDeci == 1050);
        CHECK(s.cpuMaxDeci == 450 && s.gpuMaxDeci == 450);
        ThermalGuardState guard{};
        SmoothThermalState smooth{};
        auto decision = guard.update(s, 90);
        CHECK(decision.stage == 3 && decision.gpuCapLevel == 1);
        SmartCpuGovInput input{90, 65, 80, 15, false, false, true, {}};
        auto caps = smooth.update(s, decision);
        auto targets = computeSmartDomainCpuPcts(input, caps);
        for (auto pct : targets.pct) CHECK(pct == 1);
        input.basePct = 0;
        targets = computeSmartDomainCpuPcts(input, caps);
        for (auto pct : targets.pct) CHECK(pct == 0);
    }

    {
        CHECK(!frameDemand(9, 8, 50, 6));
        CHECK(!frameDemand(9, 9, 50, 6));
        CHECK(!frameDemand(9, 10, 0, 6));
        CHECK(!frameDemand(9, 14, 1000, 6));
        CHECK(frameDemand(9, 15, 1000, 6));
        CHECK(frameDemand(4, 5, 250, 4));
        CHECK(!frameDemand(4, 5, 251, 4));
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

    // 5b. Partial sensor quorum. One valid channel can still escalate a hot
    // reading, but repeated lone-channel samples enter bounded fallback until
    // at least two channels are valid again.
    {
        ThermalGuardState g{};
        ThermalSample one{};
        one.validCount = 1;
        one.socMaxDeci = 1080;
        one.cpuMaxDeci = 1080;
        CHECK(g.update(one, 85).stage == 3);
        ThermalSample coolOne{};
        coolOne.validCount = 1;
        coolOne.socMaxDeci = 450;
        coolOne.cpuMaxDeci = 450;
        CHECK(!g.update(coolOne, 85).unreadableFallback);
        CHECK(!g.update(coolOne, 85).unreadableFallback);
        CHECK(!g.update(coolOne, 85).unreadableFallback);
        CHECK(g.update(coolOne, 85).unreadableFallback);
        ThermalSample quorum = coolOne;
        quorum.validCount = kMinimumValidSensors;
        auto recovered = g.update(quorum, 85);
        CHECK(!recovered.unreadableFallback && recovered.stage == 0);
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

    // 7. Decoupled CPU Warm vs GPU Warm/Hot/Emergency behavior
    {
        auto mk = [](int32_t soc, int32_t gpu) {
            ThermalSample s{};
            s.socMaxDeci = soc;
            s.cpuMaxDeci = soc;
            s.gpuMaxDeci = gpu;
            s.validCount = 30;
            return s;
        };
        ThermalGuardState g{};

        // CPU-only Warm (94 C SoC, 68 C GPU): trims CPU to 75%, keeps GPU uncapped (0)
        auto d = g.update(mk(940, 680), 85);
        CHECK(d.stage == 1 && d.cpuPct == kWarmCpuCapPct && kWarmCpuCapPct == 75u && d.gpuCapLevel == 0 && d.changed);

        // CPU Hot (99.5 C SoC, 70 C GPU): drops CPU to 40% and sheds GPU to Warm cap (7)
        d = g.update(mk(995, 700), 85);
        CHECK(d.stage == 2 && d.cpuPct == kHotCpuCapPct && d.gpuCapLevel == kWarmGpuCapLevel && d.changed);

        // Cooldown to Nominal
        d = g.update(mk(800, 650), 85);
        CHECK(d.stage == 0 && d.cpuPct == 85 && d.gpuCapLevel == 0 && d.changed);

        // GPU Warm (88 C SoC, 86 C GPU): caps GPU to 7
        d = g.update(mk(880, 860), 85);
        CHECK(d.stage == 1 && d.cpuPct == kWarmCpuCapPct && d.gpuCapLevel == kWarmGpuCapLevel && d.changed);

        // Emergency (105.5 C SoC, 94 C GPU): caps both CPU and GPU to emergency (1)
        d = g.update(mk(1055, 940), 85);
        CHECK(d.stage == 3 && d.cpuPct == kEmergCpuPct && d.gpuCapLevel == kEmergGpuCapLevel && d.changed);
    }

    // 8. Activity-aware per-domain CPU EPSS policy
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        CHECK(eq(computeDomainCpuPcts(0, 70, 45, true, 75), 0, 0, 0));
        CHECK(eq(computeDomainCpuPcts(0, 70, 45, false, 75), 0, 0, 0));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, true, 85), 85, 85, 70));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, true, 75), 75, 75, 70));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, true, 40), 40, 40, 40));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, false, 85), 45, 45, 45));
        CHECK(eq(computeDomainCpuPcts(85, 70, 0, false, 85), 85, 85, 70));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, false, 40), 40, 40, 40));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, true, kEmergCpuPct), kEmergCpuPct, kEmergCpuPct, kEmergCpuPct));
        CHECK(eq(computeDomainCpuPcts(85, 70, 45, false, kEmergCpuPct), kEmergCpuPct, kEmergCpuPct, kEmergCpuPct));
    }

    // 9. Smart per-cluster governor: touch/drag decoupled from Prime-X4, mid tier for light taps
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        const CpuEpssTargets uncapped{{100, 100, 100}};

        // Idle screen, no cpu activity -> dom0=40, dom1=40, dom2=35
        SmartCpuGovInput in{};
        in.basePct = 85;
        in.midPct = 65;
        in.primePct = 65;
        in.idlePct = 40;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 40, 40, 35));

        // Single light tap: dom0 capped at kDom0InteractiveMaxPct=65, dom1=85, Prime-X4 boosts to 65%
        in.touchActive = true;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 65, 85, 65));

        // Sustained drag: dom0 capped at kDom0InteractiveMaxPct=65, dom1=85, Prime-X4 boosts to 65%
        in.sustainedDrag = true;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 65, 85, 65));

        // Compositor busy without touch: dom0 capped at 65, dom1=85, Prime-X4 boosts to 65%
        in.touchActive = false;
        in.sustainedDrag = false;
        in.compositorBusy = true;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 65, 85, 65));

        // Thermal caps still clamp interactive boost cleanly (Band 1 58/70/72, Band 2 58/48/53)
        SmartCpuGovInput ramBootIn{95, 85, 95, 15, true, false, true, {}};
        CHECK(eq(computeSmartDomainCpuPcts(ramBootIn, uncapped), 65, 95, 95));
        CHECK(eq(computeSmartDomainCpuPcts(ramBootIn, CpuEpssTargets{{58, 70, 72}}), 58, 70, 72));
        CHECK(eq(computeSmartDomainCpuPcts(ramBootIn, CpuEpssTargets{{58, 48, 53}}), 58, 48, 53));

        // Independent perfPct override (dom1 A720) + compositor-only busy% gating
        SmartCpuGovInput idleComp{70, 48, 72, 15, false, false, true,
                                  CoreActivityDelta{0, 0, 0, 1000, true, 10, 3, 0}, 70};
        CHECK(eq(computeSmartDomainCpuPcts(idleComp, uncapped), 15, 15, 15));
        SmartCpuGovInput idleCompE{65, 48, 72, 15, false, false, true,
                                   CoreActivityDelta{0, 0, 0, 1000, true, 21, 3, 0}, 80};
        CHECK(eq(computeSmartDomainCpuPcts(idleCompE, uncapped), 48, 15, 15));
        SmartCpuGovInput activeComp{65, 48, 65, 15, false, false, true,
                                    CoreActivityDelta{0, 0, 0, 1000, true, 40, 50, 20}, 80};
        CHECK(eq(computeSmartDomainCpuPcts(activeComp, uncapped), 65, 80, 65));
        SmartCpuGovInput touchLowBusy{65, 48, 65, 15, true, false, true,
                                      CoreActivityDelta{0, 0, 0, 1000, true, 5, 5, 0}, 80};
        CHECK(eq(computeSmartDomainCpuPcts(touchLowBusy, uncapped), 65, 80, 65));
        // Synthetic 120 Hz drag (no hardware touch IRQ, low E/X busy, high P busy) holds dom0/dom2 steady
        SmartCpuGovInput dragNoTouch{65, 48, 72, 15, false, false, true,
                                     CoreActivityDelta{0, 0, 0, 1000, true, 8, 43, 4}, 95};
        CHECK(eq(computeSmartDomainCpuPcts(dragNoTouch, uncapped), 65, 95, 65));
    }

    // 10. SRB & voltage-cliff aware CPU burst policy: background clamped below 800 mV, interactive bursts open
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        const CpuEpssTargets uncapped{{100, 100, 100}};

        SmartCpuGovInput in{};
        in.basePct = 85;
        in.midPct = 65;
        in.primePct = 65;
        in.idlePct = 40;
        // Baseline XNU idle tick/SGI noise (eRate=2200, pRate=650, xRate=5 over 1000 ms) must stay at idlePct!
        in.activity = CoreActivityDelta{2200, 650, 5, 1000};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 40, 40, 35));

        // Non-interactive moderate P-core + E-core activity (eRate=3000, pRate=1200, xRate=0) stays <= 58/48%
        in.activity = CoreActivityDelta{600, 240, 0, 200};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 58, 48, 35));

        // Non-interactive heavy P-core load (pRate=2750/s) clamps dom1 at 48% to avoid SRB boosting dom2 to 828 mV!
        in.activity = CoreActivityDelta{600, 550, 0, 200};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 58, 48, 35));

        // Non-interactive moderate c7 spill (xRate=100/s) -> Prime-X4 steps to 40%
        in.activity = CoreActivityDelta{600, 550, 20, 200};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 58, 48, 40));

        // Non-interactive heavy c7 spill (xRate=350/s) + heavy E load (eRate=5500/s) -> 58/48/40%
        in.activity = CoreActivityDelta{1100, 550, 70, 200};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 58, 48, 40));

        // Interactive heavy c7 spill (touchActive) -> dom0=65%, dom1=base(85%), Prime-X4 opens to primePct=65%
        in.touchActive = true;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 65, 85, 65));
        in.touchActive = false;

        // Interactive sustainedDrag with Wave 18 boot-args (base=70, mid=48, prime=55, idle=15) & exact LUT cliffs
        SmartCpuGovInput dragGov{70, 48, 55, 15, true, true, false, CoreActivityDelta{1100, 550, 70, 200}};
        CHECK(eq(computeSmartDomainCpuPcts(dragGov, uncapped), 65, 70, 55));
        CHECK(targetLutIndex(15, 65) == 9u);
        CHECK(targetLutIndex(15, 58) == 8u);
        CHECK(targetLutIndex(20, 70) == 13u);
        CHECK(targetLutIndex(20, 48) == 9u);

        // Spill ends -> immediately drops back to 40/40/35
        in.activity = CoreActivityDelta{10, 5, 0, 200};
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 40, 40, 35));

        // Read-only / idlePct=0 compatibility
        in.idlePct = 0;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 85, 85, 65));
        in.basePct = 0;
        CHECK(eq(computeSmartDomainCpuPcts(in, uncapped), 0, 0, 0));
    }

    // 11. Smooth proportional thermal taper (77/83/90 C) + 4 C hysteresis + hard stage integration
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        auto mk = [](int32_t soc, int32_t gpu) {
            ThermalSample s{};
            s.socMaxDeci = soc;
            s.cpuMaxDeci = soc;
            s.gpuMaxDeci = gpu;
            s.validCount = 30;
            return s;
        };
        ThermalGuardState hard{};
        SmoothThermalState smooth{};

        // Verify LUT index mapping crosses below the 800 mV (idx 10..13) plateau cleanly.
        CHECK(targetLutIndex(20, 48) == 9);
        CHECK(targetLutIndex(20, 27) == 5);
        CHECK(targetLutIndex(20, 15) == 2);
        CHECK(targetLutIndex(15, 15) == 2);

        // 76.5 C -> Band 0 uncapped
        auto caps = smooth.update(mk(765, 600), hard.update(mk(765, 600), 85));
        CHECK(smooth.band == 0 && eq(caps, 85, 85, 85));

        // 77.5 C -> Band 1 lands on 800 mV plateau (58/70/72%), GPU uncapped
        auto hd = hard.update(mk(775, 620), 85);
        caps = smooth.update(mk(775, 620), hd);
        CHECK(smooth.band == 1 && hd.gpuCapLevel == 0 && eq(caps, 58, 70, 72));

        // 74.5 C jitter -> stays Band 1 (exit <= 73.0 C)
        caps = smooth.update(mk(745, 620), hard.update(mk(745, 620), 85));
        CHECK(smooth.band == 1 && eq(caps, 58, 70, 72));

        // Interactive WindowServer / touch in Band 1 holds 58/70/72%
        SmartCpuGovInput band1Interactive{80, 70, 72, 15, true, false, true, {}};
        CHECK(eq(computeSmartDomainCpuPcts(band1Interactive, caps), 58, 70, 72));

        // 83.5 C -> Band 2 trims 58/48/53% (dom0 1344@676mV, dom1 1594@704mV, dom2 1766@724mV)
        hd = hard.update(mk(835, 650), 85);
        caps = smooth.update(mk(835, 650), hd);
        CHECK(smooth.band == 2 && hd.gpuCapLevel == 0 && eq(caps, 58, 48, 53));

        // 90.5 C -> Band 3 tapers 43/37/30%, hard Warm stage starts at 92 C
        hd = hard.update(mk(905, 700), 85);
        caps = smooth.update(mk(905, 700), hd);
        CHECK(smooth.band == 3 && hd.stage == 0 && hd.gpuCapLevel == 0 && eq(caps, 43, 37, 30));

        // Single-step cooldown from Band 3 at 72.5 C (prevents sawtooth 3 -> 0 jump)
        hd = hard.update(mk(725, 580), 85);
        caps = smooth.update(mk(725, 580), hd);
        CHECK(smooth.band == 2 && hd.stage == 0 && eq(caps, 58, 48, 53));
        hd = hard.update(mk(725, 580), 85);
        caps = smooth.update(mk(725, 580), hd);
        CHECK(smooth.band == 1 && hd.stage == 0 && eq(caps, 58, 70, 72));
        hd = hard.update(mk(725, 580), 85);
        caps = smooth.update(mk(725, 580), hd);
        CHECK(smooth.band == 0 && hd.stage == 0 && eq(caps, 85, 85, 85));

        // 12. Emergency 105.5 C overrides even heavy load + sustained drag
        hd = hard.update(mk(1055, 720), 85);
        caps = smooth.update(mk(1055, 720), hd);
        CHECK(eq(caps, kEmergCpuPct, kEmergCpuPct, kEmergCpuPct));
        SmartCpuGovInput dragIn{85, 65, 65, 40, true, true, true, CoreActivityDelta{500, 500, 500, 200}};
        CHECK(eq(computeSmartDomainCpuPcts(dragIn, caps), kEmergCpuPct, kEmergCpuPct, kEmergCpuPct));
    }

    // 13. BusDcvsState tier transitions & SM8635 BCM constants
    {
        const auto pIdle = busParamsForTier(BusTier::Idle);
        const auto pMid = busParamsForTier(BusTier::Mid);
        const auto pHigh = busParamsForTier(BusTier::High);
        CHECK(pIdle.mc0Data == 0x60478824u && pIdle.sh1Data == 0x20000001u && pIdle.sh0Data == 0x604791dbu);
        CHECK(pMid.mc0Data == 0x612c1724u && pMid.sh1Data == 0x20000001u && pMid.sh0Data == 0x612c23b7u);
        CHECK(pHigh.mc0Data == 0x62582f6du && pHigh.sh1Data == 0x20000001u && pHigh.sh0Data == 0x6258378au);

        BusDcvsState bus{};
        CHECK(bus.tier == BusTier::High);
        CHECK(!bus.update(1499ull, false, false));
        CHECK(bus.tier == BusTier::High);
        CHECK(bus.update(1500ull, false, false));
        CHECK(bus.tier == BusTier::Mid);
        CHECK(!bus.update(2999ull, false, false));
        CHECK(bus.tier == BusTier::Mid);
        CHECK(bus.update(3000ull, false, false));
        CHECK(bus.tier == BusTier::Idle);

        // Instant promotion from Idle -> Mid, then Mid -> High
        CHECK(bus.update(3100ull, false, true));
        CHECK(bus.tier == BusTier::Mid);
        CHECK(bus.update(3150ull, true, false));
        CHECK(bus.tier == BusTier::High);

        // Hold High across quiet -> Mid -> Idle, then instant Idle -> High
        CHECK(bus.update(4650ull, false, false) && bus.tier == BusTier::Mid);
        CHECK(bus.update(6150ull, false, false) && bus.tier == BusTier::Idle);
        CHECK(bus.update(6200ull, true, false) && bus.tier == BusTier::High);
    }

    // 14. True cpuidle busy% decouples CPU/Bus DCVS from WFI/IPI noise + dynamic RPMh CX/MX corners
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        const CpuEpssTargets uncapped{{100, 100, 100}};

        // Even with 10,000 events/s WFI/IPI noise on P/E/X cores, low true busy % (5/5/2%) drops to idlePct (15/15/15)!
        SmartCpuGovInput noisyIdle{};
        noisyIdle.basePct = 70;
        noisyIdle.midPct = 48;
        noisyIdle.primePct = 55;
        noisyIdle.idlePct = 15;
        noisyIdle.activity = CoreActivityDelta{10000, 10000, 3000, 1000, true, 5, 5, 2};
        CHECK(eq(computeSmartDomainCpuPcts(noisyIdle, uncapped), 15, 15, 15));

        bool hi = true, mid = true;
        evalBusDemand(false, false, false, false, noisyIdle.activity, hi, mid);
        CHECK(!hi && !mid); // allows BusTier::Mid -> BusTier::Idle!

        // Moderate P-core busy (30%) -> mid demand, background dom1=48%
        noisyIdle.activity = CoreActivityDelta{0, 0, 0, 1000, true, 15, 30, 5};
        CHECK(eq(computeSmartDomainCpuPcts(noisyIdle, uncapped), 15, 48, 15));
        evalBusDemand(false, false, false, false, noisyIdle.activity, hi, mid);
        CHECK(!hi && mid);

        // Heavy P-core busy (60%) -> high demand for bus, background SRB cap keeps dom1 <= 48%, dom2 <= 40%
        noisyIdle.activity = CoreActivityDelta{0, 0, 0, 1000, true, 70, 60, 55};
        CHECK(eq(computeSmartDomainCpuPcts(noisyIdle, uncapped), 58, 48, 40));
        evalBusDemand(false, false, false, false, noisyIdle.activity, hi, mid);
        CHECK(hi && mid);

        // RPMh CX/MX corners per BusTier
        const auto cI = rpmhCornersForBusTier(BusTier::Idle);
        const auto cM = rpmhCornersForBusTier(BusTier::Mid);
        const auto cH = rpmhCornersForBusTier(BusTier::High);
        CHECK(cI.cxVlvl == 128u && cI.mxVlvl == 192u);
        CHECK(cM.cxVlvl == 192u && cM.mxVlvl == 192u);
        CHECK(cH.cxVlvl == 256u && cH.mxVlvl == 256u);
    }

    // 15. Event-driven thermal-state mapping (0=Nominal, 1=Moderate, 2=Trapping, 3=Sleeping)
    //     and transition-only publishing gate
    {
        CHECK(thermalStateFromBandStage(0u, 0u, false) == 0u);
        CHECK(thermalStateFromBandStage(0u, 1u, false) == 0u);
        CHECK(thermalStateFromBandStage(0u, 2u, false) == 1u);
        CHECK(thermalStateFromBandStage(0u, 3u, false) == 1u);
        CHECK(thermalStateFromBandStage(1u, 0u, false) == 1u);
        CHECK(thermalStateFromBandStage(1u, 1u, false) == 1u);
        CHECK(thermalStateFromBandStage(1u, 3u, false) == 1u);
        CHECK(thermalStateFromBandStage(2u, 0u, false) == 2u);
        CHECK(thermalStateFromBandStage(2u, 3u, false) == 2u);
        CHECK(thermalStateFromBandStage(3u, 0u, false) == 3u);
        CHECK(thermalStateFromBandStage(3u, 3u, false) == 3u);
        // Missing previously-hot critical sensor forces Sleeping regardless of stage/band
        CHECK(thermalStateFromBandStage(0u, 0u, true) == 3u);
        CHECK(thermalStateFromBandStage(1u, 2u, true) == 3u);

        ThermalStatePublisher pub{};
        CHECK(pub.update(0u));   // initial publish
        CHECK(!pub.update(0u));  // duplicate suppressed
        CHECK(pub.update(1u));   // 0 -> 1 transition
        CHECK(!pub.update(1u));  // duplicate suppressed
        CHECK(pub.update(2u));   // 1 -> 2 transition
        CHECK(pub.update(3u));   // 2 -> 3 transition
        CHECK(!pub.update(3u));  // duplicate suppressed
        CHECK(pub.update(0u));   // cooldown 3 -> 0 transition
    }

    // 16. Lock 5: sleep-set RPMh vote release (MC0/SH1/SH0/cx.lvl/mx.lvl = 0 in SLEEP set=2)
    {
        CHECK(kRpmhStateActive == 0u && kRpmhStateWake == 1u && kRpmhStateSleep == 2u);
        RpmhSleepVote votes[5] = {};
        CHECK(buildBusSleepReleaseVotes(false, 0x30004u, 0x30008u, votes) == 3u);
        CHECK(votes[0].addr == 0x50000u && votes[0].data == 0u && votes[0].wait == 1u);
        CHECK(votes[1].addr == 0x50008u && votes[1].data == 0u && votes[1].wait == 0u);
        CHECK(votes[2].addr == 0x50004u && votes[2].data == 0u && votes[2].wait == 1u);

        CHECK(buildBusSleepReleaseVotes(true, 0x30004u, 0x30008u, votes) == 5u);
        CHECK(votes[3].addr == 0x30004u && votes[3].data == 0u && votes[3].wait == 1u);
        CHECK(votes[4].addr == 0x30008u && votes[4].data == 0u && votes[4].wait == 1u);
        CHECK(buildBusSleepReleaseVotes(true, 0u, 0x30008u, votes) == 3u);
        CHECK(buildBusSleepReleaseVotes(false, 0u, 0u, nullptr) == 0u);
    }

    // 17. Thermal-charge coordination hysteresis (68/40 C enter -> 1500 mA, 63/37 C exit -> 0 mA)
    {
        ThermalChargeState tc{};
        uint32_t cap = 999u;

        // Disabled or unplugged -> stays uncapped.
        CHECK(!tc.evaluate(false, true, true, 750, 450, cap) && cap == 0u);
        CHECK(!tc.evaluate(true, true, false, 750, 450, cap) && cap == 0u);
        CHECK(!tc.evaluate(true, false, true, 750, 450, cap) && cap == 0u);

        // Below both thresholds -> no change.
        CHECK(!tc.evaluate(true, true, true, 679, 399, cap) && cap == 0u);

        // SoC >= 68.0 C enters throttle.
        CHECK(tc.evaluate(true, true, true, 680, 350, cap) && cap == 1500u);
        tc.commit(cap);
        CHECK(tc.throttled);

        // Inside hysteresis band (SoC 65.0 C, bat 35.0 C) -> stays throttled.
        CHECK(!tc.evaluate(true, true, true, 650, 350, cap) && cap == 1500u);
        CHECK(!tc.evaluate(true, true, true, 631, 370, cap) && cap == 1500u);

        // Both sensors missing while throttled -> stay latched safe.
        CHECK(!tc.evaluate(true, true, true, -2049, -2049, cap) && cap == 1500u);

        // Both cool (SoC <= 63.0 C && battery <= 37.0 C) -> restore uncapped.
        CHECK(tc.evaluate(true, true, true, 630, 370, cap) && cap == 0u);
        tc.commit(cap);
        CHECK(!tc.throttled);

        // Battery >= 40.0 C alone enters throttle.
        CHECK(tc.evaluate(true, true, true, 450, 400, cap) && cap == 1500u);
        tc.commit(cap);
        // Battery 37.1 C keeps throttle latched even though SoC is cool.
        CHECK(!tc.evaluate(true, true, true, 450, 371, cap) && cap == 1500u);
        // Battery drops to 37.0 C with SoC <= 63.0 C -> restores uncapped.
        CHECK(tc.evaluate(true, true, true, 600, 370, cap) && cap == 0u);
        tc.commit(cap);
        CHECK(!tc.throttled);

        // Unplug while throttled restores uncapped immediately.
        CHECK(tc.evaluate(true, true, true, 700, 350, cap) && cap == 1500u);
        tc.commit(cap);
        CHECK(tc.evaluate(true, true, false, 700, 450, cap) && cap == 0u);
        tc.commit(cap);
        CHECK(!tc.throttled);

        // Disabling while throttled restores uncapped immediately.
        CHECK(tc.evaluate(true, true, true, 700, 350, cap) && cap == 1500u);
        tc.commit(cap);
        CHECK(tc.evaluate(false, true, true, 700, 350, cap) && cap == 0u);
        tc.commit(cap);
        CHECK(!tc.throttled);
    }

    // 18. Stock full-turbo 100% OPP mapping (E 2016.0 / P 2803.2 / Prime X4 3014.4 MHz)
    //     and strict thermal hysteresis step-down from 100%.
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        auto lvalMhz10 = [](uint32_t lval) { return lval * 192u; }; // MHz * 10
        constexpr uint32_t kDom0Lval[15] = {16, 22, 30, 38, 46, 54, 60, 65, 70, 77, 83, 89, 95, 100, 105};
        constexpr uint32_t kDom1Lval[20] = {20, 28, 36, 44, 52, 60, 66, 73, 78, 83, 89, 95, 101, 108, 115, 121, 128, 134, 141, 146};
        constexpr uint32_t kDom2Lval[18] = {32, 38, 44, 50, 56, 63, 69, 77, 86, 92, 101, 110, 120, 128, 136, 144, 151, 157};

        // Old 95% ceiling stopped one OPP short on every SM8635 cluster.
        CHECK(lvalMhz10(kDom0Lval[targetLutIndex(15, 95u)]) == 19200u);
        CHECK(lvalMhz10(kDom1Lval[targetLutIndex(20, 95u)]) == 27072u);
        CHECK(lvalMhz10(kDom2Lval[targetLutIndex(18, 95u)]) == 28992u);

        // 100% maps to the exact SM8635 stock top OPP on all 3 domains.
        CHECK(targetLutIndex(15, 100u) == 14u && lvalMhz10(kDom0Lval[14]) == 20160u);
        CHECK(targetLutIndex(20, 100u) == 19u && lvalMhz10(kDom1Lval[19]) == 28032u);
        CHECK(targetLutIndex(18, 100u) == 17u && lvalMhz10(kDom2Lval[17]) == 30144u);

        // Idle mode with 100% max still idles at 15/15/15.
        SmartCpuGovInput idle100{100u, 65u, 100u, 15u, false, false, false, CoreActivityDelta{0, 0, 0, 1000, true, 2, 2, 1}, 100u};
        CHECK(eq(computeSmartDomainCpuPcts(idle100, SmoothThermalState::capsForBand(0)), 15u, 15u, 15u));

        // Fixed mode (idlePct=0) reaches 100/100/100 when cool.
        SmartCpuGovInput full100{100u, 65u, 100u, 0u, false, false, false, {}, 100u};
        auto mk = [](int32_t soc, int32_t gpu) {
            ThermalSample s{};
            s.socMaxDeci = soc;
            s.cpuMaxDeci = soc;
            s.gpuMaxDeci = gpu;
            s.validCount = 30;
            return s;
        };
        ThermalGuardState hard{};
        SmoothThermalState smooth{};

        // 50.0 C -> Band 0, Stage 0 -> 100/100/100
        auto hd = hard.update(mk(500, 480), 100u);
        auto caps = smooth.update(mk(500, 480), hd);
        CHECK(smooth.band == 0u && hd.stage == 0u && eq(computeSmartDomainCpuPcts(full100, caps), 100u, 100u, 100u));

        // 77.5 C -> Band 1 -> 58/70/72
        hd = hard.update(mk(775, 620), 100u);
        caps = smooth.update(mk(775, 620), hd);
        CHECK(smooth.band == 1u && hd.stage == 0u && eq(computeSmartDomainCpuPcts(full100, caps), 58u, 70u, 72u));

        // 83.5 C -> Band 2 -> 58/48/53
        hd = hard.update(mk(835, 650), 100u);
        caps = smooth.update(mk(835, 650), hd);
        CHECK(smooth.band == 2u && hd.stage == 0u && eq(computeSmartDomainCpuPcts(full100, caps), 58u, 48u, 53u));

        // 90.5 C -> Band 3 -> 43/37/30
        hd = hard.update(mk(905, 700), 100u);
        caps = smooth.update(mk(905, 700), hd);
        CHECK(smooth.band == 3u && hd.stage == 0u && eq(computeSmartDomainCpuPcts(full100, caps), 43u, 37u, 30u));

        // 92.5 C -> Stage 1 (Warm, hard 75%) stays bounded by Band 3 (43/37/30)
        hd = hard.update(mk(925, 700), 100u);
        caps = smooth.update(mk(925, 700), hd);
        CHECK(smooth.band == 3u && hd.stage == 1u && hd.cpuPct == kWarmCpuCapPct &&
              eq(computeSmartDomainCpuPcts(full100, caps), 43u, 37u, 30u));

        // 99.5 C -> Stage 2 (Hot, hard 40%) clamps dom0 from 43 -> 40
        hd = hard.update(mk(995, 720), 100u);
        caps = smooth.update(mk(995, 720), hd);
        CHECK(smooth.band == 3u && hd.stage == 2u && hd.cpuPct == kHotCpuCapPct &&
              eq(computeSmartDomainCpuPcts(full100, caps), 40u, 37u, 30u));

        // 105.5 C -> Stage 3 (Emergency) -> 1/1/1
        hd = hard.update(mk(1055, 740), 100u);
        caps = smooth.update(mk(1055, 740), hd);
        CHECK(smooth.band == 3u && hd.stage == 3u && hd.cpuPct == kEmergCpuPct &&
              eq(computeSmartDomainCpuPcts(full100, caps), 1u, 1u, 1u));

        // Inside Emergency exit hysteresis (99.0 C) -> stays 1/1/1
        hd = hard.update(mk(990, 700), 100u);
        caps = smooth.update(mk(990, 700), hd);
        CHECK(hd.stage == 3u && eq(computeSmartDomainCpuPcts(full100, caps), 1u, 1u, 1u));

        // Stepwise cooldown: hard stage follows exit hysteresis (98/92/84 C),
        // smooth band steps down 1 band per sample (3 -> 2 -> 1 -> 0) to prevent sawtooth jumps.
        hd = hard.update(mk(975, 700), 100u);
        caps = smooth.update(mk(975, 700), hd);
        CHECK(hd.stage == 2u && smooth.band == 3u && eq(computeSmartDomainCpuPcts(full100, caps), 40u, 37u, 30u));
        hd = hard.update(mk(910, 700), 100u);
        caps = smooth.update(mk(910, 700), hd);
        CHECK(hd.stage == 1u && smooth.band == 3u && eq(computeSmartDomainCpuPcts(full100, caps), 43u, 37u, 30u));
        hd = hard.update(mk(700, 600), 100u);
        caps = smooth.update(mk(700, 600), hd);
        CHECK(hd.stage == 0u && smooth.band == 2u && eq(computeSmartDomainCpuPcts(full100, caps), 58u, 48u, 53u));
        hd = hard.update(mk(700, 600), 100u);
        caps = smooth.update(mk(700, 600), hd);
        CHECK(hd.stage == 0u && smooth.band == 1u && eq(computeSmartDomainCpuPcts(full100, caps), 58u, 70u, 72u));
        hd = hard.update(mk(700, 600), 100u);
        caps = smooth.update(mk(700, 600), hd);
        CHECK(hd.stage == 0u && smooth.band == 0u && eq(computeSmartDomainCpuPcts(full100, caps), 100u, 100u, 100u));
    }

    // 19. Performance-profile smooth thermal burst window (84/89/94 C) vs default (77/83/90 C),
    //     immediate tightening on drop back to Balanced, and hard ThermalGuardState override invariants.
    {
        auto eq = [](const CpuEpssTargets &a, uint32_t p0, uint32_t p1, uint32_t p2) {
            return a.pct[0] == p0 && a.pct[1] == p1 && a.pct[2] == p2;
        };
        auto mk = [](int32_t soc, int32_t gpu) {
            ThermalSample s{};
            s.socMaxDeci = soc;
            s.cpuMaxDeci = soc;
            s.gpuMaxDeci = gpu;
            s.validCount = 30;
            return s;
        };

        // Hard safety invariants must remain untouched.
        static_assert(kWarmSocEnter == 920 && kWarmGpuEnter == 860 && kWarmCpuCapPct == 75u);
        static_assert(kHotSocEnter == 990 && kHotGpuEnter == 920 && kHotCpuCapPct == 40u);
        static_assert(kEmergSocEnter == 1050 && kEmergGpuEnter == 970 && kEmergCpuPct == 1u);

        // (a) Default/Balanced thresholds and caps remain exact at every boundary.
        CHECK(SmoothThermalState::stepSmoothBand(0u, 769, false) == 0u);
        CHECK(SmoothThermalState::stepSmoothBand(0u, 770, false) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 731, false) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 730, false) == 0u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 829, false) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 830, false) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 791, false) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 790, false) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 899, false) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 900, false) == 3u);
        CHECK(SmoothThermalState::stepSmoothBand(3u, 861, false) == 3u);
        CHECK(SmoothThermalState::stepSmoothBand(3u, 860, false) == 2u);
        CHECK(eq(SmoothThermalState::capsForBand(1u), 58u, 70u, 72u));
        CHECK(eq(SmoothThermalState::capsForBand(2u), 58u, 48u, 53u));
        CHECK(eq(SmoothThermalState::capsForBand(3u), 43u, 37u, 30u));

        // (b) Performance burst thresholds and caps enter/exit cleanly at every boundary.
        CHECK(SmoothThermalState::stepSmoothBand(0u, 909, true) == 0u);
        CHECK(SmoothThermalState::stepSmoothBand(0u, 910, true) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 871, true) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 870, true) == 0u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 949, true) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(1u, 950, true) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 911, true) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 910, true) == 1u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 989, true) == 2u);
        CHECK(SmoothThermalState::stepSmoothBand(2u, 990, true) == 3u);
        CHECK(SmoothThermalState::stepSmoothBand(3u, 951, true) == 3u);
        CHECK(SmoothThermalState::stepSmoothBand(3u, 950, true) == 2u);
        CHECK(eq(SmoothThermalState::capsForBand(0u, true), 100u, 100u, 100u));
        CHECK(eq(SmoothThermalState::capsForBand(1u, true), 75u, 80u, 85u));
        CHECK(eq(SmoothThermalState::capsForBand(2u, true), 60u, 60u, 65u));
        CHECK(eq(SmoothThermalState::capsForBand(3u, true), 43u, 37u, 30u));

        // End-to-end Performance progression + single-step cooldown.
        ThermalGuardState hard{};
        SmoothThermalState smooth{};
        auto hd = hard.update(mk(905, 650), 100u);
        auto caps = smooth.update(mk(905, 650), hd, true);
        CHECK(smooth.band == 0u && hd.stage == 0u && eq(caps, 100u, 100u, 100u));

        hd = hard.update(mk(910, 660), 100u);
        caps = smooth.update(mk(910, 660), hd, true);
        CHECK(smooth.band == 1u && hd.stage == 0u && eq(caps, 75u, 80u, 85u));

        hd = hard.update(mk(950, 700), 100u);
        caps = smooth.update(mk(950, 700), hd, true);
        CHECK(smooth.band == 2u && hd.stage == 1u && hd.cpuPct == kWarmCpuCapPct && eq(caps, 60u, 60u, 65u));

        hd = hard.update(mk(990, 720), 100u);
        caps = smooth.update(mk(990, 720), hd, true);
        CHECK(smooth.band == 3u && hd.stage == 2u && hd.cpuPct == kHotCpuCapPct && eq(caps, 40u, 37u, 30u));

        // Single-step cooldown under Performance mode (3 -> 2 -> 1 -> 0 at 75.0 C).
        hd = hard.update(mk(750, 600), 100u);
        caps = smooth.update(mk(750, 600), hd, true);
        CHECK(smooth.band == 2u && eq(caps, 60u, 60u, 65u));
        hd = hard.update(mk(750, 600), 100u);
        caps = smooth.update(mk(750, 600), hd, true);
        CHECK(smooth.band == 1u && eq(caps, 75u, 80u, 85u));
        hd = hard.update(mk(750, 600), 100u);
        caps = smooth.update(mk(750, 600), hd, true);
        CHECK(smooth.band == 0u && eq(caps, 100u, 100u, 100u));

        // (c) Dropping from Performance back to Balanced immediately enforces tighter thresholds & caps.
        // 82.0 C: Perf band 0 (100/100/100) -> Balanced band 1 (58/70/72).
        hard = {};
        smooth = {};
        hd = hard.update(mk(820, 650), 100u);
        caps = smooth.update(mk(820, 650), hd, true);
        CHECK(smooth.band == 0u && eq(caps, 100u, 100u, 100u));
        caps = smooth.update(mk(820, 650), hd, false);
        CHECK(smooth.band == 1u && eq(caps, 58u, 70u, 72u));

        // 85.0 C: Perf band 0 (100/100/100) -> Balanced band 2 (58/48/53).
        hard = {};
        smooth = {};
        hd = hard.update(mk(850, 650), 100u);
        caps = smooth.update(mk(850, 650), hd, true);
        CHECK(smooth.band == 0u && eq(caps, 100u, 100u, 100u));
        caps = smooth.update(mk(850, 650), hd, false);
        CHECK(smooth.band == 2u && eq(caps, 58u, 48u, 53u));

        // 91.0 C: Perf band 1 (75/80/85) -> Balanced band 3 (43/37/30).
        hard = {};
        smooth = {};
        hd = hard.update(mk(910, 700), 100u);
        caps = smooth.update(mk(910, 700), hd, true);
        CHECK(smooth.band == 1u && eq(caps, 75u, 80u, 85u));
        caps = smooth.update(mk(910, 700), hd, false);
        CHECK(smooth.band == 3u && eq(caps, 43u, 37u, 30u));

        // 81.0 C while in Perf band 1 (91.0 C -> 75/80/85) -> Balanced stays band 1 with tighter caps (58/70/72).
        hard = {};
        smooth = {};
        hd = hard.update(mk(910, 650), 100u);
        caps = smooth.update(mk(910, 650), hd, true);
        CHECK(smooth.band == 1u && eq(caps, 75u, 80u, 85u));
        hd = hard.update(mk(810, 650), 100u);
        caps = smooth.update(mk(810, 650), hd, false);
        CHECK(smooth.band == 1u && eq(caps, 58u, 70u, 72u));

        // Sensor-absent tick when switching from Performance to Balanced still drops caps immediately.
        hard = {};
        smooth = {};
        hd = hard.update(mk(910, 650), 100u);
        caps = smooth.update(mk(910, 650), hd, true);
        CHECK(smooth.band == 1u && eq(caps, 75u, 80u, 85u));
        ThermalSample empty{};
        caps = smooth.update(empty, hd, false);
        CHECK(smooth.band == 1u && eq(caps, 58u, 70u, 72u));

        // (d) Hard ThermalGuardState limits ALWAYS override Performance burst window.
        // GPU triggers Warm (86.0 C) while SoC is in Perf band 1 (91.0 C -> {75,80,85}) -> clamped to 75/75/75.
        hard = {};
        smooth = {};
        hd = hard.update(mk(910, 860), 100u);
        caps = smooth.update(mk(910, 860), hd, true);
        CHECK(hd.stage == 1u && hd.cpuPct == kWarmCpuCapPct && hd.gpuCapLevel == kWarmGpuCapLevel &&
              eq(caps, 75u, 75u, 75u));

        // SoC hits Warm (92.0 C) in Perf mode -> band 1 ({75,80,85}) clamped to 75/75/75.
        hard = {};
        smooth = {};
        hd = hard.update(mk(920, 700), 100u);
        caps = smooth.update(mk(920, 700), hd, true);
        CHECK(hd.stage == 1u && hd.cpuPct == kWarmCpuCapPct && eq(caps, 75u, 75u, 75u));

        // GPU hits Hot (92.0 C) while SoC is in Perf band 1 (91.0 C) -> clamped to 40/40/40.
        hard = {};
        smooth = {};
        hd = hard.update(mk(910, 920), 100u);
        caps = smooth.update(mk(910, 920), hd, true);
        CHECK(hd.stage == 2u && hd.cpuPct == kHotCpuCapPct && hd.gpuCapLevel == kHotGpuCapLevel &&
              eq(caps, 40u, 40u, 40u));

        // SoC hits Hot (99.0 C) in Perf mode -> band 3 ({43,37,30}) clamped to 40/37/30.
        hard = {};
        smooth = {};
        hd = hard.update(mk(990, 720), 100u);
        caps = smooth.update(mk(990, 720), hd, true);
        CHECK(hd.stage == 2u && hd.cpuPct == kHotCpuCapPct && eq(caps, 40u, 37u, 30u));

        // SoC hits Emergency (105.0 C) in Perf mode -> forced to 1/1/1.
        hd = hard.update(mk(1050, 720), 100u);
        caps = smooth.update(mk(1050, 720), hd, true);
        CHECK(hd.stage == 3u && hd.cpuPct == kEmergCpuPct && eq(caps, 1u, 1u, 1u));

        // GPU hits Emergency (97.0 C) while SoC is cool (60.0 C) in Perf mode -> forced to 1/1/1.
        hard = {};
        smooth = {};
        hd = hard.update(mk(600, 970), 100u);
        caps = smooth.update(mk(600, 970), hd, true);
        CHECK(hd.stage == 3u && hd.cpuPct == kEmergCpuPct && hd.gpuCapLevel == kEmergGpuCapLevel &&
              eq(caps, 1u, 1u, 1u));
    }

    if (gFails) {
        std::fprintf(stderr, "muyu_thermal_host: %d failure(s)\n", gFails);
        return 1;
    }
    std::printf("muyu_thermal_host: ALL PASSED\n");
    return 0;
}
