// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C++20 tiered Adreno 735 (SM8635 cliffs) GPU DCVS policy for GpuPowerProbe.
// Zero IOKit dependencies so ASan/UBSan host tests exercise the exact kernel governor logic.
#pragma once

#include <stdint.h>

namespace muyu_gpu_dcvs {

// Matching ShengGmuVotesSource.h SM8635 Adreno 735 11-level OPP table:
//   L1=255MHz (2.14GB/s), L2=353MHz (6.07GB/s), L6=736MHz (12.45GB/s),
//   L8=900MHz (16.50GB/s, ACV perfmode=8), L11=1100MHz (16.50GB/s).
static constexpr uint32_t kGpuMHz[12] = {
    0u, 255u, 353u, 500u, 633u, 684u, 736u, 835u, 900u, 950u, 1000u, 1100u,
};
static constexpr unsigned kTapBoostLevel = 6u;       // 736 MHz (12.45 GB/s, avoids ACV perfmode=8)
static constexpr unsigned kDragBoostLevel = 9u;      // 950 MHz (16.50 GB/s full DDR bandwidth)
static constexpr unsigned kDeadlineBoostLevel = 9u;  // 950 MHz (16.50 GB/s full DDR, avoids 1100 MHz turbo over-volt)
static constexpr unsigned kNominalTop = 9u;          // 950 MHz (16.50 GB/s full DDR, NOMINAL ACD 0xa8285ffd)
static constexpr uint64_t kUtilWindowNs = 12000000ull; // 12 ms minimum frame-scale utilization window
static constexpr uint64_t kTapHoldMaxNs = 350000000ull;       // 350 ms single-tap pulse
static constexpr uint64_t kDragTurboHoldNs = 120000000ull;    // 120 ms L11 turbo latch (independent of L9 dragHoldNs)
static constexpr uint64_t kTouchStreakGapNs = 250000000ull;   // <=250 ms between events builds drag streak
static constexpr uint64_t kWakeHoldNs = 150000000ull;         // 150 ms on idle->active resume
static constexpr uint64_t kIdleDropNs = 200000000ull;         // 200 ms idle before floor drop (prevents inter-frame IFPC thrashing)
static constexpr uint64_t kFrameHoldNs = 250000000ull;        // 250 ms active display frame-stream hold
static constexpr unsigned kFrameHoldLevel = 9u;               // 950 MHz (16.50 GB/s full DDR without L11 turbo over-volt)
static constexpr uint64_t kDeepIdleWaitNs = 1000000000ull;    // 1.0 s at floor before 250 ms poll

static inline unsigned gpuLevelFor(uint64_t mhz, unsigned top) {
    unsigned l = 1u;
    while (l < top && kGpuMHz[l] < mhz) ++l;
    return l;
}

struct GpuDcvsSample {
    uint64_t nowNs = 0;
    uint64_t dtNs = 0;
    uint64_t busyNs = 0;
    bool ringBusy = false;
    uint32_t touchCount = 0;
    bool deadlineBoost = false;
    unsigned floor = 1u;
    unsigned top = 11u;
    unsigned thermalCapLevel = 0u; // 0 = uncapped
    uint64_t dragHoldNs = 600000000ull; // 0 = touch boost disabled
    bool frameActivity = false;
};

struct GpuDcvsDecision {
    unsigned wantLevel = 1u;
    unsigned reason = 0u;      // 1=high/run/deadline, 2=need-up, 3=step-down/cap, 4=idle-floor, 5=touch, 6=wake, 7=floor
    bool active = false;
    bool idle = false;
    bool deepIdle = false;
    uint64_t needMhz = 0;
    bool voteChanged = false;
    bool tapBoostStarted = false;
    bool wakeBoostStarted = false;
};

struct GpuDcvsState {
    unsigned cur = 1u;
    unsigned down = 0u;
    unsigned hold = 0u;
    unsigned touchStreak = 0u;
    uint32_t lastTouchCount = 0u;
    bool idle = false;
    uint64_t idleSinceNs = 0u;
    uint64_t runNs = 0u;
    uint64_t lastTouchNs = 0u;
    uint64_t tapEndNs = 0u;
    uint64_t dragEndNs = 0u;
    uint64_t dragTurboEndNs = 0u;
    uint64_t wakeEndNs = 0u;
    uint32_t frameStreak = 0u;
    uint64_t lastFrameNs = 0u;
    uint64_t frameHoldEndNs = 0u;
    uint32_t turboHighStreak = 0u;
    uint32_t dragDeadlineStreak = 0u;
    uint64_t utilDtNs = 0u;
    uint64_t utilBusyNs = 0u;

