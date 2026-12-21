// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang. See ORIGIN.toml.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <LogLine.h>
#include <Sm8750PowerContract.h>
#include <Sm8750SmmuLock.h>
#include "XhciHost.h"
#include "StandalonePolicy.h"
#include "SmmuIdentity.h"
#include "SmmuStream.h"
#include "Dwc3Gadget.h"
#include "DeviceLease.h"
#include "UsbNet.h"
#include "UsbIdle.h"
#include "UsbCold.h"
#include "NcmLab.h"
#include "../common/PianoIrq.h"
#include <IOKit/IOMessage.h>
#include <sys/sysctl.h>

SYSCTL_DECL(_kern);

namespace {
using namespace pianousbhost;
using namespace pianousb;
using namespace pianohw;
struct DeviceArgs {
  uint32_t smmu = 2, pid = kProduct, delay = 0;
  bool utmi = true, handoff = false;
} gArgs;

uint32_t arg(const char *key, uint32_t fallback = 0)
{
  uint32_t value;
  return PE_parse_boot_argn(key, &value, sizeof value) ? value : fallback;
}

void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("PianoDwc3: ", fmt, ap);
  va_end(ap);
}

#include "UsbMmio.inc"
#include "UsbDma.inc"

IOLock *deviceGate;
DeviceLease lease;
DomainOwner domain;
bool claimed, network;
pianoirq::Waiter activity;
bool suspending, deviceStopping;
IONotifier *sleepNotifier;
IOService *gDeviceService;
volatile uint32_t gNcmMode = uint32_t(pianousbhost::ncmlab::NcmMode::off);
struct sysctl_oid gNcmOid;

pianousbhost::ncmlab::NcmMode readNcmModeArg()
{
  char buf[16] = {};
  const bool hasNcm = PE_parse_boot_arg_str("piano-usb-ncm", buf, sizeof buf);
  uint32_t legacy = 0;
  const bool hasLegacy = PE_parse_boot_argn("piano-usb-net", &legacy, sizeof legacy);
  return pianousbhost::ncmlab::parseNcmMode(hasNcm ? buf : nullptr, hasLegacy, legacy);
}

int ncmModeSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int value = int(__atomic_load_n(&gNcmMode, __ATOMIC_ACQUIRE));
  const int err = sysctl_handle_int(oidp, &value, 0, req);
  if (err || !req->newptr) return err;
  if (value < 0 || value > 2) return EINVAL;
  const auto mode = pianousbhost::ncmlab::ncmModeFromInt(uint32_t(value));
  __atomic_store_n(&gNcmMode, uint32_t(mode), __ATOMIC_RELEASE);
  if (gDeviceService) {
    gDeviceService->setProperty("piano-usb-ncm", pianousbhost::ncmlab::ncmModeName(mode));
  }
  note("kern.piano_usb_ncm set to %s (%d); descriptor enable/disable applies on next reboot/reload",
       pianousbhost::ncmlab::ncmModeName(mode), value);
  activity.kick();
  return 0;
}

void registerNcmSysctl()
{
  gNcmOid.oid_parent = &sysctl__kern_children;
  gNcmOid.oid_number = OID_AUTO;
  gNcmOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
  gNcmOid.oid_name = "piano_usb_ncm";
  gNcmOid.oid_handler = ncmModeSysctl;
  gNcmOid.oid_fmt = "I";
  gNcmOid.oid_descr = "USB CDC-NCM lab mode (0=off, 1=force-on, 2=auto)";
  gNcmOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gNcmOid);
}

IOReturn sleepNotice(void *, void *, natural_t msg, IOService *, void *, vm_size_t)
{
  IOLockLock(deviceGate);
  if (msg == kIOMessageSystemWillSleep) suspending = true;
  if (msg == kIOMessageSystemWillNotSleep || msg == kIOMessageSystemHasPoweredOn) suspending = false;
  IOLockUnlock(deviceGate);
  activity.kick();
  return kIOReturnSuccess;
}

