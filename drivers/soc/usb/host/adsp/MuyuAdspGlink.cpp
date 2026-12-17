// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standalone ADSP + PMIC GLINK ("PMIC_RTR_ADSP_APPS") + UCSI/PAN runtime for Xiaomi Pad 7 Pro
// (muyu, SM8635 cliffs). Boots DTB (PAS 36) & ADSP (PAS 1) from modem_a/modem_b /image via NativeUfs,
// brings up SMEM, SMP2P, AOSS QMP load_state "adsp", RPMh lcx.lvl/lmx.lvl proxy votes, IPCC SPI 229
// (with polling fallback), and GLINK PMIC_RTR_ADSP_APPS driven by PmicGlinkUcsi.
#include "MuyuAdspGlink.h"
#include "../../../../board/muyu/audio/PlaybackAmps.h"
#include "../../../../board/muyu/audio/reach/Hardware.h"
#include "../../../../board/muyu/audio/reach/AudioSequence.h"
#include "../../../../board/muyu/audio/AmpBus.h"
#include "../../../../board/muyu/audio/AudioGpr.h"
#include "../../../../board/muyu/audio/SpeakerMix.h"
#include "../../../../board/muyu/audio/output/AudioCapture.h"
#include "../../../../board/muyu/audio/output/AudioPcm.h"
#include "../../../../board/muyu/audio/output/OutputVolume.h"
#include "../../../../board/muyu/audio/capture/CaptureHardware.h"
#include "../../../../board/muyu/audio/capture/HardwareJobs.h"
#include "../../../power/MuyuPowerSource.h"
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <LogLine.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <stdarg.h>
#include <sys/errno.h>

extern "C" {
boolean_t pmap_valid_address(uint64_t addr);
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                           uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_set_enabled(uint32_t intid, bool enabled);
struct piano_rpmh_cmd {
  uint32_t addr;
  uint32_t data;
  uint32_t wait;
};
int piano_rpmh_write_batch(uint32_t state, const struct piano_rpmh_cmd *cmds, uint32_t count);
void piano_rpmh_adsp_handover(void);
#include "MuyuAdspHw.h"
#include "MuyuAdspFirmware.h"
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "Sm8750Scm.h"
}

namespace muyuadsp {

namespace {

constexpr uint32_t kIpccConfig = 0x08u, kIpccClearOnRecvRd = 1u << 0;
constexpr uint32_t kIpccSend = 0x0cu, kIpccRecvId = 0x10u;
constexpr uint32_t kIpccRecvEnable = 0x14u, kIpccRecvDisable = 0x18u, kIpccRecvClear = 0x1cu;
constexpr uint32_t kIpccNone = 0xffffffffu;

constexpr uint32_t ipccId(uint32_t client, uint32_t signal) { return (client << 16) | (signal & 0xffffu); }

constexpr uint32_t kEvSmp2p = 1u << 0;
constexpr uint32_t kEvGlink = 1u << 1;
constexpr uint32_t kEvAop = 1u << 2;
constexpr uint32_t kEvSend = 1u << 4;
constexpr uint32_t kEvStop = 1u << 5;

constexpr uint32_t kPmicIntentSize = 1024u;
constexpr uint32_t kPmicIntentCount = 8u;

MuyuAdspConfig gCfg;

struct Window {
  IOMemoryMap *map = nullptr;
  volatile uint8_t *va = nullptr;
};

bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache)
{
  if (w.va) return true;
  IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
  w.map = memory ? memory->map(kIOMapAnywhere | cache) : nullptr;
  if (memory) memory->release();
  w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
  return w.va != nullptr;
}

void unmapWindow(Window &w)
{
  if (w.map) w.map->release();
  w = {};
}

uint32_t rd(const Window &w, uint64_t at)
{
  uint32_t v = 0;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(w.va + at) : "memory");
  return v;
}
void wr(const Window &w, uint64_t at, uint32_t value)
{
  __asm__ volatile("str %w0, [%1]" : : "r"(value), "r"(w.va + at) : "memory");
  __asm__ volatile("dsb sy" : : : "memory");
}

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("PianoUsbHost: adsp: ", fmt, ap);
  va_end(ap);
}

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000ULL;
}

uint64_t nowUs(void *)
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000ULL;
}

void sleepUs(void *, uint32_t us)
{
  if (us >= 1000u) IOSleep(us / 1000u);
  else IODelay(us);
}

// ---- shared status & protocol state ----
IOLock *gStateLock = nullptr;
IOLock *gScmLock = nullptr;
MuyuAdspStatus gStatus;
PmicGlinkUcsi gPmic;

Window gSmemW, gMutex, gIpcc, gAoss, gRsc;
QcomSmem gSmem;
QcomSmemPartition gPart;
bool gHavePart = false;
QcomSmp2p gP2p;
int gStopEntry = -1;
QcomQmp gQmp;
QcomGlink gGlink;
QcomGlinkChannel *gPmicChannel = nullptr;
uint8_t gPmicStorage[kPmicIntentSize * kPmicIntentCount];
bool gGlinkStarted = false;
bool gDoorbellsOn = false;
bool gIrqAttached = false;
uint32_t gLastRxHead = 0;
volatile uint32_t gPending = 0;
volatile uint32_t gStopRequested = 0;
volatile uint32_t gStarted = 0;
uint32_t gCurrentStep = 0;

bool stopRequested() { return __atomic_load_n(&gStopRequested, __ATOMIC_ACQUIRE) != 0; }

void noteText(const char *prefix, const char *text)
{
  if (!gStateLock) return;
  IOLockLock(gStateLock);
  snprintf(gStatus.text, sizeof gStatus.text, "%s%s", prefix ? prefix : "", text ? text : "");
  IOLockUnlock(gStateLock);
}

void setStage(int32_t s)
{
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.stage = s;
  if (gStateLock) IOLockUnlock(gStateLock);
  say("step %d done: %s", s, muyu_adsp_stage_name(s));
}

void failStage(int32_t s, int32_t err)
{
  char copy[96];
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.error = err;
  gStatus.stage = -s;
  strlcpy(copy, gStatus.text, sizeof copy);
  if (gStateLock) IOLockUnlock(gStateLock);
  say("FAILED at step %d (%s): error %d%s%s", s, muyu_adsp_stage_name(s), err, copy[0] ? ", " : "", copy);
}

bool beginStep(int32_t step, const char *detail)
{
  if (stopRequested()) return false;
  if (gCfg.stopStep && step >= static_cast<int32_t>(gCfg.stopStep)) {
    say("step %d (%s) stopped by piano-usbhost-adsp-stop=%u", step, muyu_adsp_stage_name(step), gCfg.stopStep);
    return false;
  }
  gCurrentStep = static_cast<uint32_t>(step);
  say("step %d (%s): begin%s%s", step, muyu_adsp_stage_name(step), detail[0] ? ": " : "", detail);
  return true;
}

void wake(uint32_t bits)
{
  __atomic_fetch_or(&gPending, bits, __ATOMIC_RELEASE);
  thread_wakeup_prim((event_t)(uintptr_t)&gPending, FALSE, THREAD_AWAKENED);
}

// Primary interrupt handler for IPCC SPI 229 (INTID 261): no locks, no allocation, no logs.
void ipccIrq(void *)
{
  if (!gIpcc.va) return;
  uint32_t bits = 0;
  for (unsigned n = 0; n < 32u; ++n) {
    const uint32_t id = rd(gIpcc, kIpccRecvId);
    if (id == kIpccNone) break;
    if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_SMP2P)) bits |= kEvSmp2p;
    else if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_GLINK_QMP)) bits |= kEvGlink;
    else if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_AOP, MUYU_ADSP_IPCC_SIG_GLINK_QMP)) bits |= kEvAop;
    else wr(gIpcc, kIpccRecvDisable, id);
    wr(gIpcc, kIpccRecvClear, id);
  }
  if (bits) {
    __atomic_fetch_add(&gStatus.doorbells, 1u, __ATOMIC_RELAXED);
    wake(bits);
  }
}

bool glinkRxPending()
{
  return gGlinkStarted && gGlink.rx.data && !gGlink.broken &&
         *gGlink.rx.head != *gGlink.rx.tail && *gGlink.rx.head != gLastRxHead;
}

uint32_t pollHardware()
{
  uint32_t bits = 0;
  if (gDoorbellsOn && gIpcc.va) {
    for (unsigned n = 0; n < 32u; ++n) {
      const uint32_t id = rd(gIpcc, kIpccRecvId);
      if (id == kIpccNone) break;
      wr(gIpcc, kIpccRecvClear, id);
      if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_SMP2P)) bits |= kEvSmp2p;
      else if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_GLINK_QMP)) bits |= kEvGlink;
      else if (id == ipccId(MUYU_ADSP_IPCC_CLIENT_AOP, MUYU_ADSP_IPCC_SIG_GLINK_QMP)) bits |= kEvAop;
    }
    if (bits) __atomic_fetch_add(&gStatus.doorbells, 1u, __ATOMIC_RELAXED);
  }
  if (glinkRxPending()) bits |= kEvGlink;
  return bits;
}

