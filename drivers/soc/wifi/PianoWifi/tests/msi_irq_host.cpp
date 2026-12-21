// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for WifiMsiIrq (WifiPbl.h): DesignWare PCIe iMSI status decode, W1C mask,
// empty-IRQ storm fallback, wake-flag gating, and idle watchdog sleep calculation.
#include "WifiPbl.h"
#include <cstdio>

using namespace pianowifi;

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void testConstants()
{
  CHECK(kDwMsiAddrLo == 0x820u);
  CHECK(kDwMsiAddrHi == 0x824u);
  CHECK(kDwMsiEnable0 == 0x828u);
  CHECK(kDwMsiMask0 == 0x82cu);
  CHECK(kDwMsiStatus0 == 0x830u);
  CHECK(kDwMsiAddrLoParked == 0xfffff000u);
  CHECK(kDwMsiAddrHiParked == 0xffffffffu);
  CHECK(kDwMsiAllVectors == 0xffffffffu);
  CHECK(kDwMsiSpi == 141u);
  CHECK(kDwMsiIntid == 173u);
  CHECK(kDwMsiEmptyStormLimit == 100000u);
}

static void testStatusDecodeAndW1c()
{
  WifiMsiIrq st;
  const WifiMsiIrqAction a1 = msiIrqStatusClear(st, 1u << 1);
  CHECK(a1.clearBits == (1u << 1));
  CHECK(!a1.disableReceiver);
  CHECK(a1.wake);
  CHECK(st.irqs == 1u);
  CHECK(st.empty == 0u);
  CHECK(st.emptyRun == 0u);
  CHECK(st.vectors == (1u << 1));
  CHECK(!st.stormFallback);

  // Multiple latched vectors accumulated into sticky mask and returned verbatim for W1C.
  const uint32_t multi = (1u << 2) | (1u << 0x1bu) | (1u << 0x1cu);
  const WifiMsiIrqAction a2 = msiIrqStatusClear(st, multi);
  CHECK(a2.clearBits == multi);
  CHECK(!a2.disableReceiver);
  CHECK(a2.wake);
  CHECK(st.irqs == 2u);
  CHECK(st.empty == 0u);
  CHECK(st.vectors == ((1u << 1) | multi));
  CHECK(!st.stormFallback);

  // Reset clears all counters and flags.
  st.reset();
  CHECK(st.irqs == 0u && st.empty == 0u && st.emptyRun == 0u && st.vectors == 0u && !st.stormFallback);
}

static void testEmptyStormFallback()
{
  // Exact default threshold: 100000 empty IRQs do not trigger fallback; 100001st does.
  WifiMsiIrq st;
  for (uint32_t i = 0; i < kDwMsiEmptyStormLimit; ++i) {
    const WifiMsiIrqAction a = msiIrqStatusClear(st, 0u);
    CHECK(a.clearBits == 0u);
    CHECK(!a.disableReceiver);
    CHECK(!a.wake);
    CHECK(!st.stormFallback);
  }
  CHECK(st.irqs == kDwMsiEmptyStormLimit);
  CHECK(st.empty == kDwMsiEmptyStormLimit);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit);

  // A real vector resets emptyRun before hitting the threshold.
  const WifiMsiIrqAction real = msiIrqStatusClear(st, 1u << 2);
  CHECK(real.clearBits == (1u << 2));
  CHECK(!real.disableReceiver);
  CHECK(real.wake);
  CHECK(st.emptyRun == 0u);
  CHECK(!st.stormFallback);

  // Now run past the threshold without any real vector.
  for (uint32_t i = 0; i < kDwMsiEmptyStormLimit; ++i) {
    const WifiMsiIrqAction a = msiIrqStatusClear(st, 0u);
    CHECK(!a.disableReceiver);
    CHECK(!st.stormFallback);
  }
  const WifiMsiIrqAction trip = msiIrqStatusClear(st, 0u);
  CHECK(trip.clearBits == 0u);
  CHECK(trip.disableReceiver);
  CHECK(trip.wake);
  CHECK(st.stormFallback);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit + 1u);

  // Subsequent empty IRQ stays in stormFallback without overflowing emptyRun.
  const WifiMsiIrqAction after = msiIrqStatusClear(st, 0u);
  CHECK(after.disableReceiver);
  CHECK(after.wake);
  CHECK(st.stormFallback);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit + 1u);
  CHECK(st.irqs == uint64_t(2u) * kDwMsiEmptyStormLimit + 3u);
  CHECK(st.empty == uint64_t(2u) * kDwMsiEmptyStormLimit + 2u);

  // Custom small limit works the same way.
  WifiMsiIrq small;
  CHECK(!msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(!msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(small.stormFallback);
}

static void testWakeFlagGating()
{
  volatile uint32_t wake = 0;
  CHECK(!msiIrqConsumeWake(nullptr));
  msiIrqSignalWake(nullptr);
  msiIrqClearWake(nullptr);

  CHECK(!msiIrqConsumeWake(&wake));
  msiIrqSignalWake(&wake);
  CHECK(wake == 1u);
  CHECK(msiIrqConsumeWake(&wake));
  CHECK(wake == 0u);
  CHECK(!msiIrqConsumeWake(&wake));

  // Multiple signals coalesce to a single wakeup token.
  msiIrqSignalWake(&wake);
  msiIrqSignalWake(&wake);
  CHECK(msiIrqConsumeWake(&wake));
  CHECK(!msiIrqConsumeWake(&wake));

  // Explicit clear drops pending token.
  msiIrqSignalWake(&wake);
  msiIrqClearWake(&wake);
  CHECK(!msiIrqConsumeWake(&wake));
}

static void testWatchdogSleepUs()
{
  // Polled fallback (irqActive=false): always returns fallbackSleepUs unchanged.
  CHECK(msiIrqEffectiveSleepUs(false, false, true, 16u, 2000u) == 2000u);
  CHECK(msiIrqEffectiveSleepUs(false, true, false, 100u, 500u) == 500u);

  // Active traffic window or backoff disallowed (e.g. TX blocked / control busy): keep fallbackSleepUs.
  CHECK(msiIrqEffectiveSleepUs(true, true, true, 100u, 500u) == 500u);
  CHECK(msiIrqEffectiveSleepUs(true, false, false, 100u, 2000u) == 2000u);

  // Completely idle with IRQ active: jump straight to safety watchdog (idlePollMaxMs, clamped to [2, 100] ms).
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 16u, 2000u) == 16000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 100u, 2000u) == 100000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 0u, 500u) == 2000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 500u, 2000u) == 100000u);
}

int main()
{
  testConstants();
  testStatusDecodeAndW1c();
  testEmptyStormFallback();
  testWakeFlagGating();
  testWatchdogSleepUs();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("msi_irq_host: ok\n");
  return 0;
}
