// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for DpuColdIo.h (SM8635 ldob8 + shared DRV-2 mmcx.lvl + DISP_RSC DRV-0 runtime adapter).

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>

#include "../DpuCold.h"
#include "../DpuColdIo.h"

namespace {

int gFailures = 0;

void expect(bool cond, const char *msg, int line)
{
  if (!cond) {
    fprintf(stderr, "FAIL line %d: %s\n", line, msg);
    ++gFailures;
  }
}
#define CHECK(c) expect((c), #c, __LINE__)

using namespace pianodpu;
using namespace pianodpu::cold;
using namespace pianodpu::coldio;

constexpr uint32_t kAddrLdob8 = 0x00040100u;   // VRM slave 4
constexpr uint32_t kAddrMmcx = 0x000300c0u;    // ARC slave 3
constexpr uint32_t kMmcxHlvlNomL1 = 5u;

void put16(std::vector<uint8_t> &buf, size_t off, uint16_t v)
{
  buf[off] = uint8_t(v & 0xffu);
  buf[off + 1] = uint8_t((v >> 8) & 0xffu);
}

void put32(std::vector<uint8_t> &buf, size_t off, uint32_t v)
{
  put16(buf, off, uint16_t(v & 0xffffu));
  put16(buf, off + 2, uint16_t((v >> 16) & 0xffffu));
}

void putEntry(std::vector<uint8_t> &buf, size_t off, const char *name, uint32_t addr, uint16_t auxLen, uint16_t auxOff)
{
  for (size_t i = 0; i < 8 && name[i]; ++i) buf[off + i] = uint8_t(name[i]);
  put32(buf, off + 16, addr);
  put16(buf, off + 20, auxLen);
  put16(buf, off + 22, auxOff);
}

std::vector<uint8_t> makeCmdDb(bool withLdob8, bool withMmcx)
{
  std::vector<uint8_t> db(0x400u, 0u);
  put32(db, 4, 0x0c0330dbu);
  // Slave 0: ARC (id=3) at entry offset 0, data offset 0x100.
  put16(db, 8 + 0, kCmdDbSlaveArc);
  put16(db, 8 + 2, 0u);
  put16(db, 8 + 4, 0x100u);
  put16(db, 8 + 6, withMmcx ? 1u : 0u);
  // Slave 1: VRM (id=4) at entry offset 0x40, data offset 0x180.
  put16(db, 8 + 16 + 0, kCmdDbSlaveVrm);
  put16(db, 8 + 16 + 2, 0x40u);
  put16(db, 8 + 16 + 4, 0x180u);
  put16(db, 8 + 16 + 6, withLdob8 ? 1u : 0u);

  if (withMmcx) {
    putEntry(db, 144u + 0u, "mmcx.lvl", kAddrMmcx, 16u, 0u);
    const uint16_t levels[8] = {0x00u, 0x30u, 0x40u, 0x80u, 0xc0u, 0x140u, 0x180u, 0x00u};
    for (unsigned i = 0; i < 8u; ++i) put16(db, 144u + 0x100u + 2u * i, levels[i]);
  }
  if (withLdob8) {
    putEntry(db, 144u + 0x40u, "ldob8", kAddrLdob8, 0u, 0u);
  }
  return db;
}

struct RpmhCall {
  uint32_t state;
  std::vector<RpmhCmd> cmds;
};

struct MockBackend {
  std::map<uint32_t, uint32_t> rsc;
  std::vector<RpmhCall> rpmhCalls;
  std::vector<std::pair<uint32_t, uint32_t>> amcVotes;
  volatile uint32_t mmVotesWords[SM8750_MM_WORDS] = {};
  volatile uint32_t mmVotesOwner = 0;
  uint64_t us = 0;
  int forceRpmhFailState = -1;
  int forceRpmhRc = 6;
  bool forceRpmhFailOnce = false;
  bool forceRscTimeout = false;
  bool forceRscReadbackBad = false;
  uint32_t rscBadOff = 0;
  uint32_t rscTriggerCount = 0;
  bool failRscRestore = false;