    void resetTiming(uint64_t nowNs, uint32_t curTouches) {
        runNs = 0u;
        down = 0u;
        idleSinceNs = nowNs;
        lastTouchCount = curTouches;
        frameStreak = 0u;
        lastFrameNs = 0u;
        frameHoldEndNs = 0u;
        turboHighStreak = 0u;
        dragDeadlineStreak = 0u;
        utilDtNs = 0u;
        utilBusyNs = 0u;
    }

    GpuDcvsDecision step(const GpuDcvsSample &in) {
        GpuDcvsDecision out{};
        const unsigned floor = (in.floor < 1u) ? 1u : (in.floor > 11u ? 11u : in.floor);
        const unsigned top = (in.top < floor) ? floor : (in.top > 11u ? 11u : in.top);
        const uint64_t dt = in.dtNs ? in.dtNs : 1ull;
        const uint64_t busyNs = (in.busyNs > dt) ? dt : in.busyNs;

        // Ignore sub-0.5% XO counter noise (GMU keeps a tiny background tick baseline).
        const bool active = (busyNs * 200ull >= dt) || in.ringBusy;
        // Integrate busy/dt over at least kUtilWindowNs (12 ms) so 1-4 ms event wakeups
        // cannot alias an active GPU burst within a light frame into a >=55%/85% L11 spike.
        utilDtNs += dt;
        utilBusyNs += busyNs;
        const bool utilReady = (utilDtNs >= kUtilWindowNs);
        const uint64_t evalDt = utilReady ? utilDtNs : dt;
        const uint64_t evalBusy = utilReady ? ((utilBusyNs > utilDtNs) ? utilDtNs : utilBusyNs) : busyNs;
        if (utilReady) {
            utilDtNs = 0u;
            utilBusyNs = 0u;
        }
        const bool utilActive = (evalBusy * 200ull >= evalDt) || in.ringBusy;
        const uint64_t need = (evalBusy * uint64_t(kGpuMHz[cur]) * 2ull) / evalDt;
        const unsigned nomTop = (kNominalTop < top) ? kNominalTop : top;

        unsigned want = cur;
        unsigned reason = 0u;
        if (utilReady) {
            runNs = (evalBusy * 100ull >= evalDt * 95ull) ? (runNs + evalDt) : 0ull;
            if (evalBusy * 100ull >= evalDt * 60ull) {
                if (turboHighStreak < 8u) ++turboHighStreak;
            } else {
                turboHighStreak = 0u;
            }
            if (in.deadlineBoost && evalBusy * 100ull >= evalDt * 50ull) {
                if (dragDeadlineStreak < 8u) ++dragDeadlineStreak;
            } else {
                dragDeadlineStreak = 0u;
            }
            if (evalBusy * 100ull > evalDt * 90ull || runNs >= 32000000ull) {
                want = top;
                reason = 1u;
            } else {
                const bool allowTurboNeedUp = (turboHighStreak >= 2u);
                const unsigned upCap = allowTurboNeedUp ? top : ((cur > nomTop) ? cur : nomTop);
                const unsigned up = gpuLevelFor((need * 11ull) / 10ull, upCap);
                if (up > cur) {
                    want = up;
                    reason = 2u;
                } else if (utilActive) {
                    if (cur > nomTop) {
                        // In TURBO voltage tier (L10/L11, ACD 0xa02f5ffd): step directly back to nominal full-DDR
                        // L9 (950 MHz) once busy <= 48% for 3 consecutive >=12ms windows (~48 ms), avoiding sticky L11 on sparse pulses.
                        if (evalBusy * 100ull <= evalDt * 48ull) {
                            if (++down >= 3u) {
                                want = nomTop;
                                reason = 3u;
                            }
                        } else {
                            down = 0u;
                        }
                    } else if (cur > floor && need * 10ull <= uint64_t(kGpuMHz[cur - 1u]) * 8ull) {
                        if (++down >= 4u + hold) {
                            want = cur - 1u;
                            reason = 3u;
                        }
                    } else {
                        down = 0u;
                    }
                } else if (in.nowNs >= idleSinceNs && (in.nowNs - idleSinceNs) >= kIdleDropNs) {
                    want = floor;
                    reason = 4u;
                }
            }
        }

        if (active) idleSinceNs = in.nowNs;
        if (utilReady && !utilActive && cur == floor && want == floor) idle = true;
        if (active && idle) {
            idle = false;
            wakeEndNs = in.nowNs + kWakeHoldNs;
            out.wakeBoostStarted = true;
        }

        if (in.dragHoldNs > 0ull && in.touchCount != lastTouchCount) {
            lastTouchCount = in.touchCount;
            if (lastTouchNs != 0ull && in.nowNs >= lastTouchNs && (in.nowNs - lastTouchNs) <= kTouchStreakGapNs) {
                if (touchStreak < 8u) ++touchStreak;
            } else {
                touchStreak = 1u;
            }
            lastTouchNs = in.nowNs;

            const uint64_t tapHold = (in.dragHoldNs < kTapHoldMaxNs) ? in.dragHoldNs : kTapHoldMaxNs;
            if (in.nowNs >= tapEndNs && in.nowNs >= dragEndNs) {
                out.tapBoostStarted = true;
            }
            if (tapEndNs < in.nowNs + tapHold) tapEndNs = in.nowNs + tapHold;
            if (touchStreak >= 3u) {
                if (dragEndNs < in.nowNs + in.dragHoldNs) dragEndNs = in.nowNs + in.dragHoldNs;
            }
        } else if (in.dragHoldNs == 0ull) {
            lastTouchCount = in.touchCount;
        }

        // Track active display cadence from swap deadlines: consecutive frames within kFrameHoldNs
        // (or an active deadline boost) latch a 250 ms L9 (950 MHz) frame-stream hold so low-busy%
        // bursts (e.g. 14% after r3d_clear) are not repeatedly downclocked mid-animation.
        if (in.frameActivity || in.deadlineBoost) {
            if (lastFrameNs != 0ull && in.nowNs >= lastFrameNs && (in.nowNs - lastFrameNs) <= kFrameHoldNs) {
                if (frameStreak < 8u) ++frameStreak;
            } else {
                frameStreak = 1u;
            }
            lastFrameNs = in.nowNs;
            if (in.deadlineBoost || frameStreak >= 2u) {
                if (frameHoldEndNs < in.nowNs + kFrameHoldNs) {
                    frameHoldEndNs = in.nowNs + kFrameHoldNs;
                }
            }
        }
        const bool inFrameHold = (in.nowNs < frameHoldEndNs);

        // Tiered touch boost:
        //   - Single tap (<3 events): L6 (736 MHz) avoids max DDR ACV perfmode=8.
        //   - Sustained drag (>=3 events): L9 (950 MHz, full 16.5 GB/s DDR) for dragHoldNs, or
        //     short L11 (1100 MHz) turbo latch (<=120 ms) once genuinely shader-bound (busy >= 60% or deadline + >= 50%).
        const bool inDrag = (in.dragHoldNs > 0ull) && (in.nowNs < dragEndNs);
        const bool inTap = (in.dragHoldNs > 0ull) && (in.nowNs < tapEndNs);
        if (inDrag) {
            // 15-59% busy dragging fits cleanly at L9 (950 MHz) with full 16.50 GB/s DDR bandwidth;
            // only latch L11 (1100 MHz TURBO_L2) briefly (120 ms) when genuinely sustained-heavy
            // (2 consecutive >=12 ms windows at >=60% busy or deadline + >=50% busy, or >90% single spike).
            if (utilReady && (turboHighStreak >= 2u || dragDeadlineStreak >= 2u ||
                              evalBusy * 100ull > evalDt * 90ull)) {
                const uint64_t turboHold = (in.dragHoldNs < kDragTurboHoldNs) ? in.dragHoldNs : kDragTurboHoldNs;
                if (dragTurboEndNs < in.nowNs + turboHold) {
                    dragTurboEndNs = in.nowNs + turboHold;
                }
            }
            const bool dragTurbo = (in.nowNs < dragTurboEndNs);
            const unsigned dragLvl = dragTurbo ? top : (kDragBoostLevel < top ? kDragBoostLevel : top);
            if (want < dragLvl) {
                want = dragLvl;
                reason = 5u;
            }
        } else if (inTap) {
            const unsigned tapLvl = (kTapBoostLevel < top) ? kTapBoostLevel : top;
            if (want < tapLvl) {
                want = tapLvl;
                reason = 5u;
            }
        }

        if (in.deadlineBoost) {
            const unsigned dlLvl = (utilReady && (turboHighStreak >= 2u || dragDeadlineStreak >= 2u ||
                                                  evalBusy * 100ull > evalDt * 90ull))
                ? top
                : (kDeadlineBoostLevel < top ? kDeadlineBoostLevel : top);
            if (want < dlLvl) {
                want = dlLvl;
                reason = 9u;
            }
        }
        if (inFrameHold) {
            const unsigned frameLvl = (kFrameHoldLevel < top) ? kFrameHoldLevel : top;
            if (want < frameLvl) {
                want = frameLvl;
                reason = 9u;
            }
        } else if (!in.deadlineBoost && !inDrag && !inTap && in.nowNs < wakeEndNs) {
            const uint32_t curDouble = kGpuMHz[cur] * 2u;
            const uint32_t wakeMhz = (curDouble > 578u) ? (curDouble < 736u ? curDouble : 736u) : 578u;
            const unsigned wakeLvl = gpuLevelFor(wakeMhz, top);
            if (want < wakeLvl) {
                want = wakeLvl;
                reason = 6u;
            }
        }

        if (want < floor) {
            want = floor;
            reason = 7u;
        }
        if (want > top) {
            want = top;
            reason = 3u;
        }
        if (in.thermalCapLevel >= 1u && want > in.thermalCapLevel) {
            want = in.thermalCapLevel;
            reason = 3u;
        }

        out.wantLevel = want;
        out.reason = reason;
        out.active = active;
        out.idle = idle;
        out.needMhz = need;
        out.voteChanged = (want != cur);
        out.deepIdle = idle && cur == floor && want == floor && !in.deadlineBoost &&
                       in.nowNs >= tapEndNs && in.nowNs >= dragEndNs && in.nowNs >= dragTurboEndNs &&
                       in.nowNs >= wakeEndNs && in.nowNs >= frameHoldEndNs &&
                       in.nowNs >= idleSinceNs && (in.nowNs - idleSinceNs) >= kDeepIdleWaitNs;
        return out;
    }

    void commitVote(unsigned newLevel, bool ok) {
        if (ok) {
            hold = (newLevel > cur) ? 1u : 0u;
            cur = newLevel;
            down = 0u;
        }
    }
};

} // namespace muyu_gpu_dcvs
