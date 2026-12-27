// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// MuyuSensors: opt-in native IOKit driver for Xiaomi Pad 7 Pro (muyu, SM8635)
// ADSP/SLPI sensor subsystem:
//   - QSH ALS ("ambient_light") auto-brightness feeding native AppleVendor
//     0xFF00 / 0x04 IOHIDEventService for macOS CoreBrightness with full
//     IOHIDEvent::ambientLightSensorEvent dispatch (ALSSensorType=8,
//     SensorLocation=0x0101, ch0=raw_adc, 100/99/250 ms integration times,
//     32-bit HBM lux, and wake replay).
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
//   muyu-sensors=0: completely inert — no hardware access, no worker
//                   thread, no QRTR ports, no HID service, zero wakeups.
//                   Only registers read-only `kern.unixnu_als_diag`.
//                   (Default 0 on 4K builds; 1 on mixed16k builds via MUYU_SENSORS_DEFAULT.)
//   muyu-sensors=1: activates IPCRTR/QRTR sensor ports (ALS + accel),
//                   publishes 0xFF00/0x04 IOHIDEventService, and manages
//                   s2idle pause/resume cleanly.
#ifndef MUYU_SENSORS_DEFAULT
#define MUYU_SENSORS_DEFAULT 0
#endif
#include "MuyuAlsHidCore.h"
#include "QcomQshAls.h"
#include "SensorsBoardMuyu.h"
#include "SensorsCore.h"

#ifdef MUYU_ALS_STUB_NO_EVENT
#error "MUYU_ALS_STUB_NO_EVENT is forbidden; MuyuAlsHidService requires real IOHIDEvent dispatch"
#endif

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/hid/IOHIDEvent.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <IOKit/hidevent/IOHIDEventService.h>
#pragma clang diagnostic pop
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

#ifndef _IOKIT_HID_IOHIDEVENT_H
#error "drivers/board/muyu/sensors/IOKit/hid/IOHIDEvent.h must supply real IOHIDEvent"
#endif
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
  char fastrpcNote[80];
  char fastrpcPack[128];
  char fastrpcLastLine[160];
  char fastrpcLog[1024];
};

typedef void (*MuyuAdspQrtrRxFn)(void *context, uint32_t port, uint32_t node, uint32_t from_port,
                                 const uint8_t *data, uint32_t length);
typedef void (*MuyuAdspQrtrSvcFn)(void *context, uint32_t service, uint32_t instance,
                                  uint32_t node, uint32_t port, int added);

extern "C" {
int muyu_adsp_sensors_enabled(void);
int muyu_adsp_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                 MuyuAdspQrtrRxFn receive, void *context);
int muyu_adsp_qrtr_unregister_port(uint32_t port);
int muyu_adsp_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                             const uint8_t *data, uint32_t length);
int muyu_adsp_qrtr_find_remote(uint32_t service, uint32_t *node_out, uint32_t *port_out);
void muyu_adsp_qrtr_set_service_hook(MuyuAdspQrtrSvcFn hook, void *context);
void muyu_adsp_sensors_set_power_paused(int paused);
void muyu_adsp_sensors_get_status(MuyuAdspSensorsStatusAbi *out);
int muyu_adsp_fastrpc_step(int step);

// Exported zero-poll telemetry symbols matching UniXNU-sheng 40f37b0.
volatile int32_t native_als_stats[16] = {};
volatile int32_t native_qrtr_stats[16] = {};
char native_qrtr_text[96] = {};
volatile int32_t native_tftp_stats[8] = {};
volatile int32_t native_fastrpc_stats[16] = {};
// [0] stage, [1] reports_in, [2] events_dispatched (live IOHIDEvent), [3] copy_events,
// [4] report_interval_sets, [5] last_lux, [6] report_interval_us, [7] wake_replays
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

  IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching, IOOptionBits options) override;
  IOHIDEvent *copyMatchingEvent(OSDictionary *matching) override;

  void onAlsSample(uint32_t lux, uint32_t rawAdc, bool forceReplay = false);
  void replayOnWake();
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
  uint32_t fPendingLux = 0u;
  uint32_t fPendingRawAdc = 0u;
  uint32_t fLastLux = 0u;
  uint32_t fLastRawAdc = 0u;
  MuyuAlsChannels fLastCh{};
  bool fPendingValid = false;
  bool fPendingForceReplay = false;
  bool fHasSample = false;
  uint32_t fEventsDispatched = 0u;
  uint32_t fCopyEventCount = 0u;
  uint32_t fCopyMatchingEventCount = 0u;
  uint32_t fReportIntervalSetCount = 0u;
  uint32_t fWakeReplayCount = 0u;
};

OSDefineMetaClassAndStructors(MuyuAlsHidService, IOHIDEventService)

uint64_t MuyuAlsHidService::nowMs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}