  void seedDispRsc()
  {
    rsc.clear();
    rsc[kDispRscId] = 0x00030200u;        // winZ17 RSC v3.0.2
    rsc[kDispRscConfig] = 0x80000002u;    // winZ17 header cfg
    rsc[kDispRscIrqEnable] = 0x0000000fu;
    rsc[kDispRscIrqStatus] = 0x00000000u;
    for (unsigned slot = 0; slot < kDispRscTotalTcs; ++slot) {
      const uint32_t base = dispRscTcsBase(slot);
      rsc[base + kDispRscTcsWait] = 0u;
      rsc[base + kDispRscTcsCtrl] = 0u;
      rsc[base + kDispRscTcsStatus] = 1u;
      rsc[base + kDispRscTcsCmdEn] = 0u;
    }
  }

  uint32_t rscRd(uint32_t off)
  {
    if (forceRscReadbackBad && off == rscBadOff) return rsc[off] ^ 0x1u;
    const auto it = rsc.find(off);
    return it != rsc.end() ? it->second : 0u;
  }

  bool rscWr(uint32_t off, uint32_t v)
  {
    if (off == kDispRscIrqClear) {
      rsc[kDispRscIrqStatus] &= ~v;
      return true;
    }
    rsc[off] = v;
    for (unsigned slot = 0; slot < kDispRscAmcCount; ++slot) {
      const uint32_t base = dispRscTcsBase(slot);
      if (off == base + kDispRscTcsCtrl && (v & kDispRscAmcTrigger)) {
        ++rscTriggerCount;
        const uint32_t addr = rsc[base + kDispRscTcsAddr];
        const uint32_t data = rsc[base + kDispRscTcsData];
        if (forceRscTimeout || (failRscRestore && data != 0u)) {
          rsc[base + kDispRscTcsStatus] = 0u;
          rsc[base + kDispRscTcsCmdSt] = 0u;
        } else {
          amcVotes.push_back({addr, data});
          rsc[base + kDispRscTcsStatus] = 1u;
          rsc[base + kDispRscTcsCmdSt] = kDispRscCmdComplete;
          rsc[kDispRscIrqStatus] |= (1u << slot);
        }
      }
    }
    return true;
  }

  int rpmhWriteBatch(uint32_t state, const RpmhCmd *cmds, unsigned count)
  {
    if (forceRpmhFailState >= 0 && int(state) == forceRpmhFailState) {
      if (forceRpmhFailOnce) forceRpmhFailState = -1;
      return forceRpmhRc;
    }
    RpmhCall call;
    call.state = state;
    for (unsigned i = 0; i < count; ++i) call.cmds.push_back(cmds[i]);
    rpmhCalls.push_back(call);
    return 0;
  }

  volatile uint32_t *mmWords() { return mmVotesWords; }
  volatile uint32_t *mmLock() { return &mmVotesOwner; }
  void delayUs(uint32_t d) { us += d; }
  void sleepMs(uint32_t ms) { us += uint64_t(ms) * 1000u; }
};

struct AdapterIo {
  MockBackend &b;
  Runtime &rt;
  std::map<uint64_t, uint32_t> regs;
  std::vector<uint64_t> refused;
  ColdConfig cfg{};
  uint64_t us = 0;
  bool forceDpuMismatch = false;

  uint32_t rd(uint64_t pa)
  {
    for (unsigned l = 0; l < 2u; ++l) {
      if (pa == kDsi[l] + kDsiIntrCtrl) return regs[pa] | panel::kIntDmaDone;
      if (pa == kDsiPll[l] + kPllStatusOne) return regs[pa] | 1u;
      if (pa == kDsiPhy[l] + kPhyStatus) return regs[pa] | 1u;
    }
    if (pa == kVbif + kVbifAxiHalt1) return regs[kVbif + kVbifAxiHalt0] & 1u;
    if (pa == kDispCc + cfg.gdscCfgOff) return (regs[kDispCc + kCcMdssGdsc] & kGdscCollapse) ? kGdscCfgDown : kGdscCfgUp;
    for (unsigned p = 0; p < 2u; ++p) {
      if (pa == kDispCc + cfg.pllBase[p] + kPllMode) {
        return (regs[kDispCc + cfg.pllBase[p] + kPllOpmode] & kPllRun) ? (regs[pa] | kPllLockDet) : regs[pa];
      }
    }
    for (unsigned r = 0; r < kRcgCount; ++r) {
      if (cfg.rcg[r] && pa == kDispCc + cfg.rcg[r]) return regs[pa] & ~(kRcgUpdate | kRcgRootOff);
    }
    const auto it = regs.find(pa);
    return it != regs.end() ? it->second : 0u;
  }

