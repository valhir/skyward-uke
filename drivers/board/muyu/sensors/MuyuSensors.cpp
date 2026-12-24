// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// MuyuSensors: opt-in native IOKit driver for Xiaomi Pad 7 Pro (muyu, SM8635)
// ADSP/SLPI sensor subsystem:
//   - QSH ALS ("ambient_light") auto-brightness feeding native AppleVendor
//     0xFF00 / 0x04 IOHIDEventService for macOS CoreBrightness
//   - QSH IMU accelerometer ("accel") orientation reporting reusing SensorsCore.c
//     integer hysteresis filtering (ready for auto-rotation consumers)
//   - Clean s2idle pause/resume (disables streams & suppresses QRTR TX while sleeping
//     so sensors never keep ADSP awake during deep sleep)
//   - Zero-poll read-only `kern.unixnu_als_diag` telemetry
//
// Architecture note (live-fdt.dts):
//   SM8635 has NO separate slpi_pas remoteproc. Sensors run on adsp_pas@03000000
//   using adspslpi_region@9d400000 (69 MiB) and qcom,fastrpc-adsp-sensors-pdr
//   (compute_cb12, pd-type=2, SIDs 0x1005/0x1045).
//
// Boot arguments:
//   muyu-sensors=0 (default): completely inert — no hardware access, no worker
//                             thread, no QRTR ports, no HID service, zero wakeups.
//                             Only registers read-only `kern.unixnu_als_diag`.
//   muyu-sensors=1:           activates IPCRTR/QRTR sensor ports (ALS + accel),
//                             publishes 0xFF00/0x04 IOHIDEventService, and manages
//                             s2idle pause/resume cleanly.
#include "MuyuAlsHidCore.h"
#include "QcomQshAls.h"
#include "SensorsBoardMuyu.h"
#include "SensorsCore.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <IOKit/hidevent/IOHIDEventService.h>
#pragma clang diagnostic pop
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

#ifdef KERNEL
extern "C" void thread_set_thread_name(thread_t thread, const char *name);
SYSCTL_DECL(_kern);
#endif

// MuyuAdspCore exported sensor transport ABI (declared without including drivers/soc/adsp).
struct MuyuAdspSensorsStatusAbi {
  int32_t enabled;
  int32_t paused;
  int32_t qrtrStage;
  int32_t qrtrStats[16];
  char qrtrText[96];
  uint32_t servlocAnswered;
  int32_t fastrpcStats[16];
  uint16_t fastrpcSidA;
  uint16_t fastrpcSidB;
  uint32_t fastrpcPdType;
};

typedef void (*MuyuAdspQrtrRxFn)(void *context, uint32_t port, uint32_t node, uint32_t from_port,
                                 const uint8_t *data, uint32_t length);
typedef void (*MuyuAdspQrtrSvcFn)(void *context, uint32_t service, uint32_t instance,
                                  uint32_t node, uint32_t port, int added);

extern "C" {
int muyu_adsp_sensors_enabled(void);
int muyu_adsp_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                 MuyuAdspQrtrRxFn receive, void *context);
int muyu_adsp_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                             const uint8_t *data, uint32_t length);
int muyu_adsp_qrtr_find_remote(uint32_t service, uint32_t *node_out, uint32_t *port_out);
void muyu_adsp_qrtr_set_service_hook(MuyuAdspQrtrSvcFn hook, void *context);
void muyu_adsp_sensors_set_power_paused(int paused);
void muyu_adsp_sensors_get_status(MuyuAdspSensorsStatusAbi *out);

// Exported zero-poll telemetry symbols matching UniXNU-sheng 40f37b0.
volatile int32_t native_als_stats[16] = {};
volatile int32_t native_qrtr_stats[16] = {};
char native_qrtr_text[96] = {};
volatile int32_t native_tftp_stats[8] = {};
volatile int32_t native_fastrpc_stats[16] = {};
volatile int32_t native_als_hid_stats[8] = {};
}

// ---- Native macOS 0xFF00 / 0x04 AppleVendor ALS IOHIDEventService ----
class MuyuAlsHidService : public IOHIDEventService {
  OSDeclareDefaultStructors(MuyuAlsHidService)

 public:
  IOWorkLoop *getWorkLoop() const override { return fWorkLoop; }
  bool handleStart(IOService *provider) override;
  void handleStop(IOService *provider) override;
  void free() override;

