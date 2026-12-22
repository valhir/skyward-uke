// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adversarial host unit tests for SM8635 Adreno 735 tiered GPU DCVS policy (ASan + UBSan).
#include "../../package/MuyuGpuDcvsPolicy.h"
#include "../../package/MuyuGpuSubmitPack.h"
#include <cstdio>

using namespace muyu_gpu_dcvs;

static int gFails = 0;
#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++gFails; \
    } \
} while (0)

static constexpr uint64_t MS = 1000000ull;

int main() {
    // 1. Idle lock at L1 (255 MHz), ignoring sub-0.5% XO jitter, zero votes
    {
        GpuDcvsState s{};
        s.cur = 2; // start at 353 MHz
        uint64_t now = 1000 * MS;
        s.resetTiming(now, 0);

        // 0.3% noise (30 us in 16 ms): not active; waits 200 ms then drops to floor=1
        for (int i = 0; i < 14; ++i) {
            now += 16 * MS;
            GpuDcvsSample in{now, 16 * MS, 48000ull, false, 0, false, 1, 11, 0, 450 * MS};
            auto d = s.step(in);
            CHECK(!d.active);
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == 1 && s.idle);

        // Next 1.2s at floor=1 -> transitions cleanly to deepIdle (250 ms cadence eligible)
        for (int i = 0; i < 12; ++i) {
            now += 100 * MS;
            GpuDcvsSample in{now, 100 * MS, 200000ull, false, 0, false, 1, 11, 0, 450 * MS};
            auto d = s.step(in);
            CHECK(!d.active && !d.voteChanged && d.wantLevel == 1);
            if (i >= 10) CHECK(d.deepIdle);
        }
    }

    // 2. Single tap -> L6 (736 MHz) for <= 350 ms -> drops back to L1 cleanly
    {
        GpuDcvsState s{};
        uint64_t now = 5000 * MS;
        s.resetTiming(now, 10);
        s.idle = true;

        now += 16 * MS;
        auto d = s.step(GpuDcvsSample{now, 16 * MS, 0, false, 11, false, 1, 11, 0, 450 * MS});
        CHECK(d.wantLevel == kTapBoostLevel && d.reason == 5 && d.tapBoostStarted);
        s.commitVote(d.wantLevel, true);

        // Within 350 ms tap window, holds L6 (736 MHz) instead of burning L11 (1100 MHz)
        now += 200 * MS;
        d = s.step(GpuDcvsSample{now, 200 * MS, 0, false, 11, false, 1, 11, 0, 450 * MS});
        CHECK(d.wantLevel == kTapBoostLevel && !d.deepIdle);

        // After 350 ms expires and idle for >= 80 ms, drops cleanly to floor L1 (255 MHz)
        now += 200 * MS;
        d = s.step(GpuDcvsSample{now, 200 * MS, 0, false, 11, false, 1, 11, 0, 450 * MS});
        CHECK(d.wantLevel == 1 && d.reason == 4);
    }

    // 3. Sustained drag (3+ touch reports within 250 ms) -> L9 (950 MHz), latches L11 (1100 MHz) briefly (300 ms) only on >=55% busy (or deadline + >=45%)
    {
        GpuDcvsState s{};
        uint64_t now = 10000 * MS;
        s.resetTiming(now, 0);

        // Report 1 & 2: tap tier (even at 20% busy, tap stays at L6)
        now += 50 * MS;
        auto d = s.step(GpuDcvsSample{now, 50 * MS, 10 * MS, true, 1, false, 1, 11, 0, 600 * MS});
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kTapBoostLevel);

        now += 60 * MS;
        d = s.step(GpuDcvsSample{now, 60 * MS, 10 * MS, true, 2, false, 1, 11, 0, 600 * MS});
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kTapBoostLevel && s.touchStreak == 2);

        // Report 3 moderate drag (busy = 24% < 55%): holds kDragBoostLevel (L9, 950 MHz, full 16.50 GB/s DDR)
        now += 60 * MS;
        d = s.step(GpuDcvsSample{now, 60 * MS, 14400000ull, true, 3, false, 1, 11, 0, 600 * MS});
        s.commitVote(d.wantLevel, true);
        CHECK(s.touchStreak == 3 && s.cur == kDragBoostLevel);

        // 38.75% busy drag (without deadline) stays at L9; 38.75% with deadline also stays at L9 (< 40%)
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 6200000ull, true, 3, false, 1, 11, 0, 600 * MS});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kDragBoostLevel);

        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 6200000ull, true, 3, true, 1, 11, 0, 600 * MS});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kDragBoostLevel);

        // Two consecutive 72% (>= 70%) ticks during drag latch dragTurbo (250 ms) -> L11
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 3, false, 1, 11, 0, 600 * MS});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kDragBoostLevel);

        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 3, false, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11 && (d.reason == 2 || d.reason == 5));
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == 11);

        // Light tick +180 ms later (< 250 ms kDragTurboHoldNs): still holds L11 via dragTurboEndNs
        now += 180 * MS;
        d = s.step(GpuDcvsSample{now, 180 * MS, 18 * MS, true, 3, false, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11);

        // Once 250 ms kDragTurboHoldNs expires while drag continues (new touchCount=4, light 10% load),
        // steps directly back down L11 -> L9 after 4 ticks <= 32%!
        now += 80 * MS;
        for (int i = 0; i < 4; ++i) {
            now += 16 * MS;
            d = s.step(GpuDcvsSample{now, 16 * MS, 1600000ull, true, 4, false, 1, 11, 0, 600 * MS});
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == kDragBoostLevel && now < s.dragEndNs);

        // Single deadlineBoost + 72% busy tick during drag escalates cleanly to L11
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 4, true, 1, 11, 0, 600 * MS});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        CHECK(s.cur == 11);

        // Idle > 200 ms after dragHoldNs (600 ms) expires -> drops cleanly to L1 (255 MHz)
        now += 700 * MS;
        d = s.step(GpuDcvsSample{now, 700 * MS, 0, false, 4, false, 1, 11, 0, 600 * MS});
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == 1 && d.reason == 4);

        // Deadline boost at moderate load (24% < 40%, cur=1) targets tiered L9 (950 MHz) with reason=9 and stays L9
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 3840000ull, true, 4, true, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == kDeadlineBoostLevel && d.reason == 9);
        s.commitVote(d.wantLevel, true);

        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 3840000ull, true, 4, true, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == kDeadlineBoostLevel);

        // Deadline boost at 45% stays at L9; at 72% busy escalates directly to L11
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 7200000ull, true, 4, true, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == kDeadlineBoostLevel);

        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 4, true, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11 && (d.reason == 1 || d.reason == 9));

        GpuDcvsState heavy{};
        heavy.resetTiming(now, 4);
        now += 16 * MS;
        d = heavy.step(GpuDcvsSample{now, 16 * MS, 14800000ull, true, 4, true, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11 && d.reason == 1);
    }

    // 4. Thermal cap overrides touch/drag boost, and boostMs=0 disables touch boost
    {
        GpuDcvsState s{};
        uint64_t now = 20000 * MS;
        s.resetTiming(now, 0);
        auto d = s.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 15 * MS, true, 1, true, 1, 11, 4, 450 * MS});
        CHECK(d.wantLevel == 4);

        CHECK(thermalLimit(11, 1) == 1);
        CHECK(thermalLimit(11, 0) == 11);
        CHECK(thermalLimit(3, 7) == 3);
        // Even a configured performance floor cannot defeat the emergency OPP.
        d = s.step(GpuDcvsSample{now + 32 * MS, 16 * MS, 15 * MS, true, 2, true, 8, 11, 1, 450 * MS, true});
        CHECK(d.wantLevel == 1 && d.effectiveCapLevel == 1);

        GpuDcvsState noBoost{};
        noBoost.resetTiming(now, 0);
        d = noBoost.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 0, false, 5, false, 1, 11, 0, 0});
        CHECK(d.wantLevel == 1);
    }

    // 5. Frame-stream hold: single swap does NOT latch frame hold, sustained stream holds kFrameHoldLevel (L6 = 736 MHz)
    //    even at 14% busy with zero downclock votes, then drops cleanly after frameHoldNs + idleDropNs.
    {
        GpuDcvsState s{};
        uint64_t now = 30000 * MS;
        s.resetTiming(now, 0);
        s.idle = true;

        // Isolated single frame (no deadlineBoost): wake boost only (578 MHz = L4), must NOT latch frameHold
        now += 16 * MS;
        auto d = s.step(GpuDcvsSample{now, 16 * MS, 1600000ull, false, 0, false, 1, 11, 0, 1000 * MS, true});
        s.commitVote(d.wantLevel, true);
        CHECK(s.frameStreak == 1 && s.frameHoldEndNs == 0 && s.cur < kFrameHoldLevel);

        // Two consecutive display frames at ~14% busy -> latches 250 ms L6 (736 MHz) frame hold
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 2240000ull, false, 0, false, 1, 11, 0, 1000 * MS, true});
        CHECK(d.wantLevel == kFrameHoldLevel && d.reason == 9 && d.voteChanged);
        s.commitVote(d.wantLevel, true);
        CHECK(s.frameStreak == 2 && s.cur == kFrameHoldLevel);

        // Next 20 ticks (320 ms) of 14% busy + frameActivity: 0 downclock votes, pinned at L6
        for (int i = 0; i < 20; ++i) {
            now += 16 * MS;
            d = s.step(GpuDcvsSample{now, 16 * MS, 2240000ull, false, 0, false, 1, 11, 0, 1000 * MS, true});
            CHECK(!d.voteChanged && d.wantLevel == kFrameHoldLevel);
        }

        // Stop frames & go idle: stays above floor while frameHold active (<250 ms), then drops to L1 after >= 250 ms
        now += 100 * MS;
        d = s.step(GpuDcvsSample{now, 100 * MS, 0, false, 0, false, 1, 11, 0, 1000 * MS, false});
        CHECK(d.wantLevel == kFrameHoldLevel && !d.deepIdle);
        s.commitVote(d.wantLevel, true);

        now += 200 * MS; // total 300 ms idle > max(kFrameHoldNs=250ms, kIdleDropNs=200ms)
        d = s.step(GpuDcvsSample{now, 200 * MS, 0, false, 0, false, 1, 11, 0, 1000 * MS, false});
        CHECK(d.wantLevel == 1 && d.reason == 4);
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == 1);
        d = s.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 0, false, 0, false, 1, 11, 0, 1000 * MS, false});
        CHECK(s.cur == 1 && s.idle && !d.voteChanged);

        // Thermal cap overrides frameHold; custom frameHoldLevel override works cleanly
        GpuDcvsState capped{};
        capped.resetTiming(now, 0);
        d = capped.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 2240000ull, false, 0, true, 1, 11, 4, 1000 * MS, true});
        CHECK(d.wantLevel == 4);
        GpuDcvsState customHold{};
        customHold.resetTiming(now, 0);
        d = customHold.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 0, false, 0, false, 1, 11, 0, 1000 * MS, true, 0, 0, kDisplayWakeDesktop, false, 8u});
        customHold.commitVote(d.wantLevel, true);
        d = customHold.step(GpuDcvsSample{now + 32 * MS, 16 * MS, 0, false, 0, false, 1, 11, 0, 1000 * MS, true, 0, 0, kDisplayWakeDesktop, false, 8u});
        CHECK(d.wantLevel == 8u);
    }

    // 6. Unlocked 120 Hz L11 turbo: 43%/50% stays L9, 2x >=70% (or >75% spike) enters L11,
    //    50% active holds L11, and <=40% x4 steps cleanly L11 -> L9.
    {
        GpuDcvsState s{};
        uint64_t now = 40000 * MS;
        s.resetTiming(now, 0);
        s.cur = kNominalTop;

        // Sustained 43% and 50% busy without touch/deadline stays at L9 (auto-drag no longer triggers L11)
        for (int i = 0; i < 4; ++i) {
            now += 16 * MS;
            auto d = s.step(GpuDcvsSample{now, 16 * MS, 6880000ull, true, 0, true, 1, 11, 0, 600 * MS});
            CHECK(!d.voteChanged && s.cur == kNominalTop && s.turboHighStreak == 0);
        }
        now += 16 * MS;
        auto d = s.step(GpuDcvsSample{now, 16 * MS, 8 * MS, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(!d.voteChanged && s.cur == kNominalTop && s.turboHighStreak == 0);

        // Single 72% busy tick stays at L9 (turboHighStreak == 1); second consecutive 72% tick enters L11
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(!d.voteChanged && s.turboHighStreak == 1 && s.cur == kNominalTop);

        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11 && d.reason == 2 && s.turboHighStreak == 2);
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == 11 && s.hold == 1);

        // At cur=11, 50% busy (> 40%) holds in TURBO without mid-scroll L11->L9 oscillation
        for (int i = 0; i < 6; ++i) {
            now += 16 * MS;
            d = s.step(GpuDcvsSample{now, 16 * MS, 8 * MS, true, 0, false, 1, 11, 0, 600 * MS});
            CHECK(!d.voteChanged && s.cur == 11);
        }

        // At cur=11, sustained 35% busy (<= 40%) steps DIRECTLY L11 -> L9 on tick 4
        for (int i = 0; i < 3; ++i) {
            now += 16 * MS;
            d = s.step(GpuDcvsSample{now, 16 * MS, 5600000ull, true, 0, false, 1, 11, 0, 600 * MS});
            CHECK(!d.voteChanged && s.cur == 11);
        }
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 5600000ull, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == kNominalTop && d.reason == 3);
        s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kNominalTop);

        // Single 72% spike without deadline stays at L9; single >75% (80%) spike enters L11 immediately
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(!d.voteChanged && s.cur == kNominalTop);
        now += 16 * MS;
        d = s.step(GpuDcvsSample{now, 16 * MS, 12800000ull, true, 0, false, 1, 11, 0, 600 * MS});
        CHECK(d.wantLevel == 11 && d.reason == 1);
    }

    // 7. Wave 35A: <12 ms sub-frame wakeups do not alias 25% load into L11 while keeping 0 ms L6/L9 response
    {
        GpuDcvsState s{};
        uint64_t now = 50000 * MS;
        s.resetTiming(now, 0);
        s.idle = true;

        // 1 ms touch wakeup from idle -> jumps immediately to tap boost L6 (0 ms latency), no L11
        now += 1 * MS;
        auto d = s.step(GpuDcvsSample{now, 1 * MS, 1 * MS, true, 1, false, 1, 11, 0, 600 * MS, true});
        CHECK(d.wantLevel == kTapBoostLevel && d.tapBoostStarted);
        s.commitVote(d.wantLevel, true);

        // Start drag (reports 2,3), closing the initial 12 ms window at 25% busy (3 ms / 12 ms)
        // so the steady 25% loop below starts on a clean utilization window boundary.
        now += 5 * MS;
        d = s.step(GpuDcvsSample{now, 5 * MS, 1 * MS, true, 2, false, 1, 11, 0, 600 * MS, true});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        now += 6 * MS;
        d = s.step(GpuDcvsSample{now, 6 * MS, 1 * MS, true, 3, false, 1, 11, 0, 600 * MS, true});
        if (d.voteChanged) s.commitVote(d.wantLevel, true);
        CHECK(s.cur == kNominalTop && s.utilDtNs == 0);

        uint32_t touch = 4;
        for (int frame = 0; frame < 20; ++frame) {
            for (int sub = 0; sub < 4; ++sub) {
                now += 4 * MS;
                const uint64_t b = (sub == 0) ? (4 * MS) : 0ull;
                const bool dl = (sub == 0);
                if ((frame % 2) == 0 && sub == 0) ++touch;
                d = s.step(GpuDcvsSample{now, 4 * MS, b, b > 0, touch, dl, 1, 11, 0, 600 * MS, dl});
                if (d.voteChanged) s.commitVote(d.wantLevel, true);
                CHECK(s.cur <= kNominalTop && s.cur >= kNominalTop);
            }
        }
        CHECK(s.cur == kNominalTop);

        // Genuine 75% load over >=12 ms (12ms / 16ms) with deadline DOES promote to L11
        for (int frame = 0; frame < 2; ++frame) {
            const uint64_t dts[4] = {4 * MS, 4 * MS, 2 * MS, 6 * MS};
            const uint64_t busys[4] = {4 * MS, 4 * MS, 2 * MS, 2 * MS};
            for (int sub = 0; sub < 4; ++sub) {
                now += dts[sub];
                d = s.step(GpuDcvsSample{now, dts[sub], busys[sub], busys[sub] > 0, touch, true, 1, 11, 0, 600 * MS, sub == 0});
                if (d.voteChanged) s.commitVote(d.wantLevel, true);
            }
        }
        CHECK(s.cur == 11);
    }

    // 8. Sparse light 16.8 fps pulse (37.5% for 16 ms + 3x 16 ms idle = 64 ms/frame) stays at L9,
    //    while sustained 2-frame 50% drag escalates to L11 and drops back to L9 after 250 ms hold + 4 ticks <= 32%
    {
        GpuDcvsState s{};
        uint64_t now = 70000 * MS;
        s.resetTiming(now, 0);
        uint32_t touch = 1;
        // Engage drag -> L9
        for (int i = 0; i < 3; ++i) {
            now += 16 * MS;
            auto d = s.step(GpuDcvsSample{now, 16 * MS, 2 * MS, true, ++touch, false, 1, 11, 0, 600 * MS, true});
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == kNominalTop);

        for (int cycle = 0; cycle < 20; ++cycle) {
            for (int tick = 0; tick < 4; ++tick) {
                now += 16 * MS;
                const uint64_t b = (tick == 0) ? (6 * MS) : 0ull; // 37.5% pulse once every 64 ms
                const bool dl = (tick == 0);
                if (tick == 0) ++touch;
                auto d = s.step(GpuDcvsSample{now, 16 * MS, b, b > 0, touch, dl, 1, 11, 0, 600 * MS, dl});
                if (d.voteChanged) s.commitVote(d.wantLevel, true);
                CHECK(s.cur == kNominalTop);
            }
        }

        // Sustained 2-frame 72% drag DOES escalate cleanly to L11, then drops back to L9 after 250 ms hold + 4 ticks <= 40%
        for (int i = 0; i < 2; ++i) {
            now += 16 * MS;
            auto d = s.step(GpuDcvsSample{now, 16 * MS, 11520000ull, true, touch, true, 1, 11, 0, 600 * MS, true});
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == 11);

        now += 255 * MS;
        for (int i = 0; i < 4; ++i) {
            now += 16 * MS;
            auto d = s.step(GpuDcvsSample{now, 16 * MS, 2 * MS, true, ++touch, false, 1, 11, 0, 600 * MS, false});
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == kNominalTop);
    }

    // 9. Multi-slot ceiling arbitration (slot 0 thermal, slot 1 power, slot 2 external):
    //    lowest nonzero slot wins, and clearing one slot never clobbers another.
    {
        GpuCeilingSlots c{};
        CHECK(c.effective(11u) == 11u);
        c.set(kCeilingSlotPowerMode, 8u);
        CHECK(c.effective(11u) == 8u);
        c.set(kCeilingSlotThermal, 5u);
        CHECK(c.effective(11u) == 5u);
        c.clear(kCeilingSlotThermal);
        CHECK(c.effective(11u) == 8u);  // power cap preserved!
        c.set(kCeilingSlotExternal, 4u);
        CHECK(c.effective(11u) == 4u);

        GpuDcvsState s{};
        uint64_t now = 80000 * MS;
        s.resetTiming(now, 0);
        // thermalCap=9, powerCap=6, extCap=0 -> effectiveCap=6 overrides L9 drag/deadline boost.
        auto d = s.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 4 * MS, true, 1, true, 1, 11, 9, 600 * MS, true, 6, 0, kDisplayWakeDesktop, false});
        CHECK(d.effectiveCapLevel == 6u && d.wantLevel == 6u);
    }

    // 10. Tri-state displayWakeMode:
    //     - kDisplayWakeOff: frameActivity / deadlineBoost do NOT force L9.
    //     - kDisplayWakeDesktop: normal desktop 120 Hz holds L9, sustained heavy 3D (>=60% x6) suppresses display-wake.
    //     - kDisplayWakeAlways: honors deadlineBoost even when activeGpuRender=true.
    {
        GpuDcvsState off{};
        uint64_t now = 90000 * MS;
        off.resetTiming(now, 0);
        for (int i = 0; i < 3; ++i) {
            now += 16 * MS;
            auto d = off.step(GpuDcvsSample{now, 16 * MS, 2240000ull, false, 0, true, 1, 11, 0, 600 * MS, true, 0, 0, kDisplayWakeOff, false});
            CHECK(d.displayWakeSuppressed && d.wantLevel < kFrameHoldLevel);
            if (d.voteChanged) off.commitVote(d.wantLevel, true);
        }

        GpuDcvsState desk{};
        desk.resetTiming(now, 0);
        // Heavy 3D (>=60% busy over 6+ windows without touch) engages suppression:
        for (int i = 0; i < 6; ++i) {
            now += 16 * MS;
            auto d = desk.step(GpuDcvsSample{now, 16 * MS, 11 * MS, true, 0, false, 1, 11, 0, 600 * MS, false, 0, 0, kDisplayWakeDesktop, false});
            if (d.voteChanged) desk.commitVote(d.wantLevel, true);
        }
        CHECK(desk.heavyRenderStreak >= 6u);
        now += 16 * MS;
        auto dHeavy = desk.step(GpuDcvsSample{now, 16 * MS, 10 * MS, true, 0, true, 1, 11, 0, 600 * MS, true, 0, 0, kDisplayWakeDesktop, false});
        CHECK(dHeavy.displayWakeSuppressed);

        GpuDcvsState always{};
        always.resetTiming(now, 0);
        auto dAlways = always.step(GpuDcvsSample{now + 16 * MS, 16 * MS, 0, false, 0, true, 1, 11, 0, 600 * MS, true, 0, 0, kDisplayWakeAlways, true});
        CHECK(!dAlways.displayWakeSuppressed && dAlways.wantLevel == kDeadlineBoostLevel);
    }

    // 11. pollIntervalMs: 16 ms active/trace, 100 ms shallowIdle, 250 ms deepIdle.
    {
        CHECK(pollIntervalMs(true, true, true, false) == 16u);
        CHECK(pollIntervalMs(false, false, false, false) == 16u);
        CHECK(pollIntervalMs(false, true, false, false) == 100u);
        CHECK(pollIntervalMs(false, true, true, false) == 250u);
        CHECK(pollIntervalMs(false, true, true, true) == 16u);
    }

    // 12. Scaled turbo exit hysteresis: with turboBusyPct=30, exit threshold drops to 20%
    //     so 35% busy never bounces L11 -> L9, while 4x 15% windows still step down cleanly.
    {
        GpuDcvsState s{};
        uint64_t now = 100000 * MS;
        s.resetTiming(now, 0);
        auto makeSample = [&](uint64_t dt, uint64_t busy) {
            GpuDcvsSample x{};
            x.nowNs = now;
            x.dtNs = dt;
            x.busyNs = busy;
            x.ringBusy = busy > 0;
            x.top = 11;
            x.turboBusyPct = 30u;
            return x;
        };
        for (int i = 0; i < 2; ++i) {
            now += 16 * MS;
            auto d = s.step(makeSample(16 * MS, 6 * MS)); // 37.5% -> enters L11
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == 11u);
        for (int i = 0; i < 8; ++i) {
            now += 16 * MS;
            auto d = s.step(makeSample(16 * MS, 5600000ull)); // 35%: stays at L11 (must not bounce)
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
            CHECK(s.cur == 11u);
        }
        for (int i = 0; i < 4; ++i) {
            now += 16 * MS;
            auto d = s.step(makeSample(16 * MS, 2400000ull)); // 15% <= 20% exit: steps down to L9
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == kNominalTop);
    }

    // V1 gpu-frame-dcvs: deadline-aware GPU floor sharing Idea #1 telemetry + thermal dominance.
    {
        // Formula: 4 ms work at 684 MHz with 2.5 ms left -> ~1095 MHz -> L11 (1100 MHz).
        CHECK(computeGpuFrameDeadlineLevel(2500000ull, 4000000ull, 684u, 0u, 5u, 1u, 11u, 11u) == 11u);
        // Thermal cap strictly dominates formula output and backlog bumps.
        CHECK(computeGpuFrameDeadlineLevel(2500000ull, 4000000ull, 684u, 0u, 5u, 1u, 11u, 7u) == 7u);
        CHECK(computeGpuFrameDeadlineLevel(0ull, 4000000ull, 684u, 3u, 5u, 1u, 11u, 6u) == 6u);
        // Queue backlog >= 2 bumps curLevel+1 immediately.
        CHECK(computeGpuFrameDeadlineLevel(8000000ull, 1000000ull, 684u, 2u, 5u, 1u, 11u, 11u) == 6u);

        // Default OFF parity: deadline hint is ignored when frameDcvsEnabled == false.
        GpuDcvsState s{};
        s.cur = 3u;
        uint64_t now = 20000 * MS;
        s.resetTiming(now, 0);
        GpuDcvsSample off{};
        off.nowNs = now + 16 * MS;
        off.dtNs = 16 * MS;
        off.busyNs = 1 * MS;
        off.ringBusy = true;
        off.floor = 1u;
        off.top = 11u;
        off.frameDcvsEnabled = false;
        off.hasDeadlineHint = true;
        off.wiRemainingNs = 1 * MS;
        off.wiWorkEstNs = 6 * MS;
        off.queueDepth = 3u;
        auto dOff = s.step(off);
        CHECK(!dOff.frameDcvsHit && dOff.frameDcvsFloorLevel == 0u);

        // Enabled: tight deadline bumps immediately and thermal cap still dominates.
        GpuDcvsSample on = off;
        on.frameDcvsEnabled = true;
        auto dOn = s.step(on);
        CHECK(dOn.frameDcvsHit && dOn.wantLevel >= 4u);
        on.thermalCapLevel = 2u;
        auto dTherm = s.step(on);
        CHECK(dTherm.wantLevel <= 2u);

        // 4 consecutive slack frames step down 1 level.
        GpuDcvsState sl{};
        sl.cur = 8u;
        sl.resetTiming(now, 0);
        for (int i = 0; i < 4; ++i) {
            now += 16 * MS;
            GpuDcvsSample x{};
            x.nowNs = now;
            x.dtNs = 16 * MS;
            x.busyNs = 3 * MS;
            x.ringBusy = true;
            x.floor = 1u;
            x.top = 11u;
            x.frameDcvsEnabled = true;
            x.hasDeadlineHint = true;
            x.wiRemainingNs = 12 * MS;
            x.wiWorkEstNs = 2 * MS; // 16.7% <= 85% slack
            auto d = sl.step(x);
            if (i < 3) CHECK(d.wantLevel == 8u);
            else CHECK(d.wantLevel == 7u && d.reason == 3u);
        }
    }

    // W34-C promoted runtime defaults: turboBusyPct=30 + frameDcvsEnabled=true
    // ramp on sustained drag, then drop cleanly to idle + deepIdle (gx-off preserved).
    {
        GpuDcvsState s{};
        uint64_t now = 120000 * MS;
        s.resetTiming(now, 0);
        uint32_t touch = 1;
        for (int i = 0; i < 3; ++i) {
            now += 16 * MS;
            GpuDcvsSample x{};
            x.nowNs = now; x.dtNs = 16 * MS; x.busyNs = 6 * MS; x.ringBusy = true;
            x.touchCount = ++touch; x.deadlineBoost = true; x.top = 11u;
            x.turboBusyPct = 30u; x.frameDcvsEnabled = true;
            auto d = s.step(x);
            if (d.voteChanged) s.commitVote(d.wantLevel, true);
        }
        CHECK(s.cur == 11u);
        // Stop input/work and go idle: frame-dcvs stays dormant without deadline/backlog,
        // and DCVS still reaches floor + deepIdle so gx-off is preserved.
        now += 700 * MS;
        GpuDcvsSample idleS{};
        idleS.nowNs = now; idleS.dtNs = 700 * MS; idleS.busyNs = 0; idleS.ringBusy = false;
        idleS.touchCount = touch; idleS.top = 11u;
        idleS.turboBusyPct = 30u; idleS.frameDcvsEnabled = true;
        auto di = s.step(idleS);
        CHECK(di.wantLevel == 1u && di.reason == 4u);
        s.commitVote(di.wantLevel, true);
        now += 1100 * MS;
        idleS.nowNs = now; idleS.dtNs = 1100 * MS;
        auto dd = s.step(idleS);
        CHECK(dd.idle && dd.deepIdle && dd.wantLevel == 1u);
    }

    // V1 gpu-submit-pack: logical CB coalescing & boundary classifier.
    {
        using namespace muyu_gpu_submit_pack;
        SubmitPackTracker tr{};
        CHECK(tr.observe(10u, 4u, 0u) == SubmitPackBoundary::QueueChange);          // physical #1
        CHECK(tr.observe(10u, 6u, 0u) == SubmitPackBoundary::Packable);             // packed
        CHECK(tr.observe(10u, 10u, 0u) == SubmitPackBoundary::Packable);            // packed
        CHECK(tr.observe(11u, 2u, 0u) == SubmitPackBoundary::QueueChange);          // physical #2
        CHECK(tr.observe(11u, 2u, 99u) == SubmitPackBoundary::WaitFence);           // physical #3
        CHECK(tr.observe(11u, 2u, 0u, true) == SubmitPackBoundary::Readback);       // physical #4 (closes)
        CHECK(tr.observe(11u, 2u, 0u) == SubmitPackBoundary::QueueChange);          // physical #5
        CHECK(tr.observe(11u, 2u, 0u, false, true) == SubmitPackBoundary::Present); // physical #6 (closes)
        CHECK(tr.observe(11u, 2u, 0u) == SubmitPackBoundary::QueueChange);          // physical #7
        CHECK(tr.observe(11u, 127u, 0u) == SubmitPackBoundary::Capacity);           // physical #8 (2+127 > 128)
        CHECK(tr.observe(11u, 1u, 0u, false, false, true) == SubmitPackBoundary::ExplicitFlush); // physical #9
        CHECK(tr.observe(11u, 1u, 0u, false, false, false, true) == SubmitPackBoundary::Error);  // physical #10
        CHECK(tr.logicalSubmits == 12u);
        CHECK(tr.physicalSubmits == 10u);
        CHECK(tr.packableCount == 2u);
        CHECK(tr.reductionPermille() == 166u); // (12 - 10) * 1000 / 12 = 166
        tr.reset();
        CHECK(tr.logicalSubmits == 0u && tr.reductionPermille() == 0u);
    }

    // W35-A: frame-DCVS slack down-step must NOT undercut GPU clock during active drag or frame hold.
    {
        GpuDcvsState dg{};
        uint64_t now = 150000 * MS;
        dg.resetTiming(now, 0u);
        dg.cur = 8u;
        // Prime touchStreak >= 3 to enter active sustained drag, then confirm slack frames never step down.
        uint32_t touch = 0u;
        for (int i = 0; i < 2; ++i) {
            now += 16 * MS;
            GpuDcvsSample p{};
            p.nowNs = now;
            p.dtNs = 16 * MS;
            p.busyNs = 3 * MS;
            p.ringBusy = true;
            p.touchCount = ++touch;
            p.floor = 1u;
            p.top = 11u;
            p.dragHoldNs = 500 * MS;
            (void)dg.step(p);
        }
        for (int i = 0; i < 6; ++i) {
            now += 16 * MS;
            GpuDcvsSample x{};
            x.nowNs = now;
            x.dtNs = 16 * MS;
            x.busyNs = 3 * MS;
            x.ringBusy = true;
            x.touchCount = ++touch;
            x.floor = 1u;
            x.top = 11u;
            x.dragHoldNs = 500 * MS;
            x.frameDcvsEnabled = true;
            x.hasDeadlineHint = true;
            x.wiRemainingNs = 12 * MS;
            x.wiWorkEstNs = 2 * MS; // slack
            auto d = dg.step(x);
            CHECK(d.wantLevel >= 8u);
            CHECK(dg.frameSlackStreak == 0u);
        }
        // Frame-hold guard: deadlineBoost / frameActivity sets frameHoldEndNs; slack frames must not step down.
        GpuDcvsState fh{};
        now = 160000 * MS;
        fh.resetTiming(now, 0u);
        fh.cur = 8u;
        for (int i = 0; i < 6; ++i) {
            now += 16 * MS;
            GpuDcvsSample x{};
            x.nowNs = now;
            x.dtNs = 16 * MS;
            x.busyNs = 3 * MS;
            x.ringBusy = true;
            x.floor = 1u;
            x.top = 11u;
            x.deadlineBoost = true;
            x.frameActivity = true;
            x.frameDcvsEnabled = true;
            x.hasDeadlineHint = true;
            x.wiRemainingNs = 12 * MS;
            x.wiWorkEstNs = 2 * MS; // slack
            auto d = fh.step(x);
            CHECK(d.wantLevel >= 8u);
            CHECK(fh.frameSlackStreak == 0u);
        }
    }

    if (gFails) {
        std::fprintf(stderr, "muyu_gpu_dcvs_host: %d failure(s)\n", gFails);
        return 1;
    }
    std::printf("muyu_gpu_dcvs_host: ALL PASSED\n");
    return 0;
}
