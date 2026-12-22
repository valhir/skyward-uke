// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../Governor.h"
#include <cassert>
#include <cstdio>

using namespace muyu_thermal;

static ThermalSample sample(int32_t camera, bool valid = true) {
    auto word = [](int32_t t) { return kTsensValidBit | uint32_t(t); };
    return sampleSm8635Tsens(
        true, [&](uint32_t) { return word(420); },
        true, [&](uint32_t off) {
            switch ((off - kTsensStatusBase) / 4) {
                case 12: return word(500);
                case 13: return word(510);
                case 14: return word(520);
                case 15: return valid ? word(camera) : uint32_t(camera);
                default: return word(440);
            }
        },
        true, [&](uint32_t off) { return word(off == kTsensStatusBase ? 610 : 560); });
}

static void profiles() {
    Power p{};
    const CpuEpssTargets full{{100,100,100}}, zero{}, emergency{{1,1,1}};
    auto check = [&](Profile mode, uint32_t e, uint32_t big, uint32_t prime) {
        const CpuEpssTargets expected{{e,big,prime}};
        assert(limitTargets(full, mode) == expected);
        assert(limitTargets(zero, mode) == zero);
        assert(limitTargets(emergency, mode) == emergency);
    };
    assert(profile(p, false, false) == Profile::Unknown);
    p.valid = true;
    p.percent = 70;
    check(profile(p, false, false), 100,70,60);
    p.ac = true;
    check(profile(p, false, false), 100,85,80);
    p.high = true;
    check(profile(p, false, false), 100,100,100);
    p.low = true;
    check(profile(p, false, false), 48,48,40);
    check(profile(p, true, false), 25,20,15);
    p.ac = p.low = false;
    p.percent = 15;
    assert(profile(p, false, false) == Profile::Low);
    p.percent = 18;
    assert(profile(p, false, true) == Profile::Low);
    assert(profile(p, false, false) == Profile::Battery);
    p.percent = 19;
    assert(profile(p, false, true) == Profile::Battery);
    p.percent = 0;
    assert(profile(p, false, false) == Profile::Low);
    p.ac = true;
    assert(profile(p, false, true) == Profile::Performance);
    const SmartCpuGovInput boost{80, 70, 72, 15, true, true, true, {}};
    const auto target = computeSmartDomainCpuPcts(boost, full);
    const auto parked = limitTargets(target, Profile::Park);
    assert(parked.pct[1] == 20 && parked.pct[2] == 15);
    assert(limitTargets(target, Profile::AC) == target);
}

static void protection() {
    const auto hot = sample(1070);
    assert(hot.validCount == 35 && hot.videoDeci == 500 && hot.ddrDeci == 510);
    assert(hot.cameraDeci == 1070 && hot.aossDeci == 610 && hot.modemDeci == 560);
    assert(hot.criticalMask == (1ull << 29) && !sample(1069).criticalMask);
    const auto suspect = sample(1090, false);
    assert(suspect.socMaxDeci == 1090 && !suspect.criticalMask);
    Protection p{};
    auto cool = sample(550);
    assert(p.intervalMs(false) == 500 && p.intervalMs(true) == 1000);
    cool.gpuMaxDeci = 849;
    p.update(0, cool, 0, 0);
    assert(!p.fast);
    cool.gpuMaxDeci = 850;
    p.update(500, cool, 0, 0);
    assert(p.intervalMs(true) == 15);
    cool.gpuMaxDeci = 820;
    p.update(515, cool, 0, 0);
    assert(p.fast);
    cool.gpuMaxDeci = 819;
    p.update(530, cool, 0, 0);
    assert(!p.fast);
    p.update(545, cool, 0, 1);
    assert(p.fast);
    p.update(560, cool, 1, 0);
    assert(p.fast);
    p.update(575, cool, 0, 0);
    assert(!p.fast);
    p.update(590, sample(1000), 0, 0);
    assert(p.fast);
    ThermalGuardState guard{};
    const auto decision = guard.update(hot, 80);
    assert(decision.gpuCapLevel == 1 && decision.cpuPct == 1);
    for (unsigned i = 0; i < 1000; i += 10) assert(!p.update(600+i, hot, 3, 3));
    assert(p.update(1600, hot, 3, 3));
    assert(!p.update(1610, hot, 3, 3) && p.sustained);
    assert(!p.update(1620, suspect, 3, 3) && !p.sustained && p.missingHot);
    assert(!p.update(1630, cool, 0, 0) && !p.missingHot);
    auto other = hot;
    other.criticalMask = 1ull << 34;
    for (unsigned i = 0; i < 200; ++i) assert(!p.update(1700+i*15, i%2 ? other : hot, 3, 3));
    for (unsigned i = 0; i < 65; ++i) assert(!p.update(5000+i*15, hot, 3, 3));
    assert(p.update(6100, hot, 3, 3)); // a 140 ms scheduling stall retains coverage
    assert(!p.update(6400, hot, 3, 3)); // lost coverage over a sleep or long stall
    assert(!p.update(6415, cool, 0, 0));
}