struct DeviceHal {
  uint8_t echo[Layout::kOutBytes];
  unsigned pending = 0;
  bool clocked() { return gHal.glueClocked() && !gMapFailures; }
  uint32_t rd(uint32_t off) { return load(kDwc3 + off); }
  void wr(uint32_t off, uint32_t value) { store(kDwc3 + off, value); }
  void barrier() { dsb(); }
  void udelay(unsigned us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }
  uint64_t nowUs()
  {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
  }
  uint8_t *dma() { return gDma.va; }
  uint64_t dmaPhys() { return gDma.bus; }
  unsigned rxSpace(unsigned) { return pending ? 0 : sizeof echo; }
  void rxData(unsigned, const uint8_t *src, unsigned len)
  {
    if (len > sizeof echo || pending) return;
    memcpy(echo, src, len);
    pending = len;
  }
  unsigned txFill(unsigned, uint8_t *dst, unsigned cap)
  {
    if (pending > cap) return 0;
    const unsigned n = pending;
    memcpy(dst, echo, n);
    pending = 0;
    return n;
  }
  void lineState(unsigned, uint16_t state) { if (!state) pending = 0; }
  void note(const char *fmt, ...)
  {
    va_list ap;
    va_start(ap, fmt);
    erhai_log::vlogf("PianoDwc3: ", fmt, ap);
    va_end(ap);
  }
  unsigned netTxNext(uint8_t *dst, unsigned cap) { return pianonet::txNext(dst, cap); }
  unsigned netRxSpace() { return pianonet::rxSpace(); }
  bool netRxFrame(const uint8_t *src, unsigned len) { return pianonet::rxFrame(src, len); }
  void netRxDone() { pianonet::rxDone(); }
  void netLink(bool up, uint32_t bps) { pianonet::link(up, bps); }
};
DeviceHal device;
Gadget<DeviceHal> gadget;

bool domainInfo(DomainInfo &info)
{
  if (!domain.borrow() || !gIdentityReady) return false;
  Sm8750AppsSmmuGuard guard(0x55484231u);
  if (!guard.held) return false;
  info.state = uint32_t(domain.state);
  info.table = gIdentityPa;
  info.slot = gIdentity.slot;
  info.bank = gIdentity.bank;
  info.asid = gIdentity.asid;
  info.fsr = smmuRd(gIdentity.cb() + kCbFsr);
  info.net = network && lease.canPoll() && gadget.netLinkUp();
  info.configured = lease.state == kHoDevice && gadget.configured();
  uint64_t stamp = 0;
  return validDomain(info, kFsrFaults) &&
         smmuRd(0x800 + 4 * info.slot) == (0x80000000u | kUsbStream) &&
         (smmuRd(0xc00 + 4 * info.slot) & kS2crFields) == info.bank &&
         !identityOwners(gIdentity, smmuRd, stamp) &&
         verifySmmuIdentity(gIdentity, info.table, smmuRd, [](uint32_t, uint32_t, uint32_t, uint32_t) {});
}

bool sessionWord(uint32_t off, uint32_t set, uint32_t clear = 0)
{
  if (!device.clocked()) return false;
  const uint64_t pa = kQscratch + off;
  const uint32_t value = (load(pa) | set) & ~clear;
  if (!device.clocked()) return false;
  store(pa, value);
  return load(pa) == value;
}

bool warmDevice()
{
  if (!device.clocked()) return false;
  const uint32_t ip = device.rd(dwc3::GSNPSID) >> 16;
  return (ip == 0x5533 || ip == 0x3331 || ip == 0x3332) &&
         ((device.rd(dwc3::GHWPARAMS3) >> 18) & 31) >= 3 &&
         dwc3::roleOf(device.rd(dwc3::GCTL)) == dwc3::ROLE_DEVICE &&
         !(device.rd(dwc3::GSTS) & kGstsCurmodMask) && !gMapFailures;
}