  OSString *getTransport() override { return fTransport; }
  OSString *getManufacturer() override { return fManufacturer; }
  OSString *getProduct() override { return fProduct; }
  UInt32 getLocationID() override { return 5u; }
  UInt32 getVendorID() override { return 0u; }
  UInt32 getProductID() override { return 0u; }
  UInt32 getPrimaryUsagePage() override { return MUYU_ALS_HID_USAGE_PAGE_APPLE_VENDOR; }
  UInt32 getPrimaryUsage() override { return MUYU_ALS_HID_USAGE_ALS; }
  UInt32 getReportInterval() override;
  IOReturn setSystemProperties(OSDictionary *properties) override;

#ifdef kIOHIDEventTypeAmbientLightSensor
  IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching, IOOptionBits options) override;
  IOHIDEvent *copyMatchingEvent(OSDictionary *matching) override;
#endif

  void onLuxSample(uint32_t mlux);
  void setSuspended(bool suspended);

 private:
  static void timerFired(OSObject *owner, IOTimerEventSource *);
  static uint64_t nowMs();
  void publishContainerID();
  void flushPending();

  IOWorkLoop *fWorkLoop = nullptr;
  IOTimerEventSource *fTimer = nullptr;
  IOLock *fLock = nullptr;
  OSString *fTransport = nullptr;
  OSString *fManufacturer = nullptr;
  OSString *fProduct = nullptr;
  MuyuAlsHidFilter fFilter{};
  uint32_t fPendingMlux = 0u;
  uint32_t fLastLux = 0u;
  bool fPendingValid = false;
  bool fHasSample = false;
};

OSDefineMetaClassAndStructors(MuyuAlsHidService, IOHIDEventService)

uint64_t MuyuAlsHidService::nowMs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}

void MuyuAlsHidService::publishContainerID() {
  uint64_t seed = 0;
  if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
    OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
    if (id && id->getLength() >= sizeof(seed)) {
      memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
    }
    chosen->release();
  }
  char uuid[37];
  muyu_als_format_container_uuid(seed, uuid);
  setProperty("kUSBContainerID", uuid);
}

void MuyuAlsHidService::timerFired(OSObject *owner, IOTimerEventSource *) {
  if (auto *self = OSDynamicCast(MuyuAlsHidService, owner)) self->flushPending();
}

void MuyuAlsHidService::flushPending() {
  if (!fLock) return;
  uint32_t mlux = 0u;
  bool valid = false;
  IOLockLock(fLock);
  if (fPendingValid) {
    mlux = fPendingMlux;
    fPendingValid = false;
    valid = true;
  }
  IOLockUnlock(fLock);
  if (!valid) return;

  const uint32_t lux = muyu_als_mlux_to_lux(mlux);
  const uint64_t ms = nowMs();
  IOLockLock(fLock);
  fLastLux = lux;
  fHasSample = true;
  const bool emit = (muyu_als_hid_filter_accept(&fFilter, lux, ms) != 0);
  IOLockUnlock(fLock);

  __atomic_store_n(&native_als_hid_stats[5], static_cast<int32_t>(lux), __ATOMIC_RELAXED);
  if (!emit) return;

  setProperty("CurrentLux", static_cast<unsigned long long>(lux), 32);
#ifdef kIOHIDEventTypeAmbientLightSensor
  IOHIDEvent *event = IOHIDEvent::ambientLightSensorEvent(
      mach_absolute_time(), lux, 0u, 0u, 0u, 0u, 0u);
  if (event) {
    dispatchEvent(event, 0u);
    event->release();
    __atomic_fetch_add(&native_als_hid_stats[2], 1, __ATOMIC_RELAXED);
  }
#else
  __atomic_fetch_add(&native_als_hid_stats[2], 1, __ATOMIC_RELAXED);
#endif
}

bool MuyuAlsHidService::handleStart(IOService *provider) {
  if (!IOHIDEventService::handleStart(provider)) return false;

  fLock = IOLockAlloc();
  fWorkLoop = IOWorkLoop::workLoop();
  if (!fLock || !fWorkLoop) return false;

  fTimer = IOTimerEventSource::timerEventSource(this, &MuyuAlsHidService::timerFired);
  if (!fTimer || fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) {
    OSSafeReleaseNULL(fTimer);
    return false;
  }

  fTransport = OSString::withCString("ADSP");
  fManufacturer = OSString::withCString("Xiaomi");
  fProduct = OSString::withCString("als");
  if (!fTransport || !fManufacturer || !fProduct) return false;

  muyu_als_hid_filter_init(&fFilter, MUYU_ALS_HID_DEFAULT_INTERVAL_US);

  setProperty("Built-In", true);
  setProperty("HIDServiceSupport", true);
  setProperty("PrimaryUsagePage", static_cast<unsigned long long>(MUYU_ALS_HID_USAGE_PAGE_APPLE_VENDOR), 32);
  setProperty("PrimaryUsage", static_cast<unsigned long long>(MUYU_ALS_HID_USAGE_ALS), 32);
  setProperty("Orientation", 1ULL, 32);
  setProperty("Placement", 1ULL, 32);
  setProperty("ALSSensorType", 0ULL, 32);
  setProperty("ReportInterval", static_cast<unsigned long long>(fFilter.report_interval_us), 32);
  publishContainerID();

  __atomic_store_n(&native_als_hid_stats[6], static_cast<int32_t>(fFilter.report_interval_us), __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_hid_stats[0], 1, __ATOMIC_RELAXED);
  return true;
}

