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
#include "Wn8030Protocol.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

#ifdef KERNEL
extern "C" void thread_set_thread_name(thread_t thread, const char *name);
SYSCTL_DECL(_kern);
#endif

using namespace muyukb;

namespace {

constexpr uint32_t kTlmmFuncSelMask = (0xfu << 2);  // bits [5:2]: FUNC_SEL (0 = GPIO)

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

struct SavedGpioState {
  uint32_t gpio = 0;
  uint32_t ctl = 0;
  uint32_t io = 0;
};

struct TlmmBusCtx {
  uintptr_t tlmmVa = 0;
  SavedGpioState saved[2]{};
  bool savedValid = false;

  void saveAndEnterGpioMode() {
    const uint32_t pins[2] = {kGpioSda, kGpioScl};
    for (unsigned i = 0; i < 2; ++i) {
      const uint32_t g = pins[i];
      saved[i].gpio = g;
      saved[i].ctl = rd32(tlmmVa, tlmmCtlOffset(g));
      saved[i].io = rd32(tlmmVa, tlmmIoOffset(g));
      // Switch pin to GPIO mode (FUNC_SEL=0), input/released (OE=0), keeping drive/pull.
      wr32(tlmmVa, tlmmCtlOffset(g), saved[i].ctl & ~(kTlmmFuncSelMask | kTlmmOeBit));
    }
    savedValid = true;
  }

  void restore() {
    if (!savedValid || !tlmmVa) return;
    for (unsigned i = 0; i < 2; ++i) {
      const uint32_t g = saved[i].gpio;
      wr32(tlmmVa, tlmmIoOffset(g), saved[i].io);
      wr32(tlmmVa, tlmmCtlOffset(g), saved[i].ctl);
    }
    savedValid = false;
  }
};

struct ScopedBusPins {
  TlmmBusCtx &ctx;
  explicit ScopedBusPins(TlmmBusCtx &c) : ctx(c) { ctx.saveAndEnterGpioMode(); }
  ~ScopedBusPins() { ctx.restore(); }
};

static void tlmmSetOpenDrain(uintptr_t va, uint32_t gpio, bool release) {
  const uint32_t ctlOff = tlmmCtlOffset(gpio);
  uint32_t ctl = rd32(va, ctlOff) & ~kTlmmFuncSelMask;  // enforce FUNC_SEL=0 (GPIO)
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

#ifdef KERNEL
static int muyuKeyboardDiagSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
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
#endif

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
  void finishWorker();
  void releaseMapping();
  void registerSysctl();
  void unregisterSysctl();

  IOLock *fLock = nullptr;
  IOMemoryMap *fTlmmMap = nullptr;
  uintptr_t fTlmmVa = 0;
  thread_t fWorker = nullptr;
  bool fWorkerStarted = false;
  bool fWorkerDone = false;
  bool fPmStarted = false;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  uint32_t fMode = 0;
  bool fLidPublish = false;
  PollPlan fPoll{};
  HallDebounce fLidHall{};
  HallDebounce fTableHall{};
#ifdef KERNEL
  struct sysctl_oid fOidDiag{};
  bool fSysctlRegistered = false;
#endif
};

OSDefineMetaClassAndStructors(MuyuKeyboard, IOService)

void MuyuKeyboard::registerSysctl() {
#ifdef KERNEL
  if (fSysctlRegistered) return;
  bzero(&fOidDiag, sizeof(fOidDiag));
  fOidDiag.oid_parent = &sysctl__kern_children;
  fOidDiag.oid_number = OID_AUTO;
  fOidDiag.oid_kind = static_cast<int>(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
  fOidDiag.oid_arg1 = this;
  fOidDiag.oid_name = "muyu_keyboard_diag";
  fOidDiag.oid_handler = muyuKeyboardDiagSysctl;
  fOidDiag.oid_fmt = "A";
  fOidDiag.oid_descr = "Read-only MuyuKeyboard pogo keyboard and Hall telemetry";
  fOidDiag.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&fOidDiag);
  fSysctlRegistered = true;
#endif
}

void MuyuKeyboard::unregisterSysctl() {
#ifdef KERNEL
  if (!fSysctlRegistered) return;
  sysctl_unregister_oid(&fOidDiag);
  fSysctlRegistered = false;
#endif
}

bool MuyuKeyboard::start(IOService *provider) {
  if (!IOService::start(provider)) return false;

  fLock = IOLockAlloc();
  if (!fLock) {
    IOLog("MuyuKeyboard: IOLockAlloc failed\n");
    return false;
  }

  fMode = bootArgU32("muyu-keyboard", 0);
  fLidPublish = bootArgU32("muyu-keyboard-lid", 0) != 0;
  IOLockLock(fLock);
  fPoll.reset(fMode != 0);
  fWorkerDone = true;
  const int32_t st = static_cast<int32_t>(fPoll.state);
  IOLockUnlock(fLock);
  __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);

