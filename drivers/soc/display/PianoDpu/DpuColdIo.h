// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable SM8635 runtime adapter helpers for DpuCold.h (piano-dpu-panel=2):
//   - AOP cmd-db lookup for "ldob8" (pmxr2230_l8 vddio, VRM slave 4, 1900 mV) and "mmcx.lvl" (ARC slave 3).
//   - Shared DRV-2 MMCX coordination via Sm8750MmVotes (slot SM8750_MM_DISPLAY = 2) and XNU's
//     piano_rpmh_write_batch() (which owns the DRV-2 lock internally; never touches DRV-2 TCS directly).
//   - DISP_RSC DRV-0 (0x0af20000, tcs-offset 0x1c00, tcs-stride 0x150, RSC v3) read-only probe,
//     snapshot, idle AMC TCS drop/restore with readback check & bounded completion poll, and rollback.
//
// Clean-room BSD-2-Clause-Patent. No raw SPMI writes. Fail-closed on any missing resource,
// non-v3 ID, busy/stuck TCS, active other-client MMCX vote, readback mismatch, or poll timeout.
#pragma once

#include <stdint.h>
#include <Sm8750MmVotes.h>
#include "DpuCold.h"

namespace pianodpu {
namespace coldio {

// ------------------------------------------------------------------------------- verified SM8635 constants
constexpr uint64_t kCmdDb = 0x81c60000ULL;
constexpr uint32_t kCmdDbBytes = 0x20000u;
constexpr unsigned kCmdDbSlaveVrm = 4u;
constexpr unsigned kCmdDbSlaveArc = SM8750_MM_SLAVE_ARC;

// pmxr2230_l8 (panel vddio, 1900 mV = 0x1cfde0 uV) in live-fdt.dts: qcom,resource-name = "ldob8".
constexpr const char *kVddioName = "ldob8";
constexpr uint32_t kVddioMillivolts = cold::kO81VddioMicrovolts / 1000u;
static_assert(kVddioMillivolts == 1900u, "CSOT O81 vddio must be 1900 mV");
constexpr uint32_t kVrmVoltageOff = 0u;
constexpr uint32_t kVrmEnableOff = 4u;
constexpr uint32_t kVrmModeOff = 8u;
constexpr uint32_t kVrmModeNpm = 7u;

// XNU piano_rpmh_write_batch state values (matches PIANO_RPMH_STATE_* / MuyuThermalGuard.h).
constexpr uint32_t kRpmhStateActive = 0u;
constexpr uint32_t kRpmhStateWake = 1u;
constexpr uint32_t kRpmhStateSleep = 2u;

// Shared DRV-2 MMCX vote slot and display active floor (NOM_L1 = 0x140).
constexpr const char *kMmcxName = "mmcx.lvl";
constexpr uint32_t kMmcxDisplayVlvl = 0x140u;
constexpr uint32_t kDisplayTag = 0x44495350u;   // "DISP"
constexpr unsigned kDisplayClient = SM8750_MM_DISPLAY;
constexpr uint32_t kMmLockBoundMs = 100u;

// DISP_RSC DRV-0 (0x0af20000, tcs-offset 0x1c00, tcs-stride 0x150, RSC v3.0.2 verified in winZ17).
constexpr uint32_t kDispRscMapBytes = 0x4000u;
constexpr uint32_t kDispRscId = 0x00u;
constexpr uint32_t kDispRscConfig = 0x0cu;
constexpr uint32_t kDispRscIrqEnable = cold::kDispRscTcsOffset + 0x00u;
constexpr uint32_t kDispRscIrqStatus = cold::kDispRscTcsOffset + 0x04u;
constexpr uint32_t kDispRscIrqClear = cold::kDispRscTcsOffset + 0x08u;
// RSC v3 TCS register offsets (relative to kDispRscTcsOffset + slot * kDispRscTcsStride).
constexpr uint32_t kDispRscTcsWait = 0x20u;
constexpr uint32_t kDispRscTcsCtrl = 0x24u;
constexpr uint32_t kDispRscTcsStatus = 0x28u;
constexpr uint32_t kDispRscTcsCmdEn = 0x2cu;
constexpr uint32_t kDispRscTcsMsgId = 0x34u;
constexpr uint32_t kDispRscTcsAddr = 0x38u;
constexpr uint32_t kDispRscTcsData = 0x3cu;
constexpr uint32_t kDispRscTcsCmdSt = 0x40u;
constexpr uint32_t kDispRscTcsCmdStride = 24u;
constexpr uint32_t kDispRscAmcCount = 2u;    // TCS 0..1: AMC
constexpr uint32_t kDispRscSleepSlot = 2u;   // TCS 2: SLEEP
constexpr uint32_t kDispRscWakeSlot = 3u;    // TCS 3: WAKE
constexpr uint32_t kDispRscTotalTcs = 4u;
constexpr uint32_t kDispRscMaxCmds = 4u;
constexpr uint32_t kDispRscMsgIdWrite = 0x00010108u;
constexpr uint32_t kDispRscCmdComplete = 0x00010100u;
constexpr uint32_t kDispRscAmcEnable = 1u << 16;
constexpr uint32_t kDispRscAmcTrigger = 1u << 24;
constexpr unsigned kDispRscReadbackTries = 100u;
constexpr unsigned kDispRscCompletePolls = 100u;   // 100 * 1 ms = 100 ms max

static_assert(cold::kDispRscTcsOffset + kDispRscTotalTcs * cold::kDispRscTcsStride <= kDispRscMapBytes,
              "DISP_RSC map window must cover all 4 TCS slots");

constexpr uint32_t dispRscTcsBase(unsigned slot)
{
  return cold::kDispRscTcsOffset + slot * cold::kDispRscTcsStride;
}

// ------------------------------------------------------------------------------- runtime state & snapshot
struct RpmhCmd {
  uint32_t addr = 0;
  uint32_t data = 0;
  uint32_t wait = 0;
};

struct DispRscTcsSnapshot {
  uint32_t ctrl = 0;
  uint32_t cmdEn = 0;
  uint32_t wait = 0;
  uint32_t status = 0;
  uint32_t cmdMsgId[kDispRscMaxCmds] = {};
  uint32_t cmdAddr[kDispRscMaxCmds] = {};
  uint32_t cmdData[kDispRscMaxCmds] = {};
};

struct DispRscSnapshot {
  bool valid = false;
  uint32_t id = 0;
  uint32_t hdrConfig = 0;
  uint32_t irqEnable = 0;
  uint32_t irqStatus = 0;
  DispRscTcsSnapshot tcs[kDispRscTotalTcs] = {};
};

struct Runtime {
  bool ready = false;
  bool mmcxRegistered = false;
  bool mmcxDropped = false;
  bool drv2SleepDropped = false;
  bool dispRscDropped = false;
  bool lastMmcxBusy = false;   // true when drop was skipped only because another MM client holds MMCX
  bool vddioOn = true;
  bool dispRscStuck[kDispRscAmcCount] = {};