void MuyuAlsHidService::handleStop(IOService *provider) {
  __atomic_store_n(&native_als_hid_stats[0], 0, __ATOMIC_RELAXED);
  if (fTimer) {
    fTimer->cancelTimeout();
    if (fWorkLoop) fWorkLoop->removeEventSource(fTimer);
    OSSafeReleaseNULL(fTimer);
  }
  IOHIDEventService::handleStop(provider);
}

void MuyuAlsHidService::free() {
  if (fTimer) {
    fTimer->cancelTimeout();
    if (fWorkLoop) fWorkLoop->removeEventSource(fTimer);
    OSSafeReleaseNULL(fTimer);
  }
  OSSafeReleaseNULL(fTransport);
  OSSafeReleaseNULL(fManufacturer);
  OSSafeReleaseNULL(fProduct);
  OSSafeReleaseNULL(fWorkLoop);
  if (fLock) {
    IOLockFree(fLock);
    fLock = nullptr;
  }
  IOHIDEventService::free();
}

UInt32 MuyuAlsHidService::getReportInterval() {
  if (!fLock) return MUYU_ALS_HID_DEFAULT_INTERVAL_US;
  IOLockLock(fLock);
  const UInt32 interval = fFilter.report_interval_us;
  IOLockUnlock(fLock);
  return interval;
}

IOReturn MuyuAlsHidService::setSystemProperties(OSDictionary *properties) {
  if (properties && fLock) {
    if (OSNumber *ri = OSDynamicCast(OSNumber, properties->getObject("ReportInterval"))) {
      const uint32_t clamped = muyu_als_clamp_report_interval_us(ri->unsigned32BitValue());
      IOLockLock(fLock);
      muyu_als_hid_filter_set_interval(&fFilter, clamped);
      IOLockUnlock(fLock);
      setProperty("ReportInterval", static_cast<unsigned long long>(clamped), 32);
      __atomic_fetch_add(&native_als_hid_stats[4], 1, __ATOMIC_RELAXED);
      __atomic_store_n(&native_als_hid_stats[6], static_cast<int32_t>(clamped), __ATOMIC_RELAXED);
    }
  }
  return IOHIDEventService::setSystemProperties(properties);
}

#ifdef kIOHIDEventTypeAmbientLightSensor
IOHIDEvent *MuyuAlsHidService::copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) {
  if (type != kIOHIDEventTypeAmbientLightSensor || !fLock) return nullptr;
  IOLockLock(fLock);
  const bool ok = fHasSample;
  const uint32_t lux = fLastLux;
  IOLockUnlock(fLock);
  if (!ok) return nullptr;
  __atomic_fetch_add(&native_als_hid_stats[3], 1, __ATOMIC_RELAXED);
  return IOHIDEvent::ambientLightSensorEvent(mach_absolute_time(), lux, 0u, 0u, 0u, 0u, 0u);
}

IOHIDEvent *MuyuAlsHidService::copyMatchingEvent(OSDictionary *matching) {
  if (matching) {
    if (OSNumber *typeNum = OSDynamicCast(OSNumber, matching->getObject("EventType"))) {
      if (typeNum->unsigned32BitValue() != kIOHIDEventTypeAmbientLightSensor) return nullptr;
    }
  }
  return copyEvent(kIOHIDEventTypeAmbientLightSensor, nullptr, 0u);
}
#endif

void MuyuAlsHidService::onLuxSample(uint32_t mlux) {
  if (!fLock || !fTimer) return;
  IOLockLock(fLock);
  if (fFilter.suspended) {
    IOLockUnlock(fLock);
    return;
  }
  fPendingMlux = mlux;
  fPendingValid = true;
  IOLockUnlock(fLock);
  __atomic_fetch_add(&native_als_hid_stats[1], 1, __ATOMIC_RELAXED);
  fTimer->setTimeoutUS(1);
}

