// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi Pad 7 Pro (muyu, SM8635 cliffs) physical keys read from the PMICs over SPMI:
//   power  PMK8550 PON (SID 0 0x1300, PPID 0x013), INT_RT_STS 0x10 bit 7 (0x80, KPDPWR, active high)
//   vol-   PMK8550 PON (SID 0 0x1300, PPID 0x013), INT_RT_STS 0x10 bit 6 (0x40, RESIN, active high)
//   vol+   PMXR2230@1 GPIO6 (SID 1 0x8D00, PPID 0x18D), INT_RT_STS 0x10 bit 0 (0x01, active low)
// Read-only adaptive polling: 10 ms while busy or for 1 s after activity, piano-input-idle (default 40 ms) otherwise.
#ifndef MUYU_INPUT_BUTTONS_H
#define MUYU_INPUT_BUTTONS_H
#include <stdint.h>
#include "HidReports.h"
#include <PianoIrq.h>
#ifdef MUYU_INPUT_BOARD
#include <MuyuInputBoard.h>
#endif

namespace pianoinput {

#ifdef MUYU_INPUT_BOARD
constexpr uint16_t kPonPpid = uint16_t(MUYU_INPUT_PON_PPID);
constexpr uint16_t kVolUpGpioPpid = uint16_t(MUYU_INPUT_GPIO_PPID);
constexpr uint8_t kPonPowerBit = uint8_t(MUYU_INPUT_PON_POWER_BIT);
constexpr uint8_t kPonVolUpBit = uint8_t(MUYU_INPUT_PON_VOL_UP_BIT);
constexpr uint8_t kPonVolDownBit = uint8_t(MUYU_INPUT_PON_VOL_DOWN_BIT);
constexpr uint8_t kGpioVolUpBit = uint8_t(MUYU_INPUT_GPIO_VOL_UP_BIT);
constexpr uint8_t kGpioVolDownBit = uint8_t(MUYU_INPUT_GPIO_VOL_DOWN_BIT);
#else
constexpr uint16_t kPonPpid = 0x013u;
constexpr uint16_t kVolUpGpioPpid = 0x18du;
constexpr uint8_t kPonPowerBit = 0x80u;
constexpr uint8_t kPonVolUpBit = 0x00u;
constexpr uint8_t kPonVolDownBit = 0x40u;
constexpr uint8_t kGpioVolUpBit = 0x01u;
constexpr uint8_t kGpioVolDownBit = 0x00u;
#endif
constexpr bool kNeedsGpio = (kGpioVolUpBit != 0u || kGpioVolDownBit != 0u);

constexpr uint8_t kRegType = 0x04u, kRegSubtype = 0x05u, kRegRtStatus = 0x10u, kRegGpioMode = 0x40u, kRegGpioEnable = 0x46u;
constexpr uint8_t kRegIntSetType = 0x11u, kRegIntPolarityHigh = 0x12u, kRegIntPolarityLow = 0x13u, kRegIntEnable = 0x15u,
                  kRegIntLatched = 0x18u, kRegIntPending = 0x19u;
constexpr uint32_t kPollMs = 10u, kDebounceMs = 32u;
constexpr uint32_t kIdlePollMs = 40u, kActiveHoldMs = 1000u, kIdlePollMaxMs = 200u;

// Decode PON INT_RT_STS (active high) and PMIC GPIO INT_RT_STS (active low) into HidReports.h kKey* bits.
inline uint8_t decodeKeys(uint8_t pon, uint8_t gpio)
{
  const uint8_t power = (kPonPowerBit != 0u && (pon & kPonPowerBit) != 0u) ? kKeyPower : 0u;
  const uint8_t volUp = ((kPonVolUpBit != 0u && (pon & kPonVolUpBit) != 0u) ||
                         (kGpioVolUpBit != 0u && (gpio & kGpioVolUpBit) == 0u))
                            ? kKeyVolumeUp
                            : 0u;
  const uint8_t volDown = ((kPonVolDownBit != 0u && (pon & kPonVolDownBit) != 0u) ||
                           (kGpioVolDownBit != 0u && (gpio & kGpioVolDownBit) == 0u))
                              ? kKeyVolumeDown
                              : 0u;
  return uint8_t(power | volUp | volDown);
}

// A key changes state only after remaining stable for kDebounceMs. An invalid sample counts as all keys up so a
// sustained SPMI fault releases stuck keys. A key already held at start (or after wake) is armed only once seen up.
struct Debounce {
  uint8_t candidate = 0, stable = 0, armed = 0;
  bool primed = false, settled = false;
  uint64_t since = 0;

  uint8_t update(bool valid, uint8_t keys, uint64_t ms)
  {
    keys = valid ? uint8_t(keys & kKeysAll) : 0u;
    if (!primed || keys != candidate || ms < since) {
      candidate = keys;
      since = ms;
      primed = true;
    } else if (ms - since >= kDebounceMs) {
      stable = candidate;
      settled = true;
    }
    if (settled) armed |= uint8_t(~stable & kKeysAll);
    return uint8_t(stable & armed);
  }

  bool busy() const { return candidate != 0u || stable != 0u || !settled; }
};

struct PollPlan {
  pianoirq::Backoff backoff;
  explicit PollPlan(uint32_t idleMs)
      : backoff(pianoirq::backoff(kPollMs, clampIdle(idleMs), clampIdle(idleMs), kActiveHoldMs, 0u))
  {}
  static uint32_t clampIdle(uint32_t ms) { return ms <= kPollMs ? kPollMs : ms > kIdlePollMaxMs ? kIdlePollMaxMs : ms; }
  bool adaptive() const { return backoff.idleMs > kPollMs; }
  uint32_t next(const Debounce &f, uint64_t nowMs)
  {
    if (f.busy()) backoff.activity(nowMs);
    return backoff.periodMs(nowMs);
  }
  bool fast(uint64_t nowMs) const { return backoff.tier(nowMs) == 0u; }
};

inline uint32_t clampDark(uint32_t ms) { return ms > kIdlePollMaxMs ? kIdlePollMaxMs : ms; }
inline uint32_t darkPeriod(uint32_t period, bool dark, uint32_t darkMs)
{
  if (!dark || period <= kPollMs) return period;
  const uint32_t d = clampDark(darkMs);
  return d > period ? d : period;
}

}  // namespace pianoinput
#endif