uint32_t waitEvents(uint32_t ms)
{
  uint32_t waitMs = ms;
  if (!gIrqAttached && (!waitMs || waitMs > 20u)) waitMs = 20u;

  uint32_t bits = __atomic_exchange_n(&gPending, 0u, __ATOMIC_ACQ_REL);
  if (!gIrqAttached) bits |= pollHardware();
  else if (glinkRxPending()) bits |= kEvGlink;
  if (stopRequested()) bits |= kEvStop;
  if (bits) return bits;

  if (waitMs) {
    uint64_t deadline = 0;
    clock_interval_to_deadline(waitMs, kMillisecondScale, &deadline);
    assert_wait_deadline((event_t)(uintptr_t)&gPending, THREAD_UNINT, deadline);
  } else {
    assert_wait((event_t)(uintptr_t)&gPending, THREAD_UNINT);
  }

  bits = __atomic_exchange_n(&gPending, 0u, __ATOMIC_ACQ_REL);
  if (glinkRxPending()) bits |= kEvGlink;
  if (stopRequested()) bits |= kEvStop;
  if (bits) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    return bits;
  }

  const wait_result_t r = thread_block(THREAD_CONTINUE_NULL);
  bits = __atomic_exchange_n(&gPending, 0u, __ATOMIC_ACQ_REL);
  if (glinkRxPending()) bits |= kEvGlink;
  if (stopRequested()) bits |= kEvStop;
  if (r == THREAD_AWAKENED || bits) return bits;
  const uint32_t polled = pollHardware();
  return polled ? polled : (kEvAop | kEvSmp2p | kEvGlink);
}

void ring(uint32_t client, uint32_t signal) { wr(gIpcc, kIpccSend, ipccId(client, signal)); }
void kickAop(void *) { ring(MUYU_ADSP_IPCC_CLIENT_AOP, MUYU_ADSP_IPCC_SIG_GLINK_QMP); }
void kickGlink(void *) { ring(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_GLINK_QMP); }
void kickSmp2p() { ring(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_SMP2P); }

// ---- SMEM & TCSR hardware mutex ----
bool lockSmem()
{
  for (unsigned i = 0; i < 1000u; ++i) {
    wr(gMutex, 0, 1u);
    if (rd(gMutex, 0) == 1u) return true;
    IODelay(10);
  }
  return false;
}
void unlockSmem() { wr(gMutex, 0, 0u); }

int allocItem(uint16_t id, uint32_t size)
{
  if (!lockSmem()) return -16;
  const int rc = qcom_smem_alloc(&gSmem, &gPart, id, size);
  unlockSmem();
  return rc == QcomSmemExists ? 0 : rc;
}

volatile uint8_t *item(uint16_t id, uint32_t *size)
{
  uint32_t at = 0, bytes = 0;
  if (!gHavePart || qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) return nullptr;
  if (size) *size = bytes;
  return gSmemW.va + at;
}

void readCrashReason(char *out, size_t capacity)
{
  QcomSmemPartition global;
  uint32_t at = 0, size = 0;
  out[0] = 0;
  if (qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
      qcom_smem_find(&gSmem, &global, MUYU_ADSP_ITEM_CRASH, &at, &size) || !size)
    return;
  size_t n = 0;
  for (; n + 1 < capacity && n < size; ++n) {
    const char c = static_cast<char>(gSmemW.va[at + n]);
    if (!c) break;
    out[n] = (c >= 32 && c < 127) ? c : '.';
  }
  out[n] = 0;
}

void noteCrash()
{
  char text[80];
  readCrashReason(text, sizeof text);
  if (text[0]) {
    noteText("crash: ", text);
    say("crash reason: %s", text);
  }
  if (gStateLock) {
    IOLockLock(gStateLock);
    strlcpy(gStatus.crash, text, sizeof gStatus.crash);
    IOLockUnlock(gStateLock);
  }
}

bool mapAll(int *whichOut)
{
  int which = 0;
  if (!mapWindow(gSmemW, MUYU_ADSP_SMEM, MUYU_ADSP_SMEM_SIZE)) which = 1;
  else if (!mapWindow(gMutex, MUYU_ADSP_MUTEX, 0x1000)) which = 2;
  else if (!mapWindow(gIpcc, MUYU_ADSP_IPCC, 0x1000)) which = 3;
  else if (!mapWindow(gAoss, MUYU_ADSP_AOSS, 0x1000)) which = 4;
  else if (!mapWindow(gRsc, MUYU_ADSP_RSC_DRV, 0x10000)) which = 5;
  if (whichOut) *whichOut = which;
  if (which) return false;
  gSmem = {gSmemW.va, MUYU_ADSP_SMEM_SIZE};
  return true;
}

void surveyImpl(MuyuAdspSurvey *s)
{
  *s = {};
  s->slave = -1;
  s->partition = qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_APPS, MUYU_ADSP_REMOTE_PID, &gPart);
  gHavePart = (s->partition == 0);
  if (gHavePart) {
    const uint16_t ids[5] = {MUYU_ADSP_ITEM_SMP2P_IN, MUYU_ADSP_ITEM_SMP2P_OUT, MUYU_ADSP_ITEM_GLINK_DESC,
                             MUYU_ADSP_ITEM_GLINK_TX, MUYU_ADSP_ITEM_GLINK_RX};
    for (unsigned i = 0; i < 5u; ++i) {
      if (item(ids[i], nullptr)) s->items |= 1u << i;
    }
  }
  QcomSmemPartition global;
  if (!qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global)) s->items |= 1u << 9;
  if (volatile uint8_t *in = item(MUYU_ADSP_ITEM_SMP2P_IN, nullptr)) {
    QcomSmp2p view = {};
    view.in = reinterpret_cast<volatile uint32_t *>(in);
    view.local_pid = 0;
    view.remote_pid = MUYU_ADSP_REMOTE_PID;
    const int index = qcom_smp2p_check_in(view.in, 0, MUYU_ADSP_REMOTE_PID) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
    if (index >= 0) s->slave = static_cast<int32_t>(qcom_smp2p_in_value(&view, index));
  }
  const uint32_t up = 0xffffu;
  s->aoss = ((rd(gAoss, 0) == 0x4d41494cu) ? (1u << 12) : 0u) |
            ((rd(gAoss, 0x0c) == up) ? (1u << 8) : 0u) |
            ((rd(gAoss, 0x24) == up) ? (1u << 9) : 0u) |
            ((rd(gAoss, 0x14) == up) ? (1u << 10) : 0u) |
            ((rd(gAoss, 0x2c) == up) ? (1u << 11) : 0u);
  s->rscId = rd(gRsc, 0);
  readCrashReason(s->crash, sizeof s->crash);
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.slave = s->slave;
  strlcpy(gStatus.crash, s->crash, sizeof gStatus.crash);
  if (gStateLock) IOLockUnlock(gStateLock);
}

// ---- RPMh proxy votes ----
bool readCmdDb(uint8_t *copy)
{
  Window db = {};
  if (!mapWindow(db, MUYU_ADSP_CMD_DB, MUYU_ADSP_CMD_DB_SIZE)) return false;
  for (uint64_t i = 0; i < MUYU_ADSP_CMD_DB_SIZE; i += 4) {
    const uint32_t w = rd(db, i);
    memcpy(copy + i, &w, 4);
  }
  unmapWindow(db);
  return true;
}

QcomRpmhResource gLcx, gLmx;
bool gVoted = false;

int writeBatch(const uint32_t *addresses, const uint32_t *values, unsigned count, const char *why)
{
  if (!count || count > 3u) return -22;
  piano_rpmh_cmd batch[3];
  for (unsigned i = 0; i < count; ++i) batch[i] = {addresses[i], values[i], 1u};
  const int kr = piano_rpmh_write_batch(0u, batch, count);
  const int rc = kr == 0 ? 0 : kr == 6 ? -16 : kr == 49 ? -60 : -5;
  say("rsc: %s count %u v0=%u v1=%u rc=%d (kr=%d)", why, count, values[0], count > 1 ? values[1] : 0u, rc, kr);
  return rc;
}

int voteRails(uint32_t lcx, uint32_t lmx, const char *why)
{
  const uint32_t addrs[2] = {gLcx.address, gLmx.address};
  const uint32_t vals[2] = {lcx, lmx};
  return writeBatch(addrs, vals, 2u, why);
}

int vrmEnableImpl(const char *resource, uint32_t millivolts)
{
  if (!resource || !resource[0]) return -22;
  uint8_t *db = static_cast<uint8_t *>(IOMallocData(MUYU_ADSP_CMD_DB_SIZE));
  if (!db) return -12;
  QcomRpmhResource vrm = {};
  const bool found = readCmdDb(db) && !qcom_cmd_db_find(db, MUYU_ADSP_CMD_DB_SIZE, resource, &vrm);
  IOFreeData(db, MUYU_ADSP_CMD_DB_SIZE);
  if (!found || !vrm.address) return -2;
  if (millivolts > 0) {
    const uint32_t addrs[3] = {vrm.address, vrm.address + 8u, vrm.address + 4u};
    const uint32_t vals[3] = {millivolts, 7u, 1u};
    return writeBatch(addrs, vals, 3u, resource);
  }
  const uint32_t addrs[2] = {vrm.address + 8u, vrm.address + 4u};
  const uint32_t vals[2] = {7u, 1u};
  return writeBatch(addrs, vals, 2u, resource);
}

