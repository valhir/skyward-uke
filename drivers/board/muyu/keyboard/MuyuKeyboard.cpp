// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// MuyuKeyboard: opt-in native IOKit driver for the Xiaomi Pad 7 Pro (muyu, SM8635)
// Nanosic WN8030 magnetic pogo keyboard cover (nanosic@4c on qupv3_se3_i2c@a8c000)
// and Hall sensors (lid_hall GPIO99, table_hall GPIO100).
//
// Boot arguments:
//   muyu-keyboard=0 (default): completely inert — no MMIO mapping, no HID devices,
//                              no polling, no logs.
//   muyu-keyboard=1:           fail-safe survey + bounded probe of nanosic@4c and
//                              Hall pins. When present, registers dual IOHIDDevice
//                              instances (generic I2C keyboard + built-in FIFO Apple
//                              Multitouch trackpad emitting MTCompactV7 report 0x31,
//                              Family ID 110 for AppleTopCaseDriverV2 gestures) and
//                              runs clean s2idle suspend/resume recovery. If no
//                              physical keyboard responds, parks cleanly with zero
//                              error spam and zero polling wakeups.
//   muyu-keyboard-lid=1:       publish lid/table Hall state properties.
#include "KeyboardBoardMuyu.h"
#include "BitI2c.h"
#include "HidDescriptors.h"
#include "Wn8030Protocol.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <PianoPerfInput.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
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
static volatile uint32_t gDiagMtSent = 0;
static volatile uint32_t gDiagSleepCycles = 0;
static volatile uint32_t gDiagResyncs = 0;
static volatile uint32_t gDiagStuckRel = 0;
static volatile int32_t gDiagIrqArmed = 0;

static void (*volatile gCapsLedSink)(void *, uint8_t) = nullptr;
static void *volatile gCapsLedContext = nullptr;

static uint32_t bootArgU32(const char *name, uint32_t fallback) {
  uint32_t v = fallback;
  return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : fallback;
}

static uint32_t monotonicMs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return static_cast<uint32_t>(ns / 1000000ULL);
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
  uint32_t intrCfg = 0;
  bool valid = false;
};

struct TlmmBusCtx {
  uintptr_t tlmmVa = 0;
  SavedGpioState saved[2]{};
  SavedGpioState savedIrq{};
  SavedGpioState savedSleep{};
  bool savedValid = false;

