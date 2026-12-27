// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoDpu's writing slices for SM8635 (muyu, CSOT O81 dual-DSI DSC):
// B1c dynamic VFP refresh (DpuRefresh.h) & porch-based mode switching (DpuModeSwitch.h, 60/120/144 Hz),
// B1d Night Light PCC matrix & gamma fitting (DpuPcc.h), B1e panel light sleep/wake (DpuPanel.h).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <libkern/libkern.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include "DpuCold.h"
#include "DpuColdIo.h"
#include "DpuFlipKernel.h"
#include "DpuIdleRefresh.h"
#include "DpuModeSwitch.h"
#include "DpuPanel.h"
#include "DpuPcc.h"
#include "DpuNightShift.h"
#include "DpuRefresh.h"
#include "DpuSliceArgs.h"

SYSCTL_DECL(_machdep);

using namespace pianodpu;
using namespace pianodpu::slices;

extern "C" {
extern volatile int32_t piano_dpu_stage;
volatile int32_t piano_dpu_slices_stage = 0;
// Exported by ARMPlatformStandIn (library dependency of PianoDpu.json).
extern volatile uint32_t sm8750_mm_votes_owner;
extern volatile uint32_t sm8750_mm_votes[32];
// Exported by XNU (owns sm8750_rpmh_drv2_owner internally; never touch DRV-2 TCS directly).
struct piano_rpmh_cmd {
  uint32_t addr;
  uint32_t data;
  uint32_t wait;
};
int piano_rpmh_write_batch(uint32_t state, const struct piano_rpmh_cmd *cmds, uint32_t count);
void piano_s2idle_set_display_quiesced(bool quiesced);
}

bool dpuSlicesWanted();
void dpuSlicesReadArgs();
void dpuSlicesStart(IOService *dpu);
void dpuSlicesRegisterIdleSysctl(IOService *dpu);
bool dpuSlicesPlatformFunction(const OSSymbol *name, void *p1, void *p2, void *p3, IOReturn *result);
void dpuSlicesSleepStatus(bool *started, bool *displayOff, bool *panelManaged, const char **panelState, bool *scanout);

namespace {

SliceArgs gA;
bool gArgsRead = false;

bool readBootNumber(const char *name, void *buf, uint32_t bytes)
{
  return PE_parse_boot_argn(name, buf, int(bytes));
}

bool readBootString(const char *name, char *buf, uint32_t bytes)
{
  return PE_parse_boot_arg_str(name, buf, int(bytes));
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  char line[480];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  IOLog("PianoDpu: %s\n", line);
}

uint64_t nowUs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000;
}
uint64_t nowMs() { return nowUs() / 1000; }

inline uint32_t rd32(uintptr_t a)
{
  uint32_t v;
  __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
  return v;
}
inline void wr32(uintptr_t a, uint32_t v)
{
  __asm__ volatile("str %w0, [%1]\n dsb sy" ::"r"(v), "r"(a) : "memory");
}

struct Page {
  uint64_t pa;
  IOMemoryMap *map;
  uintptr_t va;
};
constexpr unsigned kMaxPages = 40;
Page gPages[kMaxPages];
unsigned gPageCount = 0, gMapFailures = 0, gRefused = 0, gIrqOffMisses = 0;
uint64_t gLoads = 0, gStores = 0;
int gPanelCtl = -1;

uintptr_t pageVa(uint64_t pa)
{
  const uint64_t base = pa & ~0xfffull;
  for (unsigned i = 0; i < gPageCount; ++i)
    if (gPages[i].pa == base) return gPages[i].va;
  if (!ml_get_interrupts_enabled()) {
    ++gIrqOffMisses;
    return 0;
  }
  if (gPageCount == kMaxPages) return 0;
  IODeviceMemory *m = IODeviceMemory::withRange(base, 0x1000);
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!map) return 0;
  gPages[gPageCount] = {base, map, uintptr_t(map->getVirtualAddress())};
  return gPages[gPageCount++].va;
}

// Issue a synchronous live-cmd-db MM0 BCM active vote via MuyuThermal's "muyu-mm0-vote"
// platform function (serialized through DRV-2 piano_rpmh_write_batch with wait=1).
// Does not touch DISPCC/MDSS registers so cold wake can call it before powering MDSS on.
// Early-wake reachability: MuyuThermal.cpp:2596-2607 scales MM0 asynchronously after
// panelDark clears, and MuyuThermal.cpp:3271-3274 clamps the immediate vote to (0, 0) ->
// 0x40000000 (COMMIT-only release) while gPanelDark != 0. 待对照 muyu 实时 FDT/厂商模块核实.
IOReturn callMuyuMm0Vote(uint64_t avgBps, uint64_t peakBps, uint32_t *wordOut, uint32_t *addrOut)
{
  if (wordOut) *wordOut = 0u;
  if (addrOut) *addrOut = 0u;
  OSDictionary *match = IOService::serviceMatching("MuyuThermal");
  IOService *thermal = match ? IOService::copyMatchingService(match) : nullptr;
  if (match) match->release();
  if (!thermal) return kIOReturnNotFound;
  IOReturn mm0Rc = kIOReturnNotReady;
  if (!thermal->isInactive()) {
    if (const OSSymbol *sym = OSSymbol::withCStringNoCopy("muyu-mm0-vote")) {
      mm0Rc = thermal->callPlatformFunction(sym, false,
                                            reinterpret_cast<void *>(uintptr_t(avgBps)),
                                            reinterpret_cast<void *>(uintptr_t(peakBps)),
                                            wordOut, addrOut);
      sym->release();
    } else {
      mm0Rc = kIOReturnNoMemory;
    }
  }
  thermal->release();
  return mm0Rc;
}

struct KernelIo {
  uint32_t rd(uint64_t pa)
  {
    const uintptr_t va = pageVa(pa);
    if (!va) {
      ++gMapFailures;
      return 0xffffffffu;
    }
    ++gLoads;
    return rd32(va + uintptr_t(pa & 0xfff));
  }
  bool wr(uint64_t pa, uint32_t v, int panelCtl = -1)
  {
    if (!storeAllowed(pa, v, gA.modesEnabled(), panelCtl >= 0 ? panelCtl : gPanelCtl)) {
      if (++gRefused <= 8) note("REFUSED store %#llx = %08x (not a register of the slices)", (unsigned long long)pa, v);
      return false;
    }
    const uintptr_t va = pageVa(pa);
    if (!va) {
      ++gMapFailures;
      return false;
    }
    ++gStores;
    wr32(va + uintptr_t(pa & 0xfff), v);
    return true;
  }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
  uint64_t nowUs() { return ::nowUs(); }
  uint64_t pollDeadline(uint32_t us) { return ::nowUs() + us; }
  void pollWait(uint64_t deadline, bool sleep)
  {
    const uint64_t now = ::nowUs();
    if (now >= deadline) return;
    const uint64_t rem = deadline - now;
    if (sleep && rem >= 1000) IOSleep(uint32_t(rem / 1000));
    else IODelay(uint32_t(rem > 1000 ? 1000 : rem));
  }
  uintptr_t irqOff() { return uintptr_t(ml_set_interrupts_enabled(FALSE)); }
  void irqRestore(uintptr_t s) { ml_set_interrupts_enabled(boolean_t(s)); }
  uint32_t modeUnderruns() { return (rd(kMdp + kTopIntrStatus) | flipPendingUnderruns(false)) & kUnderrunBits; }
  bool clearModeUnderruns()
  {
    (void)flipPendingUnderruns(true);
    if (rd(kMdp + kTopIntrStatus) & kUnderrunBits) return wr(kMdp + kTopIntrClear, kUnderrunBits);
    return true;
  }
  bool voteModeBandwidth(const Mode &mode)
  {
    // Verify the live MDP clock gate, enforce the configured bandwidth cap, and issue a
    // live-cmd-db MM0 BCM active vote via MuyuThermal's "muyu-mm0-vote" platform function
    // (serialized through DRV-2 piano_rpmh_write_batch). Boot-arg muyu-mm0-vote=0 opts out.
    const uint64_t frameBytes = uint64_t(kPanelWidth) * kPanelHeight * 4;
    const uint64_t needBytesPerSec = frameBytes * mode.hz;
    const uint64_t peakBytesPerSec = (needBytesPerSec * 3ull + 1ull) / 2ull;
    const uint32_t defaultCapMBps = uint32_t((frameBytes * modes::kHighModeHz + 999999) / 1000000);
    uint32_t capMBps = defaultCapMBps;
    readBootNumber("piano-dpu-bandwidth-mbps", &capMBps, sizeof capMBps);
    const uint32_t mdpCbcr = rd(kDispCc + kCcMdp);
    const uint32_t mdpRcgCfg = rd(kDispCc + kCcMdpRcg + 4u);
    const bool rcgOk = mdpRcgCfg != 0xffffffffu && (mdpRcgCfg & (7u << 8)) != 0u;
    const uint32_t baseMdpKHz = 575000u;   // conservative boot OPP ceiling reference for scaling log
    const uint32_t scaledFloorKHz = uint32_t((uint64_t(mode.hz) * baseMdpKHz) / modes::kHighModeHz);
    const bool gateOk = mode.hz <= modes::kHighModeHz && needBytesPerSec <= uint64_t(capMBps) * 1000000 &&
                        branchOn(mdpCbcr) && rcgOk;
    if (!gateOk) {
      note("mode: bw-check %u Hz need=%llu MB/s cap=%u MB/s mdp-cbcr=%08x rcg-cfg=%08x scaled-floor=%u kHz -> refused",
           mode.hz, (unsigned long long)((needBytesPerSec + 999999) / 1000000), capMBps, mdpCbcr, mdpRcgCfg,
           scaledFloorKHz);
      return false;
    }
    uint32_t mm0Enabled = 1u;
    readBootNumber("muyu-mm0-vote", &mm0Enabled, sizeof mm0Enabled);
    uint32_t mm0Word = 0u, mm0Addr = 0u;
    IOReturn mm0Rc = kIOReturnSuccess;
    if (mm0Enabled != 0u) mm0Rc = callMuyuMm0Vote(needBytesPerSec, peakBytesPerSec, &mm0Word, &mm0Addr);
    const bool mm0Ok = (mm0Enabled == 0u) || (mm0Rc == kIOReturnSuccess);
    if (mode.hz == modes::kHighModeHz || !mm0Ok) {
      note("mode: bw-vote %u Hz need=%llu MB/s peak=%llu MB/s cap=%u MB/s mdp-cbcr=%08x rcg-cfg=%08x scaled-floor=%u kHz mm0=%s(addr=%#x word=%#x rc=%#x) -> %s",
           mode.hz, (unsigned long long)((needBytesPerSec + 999999) / 1000000),
           (unsigned long long)((peakBytesPerSec + 999999) / 1000000), capMBps, mdpCbcr, mdpRcgCfg,
           scaledFloorKHz, mm0Enabled ? (mm0Ok ? "ok" : "fail") : "opt-out", mm0Addr, mm0Word,
           unsigned(mm0Rc), mm0Ok ? "ok" : "refused");
    }
    return mm0Ok;
  }
};
KernelIo gIo;