void dropVotes()
{
  if (gVoted) {
    (void)voteRails(0u, 0u, "proxy votes off");
    gVoted = false;
  }
}

// ---- SCM (standalone mutex, never referencing external MuyuGpu symbols) ----
Sm8750Scm gScm;
void scmLock(void *) { IOLockLock(gScmLock); }
void scmUnlock(void *) { IOLockUnlock(gScmLock); }
const Sm8750ScmOps gScmOps = {nullptr, Sm8750ScmSmcInstruction, nowUs, sleepUs, scmLock, scmUnlock, nullptr, nullptr};

template <typename F>
bool secureCall(const char *what, F call)
{
  say("smc: %s: calling", what);
  IOSleep(20);
  Sm8750SmcResult r = {};
  const uint64_t t0 = nowUs(nullptr);
  const Sm8750ScmStatus status = call(&r);
  const uint64_t us = nowUs(nullptr) - t0;
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.scmX0 = r.x0;
  gStatus.scmX1 = r.x1;
  if (gStateLock) IOLockUnlock(gStateLock);
  say("smc: %s: %s (status %d x0 %lld x1 %#llx smcs %u irq %u wq %u busy %u; %llu us)", what,
      status == Sm8750ScmOk ? "ok" : "FAILED", static_cast<int>(status), static_cast<long long>(r.x0),
      static_cast<unsigned long long>(r.x1), r.calls, r.interrupted, r.waitq, r.busy, static_cast<unsigned long long>(us));
  return status == Sm8750ScmOk;
}

void shutdownPas(uint32_t pas)
{
  const uint64_t args[4] = {pas, 0, 0, 0};
  char what[32];
  snprintf(what, sizeof what, "PAS %u shutdown", pas);
  (void)secureCall(what, [&](Sm8750SmcResult *out) {
    return Sm8750ScmCall(&gScm, SM8750_SCM_FID(0, Sm8750ScmSvcPil, 0x06), SM8750_SCM_ARGS(1, 0, 0, 0, 0), args, out);
  });
}

void shutdownDsp(bool dtb, bool adsp)
{
  if (adsp) shutdownPas(MUYU_ADSP_PAS_ADSP);
  if (dtb) shutdownPas(MUYU_ADSP_PAS_DTB);
}

void cleanToPoc(const void *start, size_t length)
{
  uint64_t ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15u);
  for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1);
       a < reinterpret_cast<uintptr_t>(start) + length; a += line) {
    __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

struct Image {
  void *file = nullptr;
  uint64_t size = 0;
  QcomMdtImage mdt = {};
  IOBufferMemoryDescriptor *meta = nullptr;
};
Image gDtbImage, gAdspImage;

int fileRead(void *context, uint64_t offset, void *to, size_t length) { return muyu_adsp_fw_read(context, offset, to, length); }

void releaseImage(Image &img)
{
  if (img.file) muyu_adsp_fw_close(img.file);
  if (img.meta) img.meta->release();
  img.file = nullptr;
  img.meta = nullptr;
}

int openImage(Image &img, const char *path)
{
  int rc = muyu_adsp_fw_open(path, &img.file, &img.size);
  if (rc) {
    img.file = nullptr;
    return rc;
  }
  rc = qcom_mdt_parse(&img.mdt, img.size, fileRead, img.file);
  return rc ? (1000 - rc) : 0;
}

int prepareMetadata(Image &img, uint64_t *phys)
{
  const uint64_t bytes = qcom_mdt_metadata_size(&img.mdt);
  img.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes, 0xfffffffffffff000ull);
  if (!img.meta || img.meta->prepare() != kIOReturnSuccess) return -12;
  uint8_t *va = static_cast<uint8_t *>(img.meta->getBytesNoCopy());
  if (!va || qcom_mdt_metadata(&img.mdt, fileRead, img.file, va, bytes)) return -5;
  cleanToPoc(va, bytes);
  *phys = img.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
  say("metadata: %llu bytes at %#llx (%s)", static_cast<unsigned long long>(bytes),
      static_cast<unsigned long long>(*phys), img.mdt.relocatable ? "relocatable" : "fixed");
  return (*phys && !(*phys & 0xfffull)) ? 0 : -14;
}

IOOptionBits carveoutCache()
{
  return gCfg.mapMode == 1 ? kIOMapPostedWrite : gCfg.mapMode == 2 ? kIOMapInhibitCache : kIOMapWriteCombineCache;
}

void copyOut(volatile uint8_t *to, const uint8_t *from, uint64_t n)
{
  while (n && (reinterpret_cast<uintptr_t>(to) & 7u)) {
    *to++ = *from++;
    --n;
  }
  for (; n >= 8; n -= 8, to += 8, from += 8) {
    uint64_t v = 0;
    memcpy(&v, from, 8);
    *reinterpret_cast<volatile uint64_t *>(to) = v;
  }
  while (n--) *to++ = *from++;
}

void zeroOut(volatile uint8_t *to, uint64_t n)
{
  while (n && (reinterpret_cast<uintptr_t>(to) & 7u)) {
    *to++ = 0;
    --n;
  }
  for (; n >= 8; n -= 8, to += 8) *reinterpret_cast<volatile uint64_t *>(to) = 0;
  while (n--) *to++ = 0;
}

int loadSegments(Image &img, uint64_t base, uint64_t size)
{
  Window region = {};
  const uint64_t span = img.mdt.relocatable ? qcom_mdt_span(&img.mdt) : size;
  if (span < size) size = span;
  if (!mapWindow(region, base, size, carveoutCache())) return -12;
  constexpr size_t kChunk = 256 * 1024;
  uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(kChunk));
  int rc = bounce ? 0 : -12;
  unsigned written = 0;
  for (unsigned i = 0; !rc && i < img.mdt.count; ++i) {
    const QcomMdtSegment &s = img.mdt.segment[i];
    uint64_t at = 0;
    if (!s.load) continue;
    if (qcom_mdt_place(&img.mdt, i, base, size, &at)) {
      rc = -7;
      break;
    }
    volatile uint8_t *to = region.va + at;
    for (uint64_t done = 0; !rc && done < s.file_size;) {
      const size_t n = s.file_size - done < kChunk ? static_cast<size_t>(s.file_size - done) : kChunk;
      if (muyu_adsp_fw_read(img.file, s.file_offset + done, bounce, n)) {
        rc = -5;
        break;
      }
      copyOut(to + done, bounce, n);
      done += n;
    }
    if (!rc && s.memory_size > s.file_size) zeroOut(to + s.file_size, s.memory_size - s.file_size);
    ++written;
  }
  __asm__ volatile("dsb sy" ::: "memory");
  if (bounce) IOFreeData(bounce, kChunk);
  unmapWindow(region);
  say("carveout %#llx + %#llx: %u segments written (%d)", static_cast<unsigned long long>(base),
      static_cast<unsigned long long>(size), written, rc);
  return rc;
}

int startImage(Image &img, const char *name, uint32_t pas, uint64_t base, uint64_t size, int firstStep)
{
  char what[64];
  uint64_t phys = 0;
  if (!size || (base & 0xfffu) || (size & 0xfffu) || qcom_mdt_span(&img.mdt) > size) return -22;
  for (uint64_t off = 0; off < size; off += 4096u) {
    if (!pmap_valid_address(base + off)) continue;
    say("refusing firmware write to XNU-managed page %#llx", static_cast<unsigned long long>(base + off));
    return -22;
  }
  if (!beginStep(firstStep, name)) return 1;
  int rc = prepareMetadata(img, &phys);
  if (rc) return rc;
  setStage(firstStep);

  if (!beginStep(firstStep + 1, name)) return 1;
  snprintf(what, sizeof what, "PAS init_image (%s, PAS %u)", name, pas);
  if (!secureCall(what, [&](Sm8750SmcResult *r) { return Sm8750ScmPasInitImage(&gScm, pas, phys, r); })) return -1;
  setStage(firstStep + 1);

  if (img.mdt.relocatable) {
    if (!beginStep(firstStep + 2, name)) return 1;
    const uint64_t span = qcom_mdt_span(&img.mdt);
    snprintf(what, sizeof what, "PAS mem_setup (%s, %#llx + %#llx)", name, static_cast<unsigned long long>(base),
             static_cast<unsigned long long>(span));
    if (!secureCall(what, [&](Sm8750SmcResult *r) { return Sm8750ScmPasMemSetup(&gScm, pas, base, span, r); })) return -2;
    setStage(firstStep + 2);
  }

  if (!beginStep(firstStep + 3, name)) return 1;
  if ((rc = loadSegments(img, base, size))) return rc;
  setStage(firstStep + 3);

  if (!beginStep(firstStep + 4, name)) return 1;
  snprintf(what, sizeof what, "PAS auth_and_reset (%s, PAS %u)", name, pas);
  if (!secureCall(what, [&](Sm8750SmcResult *r) { return Sm8750ScmPasAuthAndReset(&gScm, pas, r); })) return -3;
  setStage(firstStep + 4);
  return 0;
}

