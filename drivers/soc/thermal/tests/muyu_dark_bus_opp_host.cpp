// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adversarial ASan/UBSan host unit tests for MuyuThermal.cpp policies:
//   1. Rank #2: demand-aware DarkParkPolicy (prevents dark-mode OPP0/Idle-bus pinning during SystemWillSleep / SSH)
//   2. Full 9-OPP DDR (547..4224 MHz) & 6-OPP LLCC (300..1066 MHz) DRV-2 BCM vote fidelity
#define MUYU_THERMAL_POLICY_HOST_TEST 1
#include "../MuyuThermal.cpp"

#include <cstdio>
#include <cstdlib>

using namespace muyu_thermal;
using namespace muyu_thermal_policy;

static int gFails = 0;
#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            ++gFails;                                                               \
        }                                                                           \
    } while (0)

static CoreActivityDelta makeBusyPct(uint8_t e, uint8_t p, uint8_t x) {
    CoreActivityDelta a{};
    a.hasBusyPct = true;
    a.eBusyPct = e;
    a.pBusyPct = p;
    a.xBusyPct = x;
    a.dtMs = 250ull;
    return a;
}

static CoreActivityDelta makeEventRates(uint32_t ePerSec, uint32_t pPerSec, uint32_t xPerSec) {
    CoreActivityDelta a{};
    a.hasBusyPct = false;
    a.dtMs = 1000ull;
    a.eEvents = ePerSec;
    a.pEvents = pPerSec;
    a.xEvents = xPerSec;
    return a;
}