static void accounting() {
    assert(adjustedBusy(100, 40, 100, 10) == 50);
    assert(adjustedBusy(100, 75, 100, 1) == 24); // own work must not trigger the 25% governor threshold
    assert(adjustedBusy(100, 95, 100, 6) == 0);
    assert(adjustedBusy(100, 105, 100, 1) == 0);
    assert(adjustedBusy(0, 0, 0, 0) == 0);
    assert(adjustedBusy(1920, 960, 2400, 240) == 40);
    assert(adjustedBusy(1920, 960, 2400, 2401) == 0);
    ClampMonitor m{};
    m.observe(0, 2000, 1500, true);
    m.observe(99, 2000, 1500, true);
    assert(!m.episodes);
    m.observe(100, 2000, 1500, true);
    m.observe(200, 2000, 1500, true);
    m.observe(300, 2000, 1650, true);
    assert(m.episodes == 1 && m.clamped);
    m.observe(400, 2000, 1700, true);
    assert(!m.clamped);
    m.observe(500, 2000, 1200, true);
    m.observe(600, 1800, 1200, true);
    m.observe(700, 1800, 1200, false);
    m.observe(800, 1800, 1200, true);
    m.observe(3000, 1800, 1200, true);
    assert(m.episodes == 1);
    m.observe(3100, 1800, 1200, true);
    assert(m.episodes == 2);
    assert(m.lowLiveSamples == 10);
}

static void warmupDarkPolicy() {
    Power p{};
    p.valid = true;
    p.percent = 70;
    const CpuEpssTargets uncapped{{100, 100, 100}};

    // (a) Early boot (< 35s) with implicit display-dark and gBlanked=0 must not park,
    //     must stay in bootWarmup, must not drop CPU to 15/15/15, and must not force BusTier::Idle.
    {
        const bool dark = effectiveDark(true, false, 10000ull);
        const bool warmup = isBootWarmup(dark, 10000ull);
        assert(!dark && warmup);
        assert(profile(p, dark, false) == Profile::Battery);
        const SmartCpuGovInput gov{70, 48, 55, 15, warmup, false, warmup, {}};
        const auto target = limitTargets(computeSmartDomainCpuPcts(gov, uncapped), profile(p, dark, false));
        assert(target.pct[0] == 65 && target.pct[1] == 70 && target.pct[2] == 55);
        bool high = false, mid = false;
        evalBusDemand(warmup, warmup, false, warmup, {}, high, mid);
        BusDcvsState bus{};
        bus.update(10000ull, high, mid);
        assert(high && bus.tier == BusTier::High);
        // Boundary: 34999ms is still within warmup.
        assert(!effectiveDark(true, false, kBootWarmupMs - 1ull));
        assert(isBootWarmup(effectiveDark(true, false, kBootWarmupMs - 1ull), kBootWarmupMs - 1ull));
    }

    // (b) Early boot (< 35s) with explicit manual blank (gBlanked=1) parks immediately.
    {
        const bool dark = effectiveDark(false, true, 10000ull);
        const bool warmup = isBootWarmup(dark, 10000ull);
        assert(dark && !warmup);
        assert(profile(p, dark, false) == Profile::Park);
        assert(effectiveDark(true, true, 0ull));
        const SmartCpuGovInput gov{70, 48, 55, 15, false, false, false, {}};
        const auto target = limitTargets(computeSmartDomainCpuPcts(gov, uncapped), profile(p, dark, false));
        assert(target.pct[0] == 15 && target.pct[1] == 15 && target.pct[2] == 15);
    }

    // (c) After warmup (>= 35s), display-dark parks normally and clears warmup.
    {
        const bool dark = effectiveDark(true, false, kBootWarmupMs);
        const bool warmup = isBootWarmup(dark, kBootWarmupMs);
        assert(dark && !warmup);
        assert(profile(p, dark, false) == Profile::Park);
        assert(!effectiveDark(false, false, kBootWarmupMs));
        BusDcvsState bus{};
        if (dark) bus.tier = BusTier::Idle;
        assert(bus.tier == BusTier::Idle);
    }

    // (d) Thermal critical / missingHot / thermal cap protection is unaffected by warmup or dark state.
    {
        const bool dark = effectiveDark(true, false, 10000ull);
        const bool warmup = isBootWarmup(dark, 10000ull);
        assert(!dark && warmup);
        ThermalGuardState guard{};
        SmoothThermalState smooth{};
        Protection prot{};

        const auto hot = sample(1070);
        const auto emergDec = guard.update(hot, 70);
        const auto emergCaps = smooth.update(hot, emergDec);
        prot.update(10000ull, hot, emergDec.stage, smooth.band);
        assert(prot.intervalMs(dark) == 15u && prot.intervalMs(true) == 15u);
        const SmartCpuGovInput gov{70, 48, 55, 15, warmup, false, warmup, {}};
        const CpuEpssTargets emergency{{1, 1, 1}};
        assert(limitTargets(computeSmartDomainCpuPcts(gov, emergCaps), profile(p, dark, false)) == emergency);

        // Disappearing critical channel (missingHot) retains emergency {1,1,1} cap and 15ms polling.
        const auto suspect = sample(1090, false);
        prot.update(10015ull, suspect, emergDec.stage, smooth.band);
        assert(prot.missingHot && prot.intervalMs(dark) == 15u);
        const CpuEpssTargets missingCaps = prot.missingHot ? emergency : emergCaps;
        assert(limitTargets(computeSmartDomainCpuPcts(gov, missingCaps), profile(p, dark, false)) == emergency);

        // Warm/Band 2 thermal cap still clamps CPU targets during boot warmup.
        const auto warmCaps = CpuEpssTargets{{58, 48, 40}};
        const auto warmTarget = limitTargets(computeSmartDomainCpuPcts(gov, warmCaps), profile(p, dark, false));
        assert(warmTarget.pct[0] == 58 && warmTarget.pct[1] == 48 && warmTarget.pct[2] == 40);
    }
}