  registerSysctl();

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
  fPmStarted = true;

  IOLockLock(fLock);
  fWorkerStarted = true;
  fWorkerDone = false;
  IOLockUnlock(fLock);

  thread_t th = nullptr;
  if (kernel_thread_start(workerEntry, this, &th) != KERN_SUCCESS) {
    IOLockLock(fLock);
    fWorkerStarted = false;
    fWorkerDone = true;
    IOLockUnlock(fLock);
    if (fPmStarted) {
      PMstop();
      fPmStarted = false;
    }
    unregisterSysctl();
    IOLockFree(fLock);
    fLock = nullptr;
    IOLog("MuyuKeyboard: failed to start worker thread\n");
    return false;
  }
  fWorker = th;
  registerService();
  return true;
}

void MuyuKeyboard::stop(IOService *provider) {
  if (fLock) {
    IOLockLock(fLock);
    __atomic_store_n(&fQuit, 1u, __ATOMIC_RELEASE);
    IOLockWakeup(fLock, const_cast<uint32_t *>(&fSleeping), false);
    while (fWorkerStarted && !fWorkerDone) {
      IOLockSleep(fLock, &fWorkerDone, THREAD_UNINT);
    }
    IOLockUnlock(fLock);
  } else {
    __atomic_store_n(&fQuit, 1u, __ATOMIC_RELEASE);
  }
  if (fWorker) {
    thread_deallocate(fWorker);
    fWorker = nullptr;
  }
  releaseMapping();
  if (fPmStarted) {
    PMstop();
    fPmStarted = false;
  }
  unregisterSysctl();
  if (fLock) {
    IOLockFree(fLock);
    fLock = nullptr;
  }
  IOService::stop(provider);
}

IOReturn MuyuKeyboard::setPowerState(unsigned long powerStateOrdinal, IOService *) {
  const bool sleeping = (powerStateOrdinal == 0);
  int32_t st = 0;
  if (fLock) {
    IOLockLock(fLock);
    __atomic_store_n(&fSleeping, sleeping ? 1u : 0u, __ATOMIC_RELEASE);
    fPoll.noteSleep(sleeping);
    st = static_cast<int32_t>(fPoll.state);
    if (!sleeping) IOLockWakeup(fLock, const_cast<uint32_t *>(&fSleeping), false);
    IOLockUnlock(fLock);
    __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
  } else {
    __atomic_store_n(&fSleeping, sleeping ? 1u : 0u, __ATOMIC_RELEASE);
  }
  return kIOPMAckImplied;
}

void MuyuKeyboard::releaseMapping() {
  if (fTlmmMap) {
    fTlmmMap->release();
    fTlmmMap = nullptr;
    fTlmmVa = 0;
  }
}

void MuyuKeyboard::finishWorker() {
  // Always drop the 2 MiB TLMM mapping before signaling completion.
  releaseMapping();
  if (fLock) {
    IOLockLock(fLock);
    fWorkerDone = true;
    IOLockWakeup(fLock, &fWorkerDone, false);
    IOLockUnlock(fLock);
  }
}