static void testDarkParkPolicy() {
    // 1. Screen ON -> never parked even if completely idle.
    {
        DarkParkPolicy p{};
        const auto idle = makeBusyPct(0, 0, 0);
        CHECK(!p.update(false, false, 0, idle, 0));
        CHECK(!p.update(false, false, 10000, idle, 0));
        CHECK(!p.parked);
    }

    // 2. displaysleep=10 while SystemWillSleep / Safari / WebKit / SSH is busy (!gSystemSleeping):
    //    must NOT pin OPP0 / Idle-bus while busy, then cleanly park 1500 ms after load settles.
    {
        DarkParkPolicy p{};
        const auto busyStorm = makeBusyPct(60, 45, 35);
        const auto lightBusy = makeBusyPct(10, 18, 5); // pBusyPct >= 15 keeps unparked
        const auto idle = makeBusyPct(5, 3, 2);

        // Panel blanks at t=10000 while SystemWillSleep storm runs for 4 seconds.
        CHECK(!p.update(true, false, 10000, busyStorm, 700));
        CHECK(!p.update(true, false, 12000, busyStorm, 600));
        CHECK(!p.update(true, false, 14000, lightBusy, 100));

        // Load settles at t=15000 -> starts 1500 ms quiet countdown.
        CHECK(!p.update(true, false, 15000, idle, 80));
        CHECK(!p.update(true, false, 16000, idle, 50));
        CHECK(!p.update(true, false, 16499, idle, 50));

        // At t=16500 (1500 ms sustained quiet) -> cleanly enters darkPark!
        CHECK(p.update(true, false, 16500, idle, 50));
        CHECK(p.parked);
    }

    // 3. Genuine idle screen-off (no storm) parks cleanly after exactly kQuietSettleMs (1500 ms).
    {
        DarkParkPolicy p{};
        const auto idle = makeBusyPct(4, 2, 1);
        CHECK(!p.update(true, false, 1000, idle, 0));
        CHECK(!p.update(true, false, 2499, idle, 0));
        CHECK(p.update(true, false, 2500, idle, 0));
        CHECK(p.parked);
    }

    // 4. Transient busy spike during settle resets quiet timer (no premature park).
    {
        DarkParkPolicy p{};
        const auto idle = makeBusyPct(2, 1, 0);
        const auto spike = makeBusyPct(26, 0, 0);
        CHECK(!p.update(true, false, 1000, idle, 0));
        CHECK(!p.update(true, false, 2000, idle, 0));
        CHECK(!p.update(true, false, 2200, spike, 0)); // resets quiet timer
        CHECK(!p.update(true, false, 2300, idle, 0));  // quiet restarts at 2300
        CHECK(!p.update(true, false, 3799, idle, 0));
        CHECK(p.update(true, false, 3800, idle, 0));
    }

    // 5. PELT-only demand signal keeps unparked even before cpuidle busy% arrives.
    {
        DarkParkPolicy p{};
        const auto noBusy = makeEventRates(0, 0, 0);
        CHECK(!p.update(true, false, 1000, noBusy, 300)); // >= 250 permille
        CHECK(!p.update(true, false, 5000, noBusy, 250));
        CHECK(!p.update(true, false, 6000, noBusy, 100)); // quiet begins at 6000
        CHECK(p.update(true, false, 7500, noBusy, 100));
    }

    // 6. Event-rate fallback when !hasBusyPct.
    {
        DarkParkPolicy p{};
        CHECK(!p.update(true, false, 1000, makeEventRates(3000, 0, 0), 0));
        CHECK(!p.update(true, false, 3000, makeEventRates(0, 1200, 0), 0));
        CHECK(!p.update(true, false, 5000, makeEventRates(0, 0, 100), 0));
        CHECK(!p.update(true, false, 6000, makeEventRates(500, 100, 10), 0));
        CHECK(p.update(true, false, 7500, makeEventRates(500, 100, 10), 0));
    }

    // 7. Hysteresis once parked: minor background timer ticks do NOT unpark,
    //    but heavy delayed SystemWillSleep / SSH burst DOES unpark and later re-parks.
    {
        DarkParkPolicy p{};
        const auto idle = makeBusyPct(5, 2, 1);
        CHECK(!p.update(true, false, 1000, idle, 0));
        CHECK(p.update(true, false, 2500, idle, 0));

        // Moderate 1 s periodic tick below wake threshold (<40 E, <25 P, <25 X, <450 PELT) stays parked!
        CHECK(p.update(true, false, 3500, makeBusyPct(30, 18, 18), 350));
        CHECK(p.parked);

        // Heavy SSH / delayed SystemWillSleep burst unparks immediately!
        CHECK(!p.update(true, false, 4500, makeBusyPct(10, 30, 5), 100));
        CHECK(!p.parked);

        // Once quiet again for 1500 ms, cleanly re-parks.
        CHECK(!p.update(true, false, 5000, idle, 0));
        CHECK(p.update(true, false, 6500, idle, 0));

        // PELT wake threshold (>= 450 permille) also unparks cleanly.
        CHECK(!p.update(true, false, 7500, idle, 450));
        CHECK(!p.parked);
    }

    // 8. gSystemSleeping == true ALWAYS parks immediately even under 100% CPU load.
    {
        DarkParkPolicy p{};
        const auto maxLoad = makeBusyPct(100, 100, 100);
        CHECK(!p.update(true, false, 1000, maxLoad, 1000));
        CHECK(p.update(true, true, 1005, maxLoad, 1000));
        CHECK(p.parked);
        // Screen turns back on after wake -> immediately unparked.
        CHECK(!p.update(false, false, 2000, maxLoad, 1000));
        CHECK(!p.parked);
    }
}