void MuyuAlsHidService::publishContainerID() {
  // Prefer pairing with the built-in NativeGopDisplay IOMFBUUID (skipping fake external displays).
  bool paired = false;
  if (OSDictionary *match = IOService::serviceMatching("NativeGopDisplay")) {
    if (OSIterator *it = IOService::getMatchingServices(match)) {
      while (OSObject *obj = it->getNextObject()) {
        IOService *disp = OSDynamicCast(IOService, obj);
        if (!disp) continue;
        OSObject *fake = disp->copyProperty("piano-dp-fake");
        const bool isFake = (fake == kOSBooleanTrue);
        OSSafeReleaseNULL(fake);
        if (isFake) continue;
        OSObject *prop = disp->copyProperty("IOMFBUUID");
        if (OSString *uuid = OSDynamicCast(OSString, prop)) {
          if (uuid->getLength() > 0u) {
            setProperty("kUSBContainerID", uuid);
            paired = true;
          }
        }
        OSSafeReleaseNULL(prop);
        if (paired) break;
      }
      it->release();
    }
    match->release();
  }
  if (paired) return;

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
  uint32_t lux = 0u;
  uint32_t rawAdc = 0u;
  bool valid = false;
  bool forceReplay = false;
  IOLockLock(fLock);
  if (fPendingValid) {
    lux = fPendingLux;
    rawAdc = fPendingRawAdc;
    forceReplay = fPendingForceReplay;
    fPendingValid = false;
    fPendingForceReplay = false;
    valid = true;
  }
  IOLockUnlock(fLock);
  if (!valid) return;

  lux = muyu_als_clamp_value(lux);
  rawAdc = muyu_als_clamp_value(rawAdc);
  MuyuAlsChannels ch{};
  muyu_als_derive_channels(lux, rawAdc, &ch);
  const uint64_t ms = nowMs();
  IOLockLock(fLock);
  fLastLux = lux;
  fLastRawAdc = rawAdc;
  fLastCh = ch;
  fHasSample = true;
  const bool emit = (muyu_als_hid_filter_accept_ex(&fFilter, lux, ms, forceReplay ? 1 : 0) != 0);
  IOLockUnlock(fLock);

  __atomic_store_n(&native_als_hid_stats[5], static_cast<int32_t>(lux), __ATOMIC_RELAXED);
  if (!emit) return;

  setProperty("CurrentLux", static_cast<unsigned long long>(lux), 32);
  setProperty("CurrentLuxValue", static_cast<unsigned long long>(lux), 32);
  setProperty("RawAdc", static_cast<unsigned long long>(rawAdc), 32);
  IOHIDEvent *event = IOHIDEvent::ambientLightSensorEvent(
      mach_absolute_time(), lux, ch.ch0, ch.ch1, ch.ch2, ch.ch3, 0u);
  if (event) {
    dispatchEvent(event, 0u);
    event->release();
    const uint32_t dispatched = __atomic_add_fetch(&fEventsDispatched, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&native_als_hid_stats[2], 1, __ATOMIC_RELAXED);
    setProperty("EventsDispatched", static_cast<unsigned long long>(dispatched), 32);
    if (forceReplay) {
      const uint32_t replays = __atomic_add_fetch(&fWakeReplayCount, 1u, __ATOMIC_RELAXED);
      __atomic_fetch_add(&native_als_hid_stats[7], 1, __ATOMIC_RELAXED);
      setProperty("WakeReplayCount", static_cast<unsigned long long>(replays), 32);
    }
  }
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
  setProperty("Orientation", static_cast<unsigned long long>(MUYU_ALS_HID_ORIENTATION_NORTH), 32);
  setProperty("Placement", static_cast<unsigned long long>(MUYU_ALS_HID_PLACEMENT_FRONT), 32);
  setProperty("SensorLocation", static_cast<unsigned long long>(MUYU_ALS_HID_LOCATION_FRONT), 32);
  setProperty("ALSSensorType", static_cast<unsigned long long>(MUYU_ALS_HID_SENSOR_TYPE), 32);
  setProperty("ALSFastIntegrationTime", static_cast<unsigned long long>(MUYU_ALS_HID_FAST_INTEGRATION_US), 32);
  setProperty("ALSSuperFastIntegrationTime", static_cast<unsigned long long>(MUYU_ALS_HID_SUPER_FAST_INTEGRATION_US), 32);
  setProperty("ALSSlowIntegrationTime", static_cast<unsigned long long>(MUYU_ALS_HID_SLOW_INTEGRATION_US), 32);
  setProperty("ReportInterval", static_cast<unsigned long long>(fFilter.report_interval_us), 32);
  setProperty("SensorPropertySupported", static_cast<unsigned long long>(MUYU_ALS_HID_SENSOR_PROP_REPORT_INT), 32);
  setProperty("HIDEventDispatchMode", "live-iohidevent");
  setProperty("EventsDispatched", 0ULL, 32);
  setProperty("CopyEventCount", 0ULL, 32);
  setProperty("CopyMatchingEventCount", 0ULL, 32);
  setProperty("ReportIntervalSetCount", 0ULL, 32);
  setProperty("WakeReplayCount", 0ULL, 32);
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
      const uint32_t sets = __atomic_add_fetch(&fReportIntervalSetCount, 1u, __ATOMIC_RELAXED);
      setProperty("ReportIntervalSetCount", static_cast<unsigned long long>(sets), 32);
      __atomic_fetch_add(&native_als_hid_stats[4], 1, __ATOMIC_RELAXED);
      __atomic_store_n(&native_als_hid_stats[6], static_cast<int32_t>(clamped), __ATOMIC_RELAXED);
    }
  }
  return IOHIDEventService::setSystemProperties(properties);
}