// ---- events & PMIC GLINK protocol loop ----
uint32_t gSlave = 0;
bool gHandedOver = false;

void serviceSmp2p()
{
  if (!gP2p.in) {
    if (volatile uint8_t *in = item(MUYU_ADSP_ITEM_SMP2P_IN, nullptr)) {
      gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
    } else {
      return;
    }
  }
  uint32_t value = 0, changed = 0;
  if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
  if (value != gSlave) say("slave-kernel bits %#x", value);
  gSlave = value;
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.slave = static_cast<int32_t>(value);
  if (gStateLock) IOLockUnlock(gStateLock);

  if (changed & value & MUYU_ADSP_SMP2P_FATAL) {
    if (gStateLock) IOLockLock(gStateLock);
    gStatus.fatalReports++;
    if (gStateLock) IOLockUnlock(gStateLock);
    say("DSP reports FATAL error");
    noteCrash();
    if (gCfg.power > 0) muyupower::invalidatePowerSource();
  }
  if ((value & MUYU_ADSP_SMP2P_HANDOVER) && !gHandedOver) {
    gHandedOver = true;
    piano_rpmh_adsp_handover();
    say("handover: DSP owns its rails");
    dropVotes();
  }
}

void publishBatteryOutsideLock()
{
  if (!gCfg.power) return;
  static uint32_t lastLoggedCycles = 0;
  static bool lastValid = false;
  static uint8_t lastLayout = 0;
  static int64_t lastPct = -1;
  static bool lastOnline = false;
  static bool lastCharging = false;
  static uint32_t lastSetDone = 0;
  static uint32_t lastClim = 0;
  static uint32_t lastIcl = 0;
  static bool lastHold = false;
  static bool lastSuspend = false;

  muyupower::MuyuBatterySnapshot snap;
  IOLockLock(gStateLock);
  snap = gPmic.battmgr.latest;
  IOLockUnlock(gStateLock);

  if (snap.lastSetDone != lastSetDone) {
    lastSetDone = snap.lastSetDone;
    say("battmgr: set #%u tag=%u val=%#x res=%d ok=%u ref=%u th=%u hold=%u susp=%u "
        "appliedClim=%u appliedIcl=%#x rawClim=%u rawIcl=%u",
        snap.lastSetDone, snap.lastSetTag, snap.lastSetValue, snap.lastSetResult,
        snap.policy.writesSucceeded, snap.policy.writesRefused,
        snap.policy.thermalIndexMode ? 1u : 0u, snap.policy.holdActive ? 1u : 0u,
        snap.policy.inputSuspended ? 1u : 0u, snap.policy.appliedChargeLimitUa,
        snap.policy.appliedInputLimitUa, snap.rawChargeLimitUa, snap.rawInputLimitUa);
  }

  const bool milestone =
      ((snap.cyclesDone == 1u || snap.cyclesDone == 2u) && snap.cyclesDone != lastLoggedCycles) ||
      snap.valid != lastValid || snap.layout != lastLayout ||
      (snap.valid && (snap.power.percent != lastPct || snap.power.online != lastOnline ||
                      snap.power.charging != lastCharging ||
                      snap.rawChargeLimitUa != lastClim ||
                      snap.rawInputLimitUa != lastIcl ||
                      snap.policy.holdActive != lastHold ||
                      snap.policy.inputSuspended != lastSuspend));
  if (milestone) {
    lastLoggedCycles = snap.cyclesDone;
    lastValid = snap.valid;
    lastLayout = snap.layout;
    lastPct = snap.valid ? snap.power.percent : -1;
    lastOnline = snap.valid && snap.power.online;
    lastCharging = snap.valid && snap.power.charging;
    lastClim = snap.valid ? snap.rawChargeLimitUa : 0u;
    lastIcl = snap.valid ? snap.rawInputLimitUa : 0u;
    lastHold = snap.valid && snap.policy.holdActive;
    lastSuspend = snap.valid && snap.policy.inputSuspended;
    say("battmgr: cyc=%u layout=%u(assumed=%u) mask=%#llx resp=%u err=%u to=%u st=%d cap=%d "
        "vbat=%d ibat=%d temp=%d cc=%d des=%d full=%d bcyc=%d clim=%u clmax=%d uon=%d vbus=%d "
        "ibus=%d imax=%d icl=%u uadap=%u sign=%u/%u pv=%u",
        snap.cyclesDone, snap.layout, snap.layoutAssumed ? 1u : 0u,
        static_cast<unsigned long long>(snap.validMask), snap.responses, snap.errors, snap.timeouts,
        snap.rawStatus, snap.rawCap, snap.rawVoltUv, snap.rawCurrentUa, snap.rawTemp,
        snap.rawChargeCounter, snap.rawDesign, snap.rawFull, snap.rawCycles,
        snap.rawChargeLimitUa, snap.rawChargeLimitMax, snap.rawUsbOnline, snap.rawUsbVoltUv,
        snap.rawUsbCurrUa, snap.rawUsbMaxUa, snap.rawInputLimitUa, snap.rawAdapterType,
        snap.signLocked ? 1u : 0u, snap.signChargePositive ? 1u : 0u, snap.valid ? 1u : 0u);
  }
  muyupower::publishPowerSource(static_cast<IOService *>(gCfg.powerOwner), snap, {gCfg.emergencySleep});
}

void logPmicEvents(uint32_t events)
{
  const PmicGlinkSnapshot snap = gPmic.snapshot();
  if (events & pianoucsi::kEvReady) {
    say("UCSI ready (v%x.%02x, %u connector(s), connected=%u provider=%u partner=%s orient=%u)",
        snap.ucsiVersion >> 8, snap.ucsiVersion & 0xffu, gPmic.ucsi.cap.connectors, snap.ucsiConnected, snap.ucsiProvider,
        pianoucsi::partnerTypeName(snap.ucsiPartnerType), snap.effectiveOrientation);
  }
  if (events & pianoucsi::kEvStatus) {
    say("UCSI status: connected=%u provider=%u power=%s partner=%s ucsiOrient=%u panOrient=%u effective=%u",
        snap.ucsiConnected, snap.ucsiProvider, pianoucsi::powerModeName(snap.ucsiPowerMode),
        pianoucsi::partnerTypeName(snap.ucsiPartnerType), snap.ucsiOrientation, snap.panOrientation,
        snap.effectiveOrientation);
  }
  if (events & (pianoucsi::kEvFailed | pianoucsi::kEvError)) {
    say("UCSI notice: step=\"%s\" err=\"%s\" (lastErr %#x)", pianoucsi::stepName(gPmic.ucsi.failedStep),
        gPmic.ucsi.failure ? gPmic.ucsi.failure : "-", gPmic.ucsi.lastError);
  }
}

void pmicChannelState(void *, QcomGlinkChannel *, int up)
{
  const uint64_t now = nowMs();
  say("channel PMIC_RTR_ADSP_APPS %s", up ? "up" : "down");
  IOLockLock(gStateLock);
  gPmic.onChannelState(up != 0, now);
  gStatus.glinkIn = gGlink.rx_messages;
  gStatus.glinkOut = gGlink.tx_messages;
  gStatus.versionAgreed = gGlink.version_agreed;
  gStatus.broken = gGlink.broken;
  gStatus.unknownOpens = gGlink.unknown_opens;
  if (up && gStatus.stage >= MuyuAdspGlink && gStatus.stage < MuyuAdspChannelUp) {
    gStatus.stage = MuyuAdspChannelUp;
  }
  IOLockUnlock(gStateLock);
  if (!up && gCfg.power > 0) muyupower::invalidatePowerSource();
}

void pmicChannelReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
  const uint64_t now = nowMs();
  IOLockLock(gStateLock);
  const uint32_t events = gPmic.receive(data, length, now);
  IOLockUnlock(gStateLock);
  if (events & (pianoucsi::kEvReady | pianoucsi::kEvStatus | pianoucsi::kEvFailed | pianoucsi::kEvError)) {
    logPmicEvents(events);
  }
  if (events & kEvBattery) publishBatteryOutsideLock();
}

void pumpPmicSends()
{
  if (!gPmicChannel || !gPmicChannel->up) return;
  for (unsigned n = 0; n < 16u; ++n) {
    TxRequest req;
    const uint64_t now = nowMs();
    IOLockLock(gStateLock);
    const bool have = gPmic.takeRequest(req, now);
    IOLockUnlock(gStateLock);
    if (!have) break;
    const int rc = qcom_glink_send(&gGlink, gPmicChannel, req.data, req.length);
    IOLockLock(gStateLock);
    gPmic.requestSent(rc == QcomGlinkOk, now);
    IOLockUnlock(gStateLock);
    if (rc != QcomGlinkOk) break;
  }
}

QcomGlinkChannel *gAudioChannel = nullptr;
uint8_t gAudioStorage[20 * 512];
muyuaudio::AudioGpr gAudio;
IOLock *gAudioLock = nullptr;
#include "MuyuPlayback.inc"
#include "MuyuCapture.inc"

void muyuAudioRunning(void *, int out, int in)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  const bool wasOut = playback.requested;
  playback.requested = out != 0;
  if (out && !wasOut) ++playback.playbackEpoch;
  if (gCfg.coreAudioMic) capture.requestLocked(in != 0);
  IOLockUnlock(gAudioLock);
  wake(kEvSend);
}

