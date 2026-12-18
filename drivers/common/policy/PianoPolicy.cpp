// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoPolicy: short-press Power key coordinator for Xiaomi Pad 7 Pro (muyu) on macOS 27.3.
// Connects PianoInput ("piano-policy-power-key"), NativeGopDisplay (piano-display-power via PianoDisplayFollow),
// MuyuBacklight ("ErhaiBacklight" / "ErhaiBacklightBlank"), MuyuTouch ("MuyuTouchHID" / "MuyuTouchBlank"),
// IOPMPowerSource, and IOPMrootDomain without link dependencies on any other kext.
//
// Boot arguments (default: piano-policy=2 acting; set piano-policy=0 to disable, 1 for decisions only):
//   piano-policy=0           disabled (probe returns nullptr)
//   piano-policy=1           decisions logged only (platform functions return kIOReturnUnsupported)
//   piano-policy=2           acting: routes short-press Power to sleep / wake / backlight+touch blank toggle (default)
//   piano-policy-powerkey=0  leave power key to macOS (default 1)
//   piano-policy-blank=0     disable backlight+touch blanking fallback when system sleep is off (default 1)
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <LogLine.h>
#include <PianoDisplayFollow.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "Policy.h"

using namespace pianopolicy;

static_assert(kErrPerm == EPERM && kErrNoEnt == ENOENT, "Policy.h errno values");
static_assert(kSleepNow == kIOPMSleepNow, "Policy.h IOPM sleep message value");

extern "C" {
int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
volatile int32_t piano_policy_stage = 0;
}

namespace {

struct Args {
  uint32_t level;
  uint32_t powerKey;
  uint32_t blankOnNoSleep;
  uint32_t sleep;
  uint32_t sleepWake;
};
Args gArgs;

uint32_t bootArg(const char *name, uint32_t fallback)
{
  uint32_t v = fallback;
  if (!PE_parse_boot_argn(name, &v, sizeof(v))) v = fallback;
  return v;
}

void readArgs()
{
  const uint32_t rawLevel = bootArg("piano-policy", 2u);
  gArgs.level = rawLevel > 2u ? 2u : rawLevel;
  gArgs.powerKey = bootArg("piano-policy-powerkey", 1u) != 0u ? 1u : 0u;
  gArgs.blankOnNoSleep = bootArg("piano-policy-blank", 1u) != 0u ? 1u : 0u;
  gArgs.sleep = bootArg("piano-sleep", 0u);
  gArgs.sleepWake = bootArg("piano-sleep-wake", kWakePowerKey);
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("PianoPolicy: ", fmt, ap);
  va_end(ap);
}

bool logged(uint32_t n) { return n <= 64u || (n % 16u) == 0u; }

IOService *copyByClass(const char *name)
{
  OSDictionary *match = IOService::serviceMatching(name);
  if (!match) return nullptr;
  IOService *s = IOService::copyMatchingService(match);
  match->release();
  return s;
}

int numberProperty(IOService *s, const char *key)
{
  if (!s) return -1;
  OSObject *o = s->copyProperty(key);
  int r = -1;
  if (OSNumber *n = OSDynamicCast(OSNumber, o)) r = int(n->unsigned32BitValue());
  else if (OSBoolean *b = OSDynamicCast(OSBoolean, o)) r = b->isTrue() ? 1 : 0;
  OSSafeReleaseNULL(o);
  return r;
}

IOLock *gStatusLock = nullptr;
char gStatus[512] = "starting\n";
struct sysctl_oid gOidStatus;

int sysctlStatus(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  char buf[sizeof(gStatus)];
  IOLockLock(gStatusLock);
  strlcpy(buf, gStatus, sizeof(buf));
  IOLockUnlock(gStatusLock);
  return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

}  // namespace

SYSCTL_DECL(_machdep);

namespace {

void fillOid(struct sysctl_oid &o, const char *name, int kind,
             int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *),
             const char *fmt, const char *descr)
{
  o.oid_parent = &sysctl__machdep_children;
  o.oid_number = OID_AUTO;
  o.oid_kind = kind | CTLFLAG_OID2;
  o.oid_arg1 = nullptr;
  o.oid_arg2 = 0;
  o.oid_name = name;
  o.oid_handler = handler;
  o.oid_fmt = fmt;
  o.oid_descr = descr;
  o.oid_version = SYSCTL_OID_VERSION;
  o.oid_refcnt = 0;
}

}  // namespace