bool takeover()
{
  DomainInfo info;
  if (!warmDevice() || !domainInfo(info)) return false;
  device.pending = 0;
  gadget.bind(&device, 1, uint16_t(gArgs.pid), 0, network);
  if (!parkDevice(device, gadget)) return false;
  if (gArgs.utmi) {
    if (!sessionWord(kQsGeneralCfg, kQsPipeUtmiClkDis)) return false;
    IODelay(100);
    if (!sessionWord(kQsGeneralCfg, kQsPipeUtmiClkSel | kQsPipe3PhystatusSw)) return false;
    IODelay(100);
    if (!sessionWord(kQsGeneralCfg, 0, kQsPipeUtmiClkDis)) return false;
  }
  uint32_t waited = 0;
  if (!gadget.softReset((device.rd(dwc3::GSNPSID) >> 16) != 0x5533, &waited) ||
      !warmDevice()) return false;
  if (network) {
    using namespace dwc3;
    const auto hw = device.rd(GHWPARAMS3);
    const unsigned in = (hw >> 18) & 31, total = (hw >> 12) & 63;
    if (in < kNetInEndpoints || total < in + kNetInEndpoints) return false;
    uint8_t packets[TxFifoPlan::kMax] = {};
    packets[notifyEp(0)] = packets[kNetNotifyEp] = 1;
    packets[bulkEp(0)] = 4;
    packets[kNetBulkEp] = 12;
    const auto ip = device.rd(GSNPSID) >> 16;
    const auto plan = planTxFifos(packets, kNetInEndpoints, device.rd(GTXFIFOSIZ0),
        txFifoRamWords(device.rd(GHWPARAMS1), device.rd(GHWPARAMS6), device.rd(GHWPARAMS7)),
        txFifoWordBytes(device.rd(GHWPARAMS0), device.rd(GHWPARAMS6), ip == 0x3332), ip != 0x5533);
    if (plan.error) return false;
    gadget.setTxFifoPlan(plan);
  }
  if (!gadget.init() || !sessionWord(kQsSsPhyCtrl, kQsLane0PwrPresent) ||
      !sessionWord(kQsHsPhyCtrl, kQsUtmiOtgVbusValid | kQsSwSessvldSel) || !gadget.run(50)) {
    (void)parkDevice(device, gadget);
    return false;
  }
  return true;
}

void worker(void *ctx, wait_result_t)
{
  auto *service = static_cast<IOService *>(ctx);
  for (unsigned t = 0; t < gArgs.delay * 10 && !__atomic_load_n(&deviceStopping, __ATOMIC_ACQUIRE); ++t)
    IOSleep(100);
  if (__atomic_load_n(&deviceStopping, __ATOMIC_ACQUIRE)) { service->release(); return; }
  const auto ncmMode = pianousbhost::ncmlab::ncmModeFromInt(__atomic_load_n(&gNcmMode, __ATOMIC_ACQUIRE));
  const bool net = pianousbhost::ncmlab::ncmEnabledInGadget(ncmMode) && pianonet::init(&gadget.netStats) &&
                   pianonet::startThread(service);
  IOLockLock(deviceGate);
  network = net;
  IOLockUnlock(deviceGate);
  service->setProperty("piano-usb-net", net);
  service->setProperty("piano-usb-ncm", pianousbhost::ncmlab::ncmModeName(ncmMode));
  if (net) {
    service->setProperty("piano-usb-ncm-ip", pianousbhost::ncmlab::kLabTabletCidr);
    service->setProperty("piano-usb-ncm-mac", pianousbhost::ncmlab::kLabDeviceMacStr);
    note("CDC-NCM lab link enabled (mode=%s, tablet=%s, mac=%s)",
         pianousbhost::ncmlab::ncmModeName(ncmMode), pianousbhost::ncmlab::kLabTabletCidr,
         pianousbhost::ncmlab::kLabDeviceMacStr);
  }
  uint32_t previous = ~0u;
  uint64_t last = nowMs();
  for (;;) {
    const uint32_t seen = activity.now();
    unsigned delay = 100;
    IOLockLock(deviceGate);
    if (__atomic_load_n(&deviceStopping, __ATOMIC_ACQUIRE)) {
      IOLockUnlock(deviceGate);
      service->release();
      return;
    }
    if (!suspending && lease.awake && lease.state == kHoStarting && device.clocked())
      lease.state = takeover() ? kHoDevice : kHoFailed;
    if (lease.canPoll()) {
      if (!device.clocked() || !gadget.deviceRole()) lease.state = kHoUnsafe;
      else {
        if (gadget.poll()) last = nowMs();
        gadget.tick();
        gadget.pump();
        if (!gadget.configured()) device.pending = 0;
        const uint64_t elapsed = nowMs() - last;
        const UsbActivity a{gadget.configured(), bool(gadget.lineState[0] & 1), gadget.netLinkUp(), gadget.ep0Active(),
                            device.pending != 0, (device.rd(dwc3::DSTS) >> 18) & 15, elapsed, elapsed};
        delay = periodMs(usbTier(a), kPolledPeriods);
      }
    }
    const uint32_t status = lease.state | (lease.canPoll() && gadget.configured() ? 256u : 0u);
    if (network && lease.state == kHoUnsafe && previous != status) pianonet::link(false, 0);
    IOLockUnlock(deviceGate);
    if (previous != status) {
      service->setProperty("piano-usb-state", handoffStateName(status & 255));
      service->setProperty("piano-usb-configured", (status & 256) != 0);
      previous = status;
    }
    if (activity.wait(seen, delay)) last = nowMs();
  }
}
} // namespace