void MuyuKeyboard::workerEntry(void *arg, wait_result_t) {
  auto *self = static_cast<MuyuKeyboard *>(arg);
  self->worker();
  self->finishWorker();
}

void MuyuKeyboard::worker() {
#ifdef KERNEL
  thread_set_thread_name(current_thread(), "muyu-keyboard");
#endif
  IODeviceMemory *mem = IODeviceMemory::withRange(kTlmmBase, kTlmmWindowSize);
  if (!mem) {
    IOLockLock(fLock);
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    const int32_t st = static_cast<int32_t>(fPoll.state);
    IOLockUnlock(fLock);
    __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
    IOLog("MuyuKeyboard: TLMM map unavailable; parked\n");
    return;
  }
  fTlmmMap = mem->map(kIOMapInhibitCache);
  mem->release();
  if (!fTlmmMap) {
    IOLockLock(fLock);
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    fPoll.noteProbeFailure();
    const int32_t st = static_cast<int32_t>(fPoll.state);
    IOLockUnlock(fLock);
    __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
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

  // Save prior GPIO12/13 CTL/IO state, switch cleanly to FUNC_SEL=0 GPIO for the
  // bounded non-intrusive probe, and automatically restore on every exit path.
  TlmmBusCtx busCtx{fTlmmVa};
  bool mcuPresent = false;
  uint8_t bootId = 0;
  {
    ScopedBusPins pinGuard(busCtx);
    LineIo io{&busCtx, busSda, busScl, busReadSda, busReadScl, busDelayUs};
    BitI2c i2c;
    i2c.configure(io, 2u, 2000u);

    uint8_t idCmd[2] = {};
    buildRomCmd(kRomCmdId, idCmd);
    uint32_t attempt = 0;
    while (attempt < PollPlan::kMaxProbeErrors && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
      if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE)) {
        // Restore GPIO12/13 and park until resume/stop instead of waking every 50 ms.
        busCtx.restore();
        IOLockLock(fLock);
        while (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
          IOLockSleep(fLock, const_cast<uint32_t *>(&fSleeping), THREAD_UNINT);
        }
        IOLockUnlock(fLock);
        if (!__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
          busCtx.saveAndEnterGpioMode();
        }
        continue;
      }
      ++attempt;
      const I2cStatus wr = i2c.write(kI2cAddr, idCmd, sizeof(idCmd));
      if (wr == I2cStatus::ok) {
        const I2cStatus rd = i2c.readReg(kI2cAddr, kRegBoot, &bootId, 1u);
        if (rd == I2cStatus::ok && bootId == kBootIdExpected) {
          mcuPresent = true;
          break;
        }
      }
      __atomic_fetch_add(&gDiagProbeErrs, 1u, __ATOMIC_RELAXED);
      IOLockLock(fLock);
      const bool shouldLog = fPoll.noteProbeFailure();
      const int32_t st = static_cast<int32_t>(fPoll.state);
      IOLockUnlock(fLock);
      if (shouldLog) {
        __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
        __atomic_store_n(&gDiagAttached, 0, __ATOMIC_RELEASE);
        setProperty("muyu-keyboard-attached", kOSBooleanFalse);
        setProperty("muyu-keyboard-state", "absent-parked");
        IOLog("MuyuKeyboard: no nanosic@4c keyboard detected (status=%d lid=%d table=%d); parked\n",
              statusHigh ? 1 : 0, fLidHall.closed ? 1 : 0, fTableHall.closed ? 1 : 0);
        return;
      }
      IOSleep(20);
    }
  }

  if (!mcuPresent || __atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
    return;
  }

  IOLockLock(fLock);
  fPoll.noteMcuAlive(false, false);
  const int32_t st = static_cast<int32_t>(fPoll.state);
  IOLockUnlock(fLock);
  __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
  IOLog("MuyuKeyboard: nanosic@4c boot ROM responded (id=0x%02x, status=%d)\n",
        bootId, statusHigh ? 1 : 0);
  setProperty("muyu-keyboard-state", "boot-rom-ready");
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}