void MuyuAlsHidService::setSuspended(bool suspended) {
  if (!fLock) return;
  IOLockLock(fLock);
  muyu_als_hid_filter_set_suspended(&fFilter, suspended ? 1 : 0);
  if (suspended) fPendingValid = false;
  IOLockUnlock(fLock);
  if (suspended && fTimer) fTimer->cancelTimeout();
}

namespace {

constexpr uint32_t kAlsClientPort = 0x4001u;
constexpr uint32_t kAccelClientPort = 0x4002u;
constexpr const char *kAlsDataType = "ambient_light";
constexpr const char *kAccelDataType = "accel";

static uint32_t bootArgU32(const char *name, uint32_t fallback) {
  uint32_t v = fallback;
  return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : fallback;
}

static bool strEq(const char *a, const char *b) {
  if (!a || !b) return false;
  while (*a && *b) {
    if (*a != *b) return false;
    ++a;
    ++b;
  }
  return *a == *b;
}

static uint64_t nowMsSys() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}

static void syncAdspTelemetry() {
  MuyuAdspSensorsStatusAbi st;
  memset(&st, 0, sizeof(st));
  muyu_adsp_sensors_get_status(&st);
  if (!st.enabled) return;
  for (size_t i = 0; i < 16; ++i) {
    __atomic_store_n(&native_qrtr_stats[i], st.qrtrStats[i], __ATOMIC_RELAXED);
    __atomic_store_n(&native_fastrpc_stats[i], st.fastrpcStats[i], __ATOMIC_RELAXED);
  }
  memcpy(native_qrtr_text, st.qrtrText, sizeof(native_qrtr_text) - 1);
  native_qrtr_text[sizeof(native_qrtr_text) - 1] = '\0';
}

#ifdef KERNEL
static int unixnuAlsDiagSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
  syncAdspTelemetry();

  MuyuAlsDiagSnapshot snap;
  memset(&snap, 0, sizeof(snap));
  for (size_t i = 0; i < 16; ++i) {
    snap.als[i] = __atomic_load_n(&native_als_stats[i], __ATOMIC_RELAXED);
    snap.qrtr[i] = __atomic_load_n(&native_qrtr_stats[i], __ATOMIC_RELAXED);
    snap.fastrpc[i] = __atomic_load_n(&native_fastrpc_stats[i], __ATOMIC_RELAXED);
  }
  for (size_t i = 0; i < 8; ++i) {
    snap.tftp[i] = __atomic_load_n(&native_tftp_stats[i], __ATOMIC_RELAXED);
  }
  memcpy(snap.qrtr_text, native_qrtr_text, sizeof(snap.qrtr_text) - 1);
  snap.qrtr_text[sizeof(snap.qrtr_text) - 1] = '\0';

  char text[1024];
  const size_t len = muyu_als_diag_format(&snap, text, sizeof(text));
  if (!len) return ENOTSUP;
  return SYSCTL_OUT(req, text, len + 1);
}
#endif

}  // namespace

class MuyuSensors : public IOService {
  OSDeclareDefaultStructors(MuyuSensors)

 public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

 private:
  static void workerEntry(void *arg, wait_result_t);
  static void qrtrServiceCb(void *ctx, uint32_t service, uint32_t instance,
                            uint32_t node, uint32_t port, int added);
  static void qrtrAlsRxCb(void *ctx, uint32_t port, uint32_t node, uint32_t from_port,
                          const uint8_t *data, uint32_t length);
  static void qrtrAccelRxCb(void *ctx, uint32_t port, uint32_t node, uint32_t from_port,
                            const uint8_t *data, uint32_t length);

  void worker();
  void finishWorker();
  void registerSysctl();
  void unregisterSysctl();
  bool sendPb(uint32_t fromPort, const uint8_t *pb, size_t pbLen, bool allowWhileSleeping = false);
  void sendSuidLookup(uint32_t fromPort, const char *dataType);
  void sendAlsEnable();
  void sendAccelEnable();
  void sendDisableAll();
  void handleServiceEvent(uint32_t service, uint32_t node, uint32_t port, int added);
  void handleAlsRx(const uint8_t *data, uint32_t length);
  void handleAccelRx(const uint8_t *data, uint32_t length);
  void publishAlsHid();
  void teardownAlsHid();

  IOLock *fLock = nullptr;
  thread_t fWorker = nullptr;
  MuyuAlsHidService *fAlsHid = nullptr;
  bool fWorkerStarted = false;
  bool fWorkerDone = true;
  bool fPmStarted = false;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  uint32_t fMode = 0;