static void testBusOppEncoding() {
    // 1. All 9 SM8635 DDR OPPs: strictly ascending, <= 0x3fff, COMMIT|VALID, verified peaks.
    static constexpr uint32_t kExpectedDdrMhz[MUYU_BUS_DDR_LEVEL_COUNT] = {
        547u, 768u, 1555u, 1708u, 2092u, 2736u, 3187u, 3686u, 4224u
    };
    static constexpr uint32_t kExpectedMc0Y[MUYU_BUS_DDR_LEVEL_COUNT] = {
        0x0824u, 0x0b6eu, 0x1724u, 0x196bu, 0x1f22u, 0x28b7u, 0x2f6du, 0x36dau, 0x3edcu
    };
    uint32_t prevX = 0u, prevY = 0u;
    for (uint32_t i = 0u; i < MUYU_BUS_DDR_LEVEL_COUNT; ++i) {
        const auto v = encodeBusOppVote(i, 0u);
        CHECK(v.ddrIdx == i);
        CHECK(v.ddrMhz == kExpectedDdrMhz[i]);
        CHECK(v.mc0Addr == kBcmMc0Addr && v.sh0Addr == kBcmSh0Addr && v.sh1Addr == kBcmSh1Addr);
        CHECK(v.sh1Data == kSh1ActiveWord);
        CHECK((v.mc0Data & 0x60000000u) == 0x60000000u);
        const uint32_t x = (v.mc0Data >> 14) & 0x3fffu;
        const uint32_t y = v.mc0Data & 0x3fffu;
        CHECK(y == kExpectedMc0Y[i]);
        CHECK(x > prevX && y > prevY);
        CHECK(x < y && y <= 0x3fffu);
        prevX = x;
        prevY = y;
    }

    // 2. All 6 SM8635 LLCC OPPs: strictly ascending, <= 0x3fff, COMMIT|VALID, independent of DDR!
    static constexpr uint32_t kExpectedLlccX10[MUYU_BUS_LLCC_LEVEL_COUNT] = {
        3000u, 4665u, 6000u, 8060u, 9330u, 10660u
    };
    static constexpr uint32_t kExpectedSh0Y[MUYU_BUS_LLCC_LEVEL_COUNT] = {
        0x11dcu, 0x1bc5u, 0x23b7u, 0x2ffau, 0x378au, 0x3f74u
    };
    prevX = prevY = 0u;
    const uint32_t mc0AtFloor = encodeBusOppVote(0u, 0u).mc0Data;
    for (uint32_t j = 0u; j < MUYU_BUS_LLCC_LEVEL_COUNT; ++j) {
        const auto v = encodeBusOppVote(0u, j);
        CHECK(v.llccIdx == j);
        CHECK(v.llccMhzX10 == kExpectedLlccX10[j]);
        CHECK(v.mc0Data == mc0AtFloor);
        CHECK((v.sh0Data & 0x60000000u) == 0x60000000u);
        const uint32_t x = (v.sh0Data >> 14) & 0x3fffu;
        const uint32_t y = v.sh0Data & 0x3fffu;
        CHECK(y == kExpectedSh0Y[j]);
        CHECK(x > prevX && y > prevY);
        CHECK(x < y && y <= 0x3fffu);
        prevX = x;
        prevY = y;
    }

    // 3. Out-of-bounds indices strictly clamp to live OPP table max (never OOB!).
    {
        const auto maxValid = encodeBusOppVote(8u, 5u);
        const auto oob = encodeBusOppVote(99u, 77u);
        CHECK(oob.ddrIdx == 8u && oob.ddrMhz == 4224u);
        CHECK(oob.llccIdx == 5u && oob.llccMhzX10 == 10660u);
        CHECK(oob.mc0Data == maxValid.mc0Data && oob.sh0Data == maxValid.sh0Data);
        CHECK(oob.railTier == BusTier::High);
    }

    // 4. Rail tier tracks max(DDR tier, LLCC tier) so CX/MX are never under-voted.
    {
        CHECK(railTierForBusOpps(0u, 0u) == BusTier::Idle);
        CHECK(railTierForBusOpps(1u, 1u) == BusTier::Idle);
        CHECK(railTierForBusOpps(0u, 2u) == BusTier::Mid);  // LLCC 600 MHz lifts rail to Mid
        CHECK(railTierForBusOpps(0u, 4u) == BusTier::High); // LLCC 933 MHz lifts rail to High
        CHECK(railTierForBusOpps(2u, 0u) == BusTier::Mid);  // DDR 1555 MHz lifts rail to Mid
        CHECK(railTierForBusOpps(5u, 0u) == BusTier::High); // DDR 2736 MHz lifts rail to High
        CHECK(railTierForBusOpps(8u, 5u) == BusTier::High);
    }

    // 5. Dynamic cmd-db BcmAux honored when valid; bogus/tiny units rejected safely.
    {
        muyu_rpmh::BcmAux customMc0 = {{'M', 'C', '0', '\0'}, 0x50010u, 8400000u, 16u, 0u};
        muyu_rpmh::BcmAux bogusSh0 = {{'S', 'H', '0', '\0'}, 0x50004u, 1050u, 16u, 1u}; // below 100k sanity floor
        const auto v = encodeBusOppVote(8u, 5u, &customMc0, &bogusSh0);
        CHECK(v.mc0Addr == 0x50010u);
        CHECK((v.mc0Data & 0x3fffu) == 8046u); // half of 16092 since unit doubled
        CHECK(v.sh0Addr == kBcmSh0Addr);
        CHECK((v.sh0Data & 0x3fffu) == 0x3f74u); // fell back to verified 1,050,000 unit
    }

    // 6. End-to-end MuyuBusArbiter + hysteresis + computeCpuBusVoteKbps reaches 3686 & 4224 MHz DDR and all LLCC tiers.
    {
        struct muyu_bus_arbiter arb = MUYU_BUS_ARBITER_INIT;
        struct muyu_bus_hysteresis hyst = MUYU_BUS_HYST_INIT;
        struct muyu_bus_decision dec = MUYU_BUS_DECISION_INIT;
        CHECK(muyu_bus_init(&arb) == MUYU_BUS_OK);

        // Idle darkPark -> floor 547 / 300
        CHECK(computeCpuBusVoteKbps(true, true, true, makeBusyPct(95, 95, 95)) == 0ull);

        // 144 Hz display scanout (~5.9 GB/s) + idle CPU -> DDR 547 MHz, LLCC 466.5 MHz (llcc_idx=1)
        const struct muyu_bus_vote disp144 = {3937076ull, 5905614ull, true, true};
        CHECK(muyu_bus_vote(&arb, MUYU_BUS_CLIENT_DISPLAY, &disp144, &dec) == MUYU_BUS_OK);
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1000ull));
        CHECK(hyst.cur_ddr_idx == 0u && hyst.cur_llcc_idx == 1u);

        // Light CPU active -> 10 GB/s + 3.94 GB/s disp = 13.94 GB/s -> DDR 1555 MHz, LLCC 933 MHz
        const uint64_t lightCpu = computeCpuBusVoteKbps(false, false, false, makeBusyPct(30, 12, 5));
        CHECK(lightCpu == 10000000ull);
        const struct muyu_bus_vote cpuLight = {lightCpu, lightCpu, true, true};
        CHECK(muyu_bus_vote(&arb, MUYU_BUS_CLIENT_CPU, &cpuLight, &dec) == MUYU_BUS_OK);