class PianoPolicy : public IOService {
  OSDeclareDefaultStructors(PianoPolicy)

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  void free() override;
  using IOService::callPlatformFunction;
  IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                void *param3, void *param4) override;

 private:
  static void onDisplayChange(void *ctx, int state);
  static void refreshCall(thread_call_param_t self, thread_call_param_t);
  static bool powerPublished(void *target, void *ref, IOService *service, IONotifier *notifier);
  static IOReturn powerInterest(void *target, void *ref, UInt32 type, IOService *provider, void *arg, vm_size_t size);
  static IOReturn rootInterest(void *target, void *ref, UInt32 type, IOService *provider, void *arg, vm_size_t size);

  Inputs gather() const;
  IOReturn callDriver(const char *serviceClass, const char *fn, uint32_t value, bool sync);
  void refreshState();

  Config fConfig{};
  Engine fEngine{Config()};
  pianodisplay::Follow fDisplay;
  thread_call_t fRefreshCall = nullptr;
  IONotifier *fPowerMatch = nullptr;
  IONotifier *fPowerInterest = nullptr;
  IONotifier *fRootInterest = nullptr;
  IOService *fPowerSource = nullptr;
  bool fSleepOn = false;
  uint32_t fWakeMask = 0u;
  uint32_t fBlanked = 0u;
  uint32_t fStopped = 0u;
  bool fSysctlRegistered = false;
  uint32_t fKeys = 0u;
  uint32_t fBlanks = 0u;
  uint32_t fWakes = 0u;
  uint32_t fSleeps = 0u;
  uint32_t fDisplayChanges = 0u;
};

OSDefineMetaClassAndStructors(PianoPolicy, IOService)