unsigned muyuAudioPlay(void *, const int16_t *, unsigned) { return 0; }

unsigned muyuAudioCapture(void *, int16_t *dst, unsigned frames)
{
  if (!gCfg.coreAudioMic || !gAudioLock || !dst || !frames) return 0;
  IOLockLock(gAudioLock);
  const unsigned n = capture.popLocked(dst, frames);
  IOLockUnlock(gAudioLock);
  return n;
}

void muyuAudioControl(void *, int level, int muted)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  if (level >= 0) playback.volume = level > 100 ? 100u : uint32_t(level);
  if (muted >= 0) playback.mute = muted != 0;
  const uint32_t gainQ15 = playback.mute ? 0u : uint32_t(erhai_output_volume_q15(int(playback.volume)));
  const uint32_t gainLeftQ15 =
      uint32_t(muyuaudio::muyu_channel_gain_q15(int(playback.volume), int(playback.volumeLeft), playback.mute));
  const uint32_t gainRightQ15 =
      uint32_t(muyuaudio::muyu_channel_gain_q15(int(playback.volume), int(playback.volumeRight), playback.mute));
  IOLockUnlock(gAudioLock);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    owner->setProperty("PlaybackGainQ15", gainQ15, 32);
    owner->setProperty("PlaybackGainLeftQ15", gainLeftQ15, 32);
    owner->setProperty("PlaybackGainRightQ15", gainRightQ15, 32);
  }
}

void muyuAudioChannelControl(void *, int left, int right)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  if (left >= 0) playback.volumeLeft = left > 100 ? 100u : uint32_t(left);
  if (right >= 0) playback.volumeRight = right > 100 ? 100u : uint32_t(right);
  const uint32_t gainLeftQ15 =
      uint32_t(muyuaudio::muyu_channel_gain_q15(int(playback.volume), int(playback.volumeLeft), playback.mute));
  const uint32_t gainRightQ15 =
      uint32_t(muyuaudio::muyu_channel_gain_q15(int(playback.volume), int(playback.volumeRight), playback.mute));
  IOLockUnlock(gAudioLock);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    owner->setProperty("PlaybackGainLeftQ15", gainLeftQ15, 32);
    owner->setProperty("PlaybackGainRightQ15", gainRightQ15, 32);
  }
}

int muyuAudioPower(void *, int sleep)
{
  if (!gAudioLock || !__atomic_load_n(&gStarted, __ATOMIC_ACQUIRE) || stopRequested()) return 0;
  IOLockLock(gAudioLock);
  playback.sleeping = sleep != 0;
  capture.sleeping = sleep != 0;
  if (!sleep && capture.want) ++capture.epoch;
  const uint32_t seq = ++playback.sleepReqSeq;
  const uint32_t capSeq = ++capture.sleepReqSeq;
  IOLockUnlock(gAudioLock);
  wake(kEvSend);
  const uint64_t limitMs = sleep ? 1500ULL : 500ULL;
  const uint64_t deadline = nowMs() + limitMs;
  while (nowMs() < deadline && !stopRequested()) {
    IOLockLock(gAudioLock);
    const bool done = playback.sleepAckSeq == seq && (!capture.enabled() || capture.sleepAckSeq == capSeq);
    IOLockUnlock(gAudioLock);
    if (done) return 0;
    IOSleep(10);
  }
  return sleep ? -1 : 0;
}

void muyuAudioInputControl(void *, int level, int muted)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  capture.controlLocked(level, muted);
  const uint32_t curLevel = capture.level;
  const bool curMute = capture.mute;
  IOLockUnlock(gAudioLock);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    owner->setProperty("CaptureInputLevel", curLevel, 32);
    owner->setProperty("CaptureInputGainQ15",
                       uint64_t(curMute ? 0 : piano_audio_input_q15(int(curLevel))), 32);
    owner->setProperty("CaptureInputMute", curMute ? kOSBooleanTrue : kOSBooleanFalse);
  }
}

void muyuAudioBindOutput(void *, const PianoOutputSink *sink)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  playback.outputSink = sink ? *sink : PianoOutputSink{};
  IOLockUnlock(gAudioLock);
}

const PianoPcmTransport kMuyuPcmTransport = {
    "Muyu AudioReach",
    nullptr,
    480u * 4u,
    480u * 2u,
    muyuAudioRunning,
    muyuAudioPlay,
    muyuAudioCapture,
    muyuAudioControl,
    muyuAudioInputControl,
    muyuAudioBindOutput,
    muyuAudioChannelControl,
    muyuAudioPower,
};

void audioState(void *, QcomGlinkChannel *, int up)
{
  gAudio.state(up != 0, nowMs());
  say("audio adsp_apps %s", up ? "up" : "down");
}

void audioReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
  uint32_t status = 0;
  const uint64_t rxTime = mach_absolute_time();
  playback.receive(data, length, rxTime);
  capture.receive(data, length);
  if (gAudio.receive(data, length, nowMs(), status))
    say("audio GPR reply token=%u op=%#x status=%#x ready=%u", gAudio.token,
        muyuaudio::AudioGpr::word(data + 20), status, unsigned(gAudio.ready));
}

void pumpAudio()
{
  if (!gAudio.deadline) return;
  const uint64_t now = nowMs();
  if (gGlink.broken || (gSlave & MUYU_ADSP_SMP2P_FATAL) || now >= gAudio.deadline ||
      (now >= gAudio.next && gAudio.attempts >= 20)) {
    say("audio GPR stopped attempts=%u waiting=%u broken=%u slave=%#x",
        gAudio.attempts, unsigned(gAudio.waiting), unsigned(gGlink.broken), gSlave);
    gAudio.state(false, now);
    return;
  }
  if (!gAudioChannel || !gAudioChannel->up || now < gAudio.next) return;
  const uint32_t packet[] = {0x1860, 0x302, 3, 1, gAudio.token + 1, 0x01001021};
  const int rc = qcom_glink_send(&gGlink, gAudioChannel, packet, sizeof packet);
  if (rc == QcomGlinkAgain) {
    gAudio.next = now + 25;
  } else if (rc != QcomGlinkOk) {
    say("audio GPR send failed rc=%d", rc);
    gAudio.state(false, now);
  } else {
    ++gAudio.token;
    ++gAudio.attempts;
    gAudio.waiting = true;
    gAudio.next = now + 800;
    say("audio GET_SPF_STATE token=%u", gAudio.token);
  }
}

void serviceGlink()
{
  if (!gGlinkStarted) return;
  if (!gGlink.rx.data) {
    uint32_t size = 0;
    if (volatile uint8_t *rx = item(MUYU_ADSP_ITEM_GLINK_RX, &size)) {
      qcom_glink_set_rx(&gGlink, rx, size);
      say("GLINK: DSP RX FIFO ready (%u bytes)", size);
    }
  }
  const bool wasAgreed = gGlink.version_agreed;
  qcom_glink_poll(&gGlink);
  if (gGlink.rx.head) gLastRxHead = *gGlink.rx.head;
  if (!wasAgreed && gGlink.version_agreed) say("GLINK: version agreed (features %#x)", gGlink.features);
  if (gGlink.version_agreed && gStatus.stage >= MuyuAdspReady && gStatus.stage < MuyuAdspGlink) {
    setStage(MuyuAdspGlink);
  }

  const uint64_t now = nowMs();
  IOLockLock(gStateLock);
  const uint32_t events = gPmic.tick(now);
  gStatus.glinkIn = gGlink.rx_messages;
  gStatus.glinkOut = gGlink.tx_messages;
  gStatus.versionAgreed = gGlink.version_agreed;
  gStatus.broken = gGlink.broken;
  gStatus.unknownOpens = gGlink.unknown_opens;
  if (gPmicChannel && gPmicChannel->up && gStatus.stage >= MuyuAdspGlink && gStatus.stage < MuyuAdspChannelUp) {
    gStatus.stage = MuyuAdspChannelUp;
  }
  IOLockUnlock(gStateLock);
  if (events & (pianoucsi::kEvReady | pianoucsi::kEvStatus | pianoucsi::kEvFailed | pianoucsi::kEvError)) {
    logPmicEvents(events);
  }
  if (events & kEvBattery) publishBatteryOutsideLock();
  pumpPmicSends();
  pumpAudio();
  playback.tick();
  capture.tick(!(playback.running && playback.seq.state == ArSeqWaiting));
}

void service(uint32_t bits)
{
  if ((bits & kEvAop) && gQmp.ram) qcom_qmp_step(&gQmp);
  if (bits & (kEvSmp2p | kEvGlink | kEvSend)) serviceSmp2p();
  if (bits & (kEvGlink | kEvSend)) serviceGlink();
}

template <typename F>
bool waitUntil(uint32_t ms, F done)
{
  uint64_t deadline = 0;
  clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
  while (!done() && !stopRequested()) {
    const uint64_t now = mach_absolute_time();
    if (now >= deadline) return done();
    uint64_t left = 0;
    absolutetime_to_nanoseconds(deadline - now, &left);
    service(waitEvents(static_cast<uint32_t>(left / 1000000ULL) + 1u));
  }
  return done();
}