  bool wr(uint64_t pa, uint32_t v)
  {
    if (!cold::storeAllowed(pa, cfg)) {
      refused.push_back(pa);
      return false;
    }
    if (forceDpuMismatch && pa == kMdp + kCtlBase + kCtlIntfMaster) {
      regs[pa] = 0xbad00000u;
      return true;
    }
    regs[pa] = v;
    for (unsigned r = 0; r < kRcgCount; ++r) {
      if (cfg.rcg[r] && pa == kDispCc + cfg.rcg[r]) regs[pa] = v & ~kRcgUpdate;
    }
    return true;
  }

  void delayUs(uint32_t d) { us += d; }
  void sleepMs(uint32_t ms) { us += uint64_t(ms) * 1000u; }
  uint64_t nowUs() const { return us; }
  uintptr_t irqOff() { return 0; }
  void irqRestore(uintptr_t) {}
  bool vddio(bool on) { return vddioVote(rt, b, on); }
  bool dispRscMmcxVote(bool on) { return mmcxVote(rt, b, on); }
};

void seedDisplay(AdapterIo &io)
{
  const ColdConfig &cfg = io.cfg;
  for (unsigned g : cold::kO81Pins) {
    io.regs[cold::pinCfg(g)] = cold::kPinOe;
    io.regs[cold::pinIo(g)] = cold::kPinOut;
  }
  io.regs[kDispCc + kCcAhb] = kCbcrEnable;
  io.regs[kDispCc + kCcMdp] = kCbcrEnable;
  io.regs[kDispCc + kCcVsync] = kCbcrEnable;
  io.regs[kDispCc + kCcEsc0] = kCbcrEnable;
  io.regs[kDispCc + cfg.esc1] = kCbcrEnable;
  io.regs[kDispCc + kCcByte0] = kCbcrEnable;
  io.regs[kDispCc + kCcByte1] = kCbcrEnable;
  io.regs[kDispCc + kCcPclk0] = kCbcrEnable;
  io.regs[kDispCc + kCcPclk1] = kCbcrEnable;
  io.regs[kDispCc + kCcMdssGdsc] = 0xf822f800u;
  io.regs[kGcc + kGccDispHfAxi] = kCbcrEnable;
  io.regs[kDispCc + cfg.rcg[cold::kRcgMdp] + 4u] = 0x00000105u;
  io.regs[kDispCc + cfg.rcg[cold::kRcgAhb] + 4u] = 0x00000001u;
  io.regs[kDispCc + cfg.pllBase[0] + cold::kPllMode] = 0xe0000005u;
  io.regs[kDispCc + cfg.pllBase[0] + cold::kPllOpmode] = cold::kPllRun;
  io.regs[kDispCc + cfg.pllBase[0] + cold::kPllWords[0]] = 0x0044005du;
  io.regs[kDispCc + cfg.pllBase[0] + cold::kPllUserCtl] = 1u;
  for (unsigned l = 0; l < 2u; ++l) {
    io.regs[kDsi[l] + kDsiCtrl] = 0x1f3u;
    io.regs[kDsi[l] + slices::kDsiTrigCtrl] = panel::kTrigDmaSw;
    io.regs[kDsi[l] + kDsiClkCtrl] = cold::kDsiEnableClocks;
    io.regs[kDsi[l] + kDsiIntrCtrl] = cold::kDsiIntrMasks;
    io.regs[kDsiPhy[l] + kPhyCtrl0] = 0x7fu;
    io.regs[kDsiPll[l] + cold::kPllStatusOne] = 1u;
  }
  io.regs[kMdp + kCtlBase + kCtlIntfActive] = slices::kIntfFlushDsi;
  io.regs[kMdp + kCtlBase + kCtlIntfMaster] = slices::kDsiIntfMaster;
  io.regs[kMdp + kCtlBase + kCtlLayerBase] = 0x0100002du;
}

void testRoundTripNormal()
{
  const auto db = makeCmdDb(true, true);
  MockBackend b;
  b.seedDispRsc();
  Runtime rt;
  CHECK(init(rt, b, db.data(), uint32_t(db.size())));
  CHECK(rt.ready && rt.vddioAddr == kAddrLdob8 && rt.mmcxArc.addr == kAddrMmcx);
  CHECK(rt.savedMmcxHlvl == kMmcxHlvlNomL1);
  // Init must NOT pin monotonic floor[].
  CHECK(b.mmVotesWords[sm8750_mm_floor_index(SM8750_MM_MMCX)] == 0u);
  CHECK(b.mmVotesWords[sm8750_mm_need_index(SM8750_MM_MMCX, SM8750_MM_DISPLAY)] == kMmcxDisplayVlvl);

  AdapterIo io{b, rt};
  seedDisplay(io);
  cold::Snapshot snap;
  const char *why = nullptr;
  CHECK(cold::capture(io, io.cfg, cold::kMdssDepth, snap, &why));

  b.rpmhCalls.clear();
  b.amcVotes.clear();
  const cold::Report off = cold::powerOffWithRollback(io, io.cfg, snap);
  CHECK(off.ok && off.rscVoteDropped && !off.rollbackAttempted && io.refused.empty());
  CHECK(!rt.vddioOn && rt.mmcxDropped && rt.drv2SleepDropped && rt.dispRscDropped);
  // ldob8 disable (+4 = 0), DRV-2 SLEEP mmcx = 0, DISP_RSC AMC mmcx = 0.
  CHECK(b.rpmhCalls.size() == 2u);
  CHECK(b.rpmhCalls[0].state == kRpmhStateActive && b.rpmhCalls[0].cmds.size() == 1u &&
        b.rpmhCalls[0].cmds[0].addr == kAddrLdob8 + kVrmEnableOff && b.rpmhCalls[0].cmds[0].data == 0u);
  CHECK(b.rpmhCalls[1].state == kRpmhStateSleep && b.rpmhCalls[1].cmds.size() == 1u &&
        b.rpmhCalls[1].cmds[0].addr == kAddrMmcx && b.rpmhCalls[1].cmds[0].data == 0u);
  CHECK(b.amcVotes.size() == 1u && b.amcVotes[0].first == kAddrMmcx && b.amcVotes[0].second == 0u);
  // IRQ_ENABLE restored after AMC completion.
  CHECK(b.rsc[kDispRscIrqEnable] == 0x0000000fu);

  b.rpmhCalls.clear();
  b.amcVotes.clear();
  const cold::Report on = cold::powerOn(io, io.cfg, snap, cold::kMdssDepth);
  CHECK(on.ok && !on.snapshotMismatch && !on.fallbackToLight && io.refused.empty());
  CHECK(rt.vddioOn && !rt.mmcxDropped && !rt.drv2SleepDropped && !rt.dispRscDropped);
  // DISP_RSC restored to exact snapshotted level, DRV-2 ACTIVE+SLEEP restored, ldob8 re-enabled at 1900 mV NPM.
  CHECK(b.amcVotes.size() == 1u && b.amcVotes[0].first == kAddrMmcx && b.amcVotes[0].second == kMmcxHlvlNomL1);
  CHECK(b.rpmhCalls.size() == 3u);
  CHECK(b.rpmhCalls[0].state == kRpmhStateActive && b.rpmhCalls[0].cmds[0].addr == kAddrMmcx &&
        b.rpmhCalls[0].cmds[0].data == kMmcxHlvlNomL1);
  CHECK(b.rpmhCalls[1].state == kRpmhStateSleep && b.rpmhCalls[1].cmds[0].addr == kAddrMmcx &&
        b.rpmhCalls[1].cmds[0].data == kMmcxHlvlNomL1);
  CHECK(b.rpmhCalls[2].state == kRpmhStateActive && b.rpmhCalls[2].cmds.size() == 3u &&
        b.rpmhCalls[2].cmds[0].addr == kAddrLdob8 + kVrmVoltageOff && b.rpmhCalls[2].cmds[0].data == 1900u &&
        b.rpmhCalls[2].cmds[1].addr == kAddrLdob8 + kVrmModeOff && b.rpmhCalls[2].cmds[1].data == 7u &&
        b.rpmhCalls[2].cmds[2].addr == kAddrLdob8 + kVrmEnableOff && b.rpmhCalls[2].cmds[2].data == 1u);
}

void testMissingResourcesFailClosed()
{
  // Missing ldob8 -> init fails closed cleanly.
  {
    const auto db = makeCmdDb(false, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(!init(rt, b, db.data(), uint32_t(db.size())));
    CHECK(!rt.ready && strcmp(rt.lastError, "cmd-db missing ldob8") == 0);
    CHECK(b.rpmhCalls.empty());
  }
  // Missing mmcx.lvl -> init fails closed cleanly.
  {
    const auto db = makeCmdDb(true, false);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(!init(rt, b, db.data(), uint32_t(db.size())));
    CHECK(!rt.ready && strcmp(rt.lastError, "cmd-db missing mmcx.lvl") == 0);
    CHECK(b.rpmhCalls.empty());
  }
  // Non-v3 DISP_RSC ID -> fails closed.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    b.rsc[kDispRscId] = 0x00020700u;
    Runtime rt;
    CHECK(!init(rt, b, db.data(), uint32_t(db.size())));
    CHECK(!rt.ready && strcmp(rt.lastError, "DISP_RSC DRV-0 not RSC v3") == 0);
  }
  // Active mmcx vote pinned in DISP_RSC SLEEP TCS -> fails closed.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    const uint32_t sleepBase = dispRscTcsBase(kDispRscSleepSlot);
    b.rsc[sleepBase + kDispRscTcsCmdEn] = 1u;
    b.rsc[sleepBase + kDispRscTcsAddr] = kAddrMmcx;
    b.rsc[sleepBase + kDispRscTcsData] = kMmcxHlvlNomL1;
    Runtime rt;
    CHECK(!init(rt, b, db.data(), uint32_t(db.size())));
    CHECK(!rt.ready && strcmp(rt.lastError, "DISP_RSC SLEEP/WAKE TCS holds mmcx vote") == 0);
  }
}