IOHIDEvent *MuyuAlsHidService::copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) {
  if (type != kIOHIDEventTypeAmbientLightSensor || !fLock) return nullptr;
  IOLockLock(fLock);
  const bool ok = fHasSample;
  const uint32_t lux = fLastLux;
  const MuyuAlsChannels ch = fLastCh;
  IOLockUnlock(fLock);
  if (!ok) return nullptr;
  const uint32_t copies = __atomic_add_fetch(&fCopyEventCount, 1u, __ATOMIC_RELAXED);
  setProperty("CopyEventCount", static_cast<unsigned long long>(copies), 32);
  __atomic_fetch_add(&native_als_hid_stats[3], 1, __ATOMIC_RELAXED);
  return IOHIDEvent::ambientLightSensorEvent(
      mach_absolute_time(), lux, ch.ch0, ch.ch1, ch.ch2, ch.ch3, 0u);
}

IOHIDEvent *MuyuAlsHidService::copyMatchingEvent(OSDictionary *matching) {
  int hasType = 0;
  uint32_t evType = 0u;
  if (matching) {
    if (OSNumber *typeNum = OSDynamicCast(OSNumber, matching->getObject("EventType"))) {
      hasType = 1;
      evType = typeNum->unsigned32BitValue();
    }
  }
  if (!muyu_als_matching_accepts(hasType, evType)) return nullptr;
  const uint32_t matches = __atomic_add_fetch(&fCopyMatchingEventCount, 1u, __ATOMIC_RELAXED);
  setProperty("CopyMatchingEventCount", static_cast<unsigned long long>(matches), 32);
  return copyEvent(kIOHIDEventTypeAmbientLightSensor, nullptr, 0u);
}

void MuyuAlsHidService::onAlsSample(uint32_t lux, uint32_t rawAdc, bool forceReplay) {
  if (!fLock || !fTimer) return;
  IOLockLock(fLock);
  if (fFilter.suspended) {
    IOLockUnlock(fLock);
    return;
  }
  fPendingLux = lux;
  fPendingRawAdc = rawAdc;
  fPendingValid = true;
  if (forceReplay) fPendingForceReplay = true;
  IOLockUnlock(fLock);
  __atomic_fetch_add(&native_als_hid_stats[1], 1, __ATOMIC_RELAXED);
  fTimer->setTimeoutUS(1);
}

void MuyuAlsHidService::replayOnWake() {
  if (!fLock || !fTimer) return;
  bool fire = false;
  IOLockLock(fLock);
  if (!fFilter.suspended && fHasSample) {
    fPendingLux = fLastLux;
    fPendingRawAdc = fLastRawAdc;
    fPendingValid = true;
    fPendingForceReplay = true;
    fire = true;
  }
  IOLockUnlock(fLock);
  if (fire) fTimer->setTimeoutUS(1);
}

void MuyuAlsHidService::setSuspended(bool suspended) {
  if (!fLock) return;
  IOLockLock(fLock);
  muyu_als_hid_filter_set_suspended(&fFilter, suspended ? 1 : 0);
  if (suspended) {
    fPendingValid = false;
    fPendingForceReplay = false;
  }
  IOLockUnlock(fLock);
  if (suspended && fTimer) fTimer->cancelTimeout();
}

namespace {

constexpr uint32_t kAlsClientPort = 0x4001u;
constexpr uint32_t kAccelClientPort = 0x4002u;
constexpr const char *kAlsDataType = "ambient_light";
constexpr const char *kAccelDataType = "accel";
constexpr const char *kRegistryDataType = "registry";

static uint32_t gAccelRawRxCount = 0u;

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

static char gFastrpcNote[80] = {};
static char gFastrpcPack[128] = {};
static char gFastrpcLastLine[160] = {};
static char gFastrpcLog[1024] = {};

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
  memcpy(gFastrpcNote, st.fastrpcNote, sizeof(gFastrpcNote) - 1);
  gFastrpcNote[sizeof(gFastrpcNote) - 1] = '\0';
  memcpy(gFastrpcPack, st.fastrpcPack, sizeof(gFastrpcPack) - 1);
  gFastrpcPack[sizeof(gFastrpcPack) - 1] = '\0';
  memcpy(gFastrpcLastLine, st.fastrpcLastLine, sizeof(gFastrpcLastLine) - 1);
  gFastrpcLastLine[sizeof(gFastrpcLastLine) - 1] = '\0';
  memcpy(gFastrpcLog, st.fastrpcLog, sizeof(gFastrpcLog) - 1);
  gFastrpcLog[sizeof(gFastrpcLog) - 1] = '\0';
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

