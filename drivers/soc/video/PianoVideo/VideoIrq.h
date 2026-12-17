// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable Iris 3.0 IRQ state machine: SPI 174 (GIC INTID 206) A2H/WD interrupt handling, storm guard, generation wake, and deadline watchdog.
#pragma once
#include <stdint.h>
#include "VideoHw.h"

namespace pianovideo {
namespace virq {

constexpr uint32_t kStormLimit = 2000u;
constexpr uint64_t kStormWindowUs = 100000ull; // 100 ms sliding window matching PianoIrq.h
constexpr uint32_t kDefaultSliceMs = 10u;
constexpr uint32_t kPollSliceMs = 1u;

struct Stats {
  uint64_t generation = 0;
  uint32_t a2hCount = 0;
  uint32_t wdCount = 0;
  uint32_t strayCount = 0;
  uint32_t stormTrips = 0;
  uint32_t wakes = 0;
  uint32_t timeouts = 0;
  uint32_t watchdogSeen = 0;
  bool attached = false;
  bool armed = false;
  bool stormTripped = false;
  bool pollingFallback = false;
};

struct Controller {
  volatile uint64_t generation = 0;
  volatile uint32_t armed = 0;
  volatile uint32_t watchdogSeen = 0;
  volatile uint32_t savedMask = 0x7fu;
  uint64_t windowStartUs = 0;
  uint32_t windowStrays = 0;
  uint32_t a2hCount = 0;
  uint32_t wdCount = 0;
  uint32_t strayCount = 0;
  uint32_t stormTrips = 0;
  uint32_t wakes = 0;
  uint32_t timeouts = 0;
  bool attached = false;
  bool stormTripped = false;
  bool pollingFallback = false;

  uint64_t gen() const { return __atomic_load_n(&generation, __ATOMIC_ACQUIRE); }

  bool isArmed() const
  {
    return __atomic_load_n(&armed, __ATOMIC_ACQUIRE) != 0 && !stormTripped && !pollingFallback;
  }

  uint32_t latchedWatchdog() const { return __atomic_load_n(&watchdogSeen, __ATOMIC_ACQUIRE); }

  void clearLatchedWatchdog() { __atomic_store_n(&watchdogSeen, 0u, __ATOMIC_RELEASE); }

  void resetForSession(bool enableIrq)
  {
    __atomic_store_n(&armed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&watchdogSeen, 0u, __ATOMIC_RELEASE);
    windowStartUs = 0;
    windowStrays = 0;
    pollingFallback = !enableIrq || !attached || stormTripped;
  }

  template <class Ops>
  void arm(Ops &ops)
  {
    if (!attached || pollingFallback || stormTripped) {
      __atomic_store_n(&armed, 0u, __ATOMIC_RELEASE);
      return;
    }
    const uint32_t cur = ops.rd(kIris + kWrapperIntrMask);
    __atomic_store_n(&savedMask, cur, __ATOMIC_RELEASE);
    windowStartUs = 0;
    windowStrays = 0;
    __atomic_store_n(&armed, 1u, __ATOMIC_RELEASE);
    ops.wr(kIris + kWrapperIntrMask, cur & ~kIntrMaskAllIrqs, "WRAPPER_INTR_MASK: unmask A2H+WD");
  }

  template <class Ops>
  void disarm(Ops &ops, bool hwReadable = true)
  {
    __atomic_store_n(&armed, 0u, __ATOMIC_RELEASE);
    if (!hwReadable) return;
    const uint32_t cur = ops.rd(kIris + kWrapperIntrMask);
    ops.wr(kIris + kWrapperIntrMask, cur | kIntrMaskAllIrqs, "WRAPPER_INTR_MASK: mask A2H+WD");
  }

  // Primary-interrupt safe: uses caller-supplied direct MMIO closures (no locks, allocations, or logging).
  template <class Rd, class Wr>
  bool handlePrimaryIrq(Rd rd, Wr wr, uint64_t nowUs)
  {
    const bool isUp = (__atomic_load_n(&armed, __ATOMIC_ACQUIRE) != 0);
    const uint32_t status = rd(kIris + kWrapperIntrStatus);
    const uint32_t active = status & kIntrMaskAllIrqs;
    if (!isUp || !active) {
      __atomic_fetch_add(&strayCount, 1u, __ATOMIC_RELAXED);
      if (windowStartUs == 0 || nowUs < windowStartUs || nowUs - windowStartUs >= kStormWindowUs) {
        windowStartUs = nowUs;
        windowStrays = 1u;
      } else {
        ++windowStrays;
      }
      if (windowStrays >= kStormLimit && !stormTripped) {
        stormTripped = true;
        pollingFallback = true;
        __atomic_store_n(&armed, 0u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&stormTrips, 1u, __ATOMIC_RELAXED);
        wr(kIris + kWrapperIntrMask, rd(kIris + kWrapperIntrMask) | kIntrMaskAllIrqs);
      }
      return false;
    }

    if (active & kIntrA2hBit) {
      wr(kIris + kCpuCsA2hSoftIntClr, kA2hSoftIntClrVal);
      __atomic_fetch_add(&a2hCount, 1u, __ATOMIC_RELAXED);
      __atomic_fetch_add(&generation, 1ull, __ATOMIC_RELEASE);
    }
    if (active & kIntrWdBit) {
      // Mask WD immediately so a latched level-high watchdog line does not cause an interrupt storm.
      wr(kIris + kWrapperIntrMask, rd(kIris + kWrapperIntrMask) | kIntrWdBit);
      __atomic_fetch_or(&watchdogSeen, kIntrWdBit, __ATOMIC_RELEASE);
      __atomic_fetch_add(&wdCount, 1u, __ATOMIC_RELAXED);
      __atomic_fetch_add(&generation, 1ull, __ATOMIC_RELEASE);
    }
    return true;
  }