bool premap()
{
  const uint64_t at[] = {
      kGcc + kGccDispAhb, kDispCc + kCcMdssGdsc, kDispCc + kCcAhb, kDispCc + kCcNonGdscAhb,
      kDispCc + kCcMdp, kDispCc + kCcPclk0, kDispCc + kCcPclk1, kDispCc + kCcByte0,
      kDispCc + kCcByte1, kDispCc + kCcEsc0, kDispCc + kCcMdpRcg, kMdp,
      intfReg(1, 0), intfReg(2, 0), dsiReg(0, 0), dsiReg(1, 0),
  };
  for (uint64_t pa : at)
    if (!pageVa(pa)) return false;
  for (unsigned d = 0; d < kDsppCount; ++d)
    if (!pageVa(pccReg(d, 0))) return false;
  for (unsigned c = 0; c < kCtlCount; ++c)
    if (!pageVa(ctlReg(c, 0))) return false;
  return true;
}

IOService *gService = nullptr;
IOLock *gLock = nullptr;
volatile uint32_t gIdleRefreshLive = 0u;
bool gIdlePinnedByUser = false;
struct sysctl_oid gIdleRefreshOid;
bool gIdleRefreshRegistered = false;
bool gIdleCountersChecked = false;
struct Shared {
  bool wake = false;
  bool started = false;
  refresh::Policy policy;
  idlerefresh::StateMachine idle;
  uint32_t idleMode = 0;
  pcc::State color;
  pcc::NightShift night;
  bool replayColor = false;
  bool displayWake = false;
  bool colorDirty = false;
  uint32_t matrixCalls = 0, matrixRefused = 0, gammaCalls = 0, gammaFits = 0, swapCalls = 0, panelCalls = 0;
  uint64_t lastRaw[9] = {};
  uint32_t lastFunction = 0, lastArg = 0;
  const char *lastMatrixWhy = "";
  bool matrixLog = false, lastMatrixOk = false;
  const char *lastGammaWhy = "";
  uint32_t gammaWorstMilli = 0, gammaWords = 0;
  bool gammaLog = false;
  int panelWant = -1;
  int cabcWant = -1;
  bool cabcCtrl = true, cabcWaiting = false, cabcDone = false;
  IOReturn cabcResult = kIOReturnNotReady;
  unsigned modeWant = 0;
  uint64_t modeSeq = 0, modeDone = 0;
  bool modeWaiting = false, panelWaiting = false, panelDone = false;
  IOReturn panelResult = kIOReturnNotReady;
  IOReturn modeResult = kIOReturnSuccess;
  unsigned modeVerifiedHz = 0;
} gS;

LivePath gPath;
bool gAsleep = false, gEnginesStopped = false, gRefreshBroken = false, gPanelBroken = false, gPccBroken = false;
bool gScanoutActive = true;
unsigned gHz = 120;
int gLastCabcMode = -1;  // last CABC mode successfully committed via PianoDpuCabc (-1 = never set)
uint32_t gSwitches = 0, gSwitchFailures = 0, gSleeps = 0, gPccApplies = 0, gPccFailures = 0;
pcc::Matrix gPccBase = pcc::identity(), gPccLast = pcc::identity();
bool gPccLastValid = false;
refresh::Options gRefreshOptions;
panel::Options gPanelOptions;
panel::Fetch gPanelFetch{};

// ------------------------------------------------------------------------------------------------- Level 2 cold runtime
struct ColdRegion {
  uint64_t pa;
  uint32_t size;
  IOMemoryMap *map;
  uintptr_t va;
};
ColdRegion gColdRegions[] = {
    {cold::pinCfg(cold::kO81ResetGpio), 0x1000u, nullptr, 0},
    {cold::pinCfg(cold::kO81VspGpio), 0x1000u, nullptr, 0},
    {cold::pinCfg(cold::kO81VsnGpio), 0x1000u, nullptr, 0},
    {(kGcc + kGccDispHfAxi) & ~0xfffull, 0x1000u, nullptr, 0},
    {kDispCc, cold::kCcBytes, nullptr, 0},
    {cold::kDispRsc, coldio::kDispRscMapBytes, nullptr, 0},
    {kMdss, 0x84000u, nullptr, 0},
    {kDsi[0], 0x4000u, nullptr, 0},
    {kVbif, 0x2000u, nullptr, 0},
};
cold::ColdConfig gColdCfg{};
coldio::Runtime gColdRt{};
cold::Snapshot *gColdSnap = nullptr;
bool gColdRequested = false;
bool gColdActiveSleep = false;
uint32_t gColdSleeps = 0, gColdWakes = 0, gColdFailures = 0;
cold::ColdFallbackTracker gColdFallback{};
uint32_t gColdMisses = 0, gColdRefused = 0;
char gColdFailReasonBuf[256] = {};
char gColdMismatchBuf[512] = {};
char gColdDsiProbeBuf[192] = {};
char gColdDiagBuf[1024] = {};
bool gColdLastBusy = false;

void setColdFailReason(const char *why)
{
  snprintf(gColdFailReasonBuf, sizeof gColdFailReasonBuf, "%s", (why && why[0]) ? why : "");
}

uintptr_t coldRegionVa(uint64_t pa, uint64_t base, uint32_t size, uintptr_t va)
{
  return (va && pa >= base && pa - base < size) ? va + uintptr_t(pa - base) : 0;
}

uintptr_t coldVa(uint64_t pa)
{
  for (const ColdRegion &r : gColdRegions) {
    if (const uintptr_t a = coldRegionVa(pa, r.pa, r.size, r.va)) return a;
  }
  return 0;
}

void coldUnmapAll()
{
  for (ColdRegion &r : gColdRegions) {
    if (r.map) {
      r.map->release();
      r.map = nullptr;
      r.va = 0;
    }
  }
}

struct ColdBackend {
  uint32_t rscRd(uint32_t off)
  {
    const uintptr_t a = (off & 3u) ? 0 : coldVa(cold::kDispRsc + off);
    if (!a) {
      ++gColdMisses;
      return 0xffffffffu;
    }
    return rd32(a);
  }
  bool rscWr(uint32_t off, uint32_t v)
  {
    if ((off & 3u) || off >= coldio::kDispRscMapBytes) return false;
    const uintptr_t a = coldVa(cold::kDispRsc + off);
    if (!a) {
      ++gColdMisses;
      return false;
    }
    wr32(a, v);
    return true;
  }
  int rpmhWriteBatch(uint32_t state, const coldio::RpmhCmd *cmds, unsigned count)
  {
    if (!cmds || !count || count > 3u) return -22;
    piano_rpmh_cmd out[3];
    for (unsigned i = 0; i < count; ++i) out[i] = {cmds[i].addr, cmds[i].data, cmds[i].wait};
    return piano_rpmh_write_batch(state, out, count);
  }
  volatile uint32_t *mmWords() { return sm8750_mm_votes; }
  volatile uint32_t *mmLock() { return &sm8750_mm_votes_owner; }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
} gColdBackend;

struct ColdKernelIo {
  uint32_t rd(uint64_t pa)
  {
    const uintptr_t a = (pa & 3u) ? 0 : coldVa(pa);
    if (!a) {
      ++gColdMisses;
      return 0xffffffffu;
    }
    ++gLoads;
    return rd32(a);
  }
  bool wr(uint64_t pa, uint32_t v, int = -1)
  {
    if (!cold::storeAllowed(pa, gColdCfg)) {
      if (++gColdRefused <= 8) note("cold: REFUSED store %#llx = %08x", (unsigned long long)pa, v);
      return false;
    }
    const uintptr_t a = coldVa(pa);
    if (!a) {
      ++gColdMisses;
      return false;
    }
    ++gStores;
    wr32(a, v);
    return true;
  }
  void delayUs(uint32_t us) { IODelay(us); }
  void sleepMs(uint32_t ms) { IOSleep(ms); }
  uint64_t nowUs() { return ::nowUs(); }
  uint64_t pollDeadline(uint32_t us) { return ::nowUs() + us; }
  void pollWait(uint64_t deadline, bool sleep)
  {
    const uint64_t now = ::nowUs();
    if (now >= deadline) return;
    const uint64_t rem = deadline - now;
    if (sleep && rem >= 1000) IOSleep(uint32_t(rem / 1000));
    else IODelay(uint32_t(rem > 1000 ? 1000 : rem));
  }
  uintptr_t irqOff() { return uintptr_t(ml_set_interrupts_enabled(FALSE)); }
  void irqRestore(uintptr_t s) { ml_set_interrupts_enabled(boolean_t(s)); }
  bool vddio(bool on) { return coldio::vddioVote(gColdRt, gColdBackend, on); }
  bool dispRscMmcxVote(bool on) { return coldio::mmcxVote(gColdRt, gColdBackend, on); }
} gColdIo;

struct ScopedFlipLock {
  IOLock *lock = nullptr;
  ScopedFlipLock() : lock(flipTransactionLock())
  {
    if (lock) IOLockLock(lock);
  }
  ~ScopedFlipLock()
  {
    if (lock) IOLockUnlock(lock);
  }
};

void milliHz(uint64_t mhz, unsigned *whole, unsigned *frac)
{
  *whole = unsigned(mhz / 1000);
  *frac = unsigned(mhz % 1000);
}

void publish()
{
  if (!gService) return;
  gService->setProperty("piano-dpu-refresh-hz", gHz, 32);
  gService->setProperty("piano-display-scanout", gScanoutActive ? kOSBooleanTrue : kOSBooleanFalse);
  if (gA.panel || gColdRequested) {
    gService->setProperty("piano-dpu-panel", gPanelBroken ? "broken" : gAsleep ? "asleep" : "awake");
    gService->setProperty("piano-dpu-panel-level", gA.panel, 32);
    gService->setProperty("piano-dpu-cold-sleeps", gColdSleeps, 32);
    gService->setProperty("piano-dpu-cold-wakes", gColdWakes, 32);
    gService->setProperty("piano-dpu-cold-failures", gColdFailures, 32);
    gService->setProperty("piano-dpu-cold-fail-reason", gColdFailReasonBuf);
    gService->setProperty("piano-dpu-cold-mismatch", gColdMismatchBuf);
    gService->setProperty("piano-dpu-cold-dsi-probe", gColdDsiProbeBuf);
    gService->setProperty("piano-dpu-cold-diag", gColdDiagBuf);
  }
  if ((gA.pcc || gA.nightShift) && gPccLastValid) {
    char s[96];
    snprintf(s, sizeof s, "%d %d %d", pcc::milli(gPccLast.m[0][0]), pcc::milli(gPccLast.m[1][1]), pcc::milli(gPccLast.m[2][2]));
    gService->setProperty("piano-dpu-pcc", s);
  }
}