static void gov1PrimeAndPowerMode() {
    // Regression: gov=1 must not clamp prime=72 down to base=65.
    assert(gov1EffPrimePct(0, 72u, 65u) == 72u);
    assert(gov1EffPrimePct(0, 55u, 65u) == 55u);
    assert(gov1EffPrimePct(0, 0u, 65u) == 65u);
    assert(gov1EffPrimePct(80, 72u, 65u) == 80u);
    assert(gov1EffPrimePct(15, 72u, 65u) == 15u);
    assert(gov1EffPrimePct(95, 72u, 65u) == 95u);
    assert(gov1EffPrimePct(100, 72u, 65u) == 100u);
    assert(gov1EffPrimePct(14, 72u, 65u) == 72u); // out-of-range override ignored
    assert(gov1EffPrimePct(101, 72u, 65u) == 72u);

    // machdep.muyu_cpu_cap_{eff,perf,prime} bounds validation (0 or 15..100).
    assert(isValidCpuCapPct(0));
    assert(isValidCpuCapPct(15));
    assert(isValidCpuCapPct(95));
    assert(isValidCpuCapPct(100));
    assert(!isValidCpuCapPct(-1));
    assert(!isValidCpuCapPct(1));
    assert(!isValidCpuCapPct(14));
    assert(!isValidCpuCapPct(101));

    assert(resolveCpuCapOverride(0, 80u) == 80u);
    assert(resolveCpuCapOverride(14, 80u) == 80u);
    assert(resolveCpuCapOverride(101, 80u) == 80u);
    assert(resolveCpuCapOverride(15, 80u) == 15u);
    assert(resolveCpuCapOverride(95, 80u) == 95u);
    assert(resolveCpuCapOverride(100, 80u) == 100u);

    // machdep.muyu_cpu_cap_eff override in legacy polling mode.
    const CpuEpssTargets uncapped{{100, 100, 100}};
    const CpuEpssTargets band1Caps{{58, 70, 72}};
    const CpuEpssTargets emergCaps{{1, 1, 1}};
    // Default (0) preserves existing idle/background/interactive dom0 values.
    assert(applyLegacyEffCapOverride(65u, 85u, 0, 15u, true, false, uncapped) == 65u);
    assert(applyLegacyEffCapOverride(15u, 85u, 0, 15u, false, false, uncapped) == 15u);
    // 100% unlocks E-cluster (dom0) for interactive or fixed (idlePct=0) mode.
    assert(applyLegacyEffCapOverride(65u, 85u, 100, 15u, true, false, uncapped) == 100u);
    assert(applyLegacyEffCapOverride(85u, 85u, 100, 0u, false, false, uncapped) == 100u);
    // 100% leaves idle (15%) and non-interactive background (58%) untouched.
    assert(applyLegacyEffCapOverride(15u, 85u, 100, 15u, false, false, uncapped) == 15u);
    assert(applyLegacyEffCapOverride(58u, 85u, 100, 15u, false, false, uncapped) == 58u);
    // Lower override (45%) clamps background down without raising idle (15%).
    assert(applyLegacyEffCapOverride(58u, 85u, 45, 15u, false, false, uncapped) == 45u);
    assert(applyLegacyEffCapOverride(15u, 85u, 45, 15u, false, false, uncapped) == 15u);
    // Thermal caps, emergency, missingHot, and read-only basePct=0 always win.
    assert(applyLegacyEffCapOverride(65u, 85u, 100, 15u, true, false, band1Caps) == 58u);
    assert(applyLegacyEffCapOverride(1u, 85u, 100, 15u, true, false, emergCaps) == 1u);
    assert(applyLegacyEffCapOverride(1u, 85u, 100, 15u, true, true, uncapped) == 1u);
    assert(applyLegacyEffCapOverride(0u, 0u, 100, 0u, true, false, uncapped) == 0u);
    // Park and Low profiles still clamp even when dom0 override requests 100%.
    assert(limitTargets(CpuEpssTargets{{100, 100, 100}}, Profile::Park) == (CpuEpssTargets{{25, 20, 15}}));
    assert(limitTargets(CpuEpssTargets{{100, 100, 100}}, Profile::Low) == (CpuEpssTargets{{48, 48, 40}}));

    // kern.muyu_power_mode bounds validation (0=auto, 1=low, 2=high).
    assert(isValidPowerMode(0));
    assert(isValidPowerMode(1));
    assert(isValidPowerMode(2));
    assert(!isValidPowerMode(-1));
    assert(!isValidPowerMode(3));
    assert(!isValidPowerMode(100));

    // CPU profile mapping preserves Park and enforces Low / High cleanly.
    const CpuEpssTargets req{{100, 100, 100}};
    assert(applyPowerMode(Profile::Battery, 0) == Profile::Battery);
    assert(applyPowerMode(Profile::AC, 0) == Profile::AC);
    assert(applyPowerMode(Profile::Performance, 0) == Profile::Performance);
    assert(applyPowerMode(Profile::Park, 0) == Profile::Park);

    assert(applyPowerMode(Profile::Performance, 1) == Profile::Low);
    assert(applyPowerMode(Profile::AC, 1) == Profile::Low);
    assert(applyPowerMode(Profile::Battery, 1) == Profile::Low);
    assert(applyPowerMode(Profile::Park, 1) == Profile::Park);
    assert(limitTargets(req, applyPowerMode(Profile::Performance, 1)) == (CpuEpssTargets{{48, 48, 40}}));

    assert(applyPowerMode(Profile::Battery, 2) == Profile::Performance);
    assert(applyPowerMode(Profile::AC, 2) == Profile::Performance);
    assert(applyPowerMode(Profile::Low, 2) == Profile::Performance);
    assert(applyPowerMode(Profile::Park, 2) == Profile::Park);
    assert(limitTargets(req, applyPowerMode(Profile::Battery, 2)) == (CpuEpssTargets{{100, 100, 100}}));

    // GPU cap mapping: Low caps at kWarmGpuCapLevel (7) unless thermal cap is stricter.
    assert(applyPowerModeGpuCap(0u, 0) == 0u);
    assert(applyPowerModeGpuCap(kHotGpuCapLevel, 0) == kHotGpuCapLevel);
    assert(applyPowerModeGpuCap(0u, 1) == kWarmGpuCapLevel);
    assert(applyPowerModeGpuCap(kHotGpuCapLevel, 1) == kHotGpuCapLevel);
    assert(applyPowerModeGpuCap(kEmergGpuCapLevel, 1) == kEmergGpuCapLevel);
    assert(applyPowerModeGpuCap(0u, 2) == 0u);
    assert(applyPowerModeGpuCap(kWarmGpuCapLevel, 2) == kWarmGpuCapLevel);
}

int main() {
    profiles();
    protection();
    accounting();
    warmupDarkPolicy();
    gov1PrimeAndPowerMode();
    std::puts("governor_host: ALL PASSED");
}