#if MUYU_BUS_HYST_UP_MS > 0
        CHECK(!muyu_bus_hyst_update(&hyst, &dec, 1005ull)); // within up-hysteresis
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1005ull + MUYU_BUS_HYST_UP_MS + 2ull));
#else
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1005ull)); // immediate ramp when MUYU_BUS_HYST_UP_MS == 0
#endif
        CHECK(hyst.cur_ddr_idx == 2u && hyst.cur_llcc_idx == 4u);

        // High CPU (45 GB/s) + display (3.94 GB/s) + UFS/GPU (8 GB/s) = 56.94 GB/s -> DDR idx 7 (3686 MHz)!
        const uint64_t highCpu = computeCpuBusVoteKbps(false, true, false, makeBusyPct(40, 60, 50));
        CHECK(highCpu == 45000000ull);
        const struct muyu_bus_vote cpuHigh = {highCpu, highCpu, true, true};
        const struct muyu_bus_vote ufsVote = {8000000ull, 8000000ull, false, true};
        CHECK(muyu_bus_vote(&arb, MUYU_BUS_CLIENT_CPU, &cpuHigh, &dec) == MUYU_BUS_OK);
        CHECK(muyu_bus_vote(&arb, MUYU_BUS_CLIENT_UFS, &ufsVote, &dec) == MUYU_BUS_OK);