bool reread(const char *after)
{
  const LivePath p = readPath(gIo, gA.ahbVote == 1);
  if (!p.ok) {
    note("path after %s: %s", after, p.why);
    return false;
  }
  gPath = p;
  const unsigned matchedHz = refresh::hzForVtotal(p.link[0].vtotal);
  if (matchedHz == 30u || matchedHz == 60u) {
    gHz = matchedHz;
  } else if (p.link[0].vtotal == 3080u) {
    gHz = 90u;
  } else {
    const uint32_t h120 = kBoardLinkHtotal120;
    gHz = (p.link[0].htotal && p.link[0].htotal < h120 - 40u) ? 144u : 120u;
  }
  gScanoutActive = p.ok;
  return true;
}

bool ensureIdleReady()
{
  if (gIdleCountersChecked) return !gRefreshBroken;
  gIdleCountersChecked = true;
  // SM8635 DPU 10.0.1 (CSOT O81) INTF_FRAME_LINE_COUNT_EN (+0x0a8) can read back 0/0 while
  // INTF_FRAME_COUNT (+0x0ac) and INTF_LINE_COUNT (+0x0b0) advance in lockstep. Validate live motion.
  const CounterInit ci = initCounters(gIo, gPath);
  if (!ci.moving) {
    note("idle-refresh: INTF counters not advancing (count-en %x/%x, frame delta %d/%d, lines %u/%u->%u/%u, moved %u/%u): disabled for this boot",
         ci.countEn[0], ci.countEn[1], ci.frameDelta[0], ci.frameDelta[1], ci.firstLine[0], ci.firstLine[1],
         ci.lastLine[0], ci.lastLine[1], unsigned(ci.lineMoved[0]), unsigned(ci.lineMoved[1]));
    gRefreshBroken = true;
    return false;
  }
  if (!ci.enabled) {
    note("idle-refresh: INTF count-en read %x/%x but counters advance in lockstep (frames +%d/+%d, lines %u/%u->%u/%u)",
         ci.countEn[0], ci.countEn[1], ci.frameDelta[0], ci.frameDelta[1], ci.firstLine[0], ci.firstLine[1],
         ci.lastLine[0], ci.lastLine[1]);
  }
  if (const char *why = refresh::refuse(gPath)) {
    note("idle-refresh: refused (%s): disabled for this boot", why);
    gRefreshBroken = true;
    return false;
  }
  return !gRefreshBroken;
}

bool doSwitch(unsigned hz, const char *why)
{
  const unsigned vt = refresh::vtotalForHz(hz);
  if (!vt) return false;
  refresh::Switch s;
  uint32_t us = 0;
  {
    ScopedFlipLock guard;
    const uint64_t t0 = nowUs();
    s = refresh::switchTo(gIo, gPath, vt, gRefreshOptions);
    us = uint32_t(nowUs() - t0);
    if (s.stores) flipInvalidateCleanEpochs();
  }
  unsigned w, f;
  milliHz(s.rate.milliHz, &w, &f);
  ++gSwitches;
  if (s.ok) {
    if (gSwitches <= 50 || gSwitches % 100 == 0)
      note("refresh: %u -> %u lines (%u Hz, %s): ok in %u us: latched in %d us, %u stores, line window %u of 3; measured %u.%03u Hz (frames "
           "%u/%u in %llu us, lockstep); periods %08x/%08x dsi totals %08x/%08x; switch %u",
           s.from, s.to, hz, why, us, s.latchUs, s.stores, s.tries - 1, w, f, s.rate.frames[0], s.rate.frames[1],
           (unsigned long long)s.rate.us, s.period[0], s.period[1], s.dsiTotal[0], s.dsiTotal[1], gSwitches);
  } else {
    ++gSwitchFailures;
    note("refresh: %u -> %u lines (%u Hz, %s): %s: %s%s; latched %d us, %u stores (%u refused), measured %u.%03u Hz (frames %u/%u), "
         "underrun %08x, periods %08x/%08x dsi totals %08x/%08x",
         s.from, s.to, hz, why, s.reverted ? "ANOMALY" : "refused", s.why,
         s.reverted ? (s.revertOk ? "; switched back, verified" : "; SWITCHED BACK BUT THAT FAILED TOO") : "",
         s.latchUs, s.stores, s.refused, w, f, s.rate.frames[0], s.rate.frames[1], s.underrun, s.period[0], s.period[1], s.dsiTotal[0],
         s.dsiTotal[1]);
    gRefreshBroken = true;
    IOLockLock(gLock);
    gS.policy.disable();
    (void)gS.idle.onSwitchFailed(nowMs());
    IOLockUnlock(gLock);
    note("refresh: off for this boot");
  }
  reread("a switch");
  publish();
  return s.ok;
}

void refreshStart()
{
  gRefreshOptions.db = refresh::Db(gA.refreshDb);
  const char *why = refresh::refuse(gPath);
  note("refresh: %s; now %u lines (%u Hz, htotal %u, progFetch %08x)",
       gA.refresh == kRefreshPlan ? "plan only (nothing written)" : gA.refresh == kRefreshAuto ? "auto" : gA.refresh == 60 ? "60 Hz" : "120 Hz",
       gPath.link[0].vtotal, gHz, gPath.link[0].htotal, gPath.link[0].progFetch);
  note("refresh: DSI timing shadow: %s (mode +%#x, flush +%#x); policy idle %u ms, burst %u in %u ms, dwell %u ms; %s",
       refresh::dbName(gRefreshOptions.db), refresh::dbWords(gRefreshOptions.db).mode,
       refresh::dbWords(gRefreshOptions.db).flush, gA.policy.idleMs, gA.policy.burstSwaps, gA.policy.burstWindowMs, gA.policy.dwellMs,
       why ? why : "the path takes a VFP switch");
  if (why) {
    gRefreshBroken = true;
    return;
  }
  if (gA.refresh == kRefreshPlan) {
    const refresh::Plan pl = refresh::plan(gPath, gHz == 60 ? kVtotal120 : kVtotal60, gRefreshOptions.db);
    refresh::describePlan(pl, gHz == 60 ? 120 : 60, note);
    gRefreshBroken = true;
    return;
  }
  if (gA.refreshTest) {
    unsigned ok = 0;
    const uint64_t t0 = nowUs();
    for (unsigned k = 0; k < gA.refreshTest && !gRefreshBroken; ++k) {
      if (doSwitch(60, "test")) ++ok;
      IOSleep(1000);
      if (!gRefreshBroken && doSwitch(120, "test")) ++ok;
      IOSleep(1000);
    }
    note("refresh: test: %u of %u switches ok in %llu s", ok, 2 * gA.refreshTest, (unsigned long long)((nowUs() - t0) / 1000000));
  }
  if (gRefreshBroken) return;
  if (gA.refresh == 60 && gHz != 60) doSwitch(60, "piano-dpu-refresh=60");
  else if (gA.refresh == 120 && gHz != 120) doSwitch(120, "piano-dpu-refresh=120");
  else if (gA.refresh == 60 || gA.refresh == 120) note("refresh: already %u Hz", gHz);
  IOLockLock(gLock);
  gS.policy.applied(gHz, nowMs());
  if (gA.refresh != kRefreshAuto) gS.policy.disable();
  IOLockUnlock(gLock);
  publish();
}

void logMatrix(const char *what, const pcc::Matrix &m)
{
  note("pcc: %s [%d %d %d | %d %d %d | %d %d %d] (thousandths)", what,
       pcc::milli(m.m[0][0]), pcc::milli(m.m[0][1]), pcc::milli(m.m[0][2]),
       pcc::milli(m.m[1][0]), pcc::milli(m.m[1][1]), pcc::milli(m.m[1][2]),
       pcc::milli(m.m[2][0]), pcc::milli(m.m[2][1]), pcc::milli(m.m[2][2]));
}

bool pccApply(const pcc::Matrix &m, const char *why)
{
  ScopedFlipLock guard;
  const pcc::Apply a = pcc::apply(gIo, gPath, m, gA.pccNegative != 0);
  ++gPccApplies;
  if (a.ok) {
    gPccLast = m;
    gPccLastValid = true;
  } else {
    ++gPccFailures;
  }
  if (!a.ok || gPccApplies <= 20 || gPccApplies % 100 == 0) {
    note("pcc: %s -> dspp mask %x: %s; latched in %d us, %u stores (%u refused)", why, a.dspps, a.ok ? "ok" : a.why,
         a.latchUs, a.stores, a.refused);
  }
  if (gPccFailures >= 3 && !gPccBroken) {
    gPccBroken = true;
    note("pcc: off for this boot after %u failed writes", gPccFailures);
  }
  publish();
  return a.ok;
}

pcc::Matrix pccWanted(bool *approximate)
{
  IOLockLock(gLock);
  pcc::Matrix user = gS.color.pcc(gA.pccEncode != 0, approximate);
  if (gA.nightShift) user = gS.night.corrected(user);
  gS.colorDirty = false;
  IOLockUnlock(gLock);
  return pcc::multiply(gPccBase, user);
}

void pccStart()
{
  pcc::Matrix found[kDsppCount];
  bool enabled[kDsppCount] = {}, sameAll = true;
  int first = -1;
  for (unsigned d = 0; d < kDsppCount; ++d) {
    if (!((gPath.dspps >> d) & 1u)) continue;
    enabled[d] = gIo.rd(pccReg(d, 0)) & 1u;
    if (!enabled[d] &&
        (gIo.rd(pccReg(d, 4)) || gIo.rd(pccReg(d, 8)) || gIo.rd(pccReg(d, 12)))) {
      gPccBroken = true;
      note("pcc: refusing to enable DSPP %u with stale offsets", d);
      return;
    }
    for (unsigned o = 0; o < 3; ++o)
      for (unsigned i = 0; i < 3; ++i) {
        const int32_t v = pccSignedQ15(gIo.rd(pccReg(d, kPccCoef[o][i])));
        found[d].m[o][i] = enabled[d] ? v * 2 : (o == i ? pcc::kOne : 0);
      }
    if (first < 0) first = int(d);
    else sameAll &= enabled[d] == enabled[first] && pcc::same(found[d], found[first]);
  }
  if (first < 0 || !sameAll) {
    gPccBroken = true;
    note("pcc: off (%s)", first < 0 ? "no DSPP on active LMs" : "halves disagree");
    return;
  }
  gPccBase = found[first];
  logMatrix("base", gPccBase);
  pccApply(gPccBase, pcc::isIdentity(gPccBase) ? "identity" : "found matrix");
  if (gA.pccTest) {
    const pcc::Matrix t = pcc::multiply(gPccBase, pcc::diagonal(pcc::fromMilli(gA.pccTestMilli[0]), pcc::fromMilli(gA.pccTestMilli[1]),
                                                                 pcc::fromMilli(gA.pccTestMilli[2])));
    pccApply(t, "test diagonal");
  }
}

// Lock-free display-power follower (ported from yzddmr6/onepluspad-2pro-macos f16db37):
// tracks NativeGopDisplay's "piano-display-power" property to gate PCC updates while dark
// and trigger an automatic Night Shift / PCC replay on display wake (panel=0 or panel=2).
struct DisplayFollow {
  static constexpr int32_t kUnknown = -1, kOff = 0, kOn = 1;
  volatile int32_t state = kUnknown;
  IONotifier *matchNotifier = nullptr;
  IONotifier *interestNotifier = nullptr;
  IOService *display = nullptr;