  uint32_t fRemoteNode = 0u;
  uint32_t fRemotePort = 0u;
  uint16_t fTxn = 0u;
  bool fSvcUp = false;
  bool fAlsHasSuid = false;
  bool fAlsEnabled = false;
  bool fAccelHasSuid = false;
  bool fAccelEnabled = false;
  QshSuid fAlsSuid{};
  QshSuid fAccelSuid{};

  MuyuSensorGuard fGuard{};
  MuyuOrientFilter fOrient{};
  MuyuAlsFilter fAls{};
#ifdef KERNEL
  struct sysctl_oid fOidAlsDiag{};
  bool fSysctlRegistered = false;
#endif
};

OSDefineMetaClassAndStructors(MuyuSensors, IOService)

void MuyuSensors::registerSysctl() {
#ifdef KERNEL
  if (fSysctlRegistered) return;
  bzero(&fOidAlsDiag, sizeof(fOidAlsDiag));
  fOidAlsDiag.oid_parent = &sysctl__kern_children;
  fOidAlsDiag.oid_number = OID_AUTO;
  fOidAlsDiag.oid_kind = static_cast<int>(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
  fOidAlsDiag.oid_arg1 = this;
  fOidAlsDiag.oid_name = "unixnu_als_diag";
  fOidAlsDiag.oid_handler = unixnuAlsDiagSysctl;
  fOidAlsDiag.oid_fmt = "A";
  fOidAlsDiag.oid_descr = "Read-only QSH ALS, QRTR, TFTP and FastRPC sensorspd telemetry";
  fOidAlsDiag.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&fOidAlsDiag);
  fSysctlRegistered = true;
#endif
}

void MuyuSensors::unregisterSysctl() {
#ifdef KERNEL
  if (!fSysctlRegistered) return;
  sysctl_unregister_oid(&fOidAlsDiag);
  fSysctlRegistered = false;
#endif
}

bool MuyuSensors::sendPb(uint32_t fromPort, const uint8_t *pb, size_t pbLen, bool allowWhileSleeping) {
  if (!fSvcUp || !pb || !pbLen || pbLen > 360u) return false;
  if (!allowWhileSleeping && __atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) return false;
  uint8_t qmi[384];
  const uint16_t txn = ++fTxn;
  const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof(qmi), txn, pb, static_cast<uint16_t>(pbLen));
  if (!qlen) {
    __atomic_fetch_add(&native_als_stats[15], 1, __ATOMIC_RELAXED);
    return false;
  }
  if (muyu_adsp_qrtr_send_data(fromPort, fRemoteNode, fRemotePort, qmi, static_cast<uint32_t>(qlen)) != 0) {
    __atomic_fetch_add(&native_als_stats[15], 1, __ATOMIC_RELAXED);
    return false;
  }
  __atomic_fetch_add(&native_als_stats[7], 1, __ATOMIC_RELAXED);
  return true;
}

void MuyuSensors::sendSuidLookup(uint32_t fromPort, const char *dataType) {
  uint8_t pb[160];
  const size_t n = qsh_pb_encode_suid_lookup(pb, sizeof(pb), dataType);
  if (!n || !sendPb(fromPort, pb, n)) {
    muyu_guard_result(&fGuard, 0);
    return;
  }
  muyu_guard_result(&fGuard, 1);
  if (fromPort == kAlsClientPort) {
    __atomic_store_n(&native_als_stats[1], 3, __ATOMIC_RELAXED);
  }
}

void MuyuSensors::sendAlsEnable() {
  if (!fSvcUp || !fAlsHasSuid || fAlsEnabled) return;
  uint8_t pb[128];
  const size_t n = qsh_pb_encode_on_change_enable(pb, sizeof(pb), fAlsSuid);
  if (n && sendPb(kAlsClientPort, pb, n)) {
    fAlsEnabled = true;
    __atomic_store_n(&native_als_stats[1], 5, __ATOMIC_RELAXED);
  }
}

void MuyuSensors::sendAccelEnable() {
  if (!fSvcUp || !fAccelHasSuid || fAccelEnabled) return;
  uint8_t pb[128];
  const size_t n = qsh_pb_encode_sensor_cfg(pb, sizeof(pb), fAccelSuid, QSH_ACCEL_5HZ_F32_BITS);
  if (n && sendPb(kAccelClientPort, pb, n)) {
    fAccelEnabled = true;
  }
}

void MuyuSensors::sendDisableAll() {
  uint8_t pb[128];
  if (fSvcUp && fAlsEnabled && fAlsHasSuid) {
    const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), fAlsSuid);
    if (n) (void)sendPb(kAlsClientPort, pb, n, true);
    fAlsEnabled = false;
  }
  if (fSvcUp && fAccelEnabled && fAccelHasSuid) {
    const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), fAccelSuid);
    if (n) (void)sendPb(kAccelClientPort, pb, n, true);
    fAccelEnabled = false;
  }
}