  char text[2560];
  size_t len = muyu_als_diag_format(&snap, text, sizeof(text));
  if (!len) return ENOTSUP;
  const int extra = snprintf(text + len, sizeof(text) - len,
                             "rpc_detail: st=%d err=%d bank=%d att=%d calls=%d opens=%d miss=%d rd=%d kib=%d heap=%d up=%d fr=%d inits=%d rel=%d pack=%d on=%d\n"
                             "rpc_pack: %s\nrpc_note: %s\nrpc_last: %s\nrpc_log:\n%s",
                             snap.fastrpc[0], snap.fastrpc[1], snap.fastrpc[2], snap.fastrpc[3],
                             snap.fastrpc[4], snap.fastrpc[5], snap.fastrpc[6], snap.fastrpc[7],
                             snap.fastrpc[8], snap.fastrpc[9], snap.fastrpc[10], snap.fastrpc[11],
                             snap.fastrpc[12], snap.fastrpc[13], snap.fastrpc[14], snap.fastrpc[15],
                             gFastrpcPack, gFastrpcNote, gFastrpcLastLine, gFastrpcLog);
  if (extra > 0 && static_cast<size_t>(extra) < sizeof(text) - len) {
    len += static_cast<size_t>(extra);
  }
  return SYSCTL_OUT(req, text, len + 1);
}

static volatile uint32_t gRequerySeq = 0;

static int gFastrpcGoVal = 0;
static int muyuFastrpcGoSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
  int val = gFastrpcGoVal;
  const int err = sysctl_handle_int(oidp, &val, 0, req);
  if (err || !req->newptr) return err;
  if (val < 1 || val > 6) return EINVAL;
  if (val == 6) {
    __atomic_fetch_add(&gRequerySeq, 1u, __ATOMIC_RELEASE);
    gFastrpcGoVal = 6;
    return 0;
  }
  const int rc = muyu_adsp_fastrpc_step(val);
  gFastrpcGoVal = (rc == 0) ? val : rc;
  return rc == 0 ? 0 : EIO;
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
  bool sendPbTo(uint32_t fromPort, uint32_t node, uint32_t port, uint16_t txn,
                const uint8_t *pb, size_t pbLen, bool allowWhileSleeping = false);
  bool waitForAdspSensors();
  void sendSuidLookup(uint32_t fromPort, const char *dataType);
  void requeryAll();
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
  MuyuAlsHidService *fAlsHid = nullptr;  // guarded by fLock
  bool fWorkerStarted = false;
  bool fWorkerDone = true;
  bool fPmStarted = false;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  uint32_t fMode = 0;

  // All protocol state below is guarded by fLock.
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
  uint32_t fOrientSeq = 0u;
#ifdef KERNEL
  struct sysctl_oid fOidAlsDiag{};
  struct sysctl_oid fOidFastrpcGo{};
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
  bzero(&fOidFastrpcGo, sizeof(fOidFastrpcGo));
  fOidFastrpcGo.oid_parent = &sysctl__kern_children;
  fOidFastrpcGo.oid_number = OID_AUTO;
  fOidFastrpcGo.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
  fOidFastrpcGo.oid_arg1 = this;
  fOidFastrpcGo.oid_name = "muyu_fastrpc_go";
  fOidFastrpcGo.oid_handler = muyuFastrpcGoSysctl;
  fOidFastrpcGo.oid_fmt = "I";
  fOidFastrpcGo.oid_descr = "Step FastRPC listener bring-up (1=bufs 2=arena 3=pack 4=smmu 5=run)";
  fOidFastrpcGo.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&fOidFastrpcGo);
  fSysctlRegistered = true;
#endif
}

void MuyuSensors::unregisterSysctl() {
#ifdef KERNEL
  if (!fSysctlRegistered) return;
  sysctl_unregister_oid(&fOidFastrpcGo);
  sysctl_unregister_oid(&fOidAlsDiag);
  fSysctlRegistered = false;
#endif
}

bool MuyuSensors::sendPbTo(uint32_t fromPort, uint32_t node, uint32_t port, uint16_t txn,
                           const uint8_t *pb, size_t pbLen, bool allowWhileSleeping) {
  if (!pb || !pbLen || pbLen > 360u) return false;
  if (!allowWhileSleeping && __atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) return false;
  uint8_t qmi[384];
  const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof(qmi), txn, pb, static_cast<uint16_t>(pbLen));
  if (!qlen) {
    __atomic_fetch_add(&native_als_stats[15], 1, __ATOMIC_RELAXED);
    return false;
  }
  if (muyu_adsp_qrtr_send_data(fromPort, node, port, qmi, static_cast<uint32_t>(qlen)) != 0) {
    __atomic_fetch_add(&native_als_stats[15], 1, __ATOMIC_RELAXED);
    return false;
  }
  __atomic_fetch_add(&native_als_stats[7], 1, __ATOMIC_RELAXED);
  return true;
}

void MuyuSensors::sendSuidLookup(uint32_t fromPort, const char *dataType) {
  uint32_t node = 0u, port = 0u;
  uint16_t txn = 0u;
  IOLockLock(fLock);
  const bool up = fSvcUp;
  if (up) {
    node = fRemoteNode;
    port = fRemotePort;
    txn = ++fTxn;
  }
  IOLockUnlock(fLock);
  if (!up) return;

  uint8_t pb[160];
  const size_t n = qsh_pb_encode_suid_lookup(pb, sizeof(pb), dataType);
  const bool ok = n && sendPbTo(fromPort, node, port, txn, pb, n);
  IOLockLock(fLock);
  muyu_guard_result(&fGuard, ok ? 1 : 0);
  IOLockUnlock(fLock);
  if (ok && fromPort == kAlsClientPort) {
    __atomic_store_n(&native_als_stats[1], 3, __ATOMIC_RELAXED);
  }
}