  void saveAndEnterGpioMode() {
    const uint32_t pins[2] = {kGpioSda, kGpioScl};
    for (unsigned i = 0; i < 2; ++i) {
      const uint32_t g = pins[i];
      saved[i].gpio = g;
      saved[i].ctl = rd32(tlmmVa, tlmmCtlOffset(g));
      saved[i].io = rd32(tlmmVa, tlmmIoOffset(g));
      saved[i].valid = true;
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

  void parkIrq() {
    if (!tlmmVa) return;
    const uint32_t cfgOff = tlmmIntrCfgOffset(kGpioIrq);
    if (!savedIrq.valid) {
      savedIrq.gpio = kGpioIrq;
      savedIrq.intrCfg = rd32(tlmmVa, cfgOff);
      savedIrq.valid = true;
    }
    wr32(tlmmVa, cfgOff, rd32(tlmmVa, cfgOff) & ~(kTlmmIntrEnableBit | kTlmmIntrRawStatusEnableBit));
    wr32(tlmmVa, tlmmIntrStatusOffset(kGpioIrq), 0u);
  }

  void armIrq() {
    if (!tlmmVa) return;
    const uint32_t cfgOff = tlmmIntrCfgOffset(kGpioIrq);
    if (savedIrq.valid) {
      wr32(tlmmVa, cfgOff, savedIrq.intrCfg | kTlmmIntrRawStatusEnableBit);
    } else {
      savedIrq.gpio = kGpioIrq;
      savedIrq.intrCfg = rd32(tlmmVa, cfgOff);
      savedIrq.valid = true;
      wr32(tlmmVa, cfgOff, savedIrq.intrCfg | kTlmmIntrRawStatusEnableBit);
    }
  }

  void restoreIrq() {
    if (!tlmmVa || !savedIrq.valid) return;
    wr32(tlmmVa, tlmmIntrCfgOffset(kGpioIrq), savedIrq.intrCfg);
    savedIrq.valid = false;
  }

  void setSleepPin(bool assertSleep) {
    if (!tlmmVa) return;
    if (!savedSleep.valid) {
      savedSleep.gpio = kGpioSleep;
      savedSleep.ctl = rd32(tlmmVa, tlmmCtlOffset(kGpioSleep));
      savedSleep.io = rd32(tlmmVa, tlmmIoOffset(kGpioSleep));
      savedSleep.valid = true;
    }
    uint32_t ctl = rd32(tlmmVa, tlmmCtlOffset(kGpioSleep)) & ~kTlmmFuncSelMask;
    wr32(tlmmVa, tlmmIoOffset(kGpioSleep), assertSleep ? kTlmmIoOutBit : 0u);
    ctl |= kTlmmOeBit;
    wr32(tlmmVa, tlmmCtlOffset(kGpioSleep), ctl);
  }

  void restoreSleepPin() {
    if (!tlmmVa || !savedSleep.valid) return;
    wr32(tlmmVa, tlmmIoOffset(kGpioSleep), savedSleep.io);
    wr32(tlmmVa, tlmmCtlOffset(kGpioSleep), savedSleep.ctl);
    savedSleep.valid = false;
  }

  void pulseResetPin() {
    if (!tlmmVa) return;
    const uint32_t ctlOff = tlmmCtlOffset(kGpioReset);
    const uint32_t ioOff = tlmmIoOffset(kGpioReset);
    const uint32_t origCtl = rd32(tlmmVa, ctlOff);
    const uint32_t origIo = rd32(tlmmVa, ioOff);
    wr32(tlmmVa, ioOff, 0u);
    wr32(tlmmVa, ctlOff, (origCtl & ~kTlmmFuncSelMask) | kTlmmOeBit);
    IOSleep(10);
    wr32(tlmmVa, ioOff, kTlmmIoOutBit);
    IOSleep(20);
    wr32(tlmmVa, ioOff, origIo);
    wr32(tlmmVa, ctlOff, origCtl);
  }

  bool readIrqAsserted() const {
    if (!tlmmVa) return false;
    // Active-low irq_pin (GPIO116, flags 0x2001).
    return (rd32(tlmmVa, tlmmIoOffset(kGpioIrq)) & kTlmmIoInBit) == 0;
  }

  bool readLidHigh() const {
    return (rd32(tlmmVa, tlmmIoOffset(kGpioLidHall)) & kTlmmIoInBit) != 0;
  }

  bool readTableHigh() const {
    return (rd32(tlmmVa, tlmmIoOffset(kGpioTableHall)) & kTlmmIoInBit) != 0;
  }

  bool readStatusHigh() const {
    return (rd32(tlmmVa, tlmmIoOffset(kGpioStatus)) & kTlmmIoInBit) != 0;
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
  char buf[224];
  const int n = snprintf(
      buf, sizeof(buf),
      "muyu-kb: st=%d att=%d lid=%d table=%d frames=%u probe_err=%u mt_sent=%u "
      "sleep=%u resync=%u stuck_rel=%u irq=%d\n",
      __atomic_load_n(&gDiagState, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagAttached, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagLidClosed, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagTableMode, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagFrames, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagProbeErrs, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagMtSent, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagSleepCycles, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagResyncs, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagStuckRel, __ATOMIC_RELAXED),
      __atomic_load_n(&gDiagIrqArmed, __ATOMIC_RELAXED));
  if (n <= 0) return EINVAL;
  const size_t len = static_cast<size_t>(n) < sizeof(buf) ? static_cast<size_t>(n) : sizeof(buf) - 1;
  buf[len] = '\0';
  return SYSCTL_OUT(req, buf, len + 1);
}
#endif

}  // namespace

// Built-in Apple Multitouch trackpad child device (Transport="FIFO", VID=0, PID=0,
// Built-In=true, Family ID 110, MTCompactV7 report 0x31).
class MuyuTrackpadHid : public IOHIDDevice {
  OSDeclareDefaultStructors(MuyuTrackpadHid)

 public:
  using IOHIDDevice::getReport;
  using IOHIDDevice::setReport;

  void deliver(const uint8_t *bytes, uint32_t length);
  IOWorkLoop *getWorkLoop() const override { return fLoop; }
  OSString *newTransportString() const override { return OSString::withCString(kCoverTrackpadTransport); }
  OSString *newProductString() const override { return OSString::withCString(kCoverTrackpadProduct); }
  OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(kCoverTrackpadVendorId, 32); }
  OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(kCoverTrackpadProductId, 32); }
  IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override;
  IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override;
  IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  void free() override;

 private:
  static IOReturn submitAction(OSObject *owner, void *bytes, void *length, void *, void *);

  IOWorkLoop *fLoop = nullptr;
  IOCommandGate *fGate = nullptr;
  IOBufferMemoryDescriptor *fInputReport = nullptr;
  bool fGateAdded = false;
  bool fStopping = false;
  bool fReporting = false;
};

OSDefineMetaClassAndStructors(MuyuTrackpadHid, IOHIDDevice)

