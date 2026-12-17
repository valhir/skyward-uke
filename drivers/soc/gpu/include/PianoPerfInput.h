// SPDX-License-Identifier: BSD-2-Clause-Patent
// MuyuThermal input boost. Called on the HID reporting thread with no spin lock held.
// Cache one retained service for this boot and rate-limit late discovery.
#ifndef PIANO_PERF_INPUT_H
#define PIANO_PERF_INPUT_H
#include <IOKit/IOService.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

namespace pianoperf {

enum Source : uint32_t { kTouch = 1, kKeyboard = 2, kPointer = 3, kButtons = 4 };

class InputNotifier {
 public:
  static constexpr uint64_t kMinGapNs = 8000000ull;    // 8 ms: one event per frame at 120 Hz is plenty
  static constexpr uint64_t kRetryNs = 1000000000ull;  // a missing MuyuThermal is looked up again after 1 s

  void notify(uint32_t source)
  {
    const uint64_t now = nowNs();
    if (lastNs_ && now - lastNs_ < kMinGapNs) return;
    lastNs_ = now;
    IOService *svc = __atomic_load_n(&svc_, __ATOMIC_ACQUIRE);
    if (!svc) {
      if (lookupNs_ && now - lookupNs_ < kRetryNs) return;
      lookupNs_ = now;
      svc = lookup();
      if (!svc) return;
      IOService *expected = nullptr;
      if (!__atomic_compare_exchange_n(&svc_, &expected, svc, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        svc->release();   // another thread cached it first
        svc = expected;
      }
    }
    if (svc->isInactive()) return;
    if (!sym_) sym_ = OSSymbol::withCStringNoCopy("piano-perf-input");
    if (sym_) svc->callPlatformFunction(sym_, false, reinterpret_cast<void *>(uintptr_t(source)), nullptr, nullptr, nullptr);
    ++sent_;
  }
  uint32_t sent() const { return sent_; }

 private:
  static uint64_t nowNs()
  {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
  }
  static IOService *lookup()
  {
    OSDictionary *match = IOService::serviceMatching("MuyuThermal");
    IOService *s = match ? IOService::copyMatchingService(match) : nullptr;
    OSSafeReleaseNULL(match);
    return s;   // retained, kept for the boot
  }
  IOService *svc_ = nullptr;
  const OSSymbol *sym_ = nullptr;
  uint64_t lastNs_ = 0, lookupNs_ = 0;
  uint32_t sent_ = 0;
};

}  // namespace pianoperf

#endif
