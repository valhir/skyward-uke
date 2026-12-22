// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// MuyuSensors: opt-in native IOKit driver for Xiaomi Pad 7 Pro (muyu, SM8635)
// ADSP/SLPI sensor subsystem (auto-rotate + auto-brightness + read-only
// `kern.unixnu_als_diag` telemetry).
//
// Architecture note (muyu-live-fdt.dtb):
//   SM8635 has NO separate slpi_pas remoteproc. Sensors run on adsp_pas@03000000
//   using adspslpi_region@9d400000 (69 MiB) and qcom,fastrpc-adsp-sensors-pdr
//   (compute_cb12, pd-type=2, SIDs 0x1005/0x1045).
//
// Boot arguments:
//   muyu-sensors=0 (default): completely inert — no hardware access, no worker
//                             thread, zero wakeups. Only registers the zero-poll
//                             read-only `kern.unixnu_als_diag` sysctl.
//   muyu-sensors=1:           fail-closed bring-up check; never blocks boot or s2idle.
#include "SensorsBoardMuyu.h"
#include "SensorsCore.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

#ifdef KERNEL
extern "C" void thread_set_thread_name(thread_t thread, const char *name);
SYSCTL_DECL(_kern);
#endif

// Exported zero-poll telemetry symbols matching UniXNU-sheng 40f37b0 so
// BootDiagExport (if wired later) and `kern.unixnu_als_diag` share live state.
extern "C" {
volatile int32_t native_als_stats[16] = {};
volatile int32_t native_qrtr_stats[16] = {};
char native_qrtr_text[96] = {};
volatile int32_t native_tftp_stats[8] = {};
volatile int32_t native_fastrpc_stats[16] = {};
}

namespace {

static uint32_t bootArgU32(const char *name, uint32_t fallback) {
  uint32_t v = fallback;
  return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : fallback;
}

static int unixnuAlsDiagSysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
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

SYSCTL_PROC(_kern, OID_AUTO, unixnu_als_diag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, unixnuAlsDiagSysctl, "A",
            "Read-only QSH ALS, QRTR, TFTP and FastRPC sensorspd telemetry");

static bool gSysctlRegistered = false;

}  // namespace

class MuyuSensors : public IOService {
  OSDeclareDefaultStructors(MuyuSensors)

 public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

 private:
  static void workerEntry(void *arg, wait_result_t);
  void worker();

  thread_t fWorker = nullptr;
  volatile uint32_t fQuit = 0;
  volatile uint32_t fSleeping = 0;
  uint32_t fMode = 0;
  MuyuSensorGuard fGuard{};
  MuyuOrientFilter fOrient{};
  MuyuAlsFilter fAls{};
};

OSDefineMetaClassAndStructors(MuyuSensors, IOService)

bool MuyuSensors::start(IOService *provider) {
  if (!IOService::start(provider)) return false;

  fMode = bootArgU32("muyu-sensors", 0);
  __atomic_store_n(&native_als_stats[0], static_cast<int32_t>(fMode), __ATOMIC_RELAXED);
  __atomic_store_n(&native_fastrpc_stats[2], static_cast<int32_t>(12), __ATOMIC_RELAXED);  // compute_cb12
  __atomic_store_n(&native_fastrpc_stats[15], 1, __ATOMIC_RELAXED);                        // ro=1

  if (!gSysctlRegistered) {
    sysctl_register_oid(&sysctl__kern_unixnu_als_diag);
    gSysctlRegistered = true;
  }

  muyu_guard_init(&fGuard, 3u);
  muyu_orient_init(&fOrient, 350u);
  muyu_als_init(&fAls);

  setProperty("muyu-sensors-edge", muyu_orient_name(fOrient.current));
  setProperty("muyu-sensors-light-target", static_cast<int64_t>(fAls.last_target), 32);

  if (fMode == 0) {
    // Opt-in default: completely inert, zero threads, zero hardware access, zero wakeups.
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

  thread_t th = nullptr;
  if (kernel_thread_start(workerEntry, this, &th) != KERN_SUCCESS) {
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
  if (fWorker) {
    thread_deallocate(fWorker);
    fWorker = nullptr;
  }
  if (fMode != 0) PMstop();
  IOService::stop(provider);
}

IOReturn MuyuSensors::setPowerState(unsigned long powerStateOrdinal, IOService *) {
  const bool sleeping = (powerStateOrdinal == 0);
  __atomic_store_n(&fSleeping, sleeping ? 1u : 0u, __ATOMIC_RELEASE);
  // Never block s2idle.
  return kIOPMAckImplied;
}

void MuyuSensors::workerEntry(void *arg, wait_result_t) {
  static_cast<MuyuSensors *>(arg)->worker();
}

void MuyuSensors::worker() {
#ifdef KERNEL
  thread_set_thread_name(current_thread(), "muyu-sensors");
#endif
  // Fail-closed bring-up gate: until ADSP GLINK IPCRTR + FastRPC sensorspd
  // transport is wired for muyu's adsp_pas@03000000 / compute_cb12, verify
  // prerequisites non-blockingly and park with zero error spam / zero wakeups.
  if (!muyu_guard_allow(&fGuard)) {
    setProperty("muyu-sensors-state", "guard-tripped");
    return;
  }
  __atomic_store_n(&native_als_stats[1], 0, __ATOMIC_RELAXED);    // st=0 (idle/awaiting transport)
  __atomic_store_n(&native_qrtr_stats[0], 0, __ATOMIC_RELAXED);   // st=0
  __atomic_store_n(&native_fastrpc_stats[0], 0, __ATOMIC_RELAXED);
  setProperty("muyu-sensors-state", "awaiting-adsp-transport");
  IOLog("MuyuSensors: mode=%u armed (adsp_pas@0x%llx, cb12 pd=%u, sid=0x%x/0x%x); awaiting transport\n",
        fMode, static_cast<unsigned long long>(MUYU_ADSP_PAS_BASE),
        MUYU_SENSORS_PD_TYPE, MUYU_SENSORS_SMMU_SID_A, MUYU_SENSORS_SMMU_SID_B);
}

extern "C" kern_return_t native_kext_start(kmod_info_t *, void *) {
  return KERN_SUCCESS;
}

extern "C" kern_return_t native_kext_stop(kmod_info_t *, void *) {
  if (gSysctlRegistered) {
    sysctl_unregister_oid(&sysctl__kern_unixnu_als_diag);
    gSysctlRegistered = false;
  }
  return KERN_SUCCESS;
}