IOReturn MuyuTrackpadHid::submitAction(OSObject *owner, void *bytes, void *length, void *, void *) {
  auto *self = OSDynamicCast(MuyuTrackpadHid, owner);
  if (!self) return kIOReturnBadArgument;
  const uintptr_t count = reinterpret_cast<uintptr_t>(length);
  if (self->fStopping || self->fReporting) return kIOReturnNotReady;
  if (!self->fInputReport || count == 0 || count > kCoverMtMaxReportBytes) return kIOReturnBadArgument;
  self->fReporting = true;
  self->fInputReport->setLength(count);
  const IOReturn rc = (self->fInputReport->writeBytes(0, bytes, count) == count)
                          ? self->handleReport(self->fInputReport, kIOHIDReportTypeInput, 0)
                          : kIOReturnNoSpace;
  self->fReporting = false;
  return rc;
}

void MuyuTrackpadHid::deliver(const uint8_t *bytes, uint32_t length) {
  if (!fGate || !bytes || length == 0 || length > kCoverMtMaxReportBytes) return;
  uint8_t copy[kCoverMtMaxReportBytes];
  memcpy(copy, bytes, length);
  fGate->runAction(&MuyuTrackpadHid::submitAction, copy, reinterpret_cast<void *>(uintptr_t(length)));
}

IOReturn MuyuTrackpadHid::newReportDescriptor(IOMemoryDescriptor **out) const {
  if (!out) return kIOReturnBadArgument;
  *out = IOBufferMemoryDescriptor::withBytes(kTrackpadMtDescriptor, sizeof(kTrackpadMtDescriptor),
                                             kIODirectionNone);
  return *out ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn MuyuTrackpadHid::getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) {
  if (!report || type != kIOHIDReportTypeFeature) return kIOReturnUnsupported;
  const uint8_t *bytes = nullptr;
  size_t total = 0;
  if (!lookupMtFeatureReport(static_cast<uint8_t>(options & 0xffu), &bytes, &total)) {
    return kIOReturnUnsupported;
  }
  if (IOBufferMemoryDescriptor *buf = OSDynamicCast(IOBufferMemoryDescriptor, report)) {
    if (buf->getCapacity() < total) return kIOReturnNoSpace;
    buf->setLength(total);
  } else if (report->getLength() < total) {
    return kIOReturnNoSpace;
  }
  return (report->writeBytes(0, bytes, total) == total) ? kIOReturnSuccess : kIOReturnNoSpace;
}

IOReturn MuyuTrackpadHid::setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits) {
  if (!report || (type != kIOHIDReportTypeOutput && type != kIOHIDReportTypeFeature)) {
    return kIOReturnUnsupported;
  }
  return kIOReturnSuccess;
}

bool MuyuTrackpadHid::start(IOService *provider) {
  fLoop = IOWorkLoop::workLoop();
  if (!fLoop) return false;
  fGate = IOCommandGate::commandGate(this);
  if (!fGate || fLoop->addEventSource(fGate) != kIOReturnSuccess) return false;
  fGateAdded = true;
  fInputReport = IOBufferMemoryDescriptor::withCapacity(kCoverMtMaxReportBytes, kIODirectionNone);
  if (!fInputReport) return false;
  if (!setProperty("Built-In", true)) return false;
  return IOHIDDevice::start(provider);
}

void MuyuTrackpadHid::stop(IOService *provider) {
  if (fGateAdded) {
    fGate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
      static_cast<MuyuTrackpadHid *>(owner)->fStopping = true;
      return kIOReturnSuccess;
    });
  }
  IOHIDDevice::stop(provider);
}

void MuyuTrackpadHid::free() {
  if (fGateAdded) fLoop->removeEventSource(fGate);
  OSSafeReleaseNULL(fInputReport);
  OSSafeReleaseNULL(fGate);
  OSSafeReleaseNULL(fLoop);
  IOHIDDevice::free();
}

// Generic I2C HID keyboard + consumer device (non-Apple VID so Apple TopCase
// keyboard mapper does not alter Xiaomi's key layout). Owns child MuyuTrackpadHid.
class MuyuKeyboardHid : public IOHIDDevice {
  OSDeclareDefaultStructors(MuyuKeyboardHid)

 public:
  using IOHIDDevice::getReport;
  using IOHIDDevice::setReport;

  void submitKeyboard(const uint8_t report[kCoverKeyboardReportBytes]);
  void submitConsumer(const uint8_t report[kCoverConsumerReportBytes]);
  void submitTrackpadBatch(const MtBatch &batch);

  IOWorkLoop *getWorkLoop() const override { return fLoop; }
  OSString *newTransportString() const override { return OSString::withCString(kCoverKeyboardTransport); }
  OSString *newProductString() const override { return OSString::withCString(kCoverKeyboardProduct); }
  OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(kCoverKeyboardVendorId, 32); }
  OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(kCoverKeyboardProductId, 32); }
  IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override;
  IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) override {
    return kIOReturnUnsupported;
  }
  IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  void free() override;

 private:
  static IOReturn submitAction(OSObject *owner, void *bytes, void *length, void *, void *);
  void deliver(const uint8_t *bytes, uint32_t length);

  IOWorkLoop *fLoop = nullptr;
  IOCommandGate *fGate = nullptr;
  IOBufferMemoryDescriptor *fInputReport = nullptr;
  MuyuTrackpadHid *fTrackpad = nullptr;
  pianoperf::InputNotifier fPerf;
  bool fGateAdded = false;
  bool fStopping = false;
  bool fReporting = false;
};