bool enableDoorbells()
{
  const uint32_t enable[3] = {
      ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_SMP2P),
      ipccId(MUYU_ADSP_IPCC_CLIENT_LPASS, MUYU_ADSP_IPCC_SIG_GLINK_QMP),
      ipccId(MUYU_ADSP_IPCC_CLIENT_AOP, MUYU_ADSP_IPCC_SIG_GLINK_QMP),
  };
  const uint32_t cfg = rd(gIpcc, kIpccConfig);
  if (cfg & kIpccClearOnRecvRd) wr(gIpcc, kIpccConfig, cfg & ~kIpccClearOnRecvRd);
  for (unsigned i = 0; i < 3u; ++i) wr(gIpcc, kIpccRecvDisable, enable[i]);
  for (unsigned n = 0; n < 32u; ++n) {
    const uint32_t id = rd(gIpcc, kIpccRecvId);
    if (id == kIpccNone) break;
    if (id != enable[0] && id != enable[1] && id != enable[2]) wr(gIpcc, kIpccRecvDisable, id);
    wr(gIpcc, kIpccRecvClear, id);
  }
  uint32_t readback = 0;
  uint64_t router = 0;
  const IOReturn rc = armcpu_spi_attach(MUYU_ADSP_IPCC_INTID, false, ipccIrq, nullptr, &readback, &router);
  if (rc == kIOReturnSuccess && (readback & 0x7u) == 0x3u) {
    gIrqAttached = true;
    say("irq: SPI %u (INTID %u) attached (readback %#x)", MUYU_ADSP_IPCC_SPI, MUYU_ADSP_IPCC_INTID, readback);
  } else {
    if (rc == kIOReturnSuccess) (void)armcpu_spi_set_enabled(MUYU_ADSP_IPCC_INTID, false);
    gIrqAttached = false;
    say("irq: SPI %u attach rc %#x readback %#x; falling back to 20 ms IPCC poll", MUYU_ADSP_IPCC_SPI, unsigned(rc), readback);
  }
  if (gStateLock) IOLockLock(gStateLock);
  gStatus.irqAttached = gIrqAttached ? 1u : 0u;
  if (gStateLock) IOLockUnlock(gStateLock);
  for (unsigned i = 0; i < 3u; ++i) wr(gIpcc, kIpccRecvEnable, enable[i]);
  gDoorbellsOn = true;
  return true;
}

int openPair(Image &dtb, Image &adsp, const char *source, char *path, size_t size)
{
  const bool modem = !strcmp(source, "modem:");
  snprintf(path, size, modem ? "%sadsp_dtb" : "%s/adsp_dtb.mbn", source);
  int rc = openImage(dtb, path);
  if (rc) return rc;
  snprintf(path, size, modem ? "%sadsp" : "%s/adsp.mbn", source);
  if ((rc = openImage(adsp, path))) releaseImage(dtb);
  return rc;
}

int openFirmware(Image &dtb, Image &adsp, char *path, size_t size, const char *chosen)
{
  static const uint32_t pauses[] = {1, 2, 4, 8, 16, 30};
  const char *source = (chosen && chosen[0]) ? chosen : "modem:";
  for (unsigned i = 0;; ++i) {
    if (stopRequested()) return EINTR;
    const int rc = openPair(dtb, adsp, source, path, size);
    if (!rc) return 0;
    if (rc != ENOENT && rc != ENXIO && rc != EIO) return rc;
    if (i == sizeof pauses / sizeof pauses[0]) return rc;
    if (!i) say("firmware not readable yet (%s: %d); retrying", path, rc);
    for (uint32_t s = 0; s < pauses[i] * 10u && !stopRequested(); ++s) IOSleep(100);
  }
}

uint8_t *allocIntent(uint32_t size) { return static_cast<uint8_t *>(IOMallocData(size)); }
void freeIntent(uint8_t *data, uint32_t size) { IOFreeData(data, size); }

bool startGlink()
{
  say("GLINK: SMEM items 478/479 (%u B FIFO), channel PMIC_RTR_ADSP_APPS", MUYU_ADSP_GLINK_FIFO);
  int rc = allocItem(MUYU_ADSP_ITEM_GLINK_DESC, 32u);
  if (!rc) rc = allocItem(MUYU_ADSP_ITEM_GLINK_TX, MUYU_ADSP_GLINK_FIFO);
  uint32_t size = 0;
  volatile uint8_t *desc = item(MUYU_ADSP_ITEM_GLINK_DESC, nullptr);
  volatile uint8_t *txf = item(MUYU_ADSP_ITEM_GLINK_TX, &size);
  if (rc || !desc || !txf) {
    failStage(MuyuAdspGlink, rc ? rc : -2);
    return false;
  }
  volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(desc);
  const QcomGlinkFifo tx = {&d[1], &d[0], txf, size};
  const QcomGlinkFifo rx = {&d[3], &d[2], nullptr, 0};
  qcom_glink_init(&gGlink, tx, rx, kickGlink, nullptr);
  gGlink.dynamic_intents = 1u;
  gGlink.intent_alloc = allocIntent;
  gGlink.intent_free = freeIntent;
  const QcomGlinkClient client = {pmicChannelState, pmicChannelReceive};
  gPmicChannel = qcom_glink_channel(&gGlink, "PMIC_RTR_ADSP_APPS", kPmicIntentSize, kPmicIntentCount, gPmicStorage,
                                    &client, nullptr, 1);
  if (!gPmicChannel) {
    failStage(MuyuAdspGlink, -12);
    return false;
  }
  if (gCfg.audio) {
    const QcomGlinkClient audioClient = {audioState, audioReceive};
    gAudioChannel = qcom_glink_channel(&gGlink, "adsp_apps", 512, 20, gAudioStorage,
                                       &audioClient, nullptr, 0);
    say("audio adsp_apps %s", gAudioChannel ? "registered" : "registration failed");
    if (gAudioChannel) gAudio.deadline = nowMs() + 15000;
  }
  gGlinkStarted = true;
  serviceGlink();
  return true;
}