void MuyuSensors::sendAlsEnable() {
  uint32_t node = 0u, port = 0u;
  uint16_t txn = 0u;
  QshSuid suid{};
  IOLockLock(fLock);
  const bool go = fSvcUp && fAlsHasSuid && !fAlsEnabled;
  if (go) {
    node = fRemoteNode;
    port = fRemotePort;
    txn = ++fTxn;
    suid = fAlsSuid;
    fAlsEnabled = true;
  }
  IOLockUnlock(fLock);
  if (!go) return;

  uint8_t pb[128];
  const size_t n = qsh_pb_encode_on_change_enable(pb, sizeof(pb), suid);
  if (n && sendPbTo(kAlsClientPort, node, port, txn, pb, n)) {
    __atomic_store_n(&native_als_stats[1], 5, __ATOMIC_RELAXED);
  } else {
    IOLockLock(fLock);
    fAlsEnabled = false;
    IOLockUnlock(fLock);
  }
}

void MuyuSensors::sendAccelEnable() {
  uint32_t node = 0u, port = 0u;
  uint16_t txn = 0u;
  QshSuid suid{};
  IOLockLock(fLock);
  const bool go = fSvcUp && fAccelHasSuid && !fAccelEnabled;
  if (go) {
    node = fRemoteNode;
    port = fRemotePort;
    txn = ++fTxn;
    suid = fAccelSuid;
    fAccelEnabled = true;
  }
  IOLockUnlock(fLock);
  if (!go) return;

  uint8_t pb[128];
  const size_t n = qsh_pb_encode_sensor_cfg(pb, sizeof(pb), suid, QSH_ACCEL_5HZ_F32_BITS);
  if (!n || !sendPbTo(kAccelClientPort, node, port, txn, pb, n)) {
    IOLockLock(fLock);
    fAccelEnabled = false;
    IOLockUnlock(fLock);
  }
}

void MuyuSensors::sendDisableAll() {
  uint32_t node = 0u, port = 0u;
  uint16_t alsTxn = 0u, accTxn = 0u;
  QshSuid alsSuid{}, accSuid{};
  bool doAls = false, doAcc = false;

  IOLockLock(fLock);
  node = fRemoteNode;
  port = fRemotePort;
  if (fSvcUp && fAlsEnabled && fAlsHasSuid) {
    doAls = true;
    alsSuid = fAlsSuid;
    alsTxn = ++fTxn;
    fAlsEnabled = false;
  }
  if (fSvcUp && fAccelEnabled && fAccelHasSuid) {
    doAcc = true;
    accSuid = fAccelSuid;
    accTxn = ++fTxn;
    fAccelEnabled = false;
  }
  IOLockUnlock(fLock);

  uint8_t pb[128];
  if (doAls) {
    const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), alsSuid);
    if (n) (void)sendPbTo(kAlsClientPort, node, port, alsTxn, pb, n, true);
  }
  if (doAcc) {
    const size_t n = qsh_pb_encode_client_disable(pb, sizeof(pb), accSuid);
    if (n) (void)sendPbTo(kAccelClientPort, node, port, accTxn, pb, n, true);
  }
}

void MuyuSensors::handleServiceEvent(uint32_t service, uint32_t node, uint32_t port, int added) {
  if (service != MUYU_QMI_SVC_SNS_CLIENT || !fLock) return;

  bool query = false;
  IOLockLock(fLock);
  if (!muyu_guard_allow(&fGuard)) {
    IOLockUnlock(fLock);
    return;
  }
  if (!added) {
    fSvcUp = false;
    fAlsHasSuid = false;
    fAlsEnabled = false;
    fAccelHasSuid = false;
    fAccelEnabled = false;
    IOLockUnlock(fLock);
    __atomic_store_n(&native_als_stats[1], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&native_als_stats[2], -1, __ATOMIC_RELAXED);
    __atomic_store_n(&native_als_stats[3], -1, __ATOMIC_RELAXED);
    setProperty("muyu-sensors-state", "active-awaiting-qrtr");
    return;
  }
  if (fSvcUp && fRemoteNode == node && fRemotePort == port) {
    IOLockUnlock(fLock);
    return;
  }
  fRemoteNode = node;
  fRemotePort = port;
  fSvcUp = true;
  fAlsHasSuid = false;
  fAlsEnabled = false;
  fAccelHasSuid = false;
  fAccelEnabled = false;
  query = (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) == 0u);
  IOLockUnlock(fLock);

  __atomic_store_n(&native_als_stats[1], 2, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[2], static_cast<int32_t>(node), __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[3], static_cast<int32_t>(port), __ATOMIC_RELAXED);
  if (query) {
    sendSuidLookup(kAlsClientPort, kAlsDataType);
    sendSuidLookup(kAlsClientPort, kRegistryDataType);
    sendSuidLookup(kAccelClientPort, kAccelDataType);
  }
}

void MuyuSensors::requeryAll() {
  if (!fLock) return;
  IOLockLock(fLock);
  const bool up = fSvcUp;
  IOLockUnlock(fLock);
  if (!up) return;
  sendSuidLookup(kAlsClientPort, kAlsDataType);
  sendSuidLookup(kAlsClientPort, kRegistryDataType);
  sendSuidLookup(kAccelClientPort, kAccelDataType);
}