OSDefineMetaClassAndStructors(MuyuKeyboardHid, IOHIDDevice)

IOReturn MuyuKeyboardHid::submitAction(OSObject *owner, void *bytes, void *length, void *, void *) {
  auto *self = OSDynamicCast(MuyuKeyboardHid, owner);
  if (!self) return kIOReturnBadArgument;
  const uintptr_t count = reinterpret_cast<uintptr_t>(length);
  if (self->fStopping || self->fReporting) return kIOReturnNotReady;
  if (!self->fInputReport || count == 0 || count > kCoverMaxKeyboardReportBytes) return kIOReturnBadArgument;
  self->fReporting = true;
  self->fInputReport->setLength(count);
  const IOReturn rc = (self->fInputReport->writeBytes(0, bytes, count) == count)
                          ? self->handleReport(self->fInputReport, kIOHIDReportTypeInput, 0)
                          : kIOReturnNoSpace;
  self->fReporting = false;
  return rc;
}

void MuyuKeyboardHid::deliver(const uint8_t *bytes, uint32_t length) {
  if (!fGate || !bytes || length == 0 || length > kCoverMaxKeyboardReportBytes) return;
  uint8_t copy[kCoverMaxKeyboardReportBytes];
  memcpy(copy, bytes, length);
  fGate->runAction(&MuyuKeyboardHid::submitAction, copy, reinterpret_cast<void *>(uintptr_t(length)));
}

void MuyuKeyboardHid::submitKeyboard(const uint8_t report[kCoverKeyboardReportBytes]) {
  fPerf.notify(pianoperf::kKeyboard);
  deliver(report, kCoverKeyboardReportBytes);
}

void MuyuKeyboardHid::submitConsumer(const uint8_t report[kCoverConsumerReportBytes]) {
  fPerf.notify(pianoperf::kKeyboard);
  deliver(report, kCoverConsumerReportBytes);
}

void MuyuKeyboardHid::submitTrackpadBatch(const MtBatch &batch) {
  if (!fTrackpad || fStopping) return;
  if (batch.count > 0) fPerf.notify(pianoperf::kPointer);
  for (unsigned i = 0; i < batch.count; ++i) {
    fTrackpad->deliver(batch.data[i], batch.length[i]);
  }
}

IOReturn MuyuKeyboardHid::newReportDescriptor(IOMemoryDescriptor **out) const {
  if (!out) return kIOReturnBadArgument;
  *out = IOBufferMemoryDescriptor::withBytes(kCoverKeyboardDescriptor, sizeof(kCoverKeyboardDescriptor),
                                             kIODirectionNone);
  return *out ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn MuyuKeyboardHid::setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) {
  if (!report || type != kIOHIDReportTypeOutput) return kIOReturnUnsupported;
  uint8_t bytes[2] = {0, 0};
  const IOByteCount length = report->readBytes(0, bytes, sizeof(bytes));
  uint8_t leds = 0;
  if (length >= 2 && bytes[0] == kCoverReportIdKeyboard) leds = bytes[1];
  else if (length == 1 && (options & 0xffu) == kCoverReportIdKeyboard) leds = bytes[0];
  else return kIOReturnUnsupported;
  void (*sink)(void *, uint8_t) = __atomic_load_n(&gCapsLedSink, __ATOMIC_ACQUIRE);
  if (sink) sink(gCapsLedContext, leds & 1u);
  return kIOReturnSuccess;
}

bool MuyuKeyboardHid::start(IOService *provider) {
  fLoop = IOWorkLoop::workLoop();
  if (!fLoop) return false;
  fGate = IOCommandGate::commandGate(this);
  if (!fGate || fLoop->addEventSource(fGate) != kIOReturnSuccess) return false;
  fGateAdded = true;
  fInputReport = IOBufferMemoryDescriptor::withCapacity(kCoverMaxKeyboardReportBytes, kIODirectionNone);
  if (!fInputReport) return false;
  // Keep Built-In unset on keyboard so Apple's TopCase mapper leaves Xiaomi's layout untouched.
  if (!setProperty("HIDDefaultBehavior", true)) return false;

  // Child-before-parent startup: start MuyuTrackpadHid before parent keyboard registers.
  fTrackpad = new MuyuTrackpadHid;
  bool tpAttached = false;
  bool tpStarted = false;
  if (fTrackpad && fTrackpad->init()) {
    tpAttached = fTrackpad->attach(provider);
    tpStarted = tpAttached && fTrackpad->start(provider);
  }
  if (!tpStarted) {
    if (tpAttached) fTrackpad->detach(provider);
    OSSafeReleaseNULL(fTrackpad);
    IOLog("MuyuKeyboard: cover trackpad did not start; keyboard only\n");
  }

  if (!fPerf.prepare()) {
    if (fTrackpad) {
      fTrackpad->terminate();
      OSSafeReleaseNULL(fTrackpad);
    }
    return false;
  }
  if (!IOHIDDevice::start(provider)) {
    fPerf.finish();
    if (fTrackpad) {
      fTrackpad->terminate();
      OSSafeReleaseNULL(fTrackpad);
    }
    return false;
  }
  return true;
}

