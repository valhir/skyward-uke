// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// MuyuKeyboard: opt-in native IOKit driver for the Xiaomi Pad 7 Pro (muyu, SM8635)
// Nanosic WN8030 magnetic pogo keyboard cover (nanosic@4c on qupv3_se3_i2c@a8c000)
// and Hall sensors (lid_hall GPIO99, table_hall GPIO100).
//
// Boot arguments:
//   muyu-keyboard=0 (default): completely inert — no MMIO mapping, no polling, no logs.
//   muyu-keyboard=1:           fail-safe survey + bounded probe of nanosic@4c and Hall pins.
//                              If no physical keyboard responds, parks cleanly with zero
//                              error spam and zero polling wakeups.
//   muyu-keyboard-lid=1:       publish lid Hall state property for clamshell policy.
#include "KeyboardBoardMuyu.h"
#include "BitI2c.h"
#include "HidDescriptors.h"
#include "Wn8030Protocol.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

#ifdef KERNEL
extern "C" void thread_set_thread_name(thread_t thread, const char *name);
SYSCTL_DECL(_kern);
#endif

using namespace muyukb;

namespace {

// Read-only telemetry published via `kern.muyu_keyboard_diag` (zero hardware access).
static volatile int32_t gDiagState = static_cast<int32_t>(LinkState::disabled);
static volatile int32_t gDiagAttached = -1;
static volatile int32_t gDiagLidClosed = -1;
static volatile int32_t gDiagTableMode = -1;
static volatile uint32_t gDiagFrames = 0;
static volatile uint32_t gDiagProbeErrs = 0;

static uint32_t bootArgU32(const char *name, uint32_t fallback) {
  uint32_t v = fallback;
  return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : fallback;
}

static inline uint32_t rd32(uintptr_t va, uint32_t off) {
  return *reinterpret_cast<volatile uint32_t *>(va + off);
}

static inline void wr32(uintptr_t va, uint32_t off, uint32_t val) {
  *reinterpret_cast<volatile uint32_t *>(va + off) = val;
}

struct TlmmBusCtx {
  uintptr_t tlmmVa = 0;
};

static void tlmmSetOpenDrain(uintptr_t va, uint32_t gpio, bool release) {
  const uint32_t ctlOff = tlmmCtlOffset(gpio);
  uint32_t ctl = rd32(va, ctlOff);
  // Keep mux=0 (GPIO) and clear pull/drive changes except OE.
  if (release) {
    ctl &= ~kTlmmOeBit;
  } else {
    wr32(va, tlmmIoOffset(gpio), 0u);
    ctl |= kTlmmOeBit;
  }
  wr32(va, ctlOff, ctl);
}

static void busSda(void *ctx, bool release) {
  tlmmSetOpenDrain(static_cast<TlmmBusCtx *>(ctx)->tlmmVa, kGpioSda, release);
}

static void busScl(void *ctx, bool release) {
  tlmmSetOpenDrain(static_cast<TlmmBusCtx *>(ctx)->tlmmVa, kGpioScl, release);
}

static bool busReadSda(void *ctx) {
  const uintptr_t va = static_cast<TlmmBusCtx *>(ctx)->tlmmVa;
  return (rd32(va, tlmmIoOffset(kGpioSda)) & kTlmmIoInBit) != 0;
}

static bool busReadScl(void *ctx) {
  const uintptr_t va = static_cast<TlmmBusCtx *>(ctx)->tlmmVa;
  return (rd32(va, tlmmIoOffset(kGpioScl)) & kTlmmIoInBit) != 0;
}

static void busDelayUs(void *, unsigned us) {
  IODelay(us);
}

static int muyuKeyboardDiagSysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  char buf[160];
  const int n = snprintf(
      buf, sizeof(buf),
      "muyu-kb: st=%d att=%d lid=%d table=%d frames=%u probe_err=%u\n",
      __atomic_load_n(&gDiagState, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagAttached, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagLidClosed, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagTableMode, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagFrames, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagProbeErrs, __ATOMIC_RELAXED));
  if (n <= 0) return EINVAL;
  const size_t len = static_cast<size_t>(n) < sizeof(buf) ? static_cast<size_t>(n) : sizeof(buf) - 1;
  buf[len] = '\0';
  return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, muyu_keyboard_diag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, muyuKeyboardDiagSysctl, "A",
            "Read-only MuyuKeyboard pogo keyboard and Hall telemetry");