  uint32_t vddioAddr = 0;
  Sm8750MmArc mmcxArc = {};
  uint32_t mmcxNeedHlvl = 0;
  uint32_t savedMmcxHlvl = 0;
  uint32_t savedDisplayNeed = 0;
  uint32_t lastMmcxData = 0;

  DispRscSnapshot rscSnap = {};
  Sm8750MmVotes mmVotes = {};
  const char *lastError = "";
};

// ------------------------------------------------------------------------------- cmd-db validation
inline bool probeCmdDb(const uint8_t *db, uint32_t bytes, Runtime *rt)
{
  if (!rt) return false;
  if (!db || bytes < 144u) {
    rt->lastError = "cmd-db unavailable";
    return false;
  }
  uint32_t vddio = 0;
  if (sm8750_mm_cmd_db(db, bytes, kVddioName, kCmdDbSlaveVrm, &vddio, nullptr, nullptr) != 0 ||
      !vddio || (vddio & 3u) != 0u || (vddio >> 16) != kCmdDbSlaveVrm) {
    rt->lastError = "cmd-db missing ldob8";
    return false;
  }
  Sm8750MmArc mmcx = {};
  if (sm8750_mm_cmd_db_arc(db, bytes, kMmcxName, &mmcx) != 0 ||
      !mmcx.addr || (mmcx.addr & 3u) != 0u || mmcx.count < 2u) {
    rt->lastError = "cmd-db missing mmcx.lvl";
    return false;
  }
  if (vddio == mmcx.addr) {
    rt->lastError = "cmd-db address collision";
    return false;
  }
  uint32_t needHlvl = 0;
  if (sm8750_mm_arc_level(&mmcx, kMmcxDisplayVlvl, &needHlvl) != 0 || needHlvl == 0u) {
    rt->lastError = "cmd-db mmcx.lvl missing display corner";
    return false;
  }
  rt->vddioAddr = vddio;
  rt->mmcxArc = mmcx;
  rt->mmcxNeedHlvl = needHlvl;
  return true;
}

// ------------------------------------------------------------------------------- DISP_RSC DRV-0 helpers
template <class Backend>
bool rscWrChecked(Backend &b, uint32_t off, uint32_t value)
{
  if (!b.rscWr(off, value)) return false;
  for (unsigned i = 0; i < kDispRscReadbackTries; ++i) {
    if (b.rscRd(off) == value) return true;
    b.delayUs(1u);
  }
  return false;
}

template <class Backend>
bool snapshotDispRsc(Backend &b, const Runtime &rt, DispRscSnapshot *out, const char **why)
{
  if (!out) return false;
  DispRscSnapshot s;
  s.id = b.rscRd(kDispRscId);
  if (s.id == 0xffffffffu || ((s.id >> 16) & 0xffu) != 3u) {
    if (why) *why = "DISP_RSC DRV-0 not RSC v3";
    return false;
  }
  s.hdrConfig = b.rscRd(kDispRscConfig);
  if (s.hdrConfig == 0xffffffffu || s.hdrConfig == 0u) {
    if (why) *why = "DISP_RSC DRV-0 invalid config";
    return false;
  }
  s.irqEnable = b.rscRd(kDispRscIrqEnable);
  s.irqStatus = b.rscRd(kDispRscIrqStatus);
  if (s.irqEnable == 0xffffffffu || s.irqStatus == 0xffffffffu) {
    if (why) *why = "DISP_RSC DRV-0 IRQ regs unreadable";
    return false;
  }
  bool anyAmcIdle = false;
  for (unsigned slot = 0; slot < kDispRscTotalTcs; ++slot) {
    const uint32_t base = dispRscTcsBase(slot);
    DispRscTcsSnapshot &t = s.tcs[slot];
    t.wait = b.rscRd(base + kDispRscTcsWait);
    t.ctrl = b.rscRd(base + kDispRscTcsCtrl);
    t.status = b.rscRd(base + kDispRscTcsStatus);
    t.cmdEn = b.rscRd(base + kDispRscTcsCmdEn);
    if (t.wait == 0xffffffffu || t.ctrl == 0xffffffffu || t.status == 0xffffffffu || t.cmdEn == 0xffffffffu) {
      if (why) *why = "DISP_RSC DRV-0 TCS unreadable";
      return false;
    }
    if (slot < kDispRscAmcCount) {
      if (!rt.dispRscStuck[slot] && t.ctrl == 0u && t.cmdEn == 0u && t.wait == 0u && t.status == 1u &&
          (s.irqStatus & (1u << slot)) == 0u) {
        anyAmcIdle = true;
      }
    } else if (t.cmdEn != 0u) {
      // Snapshot SLEEP/WAKE TCS entries up to kDispRscMaxCmds; refuse if a non-zero mmcx.lvl vote is pinned there.
      if (t.cmdEn & ~((1u << kDispRscMaxCmds) - 1u)) {
        if (why) *why = "DISP_RSC SLEEP/WAKE TCS has unsupported cmd mask";
        return false;
      }
      for (unsigned i = 0; i < kDispRscMaxCmds; ++i) {
        if (!(t.cmdEn & (1u << i))) continue;
        const uint32_t c = base + i * kDispRscTcsCmdStride;
        t.cmdMsgId[i] = b.rscRd(c + kDispRscTcsMsgId);
        t.cmdAddr[i] = b.rscRd(c + kDispRscTcsAddr);
        t.cmdData[i] = b.rscRd(c + kDispRscTcsData);
        if (t.cmdAddr[i] == rt.mmcxArc.addr && t.cmdData[i] != 0u) {
          if (why) *why = "DISP_RSC SLEEP/WAKE TCS holds mmcx vote";
          return false;
        }
      }
    }
  }
  if (!anyAmcIdle) {
    if (why) *why = "DISP_RSC DRV-0 no idle AMC TCS";
    return false;
  }
  s.valid = true;
  *out = s;
  return true;
}

template <class Backend>
bool dispRscSendAmc(Backend &b, Runtime &rt, uint32_t addr, uint32_t data)
{
  if (!addr || (addr & 3u) != 0u || data > 0xffu) {
    rt.lastError = "DISP_RSC invalid AMC command";
    return false;
  }
  const uint32_t irqStatus = b.rscRd(kDispRscIrqStatus);
  if (irqStatus == 0xffffffffu) {
    rt.lastError = "DISP_RSC IRQ_STATUS unreadable";
    return false;
  }
  unsigned slot = kDispRscAmcCount;
  for (unsigned t = 0; t < kDispRscAmcCount; ++t) {
    if (rt.dispRscStuck[t]) continue;
    const uint32_t base = dispRscTcsBase(t);
    if (b.rscRd(base + kDispRscTcsCtrl) == 0u &&
        b.rscRd(base + kDispRscTcsCmdEn) == 0u &&
        b.rscRd(base + kDispRscTcsWait) == 0u &&
        (irqStatus & (1u << t)) == 0u &&
        b.rscRd(base + kDispRscTcsStatus) == 1u) {
      slot = t;
      break;
    }
  }
  if (slot == kDispRscAmcCount) {
    rt.lastError = "DISP_RSC no idle AMC TCS";
    return false;
  }
  const uint32_t base = dispRscTcsBase(slot);
  const uint32_t bit = 1u << slot;
  const uint32_t origIrqEn = b.rscRd(kDispRscIrqEnable);
  if (origIrqEn == 0xffffffffu) {
    rt.lastError = "DISP_RSC IRQ_ENABLE unreadable";
    return false;
  }

  bool ok = rscWrChecked(b, kDispRscIrqEnable, origIrqEn & ~bit) &&
            rscWrChecked(b, base + kDispRscTcsMsgId, kDispRscMsgIdWrite) &&
            rscWrChecked(b, base + kDispRscTcsAddr, addr) &&
            rscWrChecked(b, base + kDispRscTcsData, data) &&
            rscWrChecked(b, base + kDispRscTcsWait, 1u) &&
            rscWrChecked(b, base + kDispRscTcsCmdEn, 1u) &&
            rscWrChecked(b, base + kDispRscTcsCtrl, kDispRscAmcEnable);
  if (!ok) {
    (void)rscWrChecked(b, base + kDispRscTcsCtrl, 0u);
    (void)rscWrChecked(b, base + kDispRscTcsCmdEn, 0u);
    (void)rscWrChecked(b, base + kDispRscTcsWait, 0u);
    const uint32_t curIrq = b.rscRd(kDispRscIrqEnable);
    if (curIrq != 0xffffffffu) (void)rscWrChecked(b, kDispRscIrqEnable, (curIrq & ~bit) | (origIrqEn & bit));
    rt.lastError = "DISP_RSC AMC readback mismatch";
    return false;
  }

  if (!b.rscWr(base + kDispRscTcsCtrl, kDispRscAmcEnable | kDispRscAmcTrigger)) {
    (void)rscWrChecked(b, base + kDispRscTcsCtrl, 0u);
    (void)rscWrChecked(b, base + kDispRscTcsCmdEn, 0u);
    (void)rscWrChecked(b, base + kDispRscTcsWait, 0u);
    (void)rscWrChecked(b, kDispRscIrqEnable, origIrqEn);
    rt.lastError = "DISP_RSC AMC trigger write failed";
    return false;
  }

  bool done = false;
  for (unsigned p = 0; p < kDispRscCompletePolls; ++p) {
    const uint32_t st = b.rscRd(base + kDispRscTcsStatus);
    const uint32_t cmdSt = b.rscRd(base + kDispRscTcsCmdSt);
    if (st == 1u && cmdSt != 0xffffffffu && (cmdSt & kDispRscCmdComplete) == kDispRscCmdComplete) {
      done = true;
      break;
    }
    b.sleepMs(1u);
  }
  if (!done) {
    // Leave TCS triggered with IRQ masked as evidence; never reuse this slot.
    rt.dispRscStuck[slot] = true;
    rt.lastError = "DISP_RSC AMC completion timeout";
    return false;
  }

  const bool clean = rscWrChecked(b, base + kDispRscTcsCtrl, kDispRscAmcEnable) &&
                     rscWrChecked(b, base + kDispRscTcsCtrl, 0u) &&
                     rscWrChecked(b, base + kDispRscTcsCmdEn, 0u) &&
                     rscWrChecked(b, base + kDispRscTcsWait, 0u);
  (void)b.rscWr(kDispRscIrqClear, bit);
  const uint32_t nowIrq = b.rscRd(kDispRscIrqEnable);
  const bool irqOk = nowIrq != 0xffffffffu &&
                     rscWrChecked(b, kDispRscIrqEnable, (nowIrq & ~bit) | (origIrqEn & bit));
  if (!clean || !irqOk) {
    rt.dispRscStuck[slot] = true;
    rt.lastError = "DISP_RSC AMC cleanup failed";
    return false;
  }
  return true;
}

// ------------------------------------------------------------------------------- Sm8750MmVotes glue
template <class Backend>
struct MmVoteCtx {
  Backend *b;
  Runtime *rt;
  static uint32_t address(void *c, unsigned r)
  {
    const Runtime *rt = static_cast<MmVoteCtx *>(c)->rt;
    return r == SM8750_MM_MMCX ? rt->mmcxArc.addr : 0u;
  }
  static int arcLevel(void *c, unsigned r, uint32_t vlvl, uint32_t *hlvl)
  {
    const Runtime *rt = static_cast<MmVoteCtx *>(c)->rt;
    return r == SM8750_MM_MMCX ? sm8750_mm_arc_level(&rt->mmcxArc, vlvl, hlvl) : -3;
  }
  static int send(void *c, const Sm8750MmCmd *cmds, unsigned count)
  {
    if (!cmds || !count || count > SM8750_MM_RESOURCES) return -2;
    RpmhCmd out[SM8750_MM_RESOURCES];
    for (unsigned i = 0; i < count; ++i) out[i] = {cmds[i].addr, cmds[i].data, 1u};
    return static_cast<MmVoteCtx *>(c)->b->rpmhWriteBatch(kRpmhStateActive, out, count) == 0 ? 0 : -5;
  }
  static void sleepMs(void *c, uint32_t ms) { static_cast<MmVoteCtx *>(c)->b->sleepMs(ms); }
};

// ------------------------------------------------------------------------------- init / vddio / mmcxVote
// Probes cmd-db ("ldob8", "mmcx.lvl"), probes/snapshots DISP_RSC DRV-0, and registers
// display's active MMCX vote via shared Sm8750MmVotes (DRV-2). Never pins monotonic floor[].
template <class Backend>
bool init(Runtime &rt, Backend &b, const uint8_t *cmdDb, uint32_t cmdDbBytes)
{
  rt = Runtime{};
  if (!probeCmdDb(cmdDb, cmdDbBytes, &rt)) return false;

  const char *rscWhy = nullptr;
  if (!snapshotDispRsc(b, rt, &rt.rscSnap, &rscWhy)) {
    rt.lastError = rscWhy ? rscWhy : "DISP_RSC probe failed";
    return false;
  }

  volatile uint32_t *words = b.mmWords();
  volatile uint32_t *lock = b.mmLock();
  if (!words || !lock) {
    rt.lastError = "shared MM vote words unavailable";
    return false;
  }
  rt.mmVotes.words = words;
  rt.mmVotes.lock = lock;
  rt.mmVotes.tag = kDisplayTag;
  rt.mmVotes.client = kDisplayClient;
  rt.mmVotes.bound_ms = kMmLockBoundMs;
  rt.mmVotes.floor[SM8750_MM_MMCX] = 0u;   // never pin monotonic floor word (matches PianoVideo)

  MmVoteCtx<Backend> ctx{&b, &rt};
  const Sm8750MmVotesOps ops = {&ctx, MmVoteCtx<Backend>::address, MmVoteCtx<Backend>::arcLevel,
                                MmVoteCtx<Backend>::send, MmVoteCtx<Backend>::sleepMs, nullptr};
  rt.mmVotes.ops = &ops;
  const uint32_t need[SM8750_MM_RESOURCES] = {0u, kMmcxDisplayVlvl, 0u};
  const int rc = sm8750_mm_votes_update(&rt.mmVotes, 1u << SM8750_MM_MMCX, need);
  rt.mmVotes.ops = nullptr;
  if (rc != Sm8750MmOk) {
    rt.lastError = rc == Sm8750MmBusy ? "shared MM vote lock busy" : "DRV-2 mmcx.lvl init vote failed";
    return false;
  }

  rt.mmcxRegistered = true;
  rt.savedMmcxHlvl = rt.mmVotes.level[SM8750_MM_MMCX] ? rt.mmVotes.level[SM8750_MM_MMCX] : rt.mmcxNeedHlvl;
  rt.savedDisplayNeed = kMmcxDisplayVlvl;
  rt.lastMmcxData = rt.savedMmcxHlvl;
  rt.ready = true;
  rt.lastError = "";
  return true;
}

// pmxr2230_l8 ("ldob8", 1900 mV) enable/disable via apps DRV-2 (piano_rpmh_write_batch).
template <class Backend>
bool vddioVote(Runtime &rt, Backend &b, bool on)
{
  if (!rt.ready || !rt.vddioAddr) {
    rt.lastError = "ldob8 not ready";
    return false;
  }
  RpmhCmd cmds[3];
  unsigned count = 0;
  if (on) {
    cmds[count++] = {rt.vddioAddr + kVrmVoltageOff, kVddioMillivolts, 1u};
    cmds[count++] = {rt.vddioAddr + kVrmModeOff, kVrmModeNpm, 1u};
    cmds[count++] = {rt.vddioAddr + kVrmEnableOff, 1u, 1u};
  } else {
    cmds[count++] = {rt.vddioAddr + kVrmEnableOff, 0u, 1u};
  }
  const int kr = b.rpmhWriteBatch(kRpmhStateActive, cmds, count);
  if (kr != 0) {
    rt.lastError = on ? (kr == 6 ? "ldob8 on busy" : "ldob8 on failed")
                      : (kr == 6 ? "ldob8 off busy" : "ldob8 off failed");
    return false;
  }
  rt.vddioOn = on;
  return true;
}

// Safe coordinated MMCX drop/restore across DRV-2 (Sm8750MmVotes) and DISP_RSC DRV-0 (AMC TCS).
// Drop: refuses if another client (VIDEO/CAMERA/GPU) holds MMCX, snapshots held level & DISP_RSC,
// drops DRV-2 SLEEP vote then DISP_RSC DRV-0 vote; rolls back DRV-2 if DISP_RSC drop fails.
// Wake: idempotent; restores exact snapshotted level on both DRV-2 (ACTIVE + SLEEP) and DISP_RSC.
template <class Backend>
bool mmcxVote(Runtime &rt, Backend &b, bool on)
{
  // Preserve lastMmcxBusy across rollback/wake so callers can distinguish temporary
  // contention (VIDEO/CAMERA holding MMCX) from a real hardware fault.
  if (!on) rt.lastMmcxBusy = false;
  if (!rt.ready || !rt.mmcxRegistered || !rt.mmcxArc.addr) {
    rt.lastError = "MMCX runtime not ready";
    return false;
  }

  MmVoteCtx<Backend> ctx{&b, &rt};
  const Sm8750MmVotesOps ops = {&ctx, MmVoteCtx<Backend>::address, MmVoteCtx<Backend>::arcLevel,
                                MmVoteCtx<Backend>::send, MmVoteCtx<Backend>::sleepMs, nullptr};
  rt.mmVotes.ops = &ops;
  const int lockRc = sm8750_mm_lock(&rt.mmVotes);
  if (lockRc != Sm8750MmOk) {
    rt.mmVotes.ops = nullptr;
    rt.lastMmcxBusy = (lockRc == Sm8750MmBusy);
    rt.lastError = "shared MM vote lock busy";
    return false;
  }

  bool ok = true;
  if (!on) {
    if (rt.mmcxDropped) {
      sm8750_mm_unlock(&rt.mmVotes);
      rt.mmVotes.ops = nullptr;
      return true;
    }
    const uint32_t valid = sm8750_mm_load(&rt.mmVotes.words[SM8750_MM_SENT_VALID]);
    if (!(valid & (1u << SM8750_MM_MMCX))) {
      rt.lastError = "mmcx sent cache invalid";
      ok = false;
    } else if (sm8750_mm_holders(&rt.mmVotes, SM8750_MM_MMCX) & ~(1u << kDisplayClient)) {
      rt.lastMmcxBusy = true;
      rt.lastError = "mmcx held by another client";
      ok = false;
    } else {
      const char *rscWhy = nullptr;
      DispRscSnapshot fresh;
      if (!snapshotDispRsc(b, rt, &fresh, &rscWhy)) {
        rt.lastError = rscWhy ? rscWhy : "DISP_RSC pre-drop snapshot failed";
        ok = false;
      } else {
        rt.rscSnap = fresh;
        rt.savedMmcxHlvl = sm8750_mm_load(&rt.mmVotes.words[sm8750_mm_sent_index(SM8750_MM_MMCX)]);
        rt.savedDisplayNeed = sm8750_mm_need(&rt.mmVotes, SM8750_MM_MMCX, kDisplayClient);
        if (!rt.savedMmcxHlvl) {
          rt.lastError = "mmcx held level is zero";
          ok = false;
        } else {
          // Step 1: Drop DRV-2 SLEEP vote (so s2idle can collapse MMCX while asleep).
          const RpmhCmd sleepZero = {rt.mmcxArc.addr, 0u, 0u};
          if (b.rpmhWriteBatch(kRpmhStateSleep, &sleepZero, 1u) != 0) {
            rt.lastError = "DRV-2 mmcx SLEEP drop failed";
            ok = false;
          } else {
            rt.drv2SleepDropped = true;
            // Step 2: Withdraw DISP_RSC DRV-0 MMCX vote via idle AMC TCS with completion poll.
            if (!dispRscSendAmc(b, rt, rt.mmcxArc.addr, 0u)) {
              // Roll back DRV-2 SLEEP vote to exact snapshotted level.
              const RpmhCmd sleepRestore = {rt.mmcxArc.addr, rt.savedMmcxHlvl, 1u};
              if (b.rpmhWriteBatch(kRpmhStateSleep, &sleepRestore, 1u) == 0) rt.drv2SleepDropped = false;
              ok = false;
            } else {
              rt.dispRscDropped = true;
              rt.mmcxDropped = true;
              rt.lastMmcxData = 0u;
            }
          }
        }
      }
    }
  } else {
    // Wake path is idempotent: restore only what was dropped (and verify exact level on DRV-2).
    const uint32_t restoreHlvl = rt.savedMmcxHlvl ? rt.savedMmcxHlvl : rt.mmcxNeedHlvl;
    if (rt.dispRscDropped) {
      if (!dispRscSendAmc(b, rt, rt.mmcxArc.addr, restoreHlvl)) {
        ok = false;
      } else {
        rt.dispRscDropped = false;
      }
    }
    if (ok) {
      const RpmhCmd restoreCmd = {rt.mmcxArc.addr, restoreHlvl, 1u};
      if (rt.drv2SleepDropped || rt.mmcxDropped) {
        if (b.rpmhWriteBatch(kRpmhStateActive, &restoreCmd, 1u) != 0 ||
            b.rpmhWriteBatch(kRpmhStateSleep, &restoreCmd, 1u) != 0) {
          rt.lastError = "DRV-2 mmcx restore failed";
          ok = false;
        } else {
          rt.drv2SleepDropped = false;
          rt.mmcxDropped = false;
          rt.lastMmcxData = restoreHlvl;
        }
      }
    }
  }

  sm8750_mm_unlock(&rt.mmVotes);
  rt.mmVotes.ops = nullptr;
  return ok;
}

}  // namespace coldio
}  // namespace pianodpu