void MuyuKeyboardHid::stop(IOService *provider) {
  if (fGateAdded) {
    fGate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
      static_cast<MuyuKeyboardHid *>(owner)->fStopping = true;
      return kIOReturnSuccess;
    });
  }
  if (fTrackpad) {
    fTrackpad->terminate();
    OSSafeReleaseNULL(fTrackpad);
  }
  fPerf.finish();
  IOHIDDevice::stop(provider);
}

void MuyuKeyboardHid::free() {
  OSSafeReleaseNULL(fTrackpad);
  if (fGateAdded) fLoop->removeEventSource(fGate);
  OSSafeReleaseNULL(fInputReport);
  OSSafeReleaseNULL(fGate);
  OSSafeReleaseNULL(fLoop);
  IOHIDDevice::free();
}

// Primary driver service (muyu-keyboard=0 default inert, muyu-keyboard=1 full cover + s2idle recovery).
class MuyuKeyboard : public IOService {
  OSDeclareDefaultStructors(MuyuKeyboard)

 public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

 private:
  static void workerEntry(void *arg, wait_result_t);
  static void capsLedCallback(void *ctx, uint8_t on);
  void worker();
  void finishWorker();
  void releaseMapping();
  void registerSysctl();
  void unregisterSysctl();
  bool ensureHidAttached();
  void detachHid();
  void sendControlCmd(BitI2c &i2c, uint8_t cmd, uint8_t value);
  bool probeBootRom(BitI2c &i2c, uint8_t &bootIdOut);
  FwUploadStatus uploadFirmware(BitI2c &i2c, const uint8_t *image, size_t imageLen);
  void publishHallProperties();
  void emitReleaseAll(uint32_t nowMs);
  bool syncAfterWake(TlmmBusCtx &busCtx, BitI2c &i2c);
  void runRuntimeLoop(TlmmBusCtx &busCtx, BitI2c &i2c, bool mcuAlive);

  IOLock *fLock = nullptr;
  IOMemoryMap *fTlmmMap = nullptr;
  uintptr_t fTlmmVa = 0;
  MuyuKeyboardHid *fHid = nullptr;
  thread_t fWorker = nullptr;
  bool fWorkerStarted = false;
  bool fWorkerDone = false;
  bool fPmStarted = false;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  volatile uint32_t fPendingCaps = 0;
  volatile uint32_t fCapsValue = 0;
  uint32_t fMode = 0;
  bool fLidPublish = false;
  PollPlan fPoll{};
  HallDebounce fLidHall{};
  HallDebounce fTableHall{};
  KeyStateTracker fKeys{};
  MtTracker fMt{};
  SleepResumeState fSleepResume{};
#ifdef KERNEL
  struct sysctl_oid fOidDiag{};
  bool fSysctlRegistered = false;
#endif
};

OSDefineMetaClassAndStructors(MuyuKeyboard, IOService)

void MuyuKeyboard::capsLedCallback(void *ctx, uint8_t on) {
  auto *self = static_cast<MuyuKeyboard *>(ctx);
  if (!self) return;
  __atomic_store_n(&self->fCapsValue, on ? 1u : 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&self->fPendingCaps, 1u, __ATOMIC_RELEASE);
}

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
  fOidDiag.oid_descr = "Read-only MuyuKeyboard pogo keyboard, MTCompactV7 and Hall telemetry";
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

bool MuyuKeyboard::ensureHidAttached() {
  if (fHid) return true;
  auto *hid = new MuyuKeyboardHid;
  if (!hid || !hid->init()) {
    OSSafeReleaseNULL(hid);
    return false;
  }
  if (!hid->attach(this) || !hid->start(this)) {
    hid->detach(this);
    OSSafeReleaseNULL(hid);
    return false;
  }
  fHid = hid;
  gCapsLedContext = this;
  __atomic_store_n(&gCapsLedSink, &MuyuKeyboard::capsLedCallback, __ATOMIC_RELEASE);
  return true;
}

void MuyuKeyboard::detachHid() {
  __atomic_store_n(&gCapsLedSink, nullptr, __ATOMIC_RELEASE);
  gCapsLedContext = nullptr;
  if (fHid) {
    fHid->terminate();
    OSSafeReleaseNULL(fHid);
  }
}