bool coldStart(const MuyuAdspSurvey &surveyed)
{
  // If ADSP is already ready and healthy (warm reboot / pre-booted), skip PAS and attach directly.
  if (surveyed.slave > 0 && (surveyed.slave & MUYU_ADSP_SMP2P_READY) && !(surveyed.slave & MUYU_ADSP_SMP2P_FATAL)) {
    say("ADSP already running (slave-kernel %#x), attaching doorbells + GLINK directly", surveyed.slave);
    if ((surveyed.items & (1u << 1)) != 0) {
      if (volatile uint8_t *out = item(MUYU_ADSP_ITEM_SMP2P_OUT, nullptr)) {
        gP2p.out = reinterpret_cast<volatile uint32_t *>(out);
        gP2p.local_pid = 0;
        gP2p.remote_pid = MUYU_ADSP_REMOTE_PID;
      }
    } else if (allocItem(MUYU_ADSP_ITEM_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES) == 0) {
      qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(MUYU_ADSP_ITEM_SMP2P_OUT, nullptr)), 0,
                          MUYU_ADSP_REMOTE_PID);
      gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
    }
    setStage(MuyuAdspSmp2p);
    if (!beginStep(MuyuAdspDoorbells, "IPCC 0x406000")) return false;
    enableDoorbells();
    setStage(MuyuAdspDoorbells);
    setStage(MuyuAdspReady);
    return true;
  }

  Image &dtb = gDtbImage, &adsp = gAdspImage;
  char path[112] = "";
  const char *chosen = gCfg.fwDir[0] ? gCfg.fwDir : nullptr;
  if (!beginStep(MuyuAdspFirmware, chosen ? chosen : "modem_a/modem_b image/ via NativeUfs")) return false;
  int rc = openFirmware(dtb, adsp, path, sizeof path, chosen);
  if (rc) {
    noteText("fw: ", path);
    failStage(MuyuAdspFirmware, rc);
    return false;
  }
  gStatus.adspKib = static_cast<uint32_t>(adsp.size >> 10);
  say("firmware: %s (%u KiB, %u segs; DTB %u segs)", path, gStatus.adspKib, adsp.mdt.count, dtb.mdt.count);
  setStage(MuyuAdspFirmware);

  if (!beginStep(MuyuAdspSmp2p, "SMEM item 429 (TCSR mutex 3)")) {
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }
  if ((rc = allocItem(MUYU_ADSP_ITEM_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES))) {
    failStage(MuyuAdspSmp2p, rc);
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }
  qcom_smp2p_init_out(&gP2p, reinterpret_cast<volatile uint32_t *>(item(MUYU_ADSP_ITEM_SMP2P_OUT, nullptr)), 0,
                      MUYU_ADSP_REMOTE_PID);
  gStopEntry = qcom_smp2p_add_entry(&gP2p, "master-kernel");
  setStage(MuyuAdspSmp2p);

  if (!beginStep(MuyuAdspDoorbells, "IPCC 0x406000 (SPI 229 / poll fallback)")) {
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }
  enableDoorbells();
  kickSmp2p();
  setStage(MuyuAdspDoorbells);

  if (gCfg.qmp) {
    if (!beginStep(MuyuAdspLoadState, "AOSS QMP load_state=adsp")) {
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAoss.va), MUYU_ADSP_AOSS_SIZE, kickAop, nullptr);
    for (int phase = 0; phase < 4 && qcom_qmp_step(&gQmp) > 0 && gQmp.state != QcomQmpOpen; ++phase) {
      waitUntil(1000u, [] { return qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0; });
    }
    if (gQmp.state != QcomQmpOpen) {
      failStage(MuyuAdspLoadState, gQmp.state);
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    qcom_qmp_send(&gQmp, "{class: image, res: load_state, name: adsp, val: on}");
    if (!waitUntil(1000u, [] { return qcom_qmp_step(&gQmp) == QcomQmpOpen; })) {
      qcom_qmp_abandon(&gQmp);
      failStage(MuyuAdspLoadState, -60);
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    say("qmp: AOP took load_state=adsp");
    setStage(MuyuAdspLoadState);
  }

  if (gCfg.rpmh) {
    if (!beginStep(MuyuAdspRails, "cmd-db lcx.lvl/lmx.lvl proxy votes")) {
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(MUYU_ADSP_CMD_DB_SIZE));
    uint32_t lcx = 0, lmx = 0;
    const bool ok = db && readCmdDb(db) && !qcom_cmd_db_find(db, MUYU_ADSP_CMD_DB_SIZE, "lcx.lvl", &gLcx) &&
                    !qcom_cmd_db_find(db, MUYU_ADSP_CMD_DB_SIZE, "lmx.lvl", &gLmx) &&
                    !qcom_rpmh_level_index(&gLcx, 0xffffffffu, &lcx) &&
                    !qcom_rpmh_level_index(&gLmx, 0xffffffffu, &lmx);
    if (db) IOFreeData(db, MUYU_ADSP_CMD_DB_SIZE);
    if (!ok) {
      failStage(MuyuAdspRails, -2);
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    gVoted = true;
    if ((rc = voteRails(lcx, lmx, "proxy votes for ADSP start"))) {
      failStage(MuyuAdspRails, rc);
      dropVotes();
      releaseImage(dtb);
      releaseImage(adsp);
      return false;
    }
    setStage(MuyuAdspRails);
  }

  rc = startImage(dtb, "DTB", MUYU_ADSP_PAS_DTB, MUYU_ADSP_DTB_BASE, MUYU_ADSP_DTB_SIZE, MuyuAdspDtbMeta);
  if (rc) {
    if (rc < 0) {
      const int step = static_cast<int>(gCurrentStep);
      failStage(step, rc);
      if (step > MuyuAdspDtbInit) shutdownDsp(true, false);
      dropVotes();
    }
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }

  rc = startImage(adsp, "ADSP", MUYU_ADSP_PAS_ADSP, MUYU_ADSP_IMAGE_BASE, MUYU_ADSP_IMAGE_SIZE, MuyuAdspMeta);
  if (rc) {
    if (rc < 0) {
      const int step = static_cast<int>(gCurrentStep);
      failStage(step, rc);
      shutdownDsp(true, step > MuyuAdspInit);
      dropVotes();
    }
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }

  if (!beginStep(MuyuAdspReady, "SMP2P slave-kernel ready")) {
    releaseImage(dtb);
    releaseImage(adsp);
    return false;
  }
  const uint64_t began = mach_absolute_time();
  const bool ready = waitUntil(5000u, [] { return (gSlave & (MUYU_ADSP_SMP2P_READY | MUYU_ADSP_SMP2P_FATAL)) != 0; });
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
  gStatus.readyMs = static_cast<uint32_t>(ns / 1000000ULL);
  releaseImage(dtb);
  releaseImage(adsp);
  if (!ready || (gSlave & MUYU_ADSP_SMP2P_FATAL)) {
    noteCrash();
    failStage(MuyuAdspReady, ready ? -5 : -60);
    shutdownDsp(true, true);
    if (!gHandedOver) dropVotes();
    return false;
  }
  say("ready after %u ms", gStatus.readyMs);
  setStage(MuyuAdspReady);
  return true;
}

void adspThread(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "muyu-adsp-glink");
  int which = 0;
  if (!mapAll(&which)) {
    failStage(MuyuAdspMapped, which);
    return;
  }
  setStage(MuyuAdspMapped);
  MuyuAdspSurvey sv;
  surveyImpl(&sv);
  setStage(MuyuAdspSurveyed);

  if (!coldStart(sv) || !startGlink()) return;

  uint64_t lastLoopMs = nowMs();
  while (!stopRequested()) {
    const uint64_t now = nowMs();
    if (now > lastLoopMs + 1500ULL) {
      playback.adjustAfterSleep(now - lastLoopMs);
      capture.adjustAfterSleep(now - lastLoopMs);
    }
    lastLoopMs = now;
    IOLockLock(gStateLock);
    uint64_t dl = gPmic.deadline(now);
    IOLockUnlock(gStateLock);
    const uint64_t audioDl = playback.nextDeadline(now);
    if (audioDl && (!dl || audioDl < dl)) dl = audioDl;
    const uint64_t capDl = capture.nextDeadline(now);
    if (capDl && (!dl || capDl < dl)) dl = capDl;
    if (gAudio.deadline) {
      const uint64_t due = gAudio.next && gAudio.next < gAudio.deadline ? gAudio.next : gAudio.deadline;
      if (!dl || due < dl) dl = due;
    }
    uint32_t waitMs = 0;
    if (dl) waitMs = dl <= now ? 1u : static_cast<uint32_t>(dl - now > 1000ULL ? 1000u : dl - now);
    const uint32_t bits = waitEvents(waitMs);
    if (bits & kEvStop || stopRequested()) break;
    service(bits | (dl ? kEvGlink : 0u));
  }
  if (capture.active() && !gGlink.broken && !(gSlave & MUYU_ADSP_SMP2P_FATAL)) capture.requestStopFromThread();
  if ((playback.running && gCfg.coreAudio) || capture.active()) {
    if (playback.running && gCfg.coreAudio) playback.amps.muteOnly();
    const uint64_t audioStopDeadline = nowMs() + 1200ULL;
    while (((playback.running && gCfg.coreAudio) || capture.active()) && !gGlink.broken &&
           !(gSlave & MUYU_ADSP_SMP2P_FATAL) && nowMs() < audioStopDeadline) {
      service(kEvGlink | kEvSend);
      if (!(playback.running && gCfg.coreAudio) && !capture.active()) break;
      IOSleep(5);
    }
  }
  if (capture.active()) capture.abortOnShutdown();
  if (playback.running) playback.finish();
  if (gCfg.power >= 2 && gPmicChannel && gPmicChannel->up && !gGlink.broken) {
    IOLockLock(gStateLock);
    bool flush = gPmic.battmgr.beginStop(nowMs());
    const bool modClim = gPmic.battmgr.policy.modifiedChargeLimit;
    const bool modIcl = gPmic.battmgr.policy.modifiedInputLimit;
    IOLockUnlock(gStateLock);
    if (flush) {
      say("battmgr: beginStop flushing restore writes (modClim=%u modIcl=%u)",
          modClim ? 1u : 0u, modIcl ? 1u : 0u);
      const uint64_t stopDeadline = nowMs() + 500ULL;
      while (nowMs() < stopDeadline) {
        serviceGlink();
        IOLockLock(gStateLock);
        flush = gPmic.battmgr.hasPendingStopWork();
        IOLockUnlock(gStateLock);
        if (!flush || gGlink.broken) break;
        (void)waitEvents(20u);
      }
      IOLockLock(gStateLock);
      const bool pending = gPmic.battmgr.hasPendingStopWork();
      const uint32_t ok = gPmic.battmgr.policy.writesSucceeded;
      const uint32_t ref = gPmic.battmgr.policy.writesRefused;
      const uint32_t appClim = gPmic.battmgr.policy.appliedChargeLimitUa;
      const uint32_t appIcl = gPmic.battmgr.policy.appliedInputLimitUa;
      IOLockUnlock(gStateLock);
      say("battmgr: beginStop done (pending=%u ok=%u ref=%u appliedClim=%u appliedIcl=%#x)",
          pending ? 1u : 0u, ok, ref, appClim, appIcl);
    }
  }
  if (gIrqAttached) (void)armcpu_spi_set_enabled(MUYU_ADSP_IPCC_INTID, false);
  say("adspThread exiting (stop requested)");
}

}  // namespace

const char *muyu_adsp_stage_name(int s)
{
  switch (s) {
    case MuyuAdspIdle: return "idle";
    case MuyuAdspMapped: return "mapped";
    case MuyuAdspSurveyed: return "surveyed";
    case MuyuAdspFirmware: return "firmware";
    case MuyuAdspSmp2p: return "smp2p";
    case MuyuAdspDoorbells: return "doorbells";
    case MuyuAdspLoadState: return "load-state";
    case MuyuAdspRails: return "rails";
    case MuyuAdspDtbMeta: return "dtb-meta";
    case MuyuAdspDtbInit: return "dtb-init";
    case MuyuAdspDtbSetup: return "dtb-mem-setup";
    case MuyuAdspDtbLoad: return "dtb-load";
    case MuyuAdspDtbAuth: return "dtb-auth";
    case MuyuAdspMeta: return "adsp-meta";
    case MuyuAdspInit: return "adsp-init";
    case MuyuAdspSetup: return "adsp-mem-setup";
    case MuyuAdspLoad: return "adsp-load";
    case MuyuAdspAuth: return "adsp-auth";
    case MuyuAdspReady: return "ready";
    case MuyuAdspGlink: return "glink";
    case MuyuAdspChannelUp: return "channel-up";
    default: return "unknown";
  }
}