void testDrv2BusyAndOtherClientRollback()
{
  // Other MM client (PianoVideo) holds MMCX -> refuse drop, mark lastMmcxBusy, roll back cleanly.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    b.mmVotesWords[sm8750_mm_need_index(SM8750_MM_MMCX, SM8750_MM_VIDEO)] = 0x080u;
    AdapterIo io{b, rt};
    seedDisplay(io);
    cold::Snapshot snap;
    const char *why = nullptr;
    CHECK(cold::capture(io, io.cfg, cold::kMdssDepth, snap, &why));
    b.rpmhCalls.clear();
    const cold::Report off = cold::powerOffWithRollback(io, io.cfg, snap);
    CHECK(!off.ok && off.rollbackAttempted && off.rollbackOk && rt.lastMmcxBusy);
    CHECK(!rt.mmcxDropped && !rt.dispRscDropped && !rt.drv2SleepDropped && rt.vddioOn);
    CHECK(strcmp(rt.lastError, "mmcx held by another client") == 0);
    CHECK(b.amcVotes.empty());
  }
  // DRV-2 busy on ldob8(false) -> rolls back cleanly to awake.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    AdapterIo io{b, rt};
    seedDisplay(io);
    cold::Snapshot snap;
    const char *why = nullptr;
    CHECK(cold::capture(io, io.cfg, cold::kMdssDepth, snap, &why));
    b.forceRpmhFailState = int(kRpmhStateActive);
    b.forceRpmhFailOnce = true;
    b.forceRpmhRc = 6;   // busy
    const cold::Report off = cold::powerOffWithRollback(io, io.cfg, snap);
    CHECK(!off.ok && off.rollbackAttempted && off.rollbackOk);
    CHECK(rt.vddioOn && !rt.mmcxDropped);
    CHECK(strcmp(rt.lastError, "ldob8 off busy") == 0);
  }
}