void pianonet::usbKick() { activity.kick(); }

class PianoDwc3 : public IOService {
  OSDeclareDefaultStructors(PianoDwc3)
 public:
  IOService *probe(IOService *provider, SInt32 *score) override
  {
    if (arg("piano-usb") < 2 || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
    return IOService::probe(provider, score);
  }

  bool start(IOService *provider) override
  {
    if (!IOService::start(provider) || __atomic_exchange_n(&claimed, true, __ATOMIC_ACQ_REL)) return false;
    deviceGate = IOLockAlloc();
    gPageLock = IOLockAlloc();
    auto fail = [&]() {
      if (sleepNotifier) { sleepNotifier->remove(); sleepNotifier = nullptr; }
      if (gNcmOid.oid_parent) { sysctl_unregister_oid(&gNcmOid); gNcmOid.oid_parent = nullptr; }
      gDeviceService = nullptr;
      if (deviceGate) { IOLockFree(deviceGate); deviceGate = nullptr; }
      if (gPageLock) { IOLockFree(gPageLock); gPageLock = nullptr; }
      return false;
    };
    gArgs.handoff = arg("piano-usb-handoff") == 1;
    gArgs.pid = arg("piano-usb-pid", kProduct) & 0xffff;
    gArgs.utmi = arg("piano-usb-utmi", 1) != 0;
    gArgs.delay = arg("piano-usb-delay");
    const auto initialNcmMode = readNcmModeArg();
    __atomic_store_n(&gNcmMode, uint32_t(initialNcmMode), __ATOMIC_RELEASE);
    gDeviceService = this;
    registerNcmSysctl();
    if (!deviceGate || !gPageLock || gArgs.delay > 600 || arg("piano-usb-smmu", 2) != 2 ||
        (!warmDevice() && !(arg("piano-usb-cold") == 1 && coldDevice(gHal) && warmDevice())) || !domain.begin()) {
      note("requires device role, clocks and identity S1");
      return fail();
    }
    domain.finish(smmuSetup(2), gIdentityTx.held);
    if (!domain.borrow() || !dmaAlloc(Layout::kBytes)) return fail();
    setProperty("piano-usb", arg("piano-usb"), 32);
    if (sm8750power::join(this) != kIOReturnSuccess) { PMstop(); return fail(); }
    sleepNotifier = registerPrioritySleepWakeInterest(sleepNotice, this, nullptr);
    thread_t t = nullptr;
    retain();
    if (kernel_thread_start(worker, this, &t) != KERN_SUCCESS) { release(); PMstop(); return fail(); }
    thread_deallocate(t);
    registerService();
    return true;
  }

  void stop(IOService *provider) override
  {
    if (sleepNotifier) { sleepNotifier->remove(); sleepNotifier = nullptr; }
    if (gNcmOid.oid_parent) { sysctl_unregister_oid(&gNcmOid); gNcmOid.oid_parent = nullptr; }
    gDeviceService = nullptr;
    PMstop();
    IOLockLock(deviceGate);
    __atomic_store_n(&deviceStopping, true, __ATOMIC_RELEASE);
    // A borrower may still own the shared stream. Leave its DMA mappings
    // pinned and never reset a controller that was handed off.
    if (lease.canPoll() && device.clocked()) (void)parkDevice(device, gadget);
    lease.awake = false;
    if (network) pianonet::link(false, 0);
    IOLockUnlock(deviceGate);
    activity.kick();
    IOService::stop(provider);
  }

  IOReturn setPowerState(unsigned long state, IOService *) override
  {
    IOLockLock(deviceGate);
    const bool on = state == sm8750power::kOn;
    if (!on && lease.state == kHoReleased) {
      suspending = true;
      IOLockUnlock(deviceGate);
      (void)sm8750power::cancelSystemSleep("PianoDwc3", "controller on loan");
      return sm8750power::kAckNow;
    }
    if (on) suspending = false;
    if (!on && lease.canPoll()) lease.state = parkDevice(device, gadget) ? kHoStarting : kHoUnsafe;
    if (!on && network && lease.state != kHoReleased) pianonet::link(false, 0);
    const bool unsafe = !on && lease.state == kHoUnsafe;
    lease.awake = on;
    activity.kick();
    IOLockUnlock(deviceGate);
    if (unsafe) (void)sm8750power::cancelSystemSleep("PianoDwc3", "gadget halt unconfirmed");
    return sm8750power::kAckNow;
  }

  IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *token) override
  {
    if (!name || (!name->isEqualTo(kDomainFsrFunction) && !name->isEqualTo(kDomainFunction) && !name->isEqualTo(kHandoffFunction)))
      return IOService::callPlatformFunction(name, wait, a, b, c, token);
    if (!deviceGate || !gArgs.handoff) return kIOReturnUnsupported;
    IOLockLock(deviceGate);
    if (__atomic_load_n(&deviceStopping, __ATOMIC_ACQUIRE)) {
      IOLockUnlock(deviceGate);
      return kIOReturnOffline;
    }
    bool ok = false;
    if (name->isEqualTo(kDomainFsrFunction)) {
      if (a && lease.canInspect(token) && domain.borrow() && gIdentityReady) {
        Sm8750AppsSmmuGuard guard(0x55484231u);
        if (guard.held && smmuRd(0x800 + 4 * gIdentity.slot) == (0x80000000u | kUsbStream) &&
            (smmuRd(0xc00 + 4 * gIdentity.slot) & kS2crFields) == gIdentity.bank) {
          *static_cast<uint32_t *>(a) = smmuRd(gIdentity.cb() + kCbFsr);
          ok = true;
        }
      }
    } else if (name->isEqualTo(kDomainFunction)) {
      ok = a && lease.awake && domainInfo(*static_cast<DomainInfo *>(a));
    } else if (b && uintptr_t(a) <= kAskCancel && !(suspending && uintptr_t(a) == kAskRelease)) {
      ok = lease.request(uint32_t(uintptr_t(a)), token, [] {
        DomainInfo info;
        if (!domainInfo(info) || !parkDevice(device, gadget)) return false;
        if (network) pianonet::link(false, 0);
        return true;
      }, takeover);
      *static_cast<uint32_t *>(b) = lease.state;
    }
    IOLockUnlock(deviceGate);
    return ok ? kIOReturnSuccess : kIOReturnNotReady;
  }
};
OSDefineMetaClassAndStructors(PianoDwc3, IOService)