void MuyuSensors::handleAlsRx(const uint8_t *data, uint32_t length) {
  if (!fLock || !data || !length) return;
  if (data[0] != QSH_QMI_TYPE_IND) return;
  const uint8_t *pb = nullptr;
  size_t pbLen = 0u;
  uint64_t clientId = 0u;
  if (qsh_qmi_extract_ind_pb(data, length, &clientId, &pb, &pbLen) != 0) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }
  __atomic_fetch_add(&native_als_stats[4], 1, __ATOMIC_RELAXED);

  QshEventParsed ev;
  const int parseRc = qsh_pb_parse_client_event(pb, pbLen, &ev);
  if (parseRc != 0) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }

  if (ev.has_suid_resp && strEq(ev.suid_data_type, kRegistryDataType)) {
    char regBuf[96];
    snprintf(regBuf, sizeof(regBuf), "suid=%016llx:%016llx ready=%d",
             (unsigned long long)ev.found_suid.high,
             (unsigned long long)ev.found_suid.low,
             (ev.found_suid.low != 0u || ev.found_suid.high != 0u) ? 1 : 0);
    setProperty("diag-registry-suid", regBuf);
    IOLog("MuyuSensors: diag registry-%s\n", regBuf);
    return;
  }

  if (ev.has_suid_resp && strEq(ev.suid_data_type, kAlsDataType)) {
    if (ev.found_suid.low != 0u || ev.found_suid.high != 0u) {
      IOLockLock(fLock);
      fAlsSuid = ev.found_suid;
      fAlsHasSuid = true;
      IOLockUnlock(fLock);
      __atomic_store_n(&native_als_stats[1], 4, __ATOMIC_RELAXED);
      sendAlsEnable();
    }
    return;
  }

  if (!ev.has_sensor_data || ev.data_count < 1u) return;

  uint32_t lux = 0u;
  if (!qsh_f32_bits_to_u32(ev.data_bits[0], &lux)) {
    __atomic_fetch_add(&native_als_stats[5], 1, __ATOMIC_RELAXED);
    return;
  }
  uint32_t rawAdc = 0u;
  if (ev.data_count >= 2u) {
    (void)qsh_f32_bits_to_u32(ev.data_bits[1], &rawAdc);
  }
  uint32_t mlux = 0u;
  if (!qsh_f32_bits_to_millilux(ev.data_bits[0], &mlux)) {
    mlux = muyu_als_lux_to_mlux(lux);
  }

  bool match = false;
  bool targetChanged = false;
  int32_t target = -1;
  MuyuAlsHidService *hid = nullptr;
  IOLockLock(fLock);
  match = fAlsHasSuid && qsh_suid_eq(ev.src_suid, fAlsSuid);
  if (match && __atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) == 0u) {
    if (muyu_als_update(&fAls, lux)) {
      targetChanged = true;
      target = fAls.last_target;
    }
    if (fAlsHid) {
      hid = fAlsHid;
      hid->retain();
    }
  }
  IOLockUnlock(fLock);

  if (!match) return;
  if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) {
    __atomic_fetch_add(&native_als_stats[12], 1, __ATOMIC_RELAXED);
    if (hid) hid->release();
    return;
  }

  __atomic_store_n(&native_als_stats[1], 6, __ATOMIC_RELAXED);
  __atomic_fetch_add(&native_als_stats[6], 1, __ATOMIC_RELAXED);
  __atomic_store_n(&native_als_stats[8], static_cast<int32_t>(mlux), __ATOMIC_RELAXED);

  if (targetChanged) {
    setProperty("muyu-sensors-light-target", static_cast<int64_t>(target), 32);
    __atomic_store_n(&native_als_stats[10], target, __ATOMIC_RELAXED);
  }
  if (hid) {
    hid->onAlsSample(lux, rawAdc, false);
    hid->release();
  }
  setProperty("muyu-sensors-state", "streaming");
}