static bool gSysctlRegistered = false;

}  // namespace

class MuyuKeyboard : public IOService {
  OSDeclareDefaultStructors(MuyuKeyboard)

 public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

 private:
  static void workerEntry(void *arg, wait_result_t);
  void worker();
  void releaseMapping();

  IOMemoryMap *fTlmmMap = nullptr;
  uintptr_t fTlmmVa = 0;
  thread_t fWorker = nullptr;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  uint32_t fMode = 0;
  bool fLidPublish = false;
  PollPlan fPoll{};
  HallDebounce fLidHall{};
  HallDebounce fTableHall{};
};

OSDefineMetaClassAndStructors(MuyuKeyboard, IOService)

bool MuyuKeyboard::start(IOService *provider) {
  if (!IOService::start(provider)) return false;

  if (!gSysctlRegistered) {
    sysctl_register_oid(&sysctl__kern_muyu_keyboard_diag);
    gSysctlRegistered = true;
  }

  fMode = bootArgU32("muyu-keyboard", 0);
  fLidPublish = bootArgU32("muyu-keyboard-lid", 0) != 0;
  fPoll.reset(fMode != 0);
  __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);

  if (fMode == 0) {
    // Opt-in default: completely inert, zero MMIO, zero threads, zero polling wakeups.
    setProperty("muyu-keyboard-state", "disabled");
    registerService();
    return true;
  }

  static IOPMPowerState kPowerStates[2] = {
      {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
  };
  PMinit();
  provider->joinPMtree(this);
  registerPowerDriver(this, kPowerStates, 2);

  thread_t th = nullptr;
  if (kernel_thread_start(workerEntry, this, &th) != KERN_SUCCESS) {
    IOLog("MuyuKeyboard: failed to start worker thread\n");
    return false;
  }
  fWorker = th;
  registerService();
  return true;
}

void MuyuKeyboard::stop(IOService *provider) {
  __atomic_store_n(&fQuit, 1u, __ATOMIC_RELEASE);
  if (fWorker) {
    thread_deallocate(fWorker);
    fWorker = nullptr;
  }
  releaseMapping();
  if (fMode != 0) PMstop();
  IOService::stop(provider);
}

IOReturn MuyuKeyboard::setPowerState(unsigned long powerStateOrdinal, IOService *) {
  const bool sleeping = (powerStateOrdinal == 0);
  __atomic_store_n(&fSleeping, sleeping ? 1u : 0u, __ATOMIC_RELEASE);
  fPoll.noteSleep(sleeping);
  __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);
  return kIOPMAckImplied;
}

void MuyuKeyboard::releaseMapping() {
  if (fTlmmMap) {
    fTlmmMap->release();
    fTlmmMap = nullptr;
    fTlmmVa = 0;
  }
}

void MuyuKeyboard::workerEntry(void *arg, wait_result_t) {
  static_cast<MuyuKeyboard *>(arg)->worker();
}