void testDispRscTimeoutAndRollback()
{
  // DISP_RSC AMC timeout on drop: marks slot 0 stuck, rolls back DRV-2 SLEEP vote, leaves slot 0 untouched on retry.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    b.rpmhCalls.clear();
    b.forceRscTimeout = true;
    CHECK(!mmcxVote(rt, b, false));
    CHECK(rt.dispRscStuck[0] && !rt.dispRscStuck[1]);
    CHECK(!rt.mmcxDropped && !rt.dispRscDropped && !rt.drv2SleepDropped);
    CHECK(strcmp(rt.lastError, "DISP_RSC AMC completion timeout") == 0);
    // DRV-2 SLEEP drop was rolled back to exact saved level.
    CHECK(b.rpmhCalls.size() == 2u);
    CHECK(b.rpmhCalls[0].state == kRpmhStateSleep && b.rpmhCalls[0].cmds[0].data == 0u);
    CHECK(b.rpmhCalls[1].state == kRpmhStateSleep && b.rpmhCalls[1].cmds[0].data == kMmcxHlvlNomL1);
    // Retry succeeds using AMC slot 1 without touching stuck slot 0.
    b.forceRscTimeout = false;
    CHECK(mmcxVote(rt, b, false));
    CHECK(rt.mmcxDropped && rt.dispRscDropped && rt.drv2SleepDropped);
    CHECK(b.rsc[dispRscTcsBase(0) + kDispRscTcsCtrl] != 0u);   // slot 0 left triggered as evidence
    CHECK(mmcxVote(rt, b, true));
    CHECK(!rt.mmcxDropped && !rt.dispRscDropped && !rt.drv2SleepDropped);
  }
  // DISP_RSC readback mismatch -> fails cleanly without triggering AMC.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    b.forceRscReadbackBad = true;
    b.rscBadOff = dispRscTcsBase(0) + kDispRscTcsData;
    b.rpmhCalls.clear();
    CHECK(!mmcxVote(rt, b, false));
    CHECK(b.rscTriggerCount == 0u);
    CHECK(strcmp(rt.lastError, "DISP_RSC AMC readback mismatch") == 0);
    CHECK(!rt.drv2SleepDropped && !rt.dispRscDropped && !rt.mmcxDropped);
    CHECK(b.rpmhCalls.size() == 2u && b.rpmhCalls[1].state == kRpmhStateSleep &&
          b.rpmhCalls[1].cmds[0].data == kMmcxHlvlNomL1);
  }
}