void MuyuSensors::handleAccelRx(const uint8_t *data, uint32_t length) {
  if (!fLock || !data || !length) return;
  const uint32_t rawSeq = __atomic_add_fetch(&gAccelRawRxCount, 1u, __ATOMIC_RELAXED);
  if (data[0] != QSH_QMI_TYPE_IND) return;
  const uint8_t *pb = nullptr;
  size_t pbLen = 0u;
  uint64_t clientId = 0u;
  if (qsh_qmi_extract_ind_pb(data, length, &clientId, &pb, &pbLen) != 0) return;

  QshEventParsed ev;
  if (qsh_pb_parse_client_event(pb, pbLen, &ev) != 0) return;

  if (ev.has_suid_resp && strEq(ev.suid_data_type, kAccelDataType)) {
    if (ev.found_suid.low != 0u || ev.found_suid.high != 0u) {
      IOLockLock(fLock);
      fAccelSuid = ev.found_suid;
      fAccelHasSuid = true;
      IOLockUnlock(fLock);
      sendAccelEnable();
    }
    return;
  }

  if (!ev.has_sensor_data || ev.data_count < 3u) return;
  if (__atomic_load_n(&fSleeping, __ATOMIC_ACQUIRE) != 0u) return;

  int32_t ax = 0, ay = 0, az = 0;
  if (!qsh_f32_bits_to_mg(ev.data_bits[0], &ax) ||
      !qsh_f32_bits_to_mg(ev.data_bits[1], &ay) ||
      !qsh_f32_bits_to_mg(ev.data_bits[2], &az)) {
    return;
  }

  bool match = false;
  bool orientChanged = false;
  MuyuOrient orient = MUYU_ORIENT_NONE;
  uint32_t orientSeq = 0u;
  const uint64_t now = nowMsSys();
  IOLockLock(fLock);
  match = fAccelHasSuid && qsh_suid_eq(ev.src_suid, fAccelSuid);
  if (match) {
    // SM8635 muyu lsm6dso (.orient = -x, -y, +z) verified live on Z63l:
    //   flat face-up:            (28, 19, +1002) -> +Z out of screen
    //   landscape (camera top):  (+751, +6, +666) -> +X is camera/top edge
    //   right-handed frame => +Y is left short edge, -Y is right short edge.
    // SensorsCore classify_pose() maps (+Y->TOP/0, +X->RIGHT/90, -Y->BOTTOM/180, -X->LEFT/270),
    // and live Z63l confirmed display_rot=90 rotates 90 deg CCW.
    // Swap (ax, ay) -> (ay, ax) so:
    //   +X (camera top)    -> TOP    (1 -> 0 deg)
    //   +Y (camera right)  -> RIGHT  (2 -> 90 deg CCW)
    //   -X (camera bottom) -> BOTTOM (3 -> 180 deg)
    //   -Y (camera left)   -> LEFT   (4 -> 270 deg CW)
    orientChanged = (muyu_orient_update(&fOrient, ay, ax, az, now, 0) != 0);
    orient = fOrient.current;
    if (orientChanged) orientSeq = ++fOrientSeq;
  }
  IOLockUnlock(fLock);

  if (!match) return;
  if (orientChanged) {
    setProperty("muyu-sensors-edge", muyu_orient_name(orient));
    setProperty("muyu-sensors-orient", static_cast<unsigned long long>(orient), 32);
    setProperty("muyu-sensors-orient-seq", static_cast<unsigned long long>(orientSeq), 32);
  }
  if (orientChanged || (rawSeq % 20u) == 1u) {
    setProperty("muyu-sensors-accel-rx", static_cast<unsigned long long>(rawSeq), 32);
    char mgBuf[48];
    snprintf(mgBuf, sizeof(mgBuf), "%d,%d,%d", ax, ay, az);
    setProperty("muyu-sensors-accel-mg", mgBuf);
  }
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
  IOLockLock(fLock);
  const bool exists = (fAlsHid != nullptr);
  IOLockUnlock(fLock);
  if (exists) return;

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
  IOLockLock(fLock);
  if (fAlsHid == nullptr && __atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) == 0u) {
    fAlsHid = svc;
    svc = nullptr;
  }
  IOLockUnlock(fLock);
  if (svc) {
    svc->setSuspended(true);
    svc->terminate(kIOServiceSynchronous);
    svc->release();
  }
}

void MuyuSensors::teardownAlsHid() {
  MuyuAlsHidService *svc = nullptr;
  IOLockLock(fLock);
  svc = fAlsHid;
  fAlsHid = nullptr;
  IOLockUnlock(fLock);
  if (!svc) return;
  svc->setSuspended(true);
  svc->terminate(kIOServiceSynchronous);
  svc->release();
}

// Bounded retry waiting for MuyuPower -> muyu_adsp_start() to publish muyu_adsp_sensors_enabled().
// Wakes immediately on stop() via fQuit wakeup; never polls indefinitely.
bool MuyuSensors::waitForAdspSensors() {
  static const uint32_t kDelaysMs[] = {
      500u, 500u, 1000u, 1000u, 1000u, 2000u, 2000u, 2000u, 2000u, 2000u,
      2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u,
      2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u, 2000u,
  };
  for (unsigned i = 0; i < sizeof(kDelaysMs) / sizeof(kDelaysMs[0]); ++i) {
    if (__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) != 0u) return false;
    if (muyu_adsp_sensors_enabled()) return true;
    uint64_t deadline = 0;
    clock_interval_to_deadline(kDelaysMs[i], kMillisecondScale, &deadline);
    IOLockLock(fLock);
    if (__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) == 0u && !muyu_adsp_sensors_enabled()) {
      (void)IOLockSleepDeadline(fLock, const_cast<void *>(static_cast<const volatile void *>(&fQuit)),
                                deadline, THREAD_UNINT);
    }
    IOLockUnlock(fLock);
  }
  return muyu_adsp_sensors_enabled() != 0;
}