IOService *PianoPolicy::probe(IOService *provider, SInt32 *score)
{
  readArgs();
  if (!gArgs.level || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

void PianoPolicy::onDisplayChange(void *ctx, int)
{
  auto *self = static_cast<PianoPolicy *>(ctx);
  if (__atomic_load_n(&self->fStopped, __ATOMIC_ACQUIRE) != 0u) return;
  __atomic_store_n(&self->fBlanked, 0u, __ATOMIC_RELEASE);
  __atomic_add_fetch(&self->fDisplayChanges, 1u, __ATOMIC_ACQ_REL);
  if (self->fRefreshCall) thread_call_enter(self->fRefreshCall);
}

void PianoPolicy::refreshCall(thread_call_param_t self, thread_call_param_t)
{
  auto *p = static_cast<PianoPolicy *>(self);
  if (__atomic_load_n(&p->fStopped, __ATOMIC_ACQUIRE) != 0u) return;
  p->refreshState();
}

bool PianoPolicy::powerPublished(void *target, void *, IOService *service, IONotifier *)
{
  auto *self = static_cast<PianoPolicy *>(target);
  if (!service || !gStatusLock) return true;
  IOLockLock(gStatusLock);
  if (__atomic_load_n(&self->fStopped, __ATOMIC_ACQUIRE) != 0u ||
      __atomic_load_n(&self->fPowerSource, __ATOMIC_ACQUIRE) != nullptr) {
    IOLockUnlock(gStatusLock);
    return true;
  }
  service->retain();
  __atomic_store_n(&self->fPowerSource, service, __ATOMIC_RELEASE);
  self->fPowerInterest = service->registerInterest(gIOGeneralInterest, &PianoPolicy::powerInterest, self, nullptr);
  IOLockUnlock(gStatusLock);
  note("watching %s (power source)", service->getMetaClass()->getClassName());
  if (self->fRefreshCall && __atomic_load_n(&self->fStopped, __ATOMIC_ACQUIRE) == 0u)
    thread_call_enter(self->fRefreshCall);
  return true;
}

IOReturn PianoPolicy::powerInterest(void *target, void *, UInt32 type, IOService *, void *, vm_size_t)
{
  auto *self = static_cast<PianoPolicy *>(target);
  if (__atomic_load_n(&self->fStopped, __ATOMIC_ACQUIRE) != 0u) return kIOReturnUnsupported;
  if (type == kIOPMMessageBatteryStatusHasChanged) {
    if (self->fRefreshCall) thread_call_enter(self->fRefreshCall);
    return kIOReturnSuccess;
  }
  return kIOReturnUnsupported;
}

IOReturn PianoPolicy::rootInterest(void *target, void *, UInt32 type, IOService *, void *, vm_size_t)
{
  auto *self = static_cast<PianoPolicy *>(target);
  if (__atomic_load_n(&self->fStopped, __ATOMIC_ACQUIRE) != 0u) return kIOReturnUnsupported;
  if (type == kIOMessageSystemHasPoweredOn) {
    __atomic_store_n(&self->fBlanked, 0u, __ATOMIC_RELEASE);
    if (self->fRefreshCall) thread_call_enter(self->fRefreshCall);
    return kIOReturnSuccess;
  }
  return kIOReturnUnsupported;
}

Inputs PianoPolicy::gather() const
{
  Inputs in;
  const int disp = fDisplay.state();
  in.screen = disp < 0 ? Screen::unknown : disp ? Screen::on : Screen::off;
  IOLockLock(gStatusLock);
  IOService *ps = __atomic_load_n(&fPowerSource, __ATOMIC_ACQUIRE);
  if (ps) ps->retain();
  IOLockUnlock(gStatusLock);
  const int ext = numberProperty(ps, "ExternalConnected");
  OSSafeReleaseNULL(ps);
  in.power = ext < 0 ? Power::unknown : ext ? Power::external : Power::battery;
  in.sleepOn = fSleepOn;
  in.wakeMask = fWakeMask;
  in.blanked = __atomic_load_n(&fBlanked, __ATOMIC_ACQUIRE) != 0u;
  return in;
}

IOReturn PianoPolicy::callDriver(const char *serviceClass, const char *fn, uint32_t value, bool sync)
{
  IOService *s = copyByClass(serviceClass);
  if (!s) return kIOReturnNotFound;
  const IOReturn r = s->callPlatformFunction(fn, false, reinterpret_cast<void *>(uintptr_t(value)),
                                             nullptr, nullptr, sync ? this : nullptr);
  s->release();
  return r;
}

void PianoPolicy::refreshState()
{
  const Inputs in = gather();
  setProperty("piano-policy-blanked", in.blanked ? 1u : 0u, 32);
  (void)callDriver("MuyuThermal", "muyu-thermal-blank", in.blanked ? 1u : 0u, false);
  setProperty("piano-policy-keys", __atomic_load_n(&fKeys, __ATOMIC_ACQUIRE), 32);
  IOLockLock(gStatusLock);
  snprintf(gStatus, sizeof(gStatus),
           "level %u (%s); display %s; %s; sleep %s (wake mask %#x); blanked %u; "
           "keys %u (blanks %u, wakes %u, sleeps %u); dispChanges %u\n",
           gArgs.level, fConfig.act ? "acting" : "decisions only", screenName(in.screen), powerName(in.power),
           in.sleepOn ? "on" : "off", in.wakeMask, in.blanked ? 1u : 0u,
           __atomic_load_n(&fKeys, __ATOMIC_ACQUIRE), __atomic_load_n(&fBlanks, __ATOMIC_ACQUIRE),
           __atomic_load_n(&fWakes, __ATOMIC_ACQUIRE), __atomic_load_n(&fSleeps, __ATOMIC_ACQUIRE),
           __atomic_load_n(&fDisplayChanges, __ATOMIC_ACQUIRE));
  IOLockUnlock(gStatusLock);
}

bool PianoPolicy::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  gStatusLock = IOLockAlloc();
  fRefreshCall = thread_call_allocate_with_options(refreshCall, this, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
  if (!gStatusLock || !fRefreshCall) {
    note("FAILED: could not allocate lock or thread_call");
    return false;
  }

  fConfig.act = gArgs.level >= 2u;
  fConfig.powerKey = gArgs.powerKey != 0u;
  fConfig.blankOnNoSleep = gArgs.blankOnNoSleep != 0u;
  fEngine = Engine(fConfig);

  char sleep[640] = {};
  size_t len = sizeof(sleep) - 1u;
  const int err = kernel_sysctlbyname("machdep.piano_sleep", sleep, &len, nullptr, 0u);
  const SleepSource src = resolveSleep(err, sleep, gArgs.sleep, gArgs.sleepWake, &fSleepOn, &fWakeMask);

  (void)fDisplay.start(&PianoPolicy::onDisplayChange, this);
  if (OSDictionary *match = IOService::serviceMatching("IOPMPowerSource")) {
    fPowerMatch = IOService::addMatchingNotification(gIOPublishNotification, match, &PianoPolicy::powerPublished, this, nullptr);
    match->release();
  }
  if (IOPMrootDomain *root = getPMRootDomain()) {
    fRootInterest = root->registerInterest(gIOGeneralInterest, &PianoPolicy::rootInterest, this, nullptr);
  }

  fillOid(gOidStatus, "piano_policy", CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, sysctlStatus, "A",
          "PianoPolicy: short-press power key, display blank, and sleep status");
  sysctl_register_oid(&gOidStatus);
  fSysctlRegistered = true;

  setProperty("piano-policy", gArgs.level, 32);
  setProperty("piano-policy-powerkey", fConfig.powerKey ? 1u : 0u, 32);
  refreshState();
  registerService();
  piano_policy_stage = 2;

  note("start: piano-policy=%u (%s), powerKey=%u, blankOnNoSleep=%u, sleep=%s (src=%u, err=%d, wake=%#x)",
       gArgs.level, fConfig.act ? "acting" : "decisions only", unsigned(fConfig.powerKey),
       unsigned(fConfig.blankOnNoSleep), fSleepOn ? "on" : "off", unsigned(src), err, fWakeMask);
  return true;
}

IOReturn PianoPolicy::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                           void *param3, void *param4)
{
  if (functionName && functionName->isEqualTo("piano-policy-power-key")) {
    if (__atomic_load_n(&fStopped, __ATOMIC_ACQUIRE) != 0u) return kIOReturnUnsupported;
    const Inputs in = gather();
    Actions out;
    const char *why = "";
    const uint32_t held = uint32_t(uintptr_t(param1));
    const Key k = fEngine.powerKey(in, held, out, &why);
    const uint32_t n = __atomic_add_fetch(&fKeys, 1u, __ATOMIC_ACQ_REL);

    if (k == Key::passThrough) {
      if (logged(n)) {
        note("power key: short/long (%u ms), display %s -> %s (%s)", held, screenName(in.screen), keyName(k), why);
      }
      refreshState();
      return kIOReturnUnsupported;
    }

    if (k == Key::blankDisplay) {
      const IOReturn bl = callDriver("ErhaiBacklight", "ErhaiBacklightBlank", 1u, true);
      if (bl != kIOReturnSuccess) {
        note("power key (%u ms): ErhaiBacklightBlank(1) failed (%#x); falling back to macOS power key", held, bl);
        refreshState();
        return kIOReturnUnsupported;
      }
      __atomic_store_n(&fBlanked, 1u, __ATOMIC_RELEASE);
      __atomic_add_fetch(&fBlanks, 1u, __ATOMIC_ACQ_REL);
      const IOReturn tch = callDriver("MuyuTouchHID", "MuyuTouchBlank", 1u, false);
      if (logged(n)) {
        note("power key (%u ms): blankDisplay (backlight=0, touch=%#x)", held, tch);
      }
      refreshState();
      return kIOReturnSuccess;
    }

    if (k == Key::unblankDisplay || k == Key::wakeDisplay) {
      __atomic_store_n(&fBlanked, 0u, __ATOMIC_RELEASE);
      __atomic_add_fetch(&fWakes, 1u, __ATOMIC_ACQ_REL);
      for (unsigned i = 0u; i < out.n; ++i) {
        const pianopolicy::Action &x = out.a[i];
        if (x.kind == Kind::backlightBlank) (void)callDriver("ErhaiBacklight", "ErhaiBacklightBlank", x.value, false);
        else if (x.kind == Kind::touchBlank) (void)callDriver("MuyuTouchHID", "MuyuTouchBlank", x.value, false);
        else if (x.kind == Kind::userActive) {
          if (IOPMrootDomain *root = getPMRootDomain()) root->requestUserActive(this, x.why);
        }
      }
      if (logged(n)) {
        note("power key (%u ms): %s (%s)", held, keyName(k), why);
      }
      refreshState();
      return kIOReturnSuccess;
    }

    if (k == Key::sleep) {
      __atomic_add_fetch(&fSleeps, 1u, __ATOMIC_ACQ_REL);
      if (IOPMrootDomain *root = getPMRootDomain()) root->receivePowerNotification(kIOPMSleepNow);
      if (logged(n)) {
        note("power key (%u ms): kIOPMSleepNow (%s)", held, why);
      }
      refreshState();
      return kIOReturnSuccess;
    }
  }
  return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

void PianoPolicy::stop(IOService *provider)
{
  __atomic_store_n(&fStopped, 1u, __ATOMIC_RELEASE);
  fDisplay.stop();
  if (fSysctlRegistered) {
    sysctl_unregister_oid(&gOidStatus);
    fSysctlRegistered = false;
  }
  if (fPowerMatch) {
    fPowerMatch->remove();
    fPowerMatch = nullptr;
  }
  if (fPowerInterest) {
    fPowerInterest->remove();
    fPowerInterest = nullptr;
  }
  if (fRootInterest) {
    fRootInterest->remove();
    fRootInterest = nullptr;
  }
  if (fRefreshCall) {
    thread_call_cancel_wait(fRefreshCall);
  }
  if (gStatusLock) IOLockLock(gStatusLock);
  IOService *ps = __atomic_exchange_n(&fPowerSource, nullptr, __ATOMIC_ACQ_REL);
  if (gStatusLock) IOLockUnlock(gStatusLock);
  OSSafeReleaseNULL(ps);
  IOService::stop(provider);
}

void PianoPolicy::free()
{
  if (fRefreshCall) {
    thread_call_free(fRefreshCall);
    fRefreshCall = nullptr;
  }
  if (gStatusLock) {
    IOLockFree(gStatusLock);
    gStatusLock = nullptr;
  }
  IOService::free();
}