void MuyuSensors::handleServiceEvent(uint32_t service, uint32_t node, uint32_t port, int added) {
  if (service != MUYU_QMI_SVC_SNS_CLIENT || !muyu_guard_allow(&fGuard)) return;
  if (!added) {
    fSvcUp = false;
    fAlsHasSuid = false;
    fAlsEnabled = false;
    fAccelHasSuid = false;
    fAccelEnabled = false;
    __atomic_store_n(&native_als_stats[1], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&native_als_stats[2], -1, __ATOMIC_RELAXED);
    __atomic_store_n(&native_als_stats[3], -1, __ATOMIC_RELAXED);
    setProperty("muyu-sensors-state", "active-awaiting-qrtr");
    return;
  }
  if (fSvcUp && fRemoteNode == node && fRemotePort == port) return;
  fRemoteNode = node;
  fRemotePort = port;
  fSvcUp = true;
  fAlsHasSuid = false;
  fAlsEnabled = false;
  fAccelHasSuid = false;
  fAccelEnabled = false;
  __atomic_store_n(&native_als_stats[1], 2, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[2], static_cast<int32_t>(node), __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[3], static_cast<int32_t>(port), __ATOMIC_RELAXED);
  if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) == 0u) {
    sendSuidLookup(kAlsClientPort, kAlsDataType);
    sendSuidLookup(kAccelClientPort, kAccelDataType);
  }
}

void MuyuSensors::handleAlsRx(const uint8_t *data, uint32_t length) {
  if (!data || !length || data[0] != QSH_QMI_TYPE_IND) return;
  const uint8_t *pb = nullptr;
  size_t pbLen = 0u;
  uint64_t clientId = 0u;
  if (qsh_qmi_extract_ind_pb(data, length, &clientId, &pb, &pbLen) != 0) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }
  __atomic_fetch_add(&native_als_stats[4], 1, __ATOMIC_RELAXED);

  QshEventParsed ev;
  if (qsh_pb_parse_client_event(pb, pbLen, &ev) != 0) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }

  if (ev.has_suid_resp && strEq(ev.suid_data_type, kAlsDataType)) {
    if (ev.found_suid.low != 0u || ev.found_suid.high != 0u) {
      fAlsSuid = ev.found_suid;
      fAlsHasSuid = true;
      __atomic_store_n(&native_als_stats[1], 4, __ATOMIC_RELAXED);
      sendAlsEnable();
    }
    return;
  }

  if (!ev.has_sensor_data || ev.data_count < 1u || !fAlsHasSuid || !qsh_suid_eq(ev.src_suid, fAlsSuid)) {
    return;
  }
  if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) {
    __atomic_fetch_add(&native_als_stats[12], 1, __ATOMIC_RELAXED);
    return;
  }
  uint32_t mlux = 0u;
  if (!qsh_f32_bits_to_millilux(ev.data_bits[0], &mlux)) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }
  __atomic_store_n(&native_als_stats[1], 6, __ATOMIC_RELAXED);
  __atomic_fetch_add(&native_als_stats[6], 1, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[8], static_cast<int32_t>(mlux), __ATOMIC_RELAXED);

  if (muyu_als_update(&fAls, muyu_als_mlux_to_lux(mlux))) {
    setProperty("muyu-sensors-light-target", static_cast<int64_t>(fAls.last_target), 32);
    __atomic_store_n(&native_als_stats[10], fAls.last_target, __ATOMIC_RELAXED);
  }
  if (fAlsHid) {
    fAlsHid->onLuxSample(mlux);
  }
  setProperty("muyu-sensors-state", "streaming");
}

