// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared helpers for Xiaomi Pad 7 Pro (muyu) MuyuTouch driver and host adversarial tests:
//   - GENI manual SPI chip-select command sequencing
//   - Panel coordinate orientation transform
//   - Display power state and error-recovery policy state machine
#ifndef MUYU_TOUCH_HELPERS_H
#define MUYU_TOUCH_HELPERS_H

#include <stdint.h>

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

}  // namespace muyutouch

#endif
