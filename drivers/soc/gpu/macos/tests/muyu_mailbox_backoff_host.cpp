// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for NativeAdrenoMailbox.h adaptive backoff policy.
#include <cstdio>
#include <cstdlib>
#include "NativeAdrenoMailbox.h"

namespace {
unsigned gChecks = 0;
void check(bool ok, const char *expr, int line)
{
    ++gChecks;
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        std::exit(1);
    }
}
#define CHECK(x) check((x), #x, __LINE__)
} // namespace

int main()
{
    using namespace native_adreno_mailbox;

    CHECK(clampBackoffMaxMs(-5) == 1u);
    CHECK(clampBackoffMaxMs(0) == 1u);
    CHECK(clampBackoffMaxMs(1) == 1u);
    CHECK(clampBackoffMaxMs(16) == 16u);
    CHECK(clampBackoffMaxMs(1000) == 1000u);
    CHECK(clampBackoffMaxMs(5000) == 1000u);

    CHECK(!adaptiveEnabled(0u));
    CHECK(!adaptiveEnabled(1u));
    CHECK(adaptiveEnabled(2u));
    CHECK(adaptiveEnabled(100u));

    // Legacy mode (maxMs == 1): stays pinned at 1 ms.
    Backoff legacy{};
    for (int i = 0; i < 10; ++i) {
        CHECK(legacy.nextSleepMs(1u) == 1u);
        legacy.onIdle(1u);
    }
    CHECK(legacy.currentMs == 1u);
    CHECK(legacy.idleRounds == 0u);

    // Adaptive backoff doubles from 1 ms to maxMs = 100 ms and saturates.
    Backoff b{};
    CHECK(b.nextSleepMs(100u) == 1u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 2u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 4u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 8u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 16u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 32u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 64u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 100u);
    b.onIdle(100u);
    CHECK(b.nextSleepMs(100u) == 100u);
    CHECK(b.idleRounds == 8u);

    // Lowering cap dynamically clamps immediately without waiting.
    CHECK(b.nextSleepMs(16u) == 16u);
    b.onIdle(16u);
    CHECK(b.currentMs == 16u);

    // Request resets backoff back to 1 ms immediately.
    b.onRequest();
    CHECK(b.currentMs == 1u);
    CHECK(b.idleRounds == 0u);
    CHECK(b.activeRequests == 1u);
    CHECK(b.nextSleepMs(100u) == 1u);

    // Overflow safety near UINT32_MAX / 2 (cap is 1000).
    Backoff hi{};
    hi.currentMs = 600u;
    hi.onIdle(1000u);
    CHECK(hi.currentMs == 1000u);
    hi.onIdle(1000u);
    CHECK(hi.currentMs == 1000u);

    // Switching cap back to 1 resets state cleanly.
    hi.onIdle(1u);
    CHECK(hi.currentMs == 1u && hi.idleRounds == 0u);

    std::printf("muyu_mailbox_backoff_host: PASS (%u checks)\n", gChecks);
    return 0;
}