void MuyuSensors::handleAccelRx(const uint8_t *data, uint32_t length) {
  if (!data || !length || data[0] != QSH_QMI_TYPE_IND) return;
  const uint8_t *pb = nullptr;
  size_t pbLen = 0u;
  uint64_t clientId = 0u;
  if (qsh_qmi_extract_ind_pb(data, length, &clientId, &pb, &pbLen) != 0) return;

  QshEventParsed ev;
  if (qsh_pb_parse_client_event(pb, pbLen, &ev) != 0) return;

  if (ev.has_suid_resp && strEq(ev.suid_data_type, kAccelDataType)) {
    if (ev.found_suid.low != 0u || ev.found_suid.high != 0u) {
      fAccelSuid = ev.found_suid;
      fAccelHasSuid = true;
      sendAccelEnable();
    }
    return;
  }

  if (!ev.has_sensor_data || ev.data_count < 3u || !fAccelHasSuid || !qsh_suid_eq(ev.src_suid, fAccelSuid)) {
    return;
  }
  if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) return;

  int32_t ax = 0, ay = 0, az = 0;
  if (!qsh_f32_bits_to_mg(ev.data_bits[0], &ax) ||
      !qsh_f32_bits_to_mg(ev.data_bits[1], &ay) ||
      !qsh_f32_bits_to_mg(ev.data_bits[2], &az)) {
    return;
  }
  if (muyu_orient_update(&fOrient, ax, ay, az, nowMsSys(), 0)) {
    setProperty("muyu-sensors-edge", muyu_orient_name(fOrient.current));
    setProperty("muyu-sensors-orient", static_cast<unsigned long long>(fOrient.current), 32);
  }
  char mgBuf[48];
  snprintf(mgBuf, sizeof(mgBuf), "%d,%d,%d", ax, ay, az);
  setProperty("muyu-sensors-accel-mg", mgBuf);
}

void MuyuSensors::qrtrServiceCb(void *ctx, uint32_t service, uint32_t,
                                uint32_t node, uint32_t port, int added) {
  if (ctx) static_cast<MuyuSensors *>(ctx)->handleServiceEvent(service, node, port, added);
}

void MuyuSensors::qrtrAlsRxCb(void *ctx, uint32_t, uint32_t, uint32_t,
                              const uint8_t *data, uint32_t length) {
  if (ctx) static_cast<MuyuSensors *>(ctx)->handleAlsRx(data, length);
}

void MuyuSensors::qrtrAccelRxCb(void *ctx, uint32_t, uint32_t, uint32_t,
                                const uint8_t *data, uint32_t length) {
  if (ctx) static_cast<MuyuSensors *>(ctx)->handleAccelRx(data, length);
}

void MuyuSensors::publishAlsHid() {
  if (fAlsHid) return;
  auto *svc = new MuyuAlsHidService;
  if (!svc) return;
  if (!svc->init(nullptr)) {
    svc->release();
    return;
  }
  if (!svc->attach(this)) {
    svc->release();
    return;
  }
  if (!svc->start(this)) {
    svc->detach(this);
    svc->release();
    return;
  }
  svc->registerService();
  fAlsHid = svc;
}

void MuyuSensors::teardownAlsHid() {
  if (!fAlsHid) return;
  fAlsHid->setSuspended(true);
  fAlsHid->stop(this);
  fAlsHid->detach(this);
  fAlsHid->release();
  fAlsHid = nullptr;
}

bool MuyuSensors::start(IOService *provider) {
  if (!IOService::start(provider)) return false;

  fLock = IOLockAlloc();
  if (!fLock) {
    IOLog("MuyuSensors: IOLockAlloc failed; failing closed\n");
    return false;
  }

  fMode = bootArgU32("muyu-sensors", 0);
  __atomic_store_n(&native_als_stats[0], static_cast<int32_t>(fMode), __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[2], -1, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[3], -1, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[14], 1, __ATOMIC_RELAXED);
  __atomic_store_n(&native_fastrpc_stats[2], 12, __ATOMIC_RELAXED);  // compute_cb12
  __atomic_store_n(&native_fastrpc_stats[15], 1, __ATOMIC_RELAXED);  // ro=1

  registerSysctl();

  muyu_guard_init(&fGuard, 3u);
  muyu_orient_init(&fOrient, 350u);
  muyu_als_init(&fAls);

  setProperty("muyu-sensors-edge", muyu_orient_name(fOrient.current));
  setProperty("muyu-sensors-orient", static_cast<unsigned long long>(fOrient.current), 32);
  setProperty("muyu-sensors-light-target", static_cast<int64_t>(fAls.last_target), 32);

  if (fMode == 0) {
    // Opt-in default: completely inert, zero threads, zero QRTR ports, zero HID service, zero wakeups.
    setProperty("muyu-sensors-state", "disabled");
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
    IOLog("MuyuSensors: failed to start worker thread; failing closed\n");
    muyu_als_latch_fault(&fAls);
    setProperty("muyu-sensors-state", "fault-closed");
    registerService();
    return true;  // Never block boot.
  }
  fWorker = th;
  registerService();
  return true;
}