bool MuyuSensors::start(IOService *provider) {
  if (!IOService::start(provider)) return false;

  fLock = IOLockAlloc();
  if (!fLock) {
    IOLog("MuyuSensors: IOLockAlloc failed; failing closed\n");
    return false;
  }

  fMode = bootArgU32("muyu-sensors", MUYU_SENSORS_DEFAULT);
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
  setProperty("muyu-sensors-orient-seq", 0ULL, 32);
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
    IOLockWakeup(fLock, const_cast<void *>(static_cast<const volatile void *>(&fQuit)), false);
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
    // Unhook and unregister (draining any in-flight callbacks) BEFORE tearing down fAlsHid.
    muyu_adsp_qrtr_set_service_hook(nullptr, nullptr);
    sendDisableAll();
    (void)muyu_adsp_qrtr_unregister_port(kAlsClientPort);
    (void)muyu_adsp_qrtr_unregister_port(kAccelClientPort);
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
  if (fMode == 0 || !fLock || sleeping == wasSleeping) return kIOPMAckImplied;

  __atomic_store_n(&native_als_stats[14], sleeping ? 0 : 1, __ATOMIC_RELAXED);
  MuyuAlsHidService *hid = nullptr;
  IOLockLock(fLock);
  if (fAlsHid) {
    hid = fAlsHid;
    hid->retain();
  }
  IOLockUnlock(fLock);

  if (sleeping) {
    sendDisableAll();
    if (hid) hid->setSuspended(true);
    muyu_adsp_sensors_set_power_paused(1);
    setProperty("muyu-sensors-state", "suspended");
  } else {
    muyu_adsp_sensors_set_power_paused(0);
    if (hid) {
      hid->setSuspended(false);
      hid->replayOnWake();
    }
    bool svcUp = false, alsHas = false, accHas = false;
    IOLockLock(fLock);
    svcUp = fSvcUp;
    alsHas = fAlsHasSuid;
    accHas = fAccelHasSuid;
    IOLockUnlock(fLock);
    if (svcUp) {
      if (alsHas) sendAlsEnable();
      else sendSuidLookup(kAlsClientPort, kAlsDataType);
      if (accHas) sendAccelEnable();
      else sendSuidLookup(kAccelClientPort, kAccelDataType);
      setProperty("muyu-sensors-state", "active-awaiting-qrtr");
    }
  }
  if (hid) hid->release();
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
  IOLockLock(fLock);
  const bool allowed = (muyu_guard_allow(&fGuard) != 0);
  IOLockUnlock(fLock);
  if (!allowed) {
    setProperty("muyu-sensors-state", "guard-tripped");
    return;
  }

  publishAlsHid();

  if (!muyu_adsp_sensors_enabled()) {
    __atomic_store_n(&native_als_stats[1], 0, __ATOMIC_RELAXED);
    setProperty("muyu-sensors-state", "awaiting-adsp-transport");
    if (!waitForAdspSensors()) {
      if (__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) == 0u) {
        IOLog("MuyuSensors: mode=%u timed out waiting for MuyuAdspCore muyu-sensors=1 transport\n", fMode);
      }
      return;
    }
  }
  if (__atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) != 0u) return;

  const int rcAls = muyu_adsp_qrtr_register_port(0u, 0u, kAlsClientPort, qrtrAlsRxCb, this);
  const int rcAcc = muyu_adsp_qrtr_register_port(0u, 0u, kAccelClientPort, qrtrAccelRxCb, this);
  if (rcAls != 0 || rcAcc != 0) {
    IOLockLock(fLock);
    muyu_guard_result(&fGuard, 0);
    IOLockUnlock(fLock);
    (void)muyu_adsp_qrtr_unregister_port(kAlsClientPort);
    (void)muyu_adsp_qrtr_unregister_port(kAccelClientPort);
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

  bool hasHid = false;
  IOLockLock(fLock);
  hasHid = (fAlsHid != nullptr);
  IOLockUnlock(fLock);
  IOLog("MuyuSensors: mode=%u active (ALS 0xFF00/0x04 HID=%d, IMU accel port=0x%x, cb12 pd=%u sid=0x%x/0x%x)\n",
        fMode, hasHid ? 1 : 0, kAccelClientPort,
        MUYU_SENSORS_PD_TYPE, MUYU_SENSORS_SMMU_SID_A, MUYU_SENSORS_SMMU_SID_B);

  // Bounded post-FastRPC re-query loop (zero idle wakeups once SUIDs arrive or retries finish).
  uint32_t seenReq = __atomic_load_n(&gRequerySeq, __ATOMIC_ACQUIRE);
  uint32_t rpcRetries = 0u;
  bool rpcSawServing = false;
  for (uint32_t tick = 0u; tick < 60u && __atomic_load_n(&fQuit, __ATOMIC_ACQUIRE) == 0u; ++tick) {
    IOSleep(1000);
    syncAdspTelemetry();
    const bool serving = (__atomic_load_n(&native_fastrpc_stats[0], __ATOMIC_RELAXED) == 7);
    IOLockLock(fLock);
    const bool gotBoth = fAlsHasSuid && fAccelHasSuid;
    const bool svcUp = fSvcUp;
    IOLockUnlock(fLock);
    if (gotBoth) break;
    const uint32_t curReq = __atomic_load_n(&gRequerySeq, __ATOMIC_ACQUIRE);
    if (curReq != seenReq) {
      seenReq = curReq;
      requeryAll();
      continue;
    }
    if (serving && svcUp && rpcRetries < 5u) {
      if (!rpcSawServing) {
        rpcSawServing = true;
        IOSleep(1500);
      }
      rpcRetries++;
      requeryAll();
    }
  }
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}