void testWakeFailureDiagnostics()
{
  // DISP_RSC restore timeout on wake leaves mmcxDropped=true so retry/diagnostics catch it cleanly.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    AdapterIo io{b, rt};
    seedDisplay(io);
    cold::Snapshot snap;
    const char *why = nullptr;
    CHECK(cold::capture(io, io.cfg, cold::kMdssDepth, snap, &why));
    CHECK(cold::powerOffWithRollback(io, io.cfg, snap).ok);
    b.failRscRestore = true;
    const cold::Report on = cold::powerOn(io, io.cfg, snap, cold::kMdssDepth);
    CHECK(!on.ok && on.fallbackToLight);
    CHECK(rt.mmcxDropped && rt.dispRscDropped);
    CHECK(strcmp(rt.lastError, "DISP_RSC AMC completion timeout") == 0);
  }
  // Post-wake DPU snapshot mismatch surfaces honest failure & fallbackToLight.
  {
    const auto db = makeCmdDb(true, true);
    MockBackend b;
    b.seedDispRsc();
    Runtime rt;
    CHECK(init(rt, b, db.data(), uint32_t(db.size())));
    AdapterIo io{b, rt};
    seedDisplay(io);
    cold::Snapshot snap;
    const char *why = nullptr;
    CHECK(cold::capture(io, io.cfg, cold::kMdssDepth, snap, &why));
    CHECK(cold::powerOffWithRollback(io, io.cfg, snap).ok);
    io.forceDpuMismatch = true;
    const cold::Report on = cold::powerOn(io, io.cfg, snap, cold::kMdssDepth);
    CHECK(!on.ok && on.snapshotMismatch && on.fallbackToLight && on.dpuDiffer == 1u);
    CHECK(!rt.mmcxDropped && rt.vddioOn);
  }
}

}  // namespace

int main()
{
  testRoundTripNormal();
  testMissingResourcesFailClosed();
  testDrv2BusyAndOtherClientRollback();
  testDispRscTimeoutAndRollback();
  testWakeFailureDiagnostics();
  if (gFailures) {
    fprintf(stderr, "FAILED: %d check(s)\n", gFailures);
    return 1;
  }
  printf("DpuColdIo SM8635 host unit tests: ALL PASSED\n");
  return 0;
}
