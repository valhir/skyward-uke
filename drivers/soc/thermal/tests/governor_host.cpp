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
    const CpuEpssTargets full{{95,95,95}}, zero{}, emergency{{1,1,1}};
    auto check = [&](Profile mode, uint32_t e, uint32_t big, uint32_t prime) {
        const CpuEpssTargets expected{{e,big,prime}};
        assert(limitTargets(full, mode) == expected);
        assert(limitTargets(zero, mode) == zero);
        assert(limitTargets(emergency, mode) == emergency);
    };
    assert(profile(p, false, false) == Profile::Unknown);
    p.valid = true;
    p.percent = 70;
    check(profile(p, false, false), 95,70,60);
    p.ac = true;
    check(profile(p, false, false), 95,85,80);
    p.high = true;
    check(profile(p, false, false), 95,95,95);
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
}

int main() {
    profiles();
    protection();
    accounting();
    std::puts("governor_host: ALL PASSED");
}