  void noteWake(bool timedOut)
  {
    if (timedOut) __atomic_fetch_add(&timeouts, 1u, __ATOMIC_RELAXED);
    else __atomic_fetch_add(&wakes, 1u, __ATOMIC_RELAXED);
  }

  Stats snapshot() const
  {
    Stats s;
    s.generation = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
    s.a2hCount = __atomic_load_n(&a2hCount, __ATOMIC_RELAXED);
    s.wdCount = __atomic_load_n(&wdCount, __ATOMIC_RELAXED);
    s.strayCount = __atomic_load_n(&strayCount, __ATOMIC_RELAXED);
    s.stormTrips = __atomic_load_n(&stormTrips, __ATOMIC_RELAXED);
    s.wakes = __atomic_load_n(&wakes, __ATOMIC_RELAXED);
    s.timeouts = __atomic_load_n(&timeouts, __ATOMIC_RELAXED);
    s.watchdogSeen = __atomic_load_n(&watchdogSeen, __ATOMIC_ACQUIRE);
    s.attached = attached;
    s.armed = isArmed();
    s.stormTripped = stormTripped;
    s.pollingFallback = pollingFallback;
    return s;
  }
};

struct DeadlineWatchdog {
  uint64_t startUs = 0;
  uint64_t deadlineUs = 0;
  uint64_t lastProgressUs = 0;
  uint64_t lastGen = 0;

  void begin(uint64_t nowUs, uint32_t budgetMs, uint64_t curGen)
  {
    startUs = nowUs;
    lastProgressUs = nowUs;
    lastGen = curGen;
    deadlineUs = nowUs + uint64_t(budgetMs) * 1000ull;
  }

  void refresh(uint64_t nowUs, uint32_t budgetMs, uint64_t curGen)
  {
    lastProgressUs = nowUs;
    lastGen = curGen;
    deadlineUs = nowUs + uint64_t(budgetMs) * 1000ull;
  }

  uint32_t sliceMs(uint64_t nowUs, bool irqActive) const
  {
    if (nowUs >= deadlineUs) return 1u;
    const uint64_t remMs = (deadlineUs - nowUs + 999ull) / 1000ull;
    const uint64_t cap = irqActive ? uint64_t(kDefaultSliceMs) : uint64_t(kPollSliceMs);
    const uint64_t chosen = remMs < cap ? remMs : cap;
    return chosen ? uint32_t(chosen) : 1u;
  }

  bool expired(uint64_t nowUs) const { return nowUs >= deadlineUs; }

  bool stalled(uint64_t nowUs, uint64_t curGen, uint64_t stallUs) const
  {
    return curGen == lastGen && nowUs >= lastProgressUs + stallUs;
  }
};

// C++17 SFINAE dispatch so VideoBringup/VideoSession seamlessly work with both IRQ-enabled Hw and legacy host models.
namespace detail {
template <class T, class = void> struct HasIrq { static constexpr bool value = false; };
template <class T> struct HasIrq<T, decltype(void(static_cast<T *>(nullptr)->irqGen()))> {
  static constexpr bool value = true;
};

template <class Hw, bool Has = HasIrq<Hw>::value> struct Dispatch {
  static void arm(Hw &, bool) {}
  static uint64_t gen(const Hw &) { return 0; }
  static bool active(const Hw &) { return false; }
  static uint32_t watchdog(const Hw &) { return 0; }
  static void wait(Hw &hw, uint64_t, uint32_t ms) { hw.sleepMs(ms); }
};
template <class Hw> struct Dispatch<Hw, true> {
  static void arm(Hw &hw, bool enable) { hw.irqArm(enable); }
  static uint64_t gen(const Hw &hw) { return hw.irqGen(); }
  static bool active(const Hw &hw) { return hw.irqActive(); }
  static uint32_t watchdog(const Hw &hw) { return hw.irqWatchdog(); }
  static void wait(Hw &hw, uint64_t seen, uint32_t ms) { hw.irqWait(seen, ms); }
};
}  // namespace detail

template <class Hw> inline void hwArm(Hw &hw, bool enable) { detail::Dispatch<Hw>::arm(hw, enable); }
template <class Hw> inline uint64_t hwGen(const Hw &hw) { return detail::Dispatch<Hw>::gen(hw); }
template <class Hw> inline bool hwActive(const Hw &hw) { return detail::Dispatch<Hw>::active(hw); }
template <class Hw> inline uint32_t hwWatchdog(const Hw &hw) { return detail::Dispatch<Hw>::watchdog(hw); }
template <class Hw> inline void hwWait(Hw &hw, uint64_t seen, uint32_t ms) { detail::Dispatch<Hw>::wait(hw, seen, ms); }

}  // namespace virq
}  // namespace pianovideo