void MuyuKeyboard::publishHallProperties() {
  __atomic_store_n(&gDiagLidClosed, fLidHall.closed ? 1 : 0, __ATOMIC_RELEASE);
  __atomic_store_n(&gDiagTableMode, fTableHall.closed ? 1 : 0, __ATOMIC_RELEASE);
  if (fLidPublish) {
    setProperty("muyu-keyboard-hall", fLidHall.closed ? "closed" : "open");
    setProperty("muyu-keyboard-table", fTableHall.closed ? "tablet" : "dock");
  }
}

void MuyuKeyboard::emitReleaseAll(uint32_t nowMs) {
  uint8_t kbRel[kCoverKeyboardReportBytes] = {};
  uint8_t consRel[kCoverConsumerReportBytes] = {};
  MtBatch mtRel{};
  const bool hadKeys = fKeys.buildReleaseReports(kbRel, consRel);
  const unsigned mtFrames = fMt.releaseAll(nowMs, mtRel);
  if (fHid) {
    if (hadKeys) {
      fHid->submitKeyboard(kbRel);
      fHid->submitConsumer(consRel);
    }
    if (mtFrames > 0) {
      fHid->submitTrackpadBatch(mtRel);
    }
  }
}

void MuyuKeyboard::sendControlCmd(BitI2c &i2c, uint8_t cmd, uint8_t value) {
  uint8_t wire[kCommandWireBytes] = {};
  buildRuntimeCommand(cmd, value, wire);
  (void)i2c.write(kI2cAddr, wire, sizeof(wire));
}

bool MuyuKeyboard::probeBootRom(BitI2c &i2c, uint8_t &bootIdOut) {
  uint8_t idCmd[2] = {};
  buildRomCmd(kRomCmdId, idCmd);
  if (i2c.write(kI2cAddr, idCmd, sizeof(idCmd)) == I2cStatus::ok) {
    uint8_t id = 0;
    if (i2c.readReg(kI2cAddr, kRegBoot, &id, 1u) == I2cStatus::ok && id == kBootIdExpected) {
      bootIdOut = id;
      return true;
    }
  }
  return false;
}

FwUploadStatus MuyuKeyboard::uploadFirmware(BitI2c &i2c, const uint8_t *image, size_t imageLen) {
  struct Ctx {
    MuyuKeyboard *self;
    BitI2c *bus;
  } ctx{this, &i2c};
  FirmwareUploadOps ops{};
  ops.ctx = &ctx;
  ops.writeBytes = [](void *p, const uint8_t *data, size_t len) -> bool {
    auto *c = static_cast<Ctx *>(p);
    return c->bus->write(kI2cAddr, data, len) == I2cStatus::ok;
  };
  ops.readBootByte = [](void *p, uint8_t *out) -> bool {
    auto *c = static_cast<Ctx *>(p);
    return c->bus->readReg(kI2cAddr, kRegBoot, out, 1u) == I2cStatus::ok;
  };
  ops.shouldAbort = [](void *p) -> bool {
    auto *c = static_cast<Ctx *>(p);
    return __atomic_load_n(&c->self->fQuit, __ATOMIC_ACQUIRE) != 0 ||
           __atomic_load_n(&c->self->fSleeping, __ATOMIC_ACQUIRE) != 0;
  };
  return uploadWn8030Firmware(image, imageLen, ops);
}

bool MuyuKeyboard::syncAfterWake(TlmmBusCtx &busCtx, BitI2c &i2c) {
  fSleepResume.beginResetPulse();
  busCtx.pulseResetPin();
  uint8_t bootId = 0;
  bool ok = probeBootRom(i2c, bootId);
  if (!ok) {
    // MCU may already be running runtime firmware; verify with a single 68-byte read.
    uint8_t probeFrame[kFrameBytes] = {};
    if (i2c.readReg(kI2cAddr, kRegRuntime, probeFrame, sizeof(probeFrame)) == I2cStatus::ok) {
      ok = true;
    }
  }
  if (ok) {
    sendControlCmd(i2c, kCmdKeyboardPower, 1u);
    sendControlCmd(i2c, kCmdTouchpadEnable, 1u);
    busCtx.armIrq();
  }
  IOLockLock(fLock);
  fSleepResume.completeResync(ok, fPoll);
  const int32_t st = static_cast<int32_t>(fPoll.state);
  const uint32_t resyncs = fSleepResume.resyncCount;
  const int32_t irqArmed = fSleepResume.irqArmed ? 1 : 0;
  IOLockUnlock(fLock);
  __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
  __atomic_store_n(&gDiagResyncs, resyncs, __ATOMIC_RELEASE);
  __atomic_store_n(&gDiagIrqArmed, irqArmed, __ATOMIC_RELEASE);
  return ok;
}