void MuyuKeyboard::worker() {
#ifdef KERNEL
  thread_set_thread_name(current_thread(), "muyu-keyboard");
#endif
  IODeviceMemory *mem = IODeviceMemory::withRange(kTlmmBase, kTlmmWindowSize);
  if (!mem) {
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);
    IOLog("MuyuKeyboard: TLMM map unavailable; parked\n");
    return;
  }
  fTlmmMap = mem->map(kIOMapInhibitCache);
  mem->release();
  if (!fTlmmMap) {
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);
    IOLog("MuyuKeyboard: TLMM VA map failed; parked\n");
    return;
  }
  fTlmmVa = fTlmmMap->getVirtualAddress();

  // Read-only survey of Hall pins (active-low GPIO99 lid_hall, GPIO100 table_hall)
  // and nanosic status_pin (GPIO128). Does not disturb QUP SE3 or PMIC rails.
  const bool lidHigh = (rd32(fTlmmVa, tlmmIoOffset(kGpioLidHall)) & kTlmmIoInBit) != 0;
  const bool tableHigh = (rd32(fTlmmVa, tlmmIoOffset(kGpioTableHall)) & kTlmmIoInBit) != 0;
  const bool statusHigh = (rd32(fTlmmVa, tlmmIoOffset(kGpioStatus)) & kTlmmIoInBit) != 0;

  fLidHall.update(lidHigh);
  fTableHall.update(tableHigh);
  __atomic_store_n(&gDiagLidClosed, fLidHall.closed ? 1 : 0, __ATOMIC_RELEASE);
  __atomic_store_n(&gDiagTableMode, fTableHall.closed ? 1 : 0, __ATOMIC_RELEASE);
  if (fLidPublish) {
    setProperty("muyu-keyboard-hall", fLidHall.closed ? "closed" : "open");
    setProperty("muyu-keyboard-table", fTableHall.closed ? "tablet" : "dock");
  }

  // Bounded non-intrusive probe of nanosic@4c on GPIO12/13.
  // When no physical keyboard cover is connected, park immediately with zero
  // error spam and zero polling wakeups.
  TlmmBusCtx busCtx{fTlmmVa};
  LineIo io{&busCtx, busSda, busScl, busReadSda, busReadScl, busDelayUs};
  BitI2c i2c;
  i2c.configure(io, 2u, 2000u);

  uint8_t idCmd[2] = {};
  uint8_t bootId = 0;
  buildRomCmd(kRomCmdId, idCmd);
  bool mcuPresent = false;
  for (uint32_t attempt = 0; attempt < PollPlan::kMaxProbeErrors && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE); ++attempt) {
    if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE)) {
      IOSleep(50);
      continue;
    }
    const I2cStatus wr = i2c.write(kI2cAddr, idCmd, sizeof(idCmd));
    if (wr == I2cStatus::ok) {
      const I2cStatus rd = i2c.readReg(kI2cAddr, kRegBoot, &bootId, 1u);
      if (rd == I2cStatus::ok && bootId == kBootIdExpected) {
        mcuPresent = true;
        break;
      }
    }
    __atomic_fetch_add(&gDiagProbeErrs, 1u, __ATOMIC_RELAXED);
    if (fPoll.noteProbeFailure()) {
      __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);
      __atomic_store_n(&gDiagAttached, 0, __ATOMIC_RELEASE);
      setProperty("muyu-keyboard-attached", kOSBooleanFalse);
      setProperty("muyu-keyboard-state", "absent-parked");
      IOLog("MuyuKeyboard: no nanosic@4c keyboard detected (status=%d lid=%d table=%d); parked\n",
            statusHigh ? 1 : 0, fLidHall.closed ? 1 : 0, fTableHall.closed ? 1 : 0);
      return;
    }
    IOSleep(20);
  }

  if (!mcuPresent || __atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
    return;
  }

  fPoll.noteMcuAlive(false, false);
  __atomic_store_n(&gDiagState, static_cast<int32_t>(fPoll.state), __ATOMIC_RELEASE);
  IOLog("MuyuKeyboard: nanosic@4c boot ROM responded (id=0x%02x, status=%d)\n",
        bootId, statusHigh ? 1 : 0);
  setProperty("muyu-keyboard-state", "boot-rom-ready");

  // Full firmware load + HID event pump is gated until physical keyboard hardware is attached
  // and MCU_Upgrade.bin is staged. Exit worker cleanly to avoid idle wakeups.
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  if (gSysctlRegistered) {
    sysctl_unregister_oid(&sysctl__kern_muyu_keyboard_diag);
    gSysctlRegistered = false;
  }
  return KERN_SUCCESS;
}