  bool dark() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE) == kOff; }

  void handleProperty(IOService *svc)
  {
    if (!svc) return;
    OSObject *prop = svc->copyProperty("piano-display-power");
    OSBoolean *b = OSDynamicCast(OSBoolean, prop);
    if (b) {
      const int32_t next = b->getValue() ? kOn : kOff;
      const int32_t prev = __atomic_exchange_n(&state, next, __ATOMIC_ACQ_REL);
      if (next == kOn && prev != kOn && (gA.pcc || gA.nightShift)) {
        if (IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE)) {
          IOLockLock(lock);
          gS.displayWake = gS.wake = true;
          IOLockWakeup(lock, &gS, false);
          IOLockUnlock(lock);
        }
      }
    }
    if (prop) prop->release();
  }

  static IOReturn onInterest(void *target, void *, UInt32 msgType, IOService *provider, void *msgArg, vm_size_t)
  {
    auto *self = static_cast<DisplayFollow *>(target);
    if (!self || msgType != kIOMessageServicePropertyChange) return kIOReturnSuccess;
    const char *key = static_cast<const char *>(msgArg);
    if (key && !strcmp(key, "piano-display-power")) self->handleProperty(provider);
    return kIOReturnSuccess;
  }

  static bool onMatch(void *target, void *, IOService *svc, IONotifier *)
  {
    auto *self = static_cast<DisplayFollow *>(target);
    if (!self || !svc || self->display) return true;
    IOService *expected = nullptr;
    if (!__atomic_compare_exchange_n(&self->display, &expected, svc, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
      return true;
    svc->retain();
    self->interestNotifier = svc->registerInterest(gIOGeneralInterest, onInterest, self, nullptr);
    self->handleProperty(svc);
    return true;
  }

  bool start()
  {
    if (matchNotifier) return true;
    OSDictionary *matching = IOService::serviceMatching("NativeGopDisplay");
    if (!matching) return false;
    matchNotifier = IOService::addMatchingNotification(gIOMatchedNotification, matching, onMatch, this, nullptr, 0);
    matching->release();
    return matchNotifier != nullptr;
  }
};
DisplayFollow gDisplayFollow;
bool gDisplayFollowStarted = false, gDisplayFollowOk = false;

bool nightShiftDisplayOff() { return gDisplayFollow.dark(); }

bool startDisplayFollow()
{
  if (!gDisplayFollowStarted) {
    gDisplayFollowStarted = true;
    gDisplayFollowOk = gDisplayFollow.start();
  }
  return gDisplayFollowOk;
}

void pccUpdate(bool force, const char *why, bool ignoreDisplayPower = false)
{
  if (gPccBroken || gAsleep || (!ignoreDisplayPower && nightShiftDisplayOff())) return;
  bool approximate = false;
  const pcc::Matrix m = pccWanted(&approximate);
  if (!force && gPccLastValid && pcc::same(m, gPccLast)) return;
  pccApply(m, why);
}

IOReturn doModeSwitch(unsigned hz, unsigned &verifiedHz)
{
  modes::Options opts;
  opts.db = refresh::Db(gA.refreshDb);
  opts.hwGatedAhb = gA.ahbVote == 1;
  opts.fixedHz = hz;
  const unsigned prevHz = gHz;
  // Raise the MM0 bandwidth floor synchronously before stepping up to a higher refresh rate
  // (e.g. 60 -> 90/120 Hz). 144 Hz enforces its own fail-closed vote inside modes::switchTiming().
  if (hz > prevHz && hz != modes::kHighModeHz) {
    if (const Mode *target = modes::modeByHz(hz))
      (void)gIo.voteModeBandwidth(*target);
  }
  modes::Result r;
  {
    ScopedFlipLock guard;
    r = modes::switchTo(
        gIo, hz, opts,
        []() { flipInvalidateCleanEpochs(); },
        []() {});
  }
  if (!reread("mode switch")) return kIOReturnOffline;
  if (gHz != modes::kHighModeHz && (hz == modes::kHighModeHz || hz > prevHz || !r.why)) {
    if (const Mode *cur = modes::modeByHz(gHz))
      (void)gIo.voteModeBandwidth(*cur);
  }
  if ((gA.pcc || gA.nightShift) && (!r.why || r.reverted)) pccUpdate(true, "mode switch");
  verifiedHz = gHz;
  if (!r.why) {
    unsigned w, f;
    milliHz(r.rate.milliHz, &w, &f);
    note("mode: %u -> %u Hz verified (%u.%03u Hz, lockstep, underruns %u)", r.from, gHz, w, f, r.underruns);
    publish();
    return kIOReturnSuccess;
  }
  modes::logFailure(r, hz, [](const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[384];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    note("%s", buf);
  });
  publish();
  return r.reverted ? (r.restoreWhy ? kIOReturnOffline : kIOReturnAborted) : kIOReturnUnsupported;
}

bool coldFailFallback(const char *why, bool permanent)
{
  setColdFailReason((why && why[0]) ? why : "cold path failed");
  ++gColdFailures;
  if (permanent) {
    gColdFallback.degradedToLight = true;
    gA.panel = cold::kPanelSleepLight;
  }
  return false;
}

bool coldInitRuntime()
{
  gColdMismatchBuf[0] = '\0';
  gColdLastBusy = false;
  if (const char *why = cold::fullColdGateReason(gColdCfg)) {
    setColdFailReason(why);
    note("panel: level 2 (SM8635 full cold power-down) gated off (%s); falling back to level 1 (light panel sleep)", why);
    return false;
  }
  for (ColdRegion &r : gColdRegions) {
    IODeviceMemory *m = IODeviceMemory::withRange(r.pa, r.size);
    r.map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!r.map) {
      coldUnmapAll();
      setColdFailReason("cold MMIO region map failed");
      note("panel: level 2 map failed at %#llx (len %#x); falling back to level 1", (unsigned long long)r.pa, r.size);
      return false;
    }
    r.va = uintptr_t(r.map->getVirtualAddress());
  }
  if (!gColdSnap) gColdSnap = static_cast<cold::Snapshot *>(IOMallocZero(sizeof(cold::Snapshot)));
  if (!gColdSnap) {
    coldUnmapAll();
    setColdFailReason("cold snapshot alloc failed");
    note("panel: level 2 snapshot alloc failed; falling back to level 1");
    return false;
  }
  uint8_t *db = static_cast<uint8_t *>(IOMallocData(coldio::kCmdDbBytes));
  IODeviceMemory *m = db ? IODeviceMemory::withRange(coldio::kCmdDb, coldio::kCmdDbBytes) : nullptr;
  IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
  if (m) m->release();
  if (!db || !map) {
    if (map) map->release();
    if (db) IOFreeData(db, coldio::kCmdDbBytes);
    coldUnmapAll();
    setColdFailReason("cmd-db map failed");
    note("panel: level 2 cmd-db map failed at %#llx; falling back to level 1", (unsigned long long)coldio::kCmdDb);
    return false;
  }
  const uintptr_t dbVa = uintptr_t(map->getVirtualAddress());
  for (uint32_t i = 0; i < coldio::kCmdDbBytes; i += 4u) {
    const uint32_t w = rd32(dbVa + i);
    memcpy(db + i, &w, 4u);
  }
  map->release();
  const bool ok = coldio::init(gColdRt, gColdBackend, db, coldio::kCmdDbBytes);
  IOFreeData(db, coldio::kCmdDbBytes);
  if (!ok) {
    coldUnmapAll();
    setColdFailReason((gColdRt.lastError && gColdRt.lastError[0]) ? gColdRt.lastError : "cold runtime init failed");
    note("panel: level 2 runtime probe failed (%s); falling back to level 1 (light panel sleep)", gColdFailReasonBuf);
    return false;
  }
  gColdFailReasonBuf[0] = '\0';
  uint32_t noDeepStandby = 0;
  readBootNumber("piano-dpu-cold-nods", &noDeepStandby, sizeof noDeepStandby);
  gColdCfg.noDeepStandby = noDeepStandby == 1u;
  note("panel: level 2 ready (ldob8=%#x %u mV, mmcx.lvl=%#x hlvl=%u, DISP_RSC=%#llx id=%08x cfg=%08x tcs=%u amc=%u nods=%u)",
       gColdRt.vddioAddr, coldio::kVddioMillivolts, gColdRt.mmcxArc.addr, gColdRt.savedMmcxHlvl,
       (unsigned long long)cold::kDispRsc, gColdRt.rscSnap.id, gColdRt.rscSnap.hdrConfig, gColdRt.rscSnap.numTcs,
       gColdRt.rscSnap.amcCount, unsigned(gColdCfg.noDeepStandby));
  return true;
}