void MuyuSensors::stop(IOService *provider) {
  __atomic_store_n(&fQuit, 1u, __ATOMIC_RELEASE);
  if (fLock) {
    IOLockLock(fLock);
    while (fWorkerStarted && !fWorkerDone) {
      IOLockSleep(fLock, &fWorkerDone, THREAD_UNINT);
    }
    IOLockUnlock(fLock);
  }
  if (fWorker) {
    thread_deallocate(fWorker);
    fWorker = nullptr;
  }
  if (fMode != 0) {
    muyu_adsp_qrtr_set_service_hook(nullptr, nullptr);
    sendDisableAll();
    muyu_adsp_sensors_set_power_paused(1);
    teardownAlsHid();
  }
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

IOReturn MuyuSensors::setPowerState(unsigned long powerStateOrdinal, IOService *) {
  const bool sleeping = (powerStateOrdinal == 0);
  const bool wasSleeping = (__atomic_exchange_n(&fSleeping, sleeping ? 1u : 0u, __ATOMIC_ACQ_REL) != 0u);
  if (fMode == 0 || sleeping == wasSleeping) return kIOPMAckImplied;

  __atomic_store_n(&native_als_stats[14], sleeping ? 0 : 1, __ATOMIC_RELAXED);
  if (sleeping) {
    sendDisableAll();
    if (fAlsHid) fAlsHid->setSuspended(true);
    muyu_adsp_sensors_set_power_paused(1);
    setProperty("muyu-sensors-state", "suspended");
  } else {
    muyu_adsp_sensors_set_power_paused(0);
    if (fAlsHid) fAlsHid->setSuspended(false);
    if (fSvcUp) {
      if (fAlsHasSuid) sendAlsEnable();
      else sendSuidLookup(kAlsClientPort, kAlsDataType);
      if (fAccelHasSuid) sendAccelEnable();
      else sendSuidLookup(kAccelClientPort, kAccelDataType);
      setProperty("muyu-sensors-state", "active-awaiting-qrtr");
    }
  }
  // Never block s2idle.
  return kIOPMAckImplied;
}

void MuyuSensors::finishWorker() {
  if (fLock) {
    IOLockLock(fLock);
    fWorkerDone = true;
    IOLockWakeup(fLock, &fWorkerDone, false);
    IOLockUnlock(fLock);
  }
}

void MuyuSensors::workerEntry(void *arg, wait_result_t) {
  auto *self = static_cast<MuyuSensors *>(arg);
  self->worker();
  self->finishWorker();
}

void MuyuSensors::worker() {
#ifdef KERNEL
  thread_set_thread_name(current_thread(), "muyu-sensors");
#endif
  if (!muyu_guard_allow(&fGuard)) {
    setProperty("muyu-sensors-state", "guard-tripped");
    return;
  }

  publishAlsHid();

  if (!muyu_adsp_sensors_enabled()) {
    __atomic_store_n(&native_als_stats[1], 0, __ATOMIC_RELAXED);
    setProperty("muyu-sensors-state", "awaiting-adsp-transport");
    IOLog("MuyuSensors: mode=%u armed, waiting for MuyuAdspCore muyu-sensors=1 transport\n", fMode);
    return;
  }

  const int rcAls = muyu_adsp_qrtr_register_port(0u, 0u, kAlsClientPort, qrtrAlsRxCb, this);
  const int rcAcc = muyu_adsp_qrtr_register_port(0u, 0u, kAccelClientPort, qrtrAccelRxCb, this);
  if (rcAls != 0 || rcAcc != 0) {
    muyu_guard_result(&fGuard, 0);
    __atomic_store_n(&native_als_stats[1], -1, __ATOMIC_RELAXED);
    setProperty("muyu-sensors-state", "fault-closed");
    IOLog("MuyuSensors: QRTR port registration failed (als=%d accel=%d)\n", rcAls, rcAcc);
    return;
  }

  __atomic_store_n(&native_als_stats[1], 1, __ATOMIC_RELAXED);
  setProperty("muyu-sensors-state", "active-awaiting-qrtr");
  muyu_adsp_qrtr_set_service_hook(qrtrServiceCb, this);

  uint32_t node = 0u, port = 0u;
  if (muyu_adsp_qrtr_find_remote(MUYU_QMI_SVC_SNS_CLIENT, &node, &port) == 0) {
    handleServiceEvent(MUYU_QMI_SVC_SNS_CLIENT, node, port, 1);
  }

  IOLog("MuyuSensors: mode=%u active (ALS 0xFF00/0x04 HID=%d, IMU accel port=0x%x, cb12 pd=%u sid=0x%x/0x%x)\n",
        fMode, fAlsHid ? 1 : 0, kAccelClientPort,
        MUYU_SENSORS_PD_TYPE, MUYU_SENSORS_SMMU_SID_A, MUYU_SENSORS_SMMU_SID_B);
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}