int muyu_adsp_survey(MuyuAdspSurvey *out)
{
  if (!out) return -22;
  int which = 0;
  if (!mapAll(&which)) {
    *out = {};
    out->mapped = which;
    out->slave = -1;
    return -1;
  }
  if (!gStateLock) gStateLock = IOLockAlloc();
  surveyImpl(out);
  return 0;
}

void muyu_audio_probe_amps(bool pulse)
{
  Window pins;
  // SM8635 TLMM GPIO0 starts at 0x0f100000, SDA44 / SCL45.
  if (!mapWindow(pins, 0x0f12c000, 0x2000)) {
    say("audio I2C GPIO map failed");
    unmapWindow(pins);
    return;
  }
  muyuaudio::AmpBus bus{};
  bus.base = reinterpret_cast<volatile uint32_t *>(pins.va);
  muyuaudio::Survey result{};
  Window reset[4];
  if (pulse) {
    for (unsigned i = 0; i < 4; ++i) {
      const unsigned gpio = muyuaudio::kAmps[i].resetGpio;
      if (!mapWindow(reset[i], 0x0f100000ull + gpio * 4096ull, 4096)) {
        say("audio reset GPIO%u map failed", gpio);
        for (auto &w : reset) unmapWindow(w);
        unmapWindow(pins);
        return;
      }
      bus.reset[i] = reinterpret_cast<volatile uint32_t *>(reset[i].va);
    }
  }
  const bool idle = bus.probe(result, sleepUs, pulse);
  for (unsigned i = 0; i < (pulse ? 6u : 2u); ++i)
    say("audio GPIO%u ctl=%#x io=%#x restored=%#x/%#x",
        i < 2 ? 44u + i : unsigned(muyuaudio::kAmps[i-2].resetGpio),
        bus.ctl[i], bus.initial[i], bus.pin(i)[0], bus.pin(i)[1]);
  if (bus.acquired) {
    say("audio released SDA/SCL=%#x/%#x", bus.released[0], bus.released[1]);
    if (pulse) say("audio reset high IO=%#x/%#x/%#x/%#x", bus.resetHigh[0], bus.resetHigh[1],
                   bus.resetHigh[2], bus.resetHigh[3]);
  } else say("audio GPIO preflight refused");
  for (auto &w : reset) unmapWindow(w);
  unmapWindow(pins);
  if (!idle) {
    say("audio I2C unavailable GPIO44/45 ctl=%#x/%#x", bus.ctl[0], bus.ctl[1]);
    return;
  }
  for (unsigned i = 0; i < 4; ++i)
    say("audio I2C %s addr=%#x %s ID=%#x", muyuaudio::kAmps[i].position,
        unsigned(muyuaudio::kAmps[i].address), pianoaudio::i2cName(bus.errors[i]), unsigned(result.id[i]));
  say("audio I2C responded=%#x matched=%#x", unsigned(result.responded), unsigned(result.matched));
}

void muyu_adsp_start(const MuyuAdspConfig *cfg)
{
  uint32_t expected = 0;
  if (!__atomic_compare_exchange_n(&gStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
  if (cfg) gCfg = *cfg;
  gStateLock = IOLockAlloc();
  gScmLock = IOLockAlloc();
  gAudioLock = IOLockAlloc();
  if (!gStateLock || !gScmLock || !gAudioLock) {
    failStage(MuyuAdspMapped, -12);
    return;
  }
  IOLockLock(gAudioLock);
  playback.targetAtten = gCfg.audioAtten;
  playback.swapLR = gCfg.audioSwapLR;
  IOLockUnlock(gAudioLock);
  if (gCfg.micAdcGain >= 0 || gCfg.micDecGain >= 0) {
    muyucapture::setCaptureHardwareGain(gCfg.micAdcGain, gCfg.micDecGain);
  }
  if (gCfg.power > 0) {
    muyupower::BattmgrConfig pcfg;
    pcfg.enabled = true;
    pcfg.activeMode = gCfg.power >= 2;
    pcfg.xmFastChargeUnlock = gCfg.power >= 2;
    pcfg.chargeLimitPct = gCfg.chargeLimit;
    pcfg.chargeCapMa = gCfg.chargeCapMa;
    pcfg.currentSignMode = gCfg.currentSignMode == 1   ? muyupower::CurrentSignMode::DischargePositive
                           : gCfg.currentSignMode == 2 ? muyupower::CurrentSignMode::ChargePositive
                                                       : muyupower::CurrentSignMode::Auto;
    IOLockLock(gStateLock);
    gPmic.setPowerConfig(pcfg);
    IOLockUnlock(gStateLock);
  }
  Sm8750ScmInit(&gScm, &gScmOps);
  gScm.budget_us = 30u * 1000u * 1000u;
  thread_t t = nullptr;
  if (kernel_thread_start(adspThread, nullptr, &t) != KERN_SUCCESS) {
    failStage(MuyuAdspMapped, -7);
    return;
  }
  thread_deallocate(t);
}

void muyu_adsp_request_stop(void)
{
  __atomic_store_n(&gStopRequested, 1u, __ATOMIC_RELEASE);
  wake(kEvStop);
}

void muyu_adsp_snapshot(MuyuAdspStatus *st, PmicGlinkSnapshot *glink)
{
  if (!gStateLock) {
    if (st) *st = MuyuAdspStatus();
    if (glink) *glink = PmicGlinkSnapshot();
    return;
  }
  IOLockLock(gStateLock);
  if (st) *st = gStatus;
  if (glink) *glink = gPmic.snapshot();
  IOLockUnlock(gStateLock);
}

void muyu_adsp_battery_snapshot(muyupower::MuyuBatterySnapshot *out)
{
  if (!out) return;
  if (!gStateLock) {
    *out = muyupower::MuyuBatterySnapshot();
    return;
  }
  IOLockLock(gStateLock);
  *out = gPmic.battmgr.latest;
  IOLockUnlock(gStateLock);
}

void muyu_adsp_set_charge_limit(uint32_t pct)
{
  if (!gStateLock) return;
  IOLockLock(gStateLock);
  gPmic.battmgr.setChargeLimit(pct, nowMs());
  IOLockUnlock(gStateLock);
  wake(kEvSend);
}

void muyu_adsp_set_charge_cap_ma(uint32_t ma)
{
  if (!gStateLock) return;
  IOLockLock(gStateLock);
  gPmic.battmgr.setChargeCapMa(ma, nowMs());
  IOLockUnlock(gStateLock);
  wake(kEvSend);
}

void muyu_adsp_set_input_suspend(bool suspend)
{
  if (!gStateLock) return;
  IOLockLock(gStateLock);
  gPmic.battmgr.setInputSuspend(suspend, nowMs());
  IOLockUnlock(gStateLock);
  wake(kEvSend);
}

void muyu_adsp_force_battery_refresh(void)
{
  if (!gStateLock) return;
  IOLockLock(gStateLock);
  gPmic.battmgr.forceRefresh(nowMs());
  IOLockUnlock(gStateLock);
  wake(kEvSend);
}

void muyu_adsp_set_audio_atten(uint16_t atten)
{
  const uint16_t clamped = muyuaudio::muyu_clamp_atten(atten);
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  playback.targetAtten = clamped;
  playback.attenDirty = true;
  IOLockUnlock(gAudioLock);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    owner->setProperty("PlaybackAudioAtten", uint64_t(clamped), 32);
  }
  wake(kEvSend);
}

void muyu_adsp_set_audio_swap_lr(bool swapLR)
{
  if (!gAudioLock) return;
  IOLockLock(gAudioLock);
  playback.swapLR = swapLR;
  IOLockUnlock(gAudioLock);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    owner->setProperty("PlaybackSwapLR", swapLR ? kOSBooleanTrue : kOSBooleanFalse);
  }
}

void muyu_adsp_set_mic_gain(int adcGain, int decGain)
{
  muyucapture::setCaptureHardwareGain(adcGain, decGain);
  if (auto *owner = static_cast<IOService *>(gCfg.powerOwner)) {
    if (adcGain >= 0) owner->setProperty("CaptureAdcGain", uint64_t(adcGain > 31 ? 31 : adcGain), 32);
    if (decGain >= 0) owner->setProperty("CaptureDecimatorGainDb", uint64_t(decGain > 84 ? 84 : decGain), 32);
  }
}

}  // namespace muyuadsp

extern "C" const PianoPcmTransport *muyu_audio_pcm_transport(void)
{
  return &muyuadsp::kMuyuPcmTransport;
}

extern "C" int muyu_adsp_vrm_enable(const char *resource, uint32_t millivolts)
{
  return muyuadsp::vrmEnableImpl(resource, millivolts);
}