bool panelSleep()
{
  if (gAsleep || gPanelBroken) {
    gColdLastBusy = false;
    return false;
  }
  gColdLastBusy = false;
  flipPanelBegin();
  bool tryCold = (gA.panel == cold::kPanelSleepCold && gColdRt.ready && gColdSnap);
  if (tryCold) {
    // Pre-check shared MMCX contention BEFORE blanking the panel or tearing down DSI/PHY/GDSC.
    bool mmcxBusy = false;
    if (const char *busyWhy = coldio::mmcxContentionReason(gColdRt, &mmcxBusy)) {
      gColdLastBusy = mmcxBusy;
      gColdMismatchBuf[0] = '\0';
      note("panel: cold sleep skipped before blank (%s, busy=%u); falling back to level 1 light sleep",
           busyWhy, unsigned(mmcxBusy));
      coldFailFallback(busyWhy, !mmcxBusy);
      tryCold = false;
    }
  }
  if (tryCold) {
    // Stop INTF1 (master) then INTF2 cleanly BEFORE cold::capture() / powerOffWithRollback() so DSI reset
    // never runs while timing engines are actively scanning pixels. Save pre-stop INTF_EN so wake restarts them.
    uint32_t savedIntfEn[2] = {};
    const char *stopWhy = nullptr;
    bool frameDrained = false;
    if (!cold::stopIntfsBeforeCold(gColdIo, savedIntfEn, &stopWhy, &frameDrained)) {
      cold::restartIntfsAfterAbort(gColdIo, savedIntfEn);
      flipPanelEnd(false);
      gColdMismatchBuf[0] = '\0';
      note("panel: cold INTF stop failed (%s); falling back to level 1", stopWhy ? stopWhy : "?");
      (void)gColdFallback.recordFailure(/*fatal=*/true, /*mmcxBusy=*/false);
      coldFailFallback(stopWhy ? stopWhy : "cold INTF stop failed", true);
      publish();
      return false;
    }
    const char *capWhy = nullptr;
    if (!cold::capture(gColdIo, gColdCfg, cold::kMdssDepth, *gColdSnap, &capWhy)) {
      cold::restartIntfsAfterAbort(gColdIo, savedIntfEn);
      flipPanelEnd(false);
      gColdMismatchBuf[0] = '\0';
      note("panel: cold capture failed (%s); falling back to level 1", capWhy ? capWhy : "?");
      (void)gColdFallback.recordFailure(/*fatal=*/true, /*mmcxBusy=*/false);
      coldFailFallback(capWhy ? capWhy : "cold capture failed", true);
      publish();
      return false;
    }
    // Preserve pre-stop INTF_EN so dpuOn() restarts both engines after CTL flush.
    gColdSnap->intfEn[0] = savedIntfEn[0];
    gColdSnap->intfEn[1] = savedIntfEn[1];
    gColdDiagBuf[0] = '\0';
    gColdRt.lastMmcxBusy = false;
    gColdRt.lastError = "";
    const cold::Report off = cold::powerOffWithRollback(gColdIo, gColdCfg, *gColdSnap);
    if (off.ok) {
      gColdFallback.recordSuccess();
      gAsleep = true;
      gColdActiveSleep = true;
      gEnginesStopped = true;
      gScanoutActive = false;
      ++gSleeps;
      ++gColdSleeps;
      piano_s2idle_set_display_quiesced(true);
      gColdFailReasonBuf[0] = '\0';
      gColdMismatchBuf[0] = '\0';
      note("panel: cold sleep ok (depth=%u, rscDropped=%u, dcs=%u, nods=%u, drained=%u, vbifRetry=%u, ctlReset=%u, intfEn=%x/%x, stores=%u, refused=%u, %llu us)",
           off.reached, unsigned(off.rscVoteDropped), off.dcsSent, unsigned(gColdCfg.noDeepStandby),
           unsigned(frameDrained), unsigned(off.vbifRetryUsed), unsigned(off.ctlResetAttempted),
           savedIntfEn[0], savedIntfEn[1], off.stores, off.refused, (unsigned long long)off.us);
      publish();
      return true;
    }
    const bool needIntfRestart = !off.rollbackAttempted;
    bool restartOk = true;
    if (needIntfRestart) {
      restartOk = cold::restartIntfsAfterAbort(gColdIo, savedIntfEn);
      if (!restartOk) {
        note("panel: cold sleep abort/rollback failed to restart INTF1/2 (saved=%x/%x)", savedIntfEn[0], savedIntfEn[1]);
      }
    }
    const char *why = (gColdRt.lastMmcxBusy && gColdRt.lastError && gColdRt.lastError[0])
                          ? gColdRt.lastError
                          : (off.failed && off.failed[0]) ? off.failed : gColdRt.lastError;
    gColdMismatchBuf[0] = '\0';
    cold::formatRollbackDiag(off, gColdDiagBuf, sizeof gColdDiagBuf);
    if ((off.rollbackAttempted && !off.rollbackOk) || !restartOk) {
      note("panel: cold sleep FAILED at %s (%s; reached=%u, dcs=%02x:%s, drained=%u, vbifRetry=%u, ctlReset=%u, rollback=%u/%u, mmcxBusy=%u, stores=%u, refused=%u, diag=[%s])",
           off.step, why ? why : "?", off.reached, off.lastDcs, off.dcsWhy, unsigned(frameDrained),
           unsigned(off.vbifRetryUsed), unsigned(off.ctlResetAttempted), unsigned(off.rollbackAttempted),
           unsigned(off.rollbackOk), unsigned(gColdRt.lastMmcxBusy), off.stores, off.refused, gColdDiagBuf);
      gPanelBroken = true;
      gScanoutActive = false;
      flipPanelEnd(true);
      (void)gColdFallback.recordFailure(/*fatal=*/true, /*mmcxBusy=*/false);
      coldFailFallback(!restartOk ? "cold INTF restart failed" : (why ? why : "cold sleep rollback failed"), true);
      publish();
      return false;
    }
    // Display remained awake (or rolled back cleanly without touching GDSC/PLL/MMCX).
    // Do NOT permanently degrade panel=2 -> 1 on a single clean-rollback transient (e.g. hot-display
    // VBIF AXI halt timeout); degrade permanently only after consecutive clean-rollback failures reach
    // ColdFallbackTracker::kDefaultTransientThreshold, while immediately falling back to Level 1 light
    // sleep for this sleep cycle so s2idle/sleep completes cleanly.
    const bool permanent = gColdFallback.recordFailure(/*fatal=*/false, gColdRt.lastMmcxBusy);
    note("panel: cold sleep FAILED at %s (%s; reached=%u, dcs=%02x:%s, drained=%u, vbifRetry=%u, ctlReset=%u, rollback=%u/%u, mmcxBusy=%u, transient=%u/%u, permanent=%u, stores=%u, refused=%u, diag=[%s]); falling back to level 1 light sleep for this cycle",
         off.step, why ? why : "?", off.reached, off.lastDcs, off.dcsWhy, unsigned(frameDrained),
         unsigned(off.vbifRetryUsed), unsigned(off.ctlResetAttempted), unsigned(off.rollbackAttempted),
         unsigned(off.rollbackOk), unsigned(gColdRt.lastMmcxBusy), gColdFallback.consecutiveTransients,
         gColdFallback.threshold, unsigned(permanent), off.stores, off.refused, gColdDiagBuf);
    gColdLastBusy = gColdRt.lastMmcxBusy;
    coldFailFallback(why ? why : "cold sleep failed", permanent);
    if (gColdRt.lastMmcxBusy) {
      gScanoutActive = true;
      flipPanelEnd(false);
      publish();
      return false;
    }
    // Fall through to Level 1 light sleep below with gPanelPaused still held.
  }
  const panel::Result r = panel::panelOff(gIo, gPath, gPanelOptions);
  if (r.ok) {
    gAsleep = true;
    gColdActiveSleep = false;
    gColdLastBusy = false;
    gEnginesStopped = r.enginesStopped;
    gPanelFetch = r.fetch;
    gScanoutActive = !r.enginesStopped;
    ++gSleeps;
  } else if (r.safeAwake) {
    gScanoutActive = true;
    flipPanelEnd(false);
    note("panel: sleep skipped safely (%s); panel remains awake", r.why ? r.why : "?");
  } else {
    gPanelBroken = true;
    flipPanelEnd(true);
    note("panel: sleep failed (%s); off for this boot", r.why ? r.why : "?");
  }
  publish();
  return r.ok;
}

// The DRAM first, then what fetches from it (mirrors erhai DpuSlices.cpp:beforeScanout()).
// Called synchronously on BOTH cold-wake and light-wake paths BEFORE restarting INTF1/2.
// MuyuThermal early-wake reachability (panelDark gating at MuyuThermal.cpp:2596-2607,3271):
// 待对照 muyu 实时 FDT/厂商模块核实.
BeforeScanoutResult beforeScanout(const char *path)
{
  uint32_t mm0Enabled = 1u;
  readBootNumber("muyu-mm0-vote", &mm0Enabled, sizeof mm0Enabled);
  const BeforeScanoutResult bs = runBeforeScanout(
      gHz, mm0Enabled != 0u,
      [](uint64_t avgBps, uint64_t peakBps, uint32_t *wordOut, uint32_t *addrOut) -> int32_t {
        return int32_t(callMuyuMm0Vote(avgBps, peakBps, wordOut, addrOut));
      });
  if (bs.optedOut) {
    note("scanout(%s): MM0 vote opted out (muyu-mm0-vote=0)", path ? path : "wake");
  } else if (bs.status != 0) {
    note("scanout(%s): MM0 vote/settle failed for %u Hz (avg=%llu MB/s peak=%llu MB/s rc=%#x)",
         path ? path : "wake", bs.hz,
         (unsigned long long)((bs.avgBps + 999999ull) / 1000000ull),
         (unsigned long long)((bs.peakBps + 999999ull) / 1000000ull),
         unsigned(bs.status));
  } else if (bs.deferredDark) {
    // MuyuThermal stored gMm0ModeFloorAvgBps/PeakBps but emitted COMMIT-only 0x40000000 while gPanelDark != 0.
    // 待对照 muyu 实时 FDT/厂商模块核实.
    note("scanout(%s): MM0 floor stored for %u Hz (avg=%llu MB/s peak=%llu MB/s) but vote deferred while panelDark (addr=%#x word=%#x)",
         path ? path : "wake", bs.hz,
         (unsigned long long)((bs.avgBps + 999999ull) / 1000000ull),
         (unsigned long long)((bs.peakBps + 999999ull) / 1000000ull),
         bs.addr, bs.word);
  } else {
    note("scanout(%s): MM0 settled for %u Hz (avg=%llu MB/s peak=%llu MB/s addr=%#x word=%#x)",
         path ? path : "wake", bs.hz,
         (unsigned long long)((bs.avgBps + 999999ull) / 1000000ull),
         (unsigned long long)((bs.peakBps + 999999ull) / 1000000ull),
         bs.addr, bs.word);
  }
  return bs;
}