void MuyuKeyboard::runRuntimeLoop(TlmmBusCtx &busCtx, BitI2c &i2c, bool mcuAlive) {
  bool attached = false;
  uint32_t lastKeepAliveMs = monotonicMs();
  bool wasSleeping = false;

  if (mcuAlive) {
    (void)ensureHidAttached();
    sendControlCmd(i2c, kCmdKeyboardPower, 1u);
    sendControlCmd(i2c, kCmdTouchpadEnable, 1u);
    busCtx.armIrq();
    fSleepResume.irqArmed = true;
    __atomic_store_n(&gDiagIrqArmed, 1, __ATOMIC_RELEASE);
  }

  while (!__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
    const bool sleeping = __atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0;
    if (sleeping) {
      if (!wasSleeping) {
        wasSleeping = true;
        uint8_t kbRel[kCoverKeyboardReportBytes] = {};
        uint8_t consRel[kCoverConsumerReportBytes] = {};
        MtBatch mtRel{};
        IOLockLock(fLock);
        const bool hadHeld = fSleepResume.enterSleep(mcuAlive, fKeys, fMt, monotonicMs(),
                                                     kbRel, consRel, mtRel, fPoll);
        const int32_t sleepSt = static_cast<int32_t>(fPoll.state);
        IOLockUnlock(fLock);
        if (fHid) {
          if (hadHeld) {
            fHid->submitKeyboard(kbRel);
            fHid->submitConsumer(consRel);
          }
          if (mtRel.count > 0) fHid->submitTrackpadBatch(mtRel);
        }
        busCtx.parkIrq();
        busCtx.setSleepPin(true);
        busCtx.restore();
        __atomic_store_n(&gDiagIrqArmed, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gDiagSleepCycles, fSleepResume.sleepCycles, __ATOMIC_RELEASE);
        __atomic_store_n(&gDiagStuckRel, fSleepResume.stuckKeyReleases, __ATOMIC_RELEASE);
        __atomic_store_n(&gDiagState, sleepSt, __ATOMIC_RELEASE);
      }
      IOLockLock(fLock);
      while (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
        IOLockSleep(fLock, const_cast<uint32_t *>(&fSleeping), THREAD_UNINT);
      }
      IOLockUnlock(fLock);
      continue;
    }

    if (wasSleeping) {
      wasSleeping = false;
      busCtx.setSleepPin(false);
      busCtx.saveAndEnterGpioMode();
      IOLockLock(fLock);
      const bool needResync = fSleepResume.exitSleep(busCtx.readLidHigh(), busCtx.readTableHigh(),
                                                     fLidHall, fTableHall, fPoll);
      const int32_t wakeSt = static_cast<int32_t>(fPoll.state);
      IOLockUnlock(fLock);
      publishHallProperties();
      if (needResync) {
        mcuAlive = syncAfterWake(busCtx, i2c);
        lastKeepAliveMs = monotonicMs();
      } else {
        __atomic_store_n(&gDiagState, wakeSt, __ATOMIC_RELEASE);
      }
      if (!mcuAlive) break;
    }

    // Check Hall transitions continuously.
    if (fLidHall.update(busCtx.readLidHigh()) || fTableHall.update(busCtx.readTableHigh())) {
      publishHallProperties();
    }

    // Forward pending Caps Lock LED changes from HID output report.
    if (__atomic_exchange_n(&fPendingCaps, 0u, __ATOMIC_ACQ_REL)) {
      const uint8_t on = static_cast<uint8_t>(__atomic_load_n(&fCapsValue, __ATOMIC_ACQUIRE) & 1u);
      sendControlCmd(i2c, kCmdCapsLed, on ? kLedCapsOn : kLedCapsOff);
    }

    const uint32_t now = monotonicMs();
    static uint32_t lastInputMs = 0u;
    const bool activeDrag = (now - lastInputMs) < 100u;
    if (attached && ((!activeDrag && (now - lastKeepAliveMs) >= 1000u) ||
                     (now - lastKeepAliveMs) >= 5000u)) {
      sendControlCmd(i2c, kCmdKeyboardPower, 1u);
      lastKeepAliveMs = now;
    }

    bool hadInput = false;
    if (busCtx.readIrqAsserted() || (now - lastKeepAliveMs) >= PollPlan::kDetachedMs) {
      for (unsigned drain = 0; drain < PollPlan::kMaxReadAgainDrain &&
                               !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) &&
                               !__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE); ++drain) {
        if (drain > 0u && !busCtx.readIrqAsserted()) break;
        uint8_t frame[kFrameBytes] = {};
        if (i2c.readReg(kI2cAddr, kRegRuntime, frame, sizeof(frame)) != I2cStatus::ok) break;
        const FrameResult fr = parseFrame(frame, &fKeys.keyboard);
        if (!fr.validHeader || !fr.frameSumOk) break;
        __atomic_fetch_add(&gDiagFrames, 1u, __ATOMIC_RELAXED);
        const uint32_t frameNow = monotonicMs();
        if (fr.hasVendor && fr.vendor.hasAttach) {
          const bool nextAttached = fr.vendor.attached;
          if (attached && !nextAttached) {
            emitReleaseAll(frameNow);
          }
          attached = nextAttached;
          __atomic_store_n(&gDiagAttached, attached ? 1 : 0, __ATOMIC_RELEASE);
          setProperty("muyu-keyboard-attached", attached ? kOSBooleanTrue : kOSBooleanFalse);
        } else if (!attached && (fr.hasKeyboard || fr.hasConsumer || fr.hasTouchpad)) {
          attached = true;
          __atomic_store_n(&gDiagAttached, 1, __ATOMIC_RELEASE);
          setProperty("muyu-keyboard-attached", kOSBooleanTrue);
        }
        if (fr.hasKeyboard) {
          fKeys.onKeyboard(fr.keyboard);
          uint8_t kbWire[kCoverKeyboardReportBytes] = {};
          packCoverKeyboardReport(fr.keyboard, kbWire);
          if (fHid) fHid->submitKeyboard(kbWire);
          hadInput = true;
          lastInputMs = frameNow;
        }
        if (fr.hasConsumer) {
          fKeys.onConsumer(fr.consumer);
          uint8_t consWire[kCoverConsumerReportBytes] = {};
          packCoverConsumerReport(fr.consumer, consWire);
          if (fHid) fHid->submitConsumer(consWire);
          hadInput = true;
          lastInputMs = frameNow;
        }
        if (fr.hasTouchpad) {
          MtBatch batch{};
          const unsigned nframes = fMt.processTouchpad(fr.touchpad, frameNow, batch);
          if (nframes > 0 && fHid) {
            fHid->submitTrackpadBatch(batch);
            __atomic_store_n(&gDiagMtSent, fMt.sent, __ATOMIC_RELEASE);
          }
          hadInput = true;
          lastInputMs = frameNow;
        }
        if (!fr.readAgain) break;
      }
    }

    const uint32_t pollNow = monotonicMs();
    IOLockLock(fLock);
    fPoll.noteMcuAlive(attached, hadInput, pollNow);
    const uint32_t delayMs = fPoll.nextPollMs();
    const int32_t st = static_cast<int32_t>(fPoll.state);
    IOLockUnlock(fLock);
    __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);

    if (delayMs == 0u) break;
    IOSleep(delayMs);
  }

  emitReleaseAll(monotonicMs());
  busCtx.restoreIrq();
  busCtx.restoreSleepPin();
  __atomic_store_n(&gDiagIrqArmed, 0, __ATOMIC_RELEASE);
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
    // Opt-in default: completely inert, zero MMIO, zero threads, zero HID devices, zero wakeups.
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
  detachHid();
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
    IOLockWakeup(fLock, const_cast<uint32_t *>(&fSleeping), false);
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

  TlmmBusCtx busCtx{fTlmmVa};
  const bool statusHigh = busCtx.readStatusHigh();
  fLidHall.update(busCtx.readLidHigh());
  fTableHall.update(busCtx.readTableHigh());
  publishHallProperties();

  bool mcuPresent = false;
  uint8_t bootId = 0;
  {
    ScopedBusPins pinGuard(busCtx);
    LineIo io{&busCtx, busSda, busScl, busReadSda, busReadScl, busDelayUs};
    BitI2c i2c;
    i2c.configure(io, 2u, 2000u);

    uint32_t attempt = 0;
    while (attempt < PollPlan::kMaxProbeErrors && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
      if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE)) {
        busCtx.restore();
        IOLockLock(fLock);
        while (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) && !__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
          IOLockSleep(fLock, const_cast<uint32_t *>(&fSleeping), THREAD_UNINT);
        }
        IOLockUnlock(fLock);
        if (!__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
          busCtx.saveAndEnterGpioMode();
          fLidHall.initialized = false;
          fTableHall.initialized = false;
          fLidHall.update(busCtx.readLidHigh());
          fTableHall.update(busCtx.readTableHigh());
          publishHallProperties();
        }
        continue;
      }
      ++attempt;
      if (probeBootRom(i2c, bootId)) {
        mcuPresent = true;
        break;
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

    if (!mcuPresent || __atomic_load_n(&fQuit, __ATOMIC_ACQUIRE)) {
      return;
    }

    IOLockLock(fLock);
    fPoll.noteMcuAlive(false, false);
    const int32_t st = static_cast<int32_t>(fPoll.state);
    IOLockUnlock(fLock);
    __atomic_store_n(&gDiagState, st, __ATOMIC_RELEASE);
    IOLog("MuyuKeyboard: nanosic@4c responded (id=0x%02x, status=%d)\n",
          bootId, statusHigh ? 1 : 0);
    setProperty("muyu-keyboard-state", "active");

    runRuntimeLoop(busCtx, i2c, true);
  }
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}