#if MUYU_BUS_HYST_UP_MS > 0
        CHECK(!muyu_bus_hyst_update(&hyst, &dec, 1020ull));
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1020ull + MUYU_BUS_HYST_UP_MS + 2ull));
#else
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1020ull));
#endif
        CHECK(hyst.cur_ddr_idx == 7u && hyst.cur_llcc_idx == 5u);
        const auto v3686 = encodeBusOppVote(hyst.cur_ddr_idx, hyst.cur_llcc_idx);
        CHECK(v3686.ddrMhz == 3686u && v3686.llccMhzX10 == 10660u);

        // Saturated P+Prime (60 GB/s) -> DDR idx 8 (4224 MHz)!
        const uint64_t peakCpu = computeCpuBusVoteKbps(false, true, false, makeBusyPct(50, 90, 90));
        CHECK(peakCpu == 60000000ull);
        const struct muyu_bus_vote cpuPeak = {peakCpu, peakCpu, true, true};
        CHECK(muyu_bus_vote(&arb, MUYU_BUS_CLIENT_CPU, &cpuPeak, &dec) == MUYU_BUS_OK);
#if MUYU_BUS_HYST_UP_MS > 0
        CHECK(!muyu_bus_hyst_update(&hyst, &dec, 1040ull));
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1040ull + MUYU_BUS_HYST_UP_MS + 2ull));
#else
        CHECK(muyu_bus_hyst_update(&hyst, &dec, 1040ull));
#endif
        CHECK(hyst.cur_ddr_idx == 8u && hyst.cur_llcc_idx == 5u);
        const auto v4224 = encodeBusOppVote(hyst.cur_ddr_idx, hyst.cur_llcc_idx);
        CHECK(v4224.ddrMhz == 4224u && (v4224.mc0Data & 0x3fffu) == 0x3edcu);

        // Single saturated P-core (pBusyPct=25 cluster avg, pMaxBusyPct=95) triggers highDemand + 60 GB/s!
        CoreActivityDelta singleP = makeBusyPct(5, 25, 0);
        singleP.pMaxBusyPct = 95;
        bool hiSingleP = false, midSingleP = false;
        evalBusDemand(false, false, false, false, singleP, hiSingleP, midSingleP);
        CHECK(hiSingleP);
        CHECK(computeCpuBusVoteKbps(false, hiSingleP, midSingleP, singleP) == 60000000ull);

        // Single saturated Prime-X4 core (xBusyPct=95) also unlocks 60 GB/s!
        const CoreActivityDelta singleX = makeBusyPct(5, 5, 95);
        bool hiSingleX = false, midSingleX = false;
        evalBusDemand(false, false, false, false, singleX, hiSingleX, midSingleX);
        CHECK(hiSingleX);
        CHECK(computeCpuBusVoteKbps(false, hiSingleX, midSingleX, singleX) == 60000000ull);

        // 4 lightly-loaded P-cores (pBusyPct=20, pMaxBusyPct=25) stay at light/mid, NOT 60 GB/s!
        CoreActivityDelta spreadP = makeBusyPct(5, 20, 0);
        spreadP.pMaxBusyPct = 25;
        bool hiSpread = false, midSpread = false;
        evalBusDemand(false, false, false, false, spreadP, hiSpread, midSpread);
        CHECK(!hiSpread);
        CHECK(computeCpuBusVoteKbps(false, hiSpread, midSpread, spreadP) == 10000000ull);
    }
}

int main() {
    testDarkParkPolicy();
    testBusOppEncoding();
    if (gFails != 0) {
        std::fprintf(stderr, "muyu_dark_bus_opp_host: %d FAILURES\n", gFails);
        return 1;
    }
    std::printf("muyu_dark_bus_opp_host: ALL PASSED\n");
    return 0;
}
