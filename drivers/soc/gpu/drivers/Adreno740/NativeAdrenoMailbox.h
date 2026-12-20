/* SPDX-License-Identifier: MIT */
/* Pure adaptive backoff policy for the GPU mailbox poller (Scheme A).
 * Kept kernel-header-free for host unit testing. */
#pragma once

#include <stdint.h>

namespace native_adreno_mailbox {

constexpr uint32_t kMinBackoffMs = 1u;
constexpr uint32_t kMaxBackoffMsLimit = 1000u;

inline uint32_t clampBackoffMaxMs(int raw)
{
    if (raw <= int(kMinBackoffMs)) return kMinBackoffMs;
    if (raw >= int(kMaxBackoffMsLimit)) return kMaxBackoffMsLimit;
    return uint32_t(raw);
}

inline bool adaptiveEnabled(uint32_t maxMs)
{
    return clampBackoffMaxMs(int(maxMs)) > kMinBackoffMs;
}

struct Backoff {
    uint32_t currentMs = kMinBackoffMs;
    uint32_t idleRounds = 0u;
    uint64_t activeRequests = 0u;

    void reset()
    {
        currentMs = kMinBackoffMs;
        idleRounds = 0u;
    }

    uint32_t nextSleepMs(uint32_t maxMs) const
    {
        const uint32_t cap = maxMs <= kMinBackoffMs ? kMinBackoffMs
                           : maxMs >= kMaxBackoffMsLimit ? kMaxBackoffMsLimit
                           : maxMs;
        if (cap <= kMinBackoffMs) return kMinBackoffMs;
        return currentMs > cap ? cap : currentMs;
    }

    void onIdle(uint32_t maxMs)
    {
        const uint32_t cap = maxMs <= kMinBackoffMs ? kMinBackoffMs
                           : maxMs >= kMaxBackoffMsLimit ? kMaxBackoffMsLimit
                           : maxMs;
        if (cap <= kMinBackoffMs) {
            reset();
            return;
        }
        ++idleRounds;
        if (currentMs < cap) {
            const uint32_t doubled = currentMs > cap / 2u ? cap : currentMs * 2u;
            currentMs = doubled < kMinBackoffMs ? kMinBackoffMs : doubled;
        } else {
            currentMs = cap;
        }
    }

    void onRequest()
    {
        ++activeRequests;
        reset();
    }
};

} // namespace native_adreno_mailbox