bool panelWake()
{
  if (!gAsleep) return false;
  if (gColdActiveSleep && gColdSnap) {
    piano_s2idle_set_display_quiesced(false);
    gColdRt.lastMmcxBusy = false;
    gColdRt.lastError = "";
    (void)beforeScanout("cold-wake");
    cold::Report on = cold::powerOn(gColdIo, gColdCfg, *gColdSnap, gColdSnap->depth);
    cold::formatDsi01d4Probe(on, gColdDsiProbeBuf, sizeof gColdDsiProbeBuf);
    gColdActiveSleep = false;
    if (on.ok) {
      // Restore non-VSync top interrupt enables while gPanelPaused is still true (no race with gFlipper.intrEn).
      cold::interruptsOn(gColdIo, *gColdSnap);
      // Anti-fake-green hardware liveness check: wait 40 ms (covers 30 Hz VRR) and verify both INTF frame counters advance.
      const bool liveOk = cold::verifyLiveness(gColdIo, *gColdSnap, on, 40u);
      cold::formatDiagSummary(on, gColdDiagBuf, sizeof gColdDiagBuf);
      if (liveOk) {
        // Wait for at least 1 clean VBL (bounded, fail-safe) and clear any stale cold-wake
        // INTF1/INTF2 underflow status before unpausing flips so a wake transient is never
        // billed to the first desktop flip. Then atomically arm DpuFlip's post-wake grace window.
        const WakeSettleResult settle =
            settleAfterColdWake(gIo, []() { return flipPendingUnderruns(true); });
        const uint32_t mdpCbcr = gIo.rd(kDispCc + kCcMdp);
        gAsleep = false;
        gEnginesStopped = false;
        gScanoutActive = true;
        ++gColdWakes;
        gColdFailReasonBuf[0] = '\0';
        gColdMismatchBuf[0] = '\0';
        gColdLastBusy = false;
        flipPanelEnd(false, /*woke=*/true);
        note("panel: cold wake ok (dcs=%u, stores=%u, refused=%u, %llu us, settle vbl=%u %u ms clr=%#x/%#x mdp=%08x, 0x1d4=[%s], diag=[%s])",
             on.dcsSent, on.stores, on.refused, (unsigned long long)on.us,
             unsigned(settle.vblSeen), settle.waitedMs, settle.clearedHw, settle.clearedSticky,
             mdpCbcr, gColdDsiProbeBuf, gColdDiagBuf);
        reread("cold-wake");
        if (gA.pcc || gA.nightShift) pccUpdate(true, "re-applied at cold wake", true);
        if (gLastCabcMode >= 0 && gPath.ok) {
          ScopedFlipLock guard;
          const bool sendCtrl = gLastCabcMode != 0;
          const panel::CabcResult cr =
              panel::sendCabc(gIo, gPath, uint8_t(gLastCabcMode), gPanelOptions, gAsleep, gEnginesStopped, sendCtrl);
          note("panel: cold-wake cabc replay mode=%d ctrl=%u -> %s (%s)",
               gLastCabcMode, unsigned(sendCtrl), cr.ok ? "ok" : "refused", cr.why ? cr.why : "?");
        }
        publish();
        return true;
      }
      on.ok = false;
      on.fallbackToLight = true;
      on.failed = "cold wake FAILED (INTF frame counter stalled)";
      const char *stallWhy = on.failed;
      note("panel: %s (diag=[%s])", stallWhy, gColdDiagBuf);
      gPanelBroken = true;
      gColdLastBusy = false;
      gAsleep = false;
      gEnginesStopped = false;
      gScanoutActive = false;
      flipPanelEnd(true);
      coldFailFallback(stallWhy, true);
      publish();
      return false;
    }
    cold::formatDiagSummary(on, gColdDiagBuf, sizeof gColdDiagBuf);
    const char *why = (on.failed && on.failed[0]) ? on.failed : gColdRt.lastError;
    const size_t mmLen = cold::formatMismatchSummary(on, gColdMismatchBuf, sizeof gColdMismatchBuf);
    if (gColdDsiProbeBuf[0] && mmLen + 10u < sizeof gColdMismatchBuf) {
      snprintf(gColdMismatchBuf + mmLen, sizeof gColdMismatchBuf - mmLen, "%s0x1d4=[%s]",
               mmLen ? "; " : "", gColdDsiProbeBuf);
    }
    char failReason[sizeof gColdFailReasonBuf];
    cold::formatFailReason(on, why ? why : "cold wake failed", failReason, sizeof failReason);
    note("panel: cold wake FAILED at %s (%s; dcs=%02x:%s, mismatch=%u diffs=%u count=%u [%s] pll=%u/%u phy=%u/%u dsi=%u/%u dpu=%u, stores=%u, refused=%u, diag=[%s])",
         on.step, failReason, on.lastDcs, on.dcsWhy, unsigned(on.snapshotMismatch), on.diffs, on.mismatchCount,
         gColdMismatchBuf, on.pllDiffer[0], on.pllDiffer[1], on.phyDiffer[0], on.phyDiffer[1], on.dsiDiffer[0], on.dsiDiffer[1], on.dpuDiffer, on.stores,
         on.refused, gColdDiagBuf);
    const bool lockBusyOnly = gColdRt.lastMmcxBusy && !gColdRt.vddioOn && gColdRt.mmcxDropped &&
                              strcmp(on.step, "DISP_RSC/MMCX vote on") == 0;
    if (lockBusyOnly) {
      // Failed strictly on shared MMCX lock contention before touching DISPCC/MDSS/PHY/O81;
      // keep display marked cold-asleep so a subsequent wake retry can succeed cleanly
      // (and do not spuriously re-invoke mmcxVote(true) right after it returned busy).
      gAsleep = true;
      gColdActiveSleep = true;
      gEnginesStopped = true;
      gScanoutActive = false;
      gColdLastBusy = true;
      piano_s2idle_set_display_quiesced(true);
      flipPanelEnd(true);
      coldFailFallback(failReason, false);
      publish();
      return false;
    }
    if (gColdRt.mmcxDropped || gColdRt.drv2SleepDropped || gColdRt.dispRscDropped) {
      (void)coldio::mmcxVote(gColdRt, gColdBackend, true);
    }
    const bool live = reread("cold-wake");
    gPanelBroken = true;
    gColdLastBusy = false;
    // Never silently report awake on a failed cold wake.
    gAsleep = !live;
    gEnginesStopped = !live;
    gScanoutActive = live;
    flipPanelEnd(true);
    coldFailFallback(failReason, true);
    publish();
    return false;
  }
  (void)beforeScanout("light-wake");
  const panel::Result r = panel::panelOn(gIo, gPath, gPanelOptions, gEnginesStopped, gPanelFetch);
  gPanelFetch = {};
  gAsleep = false;
  gEnginesStopped = false;
  gScanoutActive = r.ok;
  flipPanelEnd(!r.ok, /*woke=*/r.ok);
  if (!r.ok) {
    gPanelBroken = true;
    note("panel: wake failed (%s)", r.why ? r.why : "?");
  }
  reread("wake");
  if (r.ok && (gA.pcc || gA.nightShift)) pccUpdate(true, "re-applied at wake", true);
  publish();
  return r.ok;
}

void panelStart()
{
  gPanelOptions.lowPower = !gA.panelHs;
  gPanelOptions.engines = gA.panelEngines != 0;
  if (gA.panel == cold::kPanelSleepCold) {
    gColdRequested = true;
    if (!coldInitRuntime()) {
      gA.panel = cold::kPanelSleepLight;
    }
  }
  publish();
  for (unsigned k = 0; k < gA.panelTest && !gPanelBroken; ++k) {
    if (!panelSleep()) break;
    IOSleep(5000);
    if (!panelWake()) break;
    IOSleep(5000);
  }
}

void serve()
{
  uint64_t nextAlive = nowMs() + 600000;
  for (;;) {
    IOLockLock(gLock);
    uint64_t due = nextAlive;
    const uint64_t now0 = nowMs();
    const uint32_t idleMode0 = gS.idleMode;
    const idlerefresh::Decision id0 = idleMode0 ? gS.idle.decide(now0) : idlerefresh::Decision{};
    const refresh::Policy::Decision d0 = gS.policy.decide(now0);
    const bool idleNeedsWork = idleMode0 && gHz != modes::kHighModeHz && !gRefreshBroken && !gAsleep &&
                               id0.action == idlerefresh::Action::SwitchNow && id0.targetHz != gHz;
    const bool legacyNeedsWork = !idleMode0 && gHz != modes::kHighModeHz && gA.refresh == kRefreshAuto &&
                                 !gRefreshBroken && !gAsleep && d0.hz != gHz;
    if (idleMode0 && gHz != modes::kHighModeHz && !gRefreshBroken && !gAsleep && id0.nextEvalMs && id0.nextEvalMs < due) due = id0.nextEvalMs;
    else if (!idleMode0 && gHz != modes::kHighModeHz && gA.refresh == kRefreshAuto && !gRefreshBroken && !gAsleep && d0.nextMs && d0.nextMs < due) due = d0.nextMs;
    if (!gS.wake && !idleNeedsWork && !legacyNeedsWork && !gS.modeWant && gS.cabcWant < 0) {
      const uint64_t now = nowMs();
      if (due > now) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(uint32_t(due - now), kMillisecondScale, &deadline);
        IOLockSleepDeadline(gLock, &gS, deadline, THREAD_UNINT);
      }
    }
    gS.wake = false;
    const int want = gS.panelWant;
    gS.panelWant = -1;
    const int cabcWant = gS.cabcWant;
    const bool cabcCtrl = gS.cabcCtrl;
    gS.cabcWant = -1;
    const unsigned modeWant = gS.modeWant;
    const uint64_t modeSeq = gS.modeSeq;
    const bool replay = gS.replayColor;
    const bool displayWake = gS.displayWake;
    gS.replayColor = false;
    gS.displayWake = false;
    gS.modeWant = 0;
    const bool colorDirty = gS.colorDirty;
    const uint64_t nowEval = nowMs();
    const uint32_t idleMode = gS.idleMode;
    const idlerefresh::Decision id = idleMode ? gS.idle.decide(nowEval) : idlerefresh::Decision{};
    const refresh::Policy::Decision d = gS.policy.decide(nowEval);
    IOLockUnlock(gLock);

    if (want >= 0) {
      const bool ok = want ? panelWake() : panelSleep();
      const panel::SleepReply sr = want
          ? panel::classifyWakeReply(ok, gAsleep, gColdActiveSleep, gColdLastBusy)
          : panel::classifySleepReply(ok, gAsleep, gPanelBroken, gColdLastBusy);
      const IOReturn reply = sr == panel::SleepReply::kOk         ? kIOReturnSuccess
                             : sr == panel::SleepReply::kBusy     ? kIOReturnBusy
                             : sr == panel::SleepReply::kNotReady ? kIOReturnNotReady
                                                                  : kIOReturnIOError;
      IOLockLock(gLock);
      gS.panelResult = reply;
      gS.panelDone = true;
      if (want && ok) {
        (void)idlerefresh::applySysctlMode(gS.idle, gS.idleMode, gA.vrrMinHz, gIdlePinnedByUser || gHz == modes::kHighModeHz, nowMs());
        gS.idle.onSwitchApplied(gHz, nowMs());
      }
      IOLockWakeup(gLock, &gS.panelDone, true);
      IOLockUnlock(gLock);
    }
    if (cabcWant >= 0) {
      panel::CabcResult cr;
      IOReturn cabcRes = kIOReturnNotReady;
      if (!gAsleep && !gEnginesStopped && gPath.ok) {
        ScopedFlipLock guard;
        cr = panel::sendCabc(gIo, gPath, uint8_t(cabcWant), gPanelOptions, gAsleep, gEnginesStopped, cabcCtrl);
        cabcRes = cr.ok ? kIOReturnSuccess : kIOReturnIOError;
        if (cr.ok) gLastCabcMode = cabcWant;
      } else {
        cr.why = "panel not active/awake";
      }
      note("cabc: mode=%d ctrl=%u -> %s (%s)", cabcWant, unsigned(cabcCtrl), cr.ok ? "ok" : "refused", cr.why ? cr.why : "?");
      IOLockLock(gLock);
      gS.cabcResult = cabcRes;
      gS.cabcDone = true;
      IOLockWakeup(gLock, &gS.cabcDone, true);
      IOLockUnlock(gLock);
    }
    if (modeWant) {
      unsigned verifiedHz = gHz;
      const IOReturn mr = gAsleep ? kIOReturnOffline : doModeSwitch(modeWant, verifiedHz);
      IOLockLock(gLock);
      gS.modeResult = mr;
      gS.modeVerifiedHz = verifiedHz;
      gS.modeDone = modeSeq;
      // Auto refresh uses VFP only. Keep ProMotion active only when the user picked 120 Hz.
      if (!mr) {
        gIdlePinnedByUser = (gHz != modes::kInheritedModeHz);
        if (gHz != modes::kHighModeHz) gS.policy.applied(gHz, nowMs());
        (void)idlerefresh::applySysctlMode(gS.idle, gS.idleMode, gA.vrrMinHz, gIdlePinnedByUser || gHz == modes::kHighModeHz, nowMs());
        gS.idle.onSwitchApplied(gHz, nowMs());
      }
      IOLockWakeup(gLock, &gS.modeDone, true);
      IOLockUnlock(gLock);
    }
    if ((replay || displayWake || colorDirty) && (gA.pcc || gA.nightShift))
      pccUpdate(replay || displayWake, displayWake ? "display wake" : "macOS matrices");
    if (!modeWant && (idleMode || id.reason == idlerefresh::WakeReason::Disabled) && !gIdlePinnedByUser && gHz != modes::kHighModeHz && !gRefreshBroken && !gAsleep &&
        id.action == idlerefresh::Action::SwitchNow && id.targetHz != gHz) {
      if (ensureIdleReady()) {
        const char *reason = id.reason == idlerefresh::WakeReason::DirtyFrame ? "idle-wake-swap"
                           : id.reason == idlerefresh::WakeReason::Input      ? "idle-wake-touch"
                           : id.reason == idlerefresh::WakeReason::Cursor     ? "idle-wake-cursor"
                           : id.reason == idlerefresh::WakeReason::Disabled   ? "idle-off"
                                                                              : "idle-drop";
        const bool ok = doSwitch(id.targetHz, reason);
        IOLockLock(gLock);
        if (ok) gS.idle.onSwitchApplied(gHz, nowMs());
        IOLockUnlock(gLock);
      }
    } else if (!modeWant && !idleMode && gHz != modes::kHighModeHz && gA.refresh == kRefreshAuto && !gRefreshBroken && !gAsleep && d.hz != gHz) {
      const bool ok = doSwitch(d.hz, d.hz == 60 ? "idle" : "swaps");
      IOLockLock(gLock);
      if (ok) gS.policy.applied(gHz, nowMs());
      IOLockUnlock(gLock);
    }
    if (nowMs() >= nextAlive) {
      nextAlive = nowMs() + 600000;
      IOLockLock(gLock);
      const uint64_t swaps = gS.policy.swaps();
      IOLockUnlock(gLock);
      note("slices: alive: refresh %u Hz%s (%u switches, %u failed, %llu swaps); pcc %u applies; panel %s; %llu loads %llu stores %u refused",
           gHz, gRefreshBroken ? " (off)" : "", gSwitches, gSwitchFailures, (unsigned long long)swaps, gPccApplies,
           gAsleep ? "asleep" : "awake", (unsigned long long)gLoads, (unsigned long long)gStores, gRefused);
    }
  }
}

