// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared helpers for Xiaomi Pad 7 Pro (muyu) MuyuTouch driver and host adversarial tests:
//   - GENI manual SPI chip-select command sequencing
//   - Panel coordinate orientation transform
//   - Display power state and error-recovery policy state machine
#ifndef MUYU_TOUCH_HELPERS_H
#define MUYU_TOUCH_HELPERS_H

#include <stdint.h>
#include "TouchScreenHid.h"

extern "C" {
#include "GeniSpi.h"
}

namespace muyutouch {

constexpr uint32_t kSpiCsAssert = 8u;
constexpr uint32_t kSpiCsDeassert = 9u;

enum class CsResult : int {
    Ok = 0,
    Timeout = -1,
    Busy = -2,
    Error = -3,
};

template <class Read, class Write, class DelayUs>
CsResult geniCsCommand(Read rd, Write wr, DelayUs delayUs, uint32_t opcode)
{
    // Wait briefly if a prior M_CMD is still winding down.
    for (unsigned wait = 0; wait < 2000u && (rd(SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE); ++wait) {
        delayUs(5u);
    }
    if (rd(SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE) {
        return CsResult::Busy;
    }
    wr(SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
    wr(SE_GENI_M_CMD0, opcode << GENI_M_OPCODE_SHIFT);
    for (unsigned poll = 0; poll < 2000u; ++poll) {
        const uint32_t status = rd(SE_GENI_M_IRQ_STATUS);
        if (status & GENI_M_ERRORS) {
            wr(SE_GENI_M_IRQ_CLEAR, status);
            return CsResult::Error;
        }
        if ((status & GENI_M_CMD_DONE) && !(rd(SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE)) {
            wr(SE_GENI_M_IRQ_CLEAR, status);
            return CsResult::Ok;
        }
        delayUs(5u);
    }
    return CsResult::Timeout;
}

enum class RotationMode : uint32_t {
    FlipY = 0,
    Identity = 1,
    Rotate180 = 2,
    FlipX = 3,
};

inline void applyPanelRotation(int32_t &x, int32_t &y, uint32_t rotMode, int32_t longMax, int32_t shortMax)
{
    switch (static_cast<RotationMode>(rotMode)) {
        case RotationMode::FlipY:
            y = (shortMax - 1) - y;
            break;
        case RotationMode::Rotate180:
            x = (longMax - 1) - x;
            y = (shortMax - 1) - y;
            break;
        case RotationMode::FlipX:
            x = (longMax - 1) - x;
            break;
        case RotationMode::Identity:
        default:
            break;
    }
}

enum class DisplayPowerState : int {
    Unknown = -1,
    Off = 0,
    On = 1,
};

struct RecoveryPolicy {
    static constexpr unsigned kCancelErrorThreshold = 5u;
    static constexpr unsigned kCancelBadHdrThreshold = 5u;
    static constexpr unsigned kRecoverErrorThreshold = 50u;
    static constexpr unsigned kRecoverBadHdrThreshold = 150u;
    static constexpr unsigned kPreFrameRecoverBadHdrThreshold = 1500u;
    static constexpr uint64_t kBaseBackoffMs = 2000ULL;
    static constexpr uint64_t kMaxBackoffMs = 16000ULL;

    unsigned consecutiveErrors = 0;
    unsigned consecutiveBadHdr = 0;
    unsigned recoveryCount = 0;
    uint64_t lastRecoveryMs = 0;
    uint64_t backoffMs = kBaseBackoffMs;

    void onValidFrame()
    {
        consecutiveErrors = 0;
        consecutiveBadHdr = 0;
        backoffMs = kBaseBackoffMs;
    }

    void onPeekError()
    {
        ++consecutiveErrors;
    }

    void onBadHeader()
    {
        ++consecutiveBadHdr;
    }

    bool shouldCancelTouches() const
    {
        return consecutiveErrors >= kCancelErrorThreshold || consecutiveBadHdr >= kCancelBadHdrThreshold;
    }

    bool shouldRecover(uint64_t nowMs, bool hadValidFrames = true) const
    {
        const unsigned badHdrLimit = hadValidFrames ? kRecoverBadHdrThreshold : kPreFrameRecoverBadHdrThreshold;
        if (consecutiveErrors < kRecoverErrorThreshold && consecutiveBadHdr < badHdrLimit) {
            return false;
        }
        return lastRecoveryMs == 0 || (nowMs - lastRecoveryMs) >= backoffMs;
    }

    void onRecoveryAttempt(uint64_t nowMs)
    {
        lastRecoveryMs = nowMs;
        ++recoveryCount;
        consecutiveErrors = 0;
        consecutiveBadHdr = 0;
        if (backoffMs < kMaxBackoffMs) {
            backoffMs *= 2u;
            if (backoffMs > kMaxBackoffMs) {
                backoffMs = kMaxBackoffMs;
            }
        }
    }
};

// Clean-room active-doze re-arm state machine and idle read-rate divider.
// Mechanism reference: UniXNU-sheng/package/TouchDoze.h (commit b33607ab68f27a16f64ddf6562a2d2d1a8f6eb66).
enum class DozeAction : uint8_t {
    None = 0,
    EnterDoze = 1,
    ExitDoze = 2,
};

struct DozeRearmState {
    static constexpr uint64_t kDefaultIdleMs = 3000ULL;

    uint64_t lastActivityMs = 0;
    uint64_t idleMs = kDefaultIdleMs;
    uint64_t skipPhase = 0;
    bool armed = false;

    void reset(uint64_t nowMs)
    {
        lastActivityMs = nowMs;
        skipPhase = 0;
        armed = false;
    }

    void onActivity(uint64_t nowMs)
    {
        lastActivityMs = nowMs;
        skipPhase = 0;
    }

    bool isIdleEnough(uint64_t nowMs) const
    {
        return lastActivityMs != 0 && nowMs >= lastActivityMs && (nowMs - lastActivityMs) >= idleMs;
    }

    DozeAction step(uint64_t nowMs, bool enabled, bool active)
    {
        if (active) {
            onActivity(nowMs);
            return armed ? DozeAction::ExitDoze : DozeAction::None;
        }
        if (!enabled) {
            skipPhase = 0;
            return armed ? DozeAction::ExitDoze : DozeAction::None;
        }
        if (armed) {
            return DozeAction::None;
        }
        return isIdleEnough(nowMs) ? DozeAction::EnterDoze : DozeAction::None;
    }

    void onEnterResult(uint64_t nowMs, bool ok)
    {
        if (ok) {
            armed = true;
        } else {
            // Back off one full idle window before retrying the mailbox command.
            lastActivityMs = nowMs;
        }
    }

    void onExitComplete()
    {
        armed = false;
    }

    // Returns true if this fresh frame header may be skipped without reading the 5 KiB matrix.
    bool shouldSkipFrame(uint64_t nowMs, bool active, uint32_t idleDiv)
    {
        if (active || idleDiv <= 1u || !isIdleEnough(nowMs)) {
            skipPhase = 0;
            return false;
        }
        const bool skip = (skipPhase % idleDiv) != 0;
        ++skipPhase;
        return skip;
    }
};

// Symmetric wrap0 clock-off helper: must only run under GccVoteGuard with SPI DMA drained.
// Withdraws TM_VOTE_WRAP0_ALL from GCC+0x52008 and clears TM_CMD_RCG_ROOT_EN in TM_S4_RCG_CMD.
// Never touches shared GPLL0. Fails closed (zero MMIO writes) if lockHeld is false.
struct ClockOffResult {
    bool ok = false;
    bool lockHeld = false;
    uint32_t voteBefore = 0;
    uint32_t voteAfter = 0;
    uint32_t cmdBefore = 0;
    uint32_t cmdAfter = 0;
};

template <class Read, class Write>
ClockOffResult disableWrap0Clock(Read rd, Write wr, bool lockHeld,
                                 uint32_t voteReg, uint32_t voteMask,
                                 uint32_t rcgCmdReg, uint32_t rcgRootEnBit)
{
    ClockOffResult res{};
    res.lockHeld = lockHeld;
    if (!lockHeld) {
        return res;
    }
    res.voteBefore = rd(voteReg);
    res.voteAfter = res.voteBefore & ~voteMask;
    wr(voteReg, res.voteAfter);
    res.cmdBefore = rd(rcgCmdReg);
    res.cmdAfter = res.cmdBefore & ~rcgRootEnBit;
    wr(rcgCmdReg, res.cmdAfter);
    res.ok = true;
    return res;
}

template <class Read, class DelayUs>
bool drainSpiDmaActive(Read rd, DelayUs delayUs, uint32_t statusReg, uint32_t activeMask, unsigned maxPolls)
{
    for (unsigned poll = 0; poll < maxPolls; ++poll) {
        if ((rd(statusReg) & activeMask) == 0u) {
            return true;
        }
        delayUs(5u);
    }
    return (rd(statusReg) & activeMask) == 0u;
}

// IRQ-first THP pump policy: when GPIO 54 IRQ is live, wait for the IRQ first (with a 50 ms
// safety timeout while active rather than a 2 ms poll ceiling) and perform a single direct
// nvt_read_frame() DMA read instead of redundant nvt_peek_frame_header() pre-reads.
struct IrqPumpPolicy {
    static constexpr unsigned kActiveIrqWaitMs = 50u;
    static constexpr unsigned kDefaultIdleIrqWaitMs = 500u;

    static bool useDirectIrqRead(bool irqLive, bool missDead)
    {
        return irqLive && !missDead;
    }

    static bool shouldWaitBeforeRead(bool irqLive, bool missDead, unsigned lastCounter)
    {
        return useDirectIrqRead(irqLive, missDead) && lastCounter != 0xffffffffu;
    }

    static unsigned irqWaitTimeoutMs(bool active, unsigned idleWaitMs)
    {
        if (active) {
            return idleWaitMs < kActiveIrqWaitMs ? idleWaitMs : kActiveIrqWaitMs;
        }
        return idleWaitMs;
    }
};

// Active-move report rate divider: coalesces steady-state MOVE-only reports
// (noteCount == 0, unchanged contact mask) to 1/div while ALWAYS delivering
// DOWN, UP, Cancel, Palm, Full, or any contact-mask transition with 0 latency.
struct ActiveMoveDivider {
    static constexpr uint32_t kMaxDiv = 4u;
    uint32_t phase = 0;
    uint32_t lastMask = 0;
    volatile uint64_t coalesced = 0;

    void reset()
    {
        phase = 0;
        lastMask = 0;
    }

    bool shouldDeliver(uint32_t div, unsigned reportCount, unsigned noteCount, uint32_t activeMask)
    {
        if (reportCount == 0u) {
            return false;
        }
        if (activeMask == 0u) {
            phase = 0;
            lastMask = 0;
            return true;
        }
        const bool stateChange = (noteCount > 0u) || (activeMask != lastMask);
        lastMask = activeMask;
        if (stateChange || div <= 1u) {
            phase = 0;
            return true;
        }
        ++phase;
        if (phase >= div) {
            phase = 0;
            return true;
        }
        __atomic_fetch_add(&coalesced, 1u, __ATOMIC_RELAXED);
        return false;
    }
};

// Time-window latching coalescer for steady-state MOVE-only HID reports:
//   - DOWN, UP, Cancel, Palm, Full, or any contact-mask transition ALWAYS deliver
//     immediately (0 latency), discard any stale latched MOVE, and reset the window timer.
//   - Steady-state MOVE arriving < minIntervalUs since the last delivered report is
//     LATCHED (latest report bytes & scanAbs preserved, never dropped).
//   - When the window expires (either on next frame or pump timeout), flushDue() emits
//     the latched final resting position so it is never stranded.
struct MoveLatchCoalescer {
    static constexpr uint32_t kDefaultMinIntervalUs = 7800u;
    static constexpr uint32_t kMaxMinIntervalUs = 20000u;

    bool hasPending = false;
    uint8_t pendingReport[kScreenReportBytes] = {};
    uint64_t pendingScanAbs = 0;
    uint64_t lastDeliverUs = 0;
    bool haveLastDeliver = false;
    volatile uint64_t coalesced = 0;

    void reset()
    {
        hasPending = false;
        pendingScanAbs = 0;
        lastDeliverUs = 0;
        haveLastDeliver = false;
    }

    bool submitMove(const uint8_t report[kScreenReportBytes], uint64_t scanAbs,
                    uint64_t nowUs, uint32_t minIntervalUs, bool bypass)
    {
        if (bypass || minIntervalUs == 0u || !haveLastDeliver ||
            nowUs < lastDeliverUs || (nowUs - lastDeliverUs) >= minIntervalUs) {
            hasPending = false;
            pendingScanAbs = 0;
            lastDeliverUs = nowUs;
            haveLastDeliver = true;
            return true;
        }
        for (size_t i = 0; i < kScreenReportBytes; ++i) {
            pendingReport[i] = report[i];
        }
        pendingScanAbs = scanAbs;
        hasPending = true;
        __atomic_fetch_add(&coalesced, 1u, __ATOMIC_RELAXED);
        return false;
    }

    bool flushDue(uint64_t nowUs, uint32_t minIntervalUs, bool force,
                  uint8_t outReport[kScreenReportBytes], uint64_t &outScanAbs)
    {
        if (!hasPending) {
            return false;
        }
        if (!force && minIntervalUs > 0u && haveLastDeliver &&
            nowUs >= lastDeliverUs && (nowUs - lastDeliverUs) < minIntervalUs) {
            return false;
        }
        for (size_t i = 0; i < kScreenReportBytes; ++i) {
            outReport[i] = pendingReport[i];
        }
        outScanAbs = pendingScanAbs;
        hasPending = false;
        pendingScanAbs = 0;
        lastDeliverUs = nowUs;
        haveLastDeliver = true;
        return true;
    }

    uint32_t remainingUs(uint64_t nowUs, uint32_t minIntervalUs) const
    {
        if (!hasPending || minIntervalUs == 0u || !haveLastDeliver ||
            nowUs < lastDeliverUs || (nowUs - lastDeliverUs) >= minIntervalUs) {
            return 0u;
        }
        return static_cast<uint32_t>(minIntervalUs - (nowUs - lastDeliverUs));
    }
};

// Toggle helper for live A/B comparison of handleReportWithTime(scanAbs, report) vs handleReport(report).
inline bool shouldUseHwTimestamp(uint32_t useHwTs)
{
    return useHwTs != 0u;
}

// Atomic inter-report timing and burst telemetry exported via machdep.muyu_touch_stats.
struct ReportTimingStats {
    static constexpr uint64_t kBurstThresholdUs = 6000u;

    uint64_t lastReportUs = 0;
    uint64_t windowStartUs = 0;
    uint32_t windowCount = 0;
    bool haveLastReport = false;
    bool haveWindow = false;

    volatile uint64_t minInterReportUs = 0;
    volatile uint64_t burstsUnder6ms = 0;
    volatile uint32_t reportsPerSec = 0;

    void reset()
    {
        lastReportUs = 0;
        windowStartUs = 0;
        windowCount = 0;
        haveLastReport = false;
        haveWindow = false;
        __atomic_store_n(&minInterReportUs, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&burstsUnder6ms, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&reportsPerSec, 0u, __ATOMIC_RELAXED);
    }

    void recordDelivery(uint64_t nowUs)
    {
        if (haveLastReport && nowUs >= lastReportUs) {
            const uint64_t dtUs = nowUs - lastReportUs;
            const uint64_t curMin = __atomic_load_n(&minInterReportUs, __ATOMIC_RELAXED);
            if (curMin == 0u || dtUs < curMin) {
                __atomic_store_n(&minInterReportUs, dtUs, __ATOMIC_RELAXED);
            }
            if (dtUs < kBurstThresholdUs) {
                __atomic_fetch_add(&burstsUnder6ms, 1u, __ATOMIC_RELAXED);
            }
        }
        lastReportUs = nowUs;
        haveLastReport = true;
        if (!haveWindow || nowUs < windowStartUs) {
            windowStartUs = nowUs;
            windowCount = 1u;
            haveWindow = true;
            return;
        }
        ++windowCount;
        const uint64_t elapsedUs = nowUs - windowStartUs;
        if (elapsedUs >= 1000000ULL) {
            const uint32_t rps = static_cast<uint32_t>((static_cast<uint64_t>(windowCount) * 1000000ULL) / elapsedUs);
            __atomic_store_n(&reportsPerSec, rps, __ATOMIC_RELAXED);
            windowStartUs = nowUs;
            windowCount = 0u;
        }
    }
};

}  // namespace muyutouch

#endif