void worker(void *, wait_result_t)
{
  thread_set_thread_name(current_thread(), "piano-dpu-slices");
  __atomic_store_n(&piano_dpu_slices_stage, 1, __ATOMIC_RELEASE);
  const int32_t targetStage = (gA.level >= 2) ? 8 : 5;
  for (unsigned i = 0; i < 1200; ++i) {
    const int32_t st = __atomic_load_n(&piano_dpu_stage, __ATOMIC_ACQUIRE);
    if (st < 0 || st >= targetStage) break;
    IOSleep(100);
  }
  const int32_t stNow = __atomic_load_n(&piano_dpu_stage, __ATOMIC_ACQUIRE);
  if (stNow < 0 && stNow > -6) {
    __atomic_store_n(&piano_dpu_slices_stage, -1, __ATOMIC_RELEASE);
    note("slices: off: survey failed at stage %d", -stNow);
    return;
  }
  __atomic_store_n(&piano_dpu_slices_stage, 2, __ATOMIC_RELEASE);
  if (!premap()) {
    __atomic_store_n(&piano_dpu_slices_stage, -2, __ATOMIC_RELEASE);
    note("slices: off: register premap failed (%u mapped)", gPageCount);
    return;
  }
  const LivePath p = readPath(gIo, gA.ahbVote == 1);
  if (!p.ok) {
    __atomic_store_n(&piano_dpu_slices_stage, -2, __ATOMIC_RELEASE);
    note("slices: off: %s", p.why);
    return;
  }
  gPath = p;
  gPanelCtl = p.ctl;
  gScanoutActive = true;
  const unsigned matchedHz = refresh::hzForVtotal(p.link[0].vtotal);
  if (matchedHz == 30u || matchedHz == 60u) gHz = matchedHz;
  else gHz = (p.link[0].htotal && p.link[0].htotal < kBoardLinkHtotal120 - 40u) ? 144u : 120u;
  gRefreshOptions.db = refresh::Db(gA.refreshDb);
  gPanelOptions.lowPower = !gA.panelHs;
  gPanelOptions.engines = gA.panelEngines != 0;

  if ((gA.refresh && gA.refresh != kRefreshPlan) || gA.idleRefresh || gA.panel) {
    const CounterInit ci = initCounters(gIo, gPath);
    gIdleCountersChecked = true;
    if (!ci.moving) {
      note("slices: INTF counters not advancing (count-en %x/%x, frame delta %d/%d, lines %u/%u->%u/%u, moved %u/%u): refresh & panel disabled",
           ci.countEn[0], ci.countEn[1], ci.frameDelta[0], ci.frameDelta[1], ci.firstLine[0], ci.firstLine[1],
           ci.lastLine[0], ci.lastLine[1], unsigned(ci.lineMoved[0]), unsigned(ci.lineMoved[1]));
      gRefreshBroken = gPanelBroken = true;
    } else if (!ci.enabled) {
      note("slices: INTF count-en read %x/%x but counters advance in lockstep (frames +%d/+%d, lines %u/%u->%u/%u)",
           ci.countEn[0], ci.countEn[1], ci.frameDelta[0], ci.frameDelta[1], ci.firstLine[0], ci.firstLine[1],
           ci.lastLine[0], ci.lastLine[1]);
    }
  }
  if (gA.pcc || gA.nightShift) {
    __atomic_store_n(&piano_dpu_slices_stage, 3, __ATOMIC_RELEASE);
    pccStart();
  }
  if (gA.refresh) {
    __atomic_store_n(&piano_dpu_slices_stage, 4, __ATOMIC_RELEASE);
    refreshStart();
  }
  IOLockLock(gLock);
  const uint32_t idleBoot = gS.idleMode ? gS.idleMode : __atomic_load_n(&gIdleRefreshLive, __ATOMIC_ACQUIRE);
  gS.idleMode = idleBoot;
  gS.idle.reset(nowMs());
  (void)idlerefresh::applySysctlMode(gS.idle, idleBoot, gA.vrrMinHz, gHz == modes::kHighModeHz, nowMs());
  gS.idle.onSwitchApplied(gHz, nowMs());
  IOLockUnlock(gLock);
  if (gA.panel) {
    __atomic_store_n(&piano_dpu_slices_stage, 5, __ATOMIC_RELEASE);
    panelStart();
  }
  __atomic_store_n(&piano_dpu_slices_stage, 6, __ATOMIC_RELEASE);
  note("slices: serving (refresh %s, idle-refresh %u, vrr-min %u, modes %u Hz, pcc %s [dspps %x lms %02x], panel %s)",
       gA.refresh == kRefreshAuto && !gRefreshBroken ? "auto" : gRefreshBroken ? "off" : gA.refresh ? "fixed" : "idle-only",
       idleBoot, gA.vrrMinHz, gA.modeHz, (gA.pcc || gA.nightShift) && !gPccBroken ? "on" : "off",
       gPath.dspps, gPath.lms, gA.panel && !gPanelBroken ? "on" : "off");
  publish();
  serve();
}

void ensureSlicesThread(IOService *dpu)
{
  if (gLock) return;
  if (!gA.level) return;
  IOLock *lock = IOLockAlloc();
  if (!lock) {
    __atomic_store_n(&piano_dpu_slices_stage, -1, __ATOMIC_RELEASE);
    note("slices: FAILED to allocate lock");
    return;
  }
  IOLock *expected = nullptr;
  if (!__atomic_compare_exchange_n(&gLock, &expected, lock, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    IOLockFree(lock);
    return;
  }
  gS.policy = refresh::Policy(gA.policy);
  gS.idleMode = __atomic_load_n(&gIdleRefreshLive, __ATOMIC_ACQUIRE);
  if (dpu) gService = dpu;
  thread_t t = nullptr;
  if (kernel_thread_start(worker, nullptr, &t) != KERN_SUCCESS) {
    __atomic_store_n(&piano_dpu_slices_stage, -1, __ATOMIC_RELEASE);
    note("slices: FAILED to start worker thread");
    return;
  }
  thread_deallocate(t);
  IOLockLock(gLock);
  gS.started = true;
  IOLockUnlock(gLock);
  if (gService) gService->registerService();
  if ((gA.pcc || gA.nightShift) && !startDisplayFollow())
    note("night shift: display-power follow unavailable; display-off gating and automatic wake PCC replay off");
}

int idleRefreshSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
  if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) return EPERM;
  int value = int(__atomic_load_n(&gIdleRefreshLive, __ATOMIC_ACQUIRE));
  const int err = sysctl_handle_int(oid, &value, 0, req);
  if (err || !req->newptr) return err;
  uint32_t next = 0u;
  if (!idlerefresh::parseSysctlMode(value, &next)) return EINVAL;
  __atomic_store_n(&gIdleRefreshLive, next, __ATOMIC_RELEASE);
  if (next != 0u && !__atomic_load_n(&gLock, __ATOMIC_ACQUIRE)) {
    ensureSlicesThread(gService);
  }
  if (IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE)) {
    IOLockLock(lock);
    gS.idleMode = next;
    gS.idle.onSwitchApplied(gHz, nowMs());
    (void)idlerefresh::applySysctlMode(gS.idle, next, gA.vrrMinHz, gIdlePinnedByUser || gHz == modes::kHighModeHz, nowMs());
    gS.wake = true;
    IOLockWakeup(lock, &gS, false);
    IOLockUnlock(lock);
  }
  note("idle-refresh: machdep.piano_dpu_idle_refresh=%u (vrr-min=%u Hz)", next, gA.vrrMinHz);
  return 0;
}

}  // namespace

void pianodpu::dpuSlicesIdleEvent(unsigned kind)
{
  if (__atomic_load_n(&gIdleRefreshLive, __ATOMIC_ACQUIRE) == 0u) return;
  IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
  if (!lock) return;
  const uint64_t now = nowMs();
  IOLockLock(lock);
  idlerefresh::Decision d{};
  if (gS.idleMode) {
    if (kind == kDpuIdleInput) d = gS.idle.onInputEvent(now);
    else if (kind == kDpuIdleCursor) d = gS.idle.onCursorMove(now);
    else d = gS.idle.onDirtyFrame(now);
    if (d.action == idlerefresh::Action::SwitchNow) {
      gS.wake = true;
      IOLockWakeup(lock, &gS, false);
    }
  }
  IOLockUnlock(lock);
}

void dpuSlicesReadArgs()
{
  if (gArgsRead) return;
  gArgsRead = true;
  gA = readStartupArgs(readBootNumber, readBootString);
  __atomic_store_n(&gIdleRefreshLive, gA.idleRefresh, __ATOMIC_RELEASE);
}

bool dpuSlicesWanted()
{
  dpuSlicesReadArgs();
  return gA.wanted();
}

void dpuSlicesRegisterIdleSysctl(IOService *dpu)
{
  dpuSlicesReadArgs();
  if (dpu) gService = dpu;
  if (gIdleRefreshRegistered) return;
  bzero(&gIdleRefreshOid, sizeof gIdleRefreshOid);
  gIdleRefreshOid.oid_parent = &sysctl__machdep_children;
  gIdleRefreshOid.oid_number = OID_AUTO;
  gIdleRefreshOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
  gIdleRefreshOid.oid_name = "piano_dpu_idle_refresh";
  gIdleRefreshOid.oid_handler = idleRefreshSysctl;
  gIdleRefreshOid.oid_fmt = "I";
  gIdleRefreshOid.oid_descr = "PianoDpu seamless VFP idle refresh (0=off default, 1=120<->60 Hz, 2=120<->60<->30 Hz)";
  gIdleRefreshOid.oid_version = SYSCTL_OID_VERSION;
  sysctl_register_oid(&gIdleRefreshOid);
  gIdleRefreshRegistered = true;
}

void dpuSlicesStart(IOService *dpu)
{
  if (!dpuSlicesWanted() || gLock) return;
  note("slices: SM8635 CSOT O81 active (refresh=%s idleRefresh=%u vrrMin=%u modes=%u pcc=%u nightShift=%u panel=%u)",
       gA.refresh == kRefreshAuto ? "auto" : gA.refresh == kRefreshPlan ? "plan" : gA.refresh == 60 ? "60" : gA.refresh == 120 ? "120" : "off",
       gA.idleRefresh, gA.vrrMinHz, gA.modeHz, gA.pcc, unsigned(gA.nightShift), gA.panel);
  ensureSlicesThread(dpu);
}

bool dpuSlicesPlatformFunction(const OSSymbol *name, void *p1, void *p2, void *p3, IOReturn *result)
{
  if (!name) return false;
  if (name->isEqualTo("PianoDpuCabc")) {
    const unsigned mode = unsigned(uintptr_t(p1));
    if (mode > 2u) {
      *result = kIOReturnBadArgument;
      return true;
    }
    IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (!lock) {
      *result = kIOReturnNotReady;
      return true;
    }
    const bool sendCtrl = uintptr_t(p2) != 0u;
    IOLockLock(lock);
    if (gS.cabcWaiting || __atomic_load_n(&piano_dpu_slices_stage, __ATOMIC_ACQUIRE) != 6 || gAsleep || gEnginesStopped) {
      *result = gS.cabcWaiting ? kIOReturnBusy : kIOReturnNotReady;
      IOLockUnlock(lock);
      return true;
    }
    gS.cabcWaiting = true;
    gS.cabcDone = false;
    gS.cabcWant = int(mode);
    gS.cabcCtrl = sendCtrl;
    gS.wake = true;
    IOLockWakeup(lock, &gS, false);
    uint64_t deadline = 0;
    clock_interval_to_deadline(1500, kMillisecondScale, &deadline);
    while (!gS.cabcDone) {
      if (gS.cabcWant < 0) {
        IOLockSleep(lock, &gS.cabcDone, THREAD_UNINT);
      } else if (IOLockSleepDeadline(lock, &gS.cabcDone, deadline, THREAD_UNINT) != THREAD_AWAKENED &&
                 gS.cabcWant >= 0) {
        gS.cabcWant = -1;
        gS.cabcResult = kIOReturnTimeout;
        break;
      }
    }
    *result = gS.cabcResult;
    gS.cabcWaiting = false;
    IOLockUnlock(lock);
    return true;
  }
  if (!gLock) return false;
  if (name->isEqualTo("PianoDpuTouch") || name->isEqualTo("PianoDpuCursor")) {
    dpuSlicesIdleEvent(name->isEqualTo("PianoDpuCursor") ? kDpuIdleCursor : kDpuIdleInput);
    *result = kIOReturnSuccess;
    return true;
  }
  if (name->isEqualTo("PianoDpuSwap")) {
    IOLockLock(gLock);
    ++gS.swapCalls;
    bool wake = false;
    if (gS.idleMode) {
      wake = gS.idle.onDirtyFrame(nowMs()).action == idlerefresh::Action::SwitchNow;
    } else if (gS.policy.swap(nowMs())) {
      wake = true;
    }
    if (wake) {
      gS.wake = true;
      IOLockWakeup(gLock, &gS, false);
    }
    IOLockUnlock(gLock);
    *result = kIOReturnSuccess;
    return true;
  }
  if (name->isEqualTo("PianoDpuMode")) {
    const unsigned reqHz = unsigned(uintptr_t(p1));
    unsigned *verifiedOut = static_cast<unsigned *>(p2);
    const int32_t st = __atomic_load_n(&piano_dpu_slices_stage, __ATOMIC_ACQUIRE);
    if (st < 0) {
      *result = kIOReturnOffline;
      return true;
    }
    if (st < 6) {
      *result = kIOReturnNotReady;
      return true;
    }
    IOLockLock(gLock);
    // Default picker modes (60/90/120 Hz) are enabled without requiring piano-dpu-modes
    // boot-arg (saves boot-args headroom) as long as DSI timing shadow (refreshDb) is active.
    // 144 Hz and other modes remain gated behind explicit piano-dpu-modes opt-in.
    const bool pickerAllowed = gA.refreshDb != 0u && modes::isPickerModeHz(reqHz);
    if (!modes::modeByHz(reqHz) || (!gA.modesEnabled() && !pickerAllowed) || gS.modeWaiting) {
      *result = gS.modeWaiting ? kIOReturnBusy : kIOReturnUnsupported;
      IOLockUnlock(gLock);
      return true;
    }
    gS.modeWaiting = true;
    const uint64_t seq = ++gS.modeSeq;
    gS.modeWant = reqHz;
    gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    uint64_t deadline = 0;
    clock_interval_to_deadline(1500, kMillisecondScale, &deadline);
    while (gS.modeDone != seq) {
      if (IOLockSleepDeadline(gLock, &gS.modeDone, deadline, THREAD_ABORTSAFE) != THREAD_AWAKENED && gS.modeDone != seq) {
        if (!gS.modeWant) {
          // The worker owns this request until it publishes the verified result.
          while (gS.modeDone != seq) IOLockSleep(gLock, &gS.modeDone, THREAD_UNINT);
          break;
        }
        gS.modeWant = 0;
        gS.modeWaiting = false;
        IOLockUnlock(gLock);
        *result = kIOReturnTimeout;
        return true;
      }
    }
    gS.modeWaiting = false;
    if (verifiedOut) *verifiedOut = gS.modeVerifiedHz;
    *result = gS.modeResult;
    IOLockUnlock(gLock);
    return true;
  }
  if (gA.nightShift && (name->isEqualTo("PianoDpuNightShiftMatrix") ||
                        name->isEqualTo("PianoDpuNightShiftCorrection") ||
                        name->isEqualTo("PianoDpuNightShiftModeSet"))) {
    IOLockLock(gLock);
    *result = kIOReturnSuccess;
    if (name->isEqualTo("PianoDpuNightShiftMatrix")) {
      if (!p1 || gS.night.setMatrix(static_cast<const uint64_t *>(p1)) == pcc::NightShift::Input::invalid)
        *result = kIOReturnBadArgument;
    } else if (name->isEqualTo("PianoDpuNightShiftCorrection")) {
      gS.night.setCorrection(uint32_t(uintptr_t(p1)));
    } else {
      gS.replayColor = true;
    }
    if (*result == kIOReturnSuccess) {
      gS.colorDirty = gS.wake = true;
      IOLockWakeup(gLock, &gS, false);
    }
    IOLockUnlock(gLock);
    return true;
  }
  if (name->isEqualTo("PianoDpuColorMatrix")) {
    if ((!gA.pcc && !gA.nightShift) || !p1) {
      *result = kIOReturnUnsupported;
      return true;
    }
    uint64_t raw[9];
    memcpy(raw, p1, sizeof raw);
    const pcc::Decoded d = pcc::decodeS3132(raw);
    const uint32_t function = uint32_t(uintptr_t(p2));
    IOLockLock(gLock);
    ++gS.matrixCalls;
    memcpy(gS.lastRaw, raw, sizeof raw);
    gS.lastFunction = function;
    gS.lastArg = uint32_t(uintptr_t(p3));
    gS.lastMatrixOk = d.ok && gS.color.setMatrix(function, d.m);
    const bool accepted = gS.lastMatrixOk;
    if (accepted) gS.colorDirty = true;
    else ++gS.matrixRefused;
    gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    IOLockUnlock(gLock);
    *result = accepted ? kIOReturnSuccess : kIOReturnBadArgument;
    return true;
  }
  if (name->isEqualTo("PianoDpuGammaTable")) {
    const uint32_t words = uint32_t(uintptr_t(p2));
    pcc::GammaFit f;
    if (gA.pcc >= 2 && p1 && words >= pcc::kGammaWords) f = pcc::fitGamma(static_cast<const uint32_t *>(p1), words);
    IOLockLock(gLock);
    ++gS.gammaCalls;
    if (f.ok) {
      ++gS.gammaFits;
      gS.color.setGamma(f.m);
      gS.colorDirty = gS.wake = true;
      IOLockWakeup(gLock, &gS, false);
    }
    IOLockUnlock(gLock);
    *result = f.ok ? kIOReturnSuccess : kIOReturnUnsupported;
    return true;
  }
  if (name->isEqualTo("PianoDpuPanel")) {
    IOLockLock(gLock);
    if (!gA.panel || gS.panelWaiting || __atomic_load_n(&piano_dpu_slices_stage, __ATOMIC_ACQUIRE) != 6) {
      *result = !gA.panel ? kIOReturnUnsupported : gS.panelWaiting ? kIOReturnBusy : kIOReturnNotReady;
      IOLockUnlock(gLock);
      return true;
    }
    gS.panelWaiting = true;
    gS.panelDone = false;
    ++gS.panelCalls;
    gS.panelWant = p1 ? 1 : 0;
    gS.wake = true;
    IOLockWakeup(gLock, &gS, false);
    uint64_t deadline = 0;
    clock_interval_to_deadline(1500, kMillisecondScale, &deadline);
    while (!gS.panelDone) {
      // Only a queued request can be cancelled. Once DCS begins, the copy
      // worker must not unblank or resume touch until the transaction finishes.
      if (gS.panelWant < 0) {
        IOLockSleep(gLock, &gS.panelDone, THREAD_UNINT);
      } else if (IOLockSleepDeadline(gLock, &gS.panelDone, deadline, THREAD_UNINT) != THREAD_AWAKENED &&
                 gS.panelWant >= 0) {
        gS.panelWant = -1;
        gS.panelResult = kIOReturnTimeout;
        break;
      }
    }
    *result = gS.panelResult;
    gS.panelWaiting = false;
    IOLockUnlock(gLock);
    return true;
  }
  return false;
}

void dpuSlicesSleepStatus(bool *started, bool *displayOff, bool *panelManaged, const char **panelState, bool *scanout)
{
  if (started) *started = gLock != nullptr && gS.started;
  if (displayOff) *displayOff = gAsleep;
  if (panelManaged) *panelManaged = gA.panel != 0 && !gPanelBroken;
  if (panelState) *panelState = !gA.panel ? "unmanaged" : gPanelBroken ? "broken" : gAsleep ? "asleep" : "awake";
  if (scanout) *scanout = gScanoutActive;
}
