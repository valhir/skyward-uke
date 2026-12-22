// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8635 (cliffs) + CSOT O81 DpuCold.h, DpuColdLink.h, and two-level piano-dpu-panel.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../DpuCold.h"
#include "../DpuColdLink.h"
#include "../DpuSliceArgs.h"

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

// Full-table ColdConfig using the REAL verified SM8635 dispcc-cliffs & CSOT O81 defaults (allowUnverified = false).
ColdConfig makeTestCfg()
{
  ColdConfig cfg{};
  return cfg;
}

struct MockIo {
  std::map<uint64_t, uint32_t> regs;
  std::vector<uint8_t> dcsLog;
  std::vector<std::pair<unsigned, bool>> pinLog;
  std::vector<bool> vddioLog;
  std::vector<bool> rscVoteLog;
  std::vector<uint64_t> pllLockReads;
  std::vector<uint64_t> refused;
  uint64_t us = 0;
  bool vddioState = true;
  bool rscVoteState = true;
  bool forcePllNoLock = false;
  bool forceGdscDownTimeout = false;
  bool forceGdscUpTimeout = false;
  bool forceVbifHaltTimeout = false;
  bool forceRscDropFail = false;
  bool forceIntfNoStart = false;
  uint64_t lastCtlFlushWriteIdx = 0;
  uint64_t intfEnWriteIdx[2] = {};
  uint64_t writeSeq = 0;
  int forceDcsFailCmd = -1;
  bool mdpBranchOffBeforePark = false;
  bool sawDpuWriteAfterGdscFail = false;
  bool corruptDpuOnWrite = false;
  uint64_t corruptDpuAddr = 0;
  uint32_t corruptDpuVal = 0xdeadbeefu;
  bool corruptPllOnRead = false;
  uint64_t corruptPllAddr = 0;
  uint32_t corruptPllVal = 0xbad00001u;
  bool wipeOnRscDrop = true;
  bool dsi01d4ReadOnly = false;
  bool dsi01d4ClearOnShadow = false;
  bool dsi01d4ClearOnSwReset = false;
  bool dsi01d4ClearOnHostReset = false;
  uint32_t dsi01d4WriteCount[2] = {};
  uint32_t dsi01d4CtrlAtWrite[2] = {};
  ColdConfig cfg{};
  uint32_t lastDsiCmd[2] = {};
  unsigned tpgWordIdx = 0;
  uint32_t pllLockPolls = 0;

  uint32_t rd(uint64_t pa)
  {
    if (corruptPllOnRead && pa == corruptPllAddr && rscVoteState) return corruptPllVal;
    for (unsigned l = 0; l < 2u; ++l) {
      if (pa == kDsi[l] + kDsiIntrCtrl) {
        if (forceDcsFailCmd >= 0 && int(lastDsiCmd[0]) == forceDcsFailCmd) return regs[pa] & ~panel::kIntDmaDone;
        return regs[pa] | panel::kIntDmaDone;
      }
      if (pa == kDsiPll[l] + kPllStatusOne) {
        return regs[pa] | 1u;
      }
      if (pa == kDsiPhy[l] + kPhyStatus) {
        return regs[pa] | 1u;
      }
    }
    if (pa == kVbif + kVbifAxiHalt1) {
      if (forceVbifHaltTimeout) return 0u;
      return regs[kVbif + kVbifAxiHalt0] & 1u;
    }
    for (unsigned i = 1u; i <= 2u; ++i) {
      if (pa == slices::intfReg(i, kIntfStatus)) {
        if (forceIntfNoStart) return 0u;
        return (regs[slices::intfReg(i, kIntfEn)] & 1u) ? slices::kIntfStatusOn : 0u;
      }
    }
    if (cfg.gdscCfgOff && pa == kDispCc + cfg.gdscCfgOff) {
      const bool collapsed = (regs[kDispCc + kCcMdssGdsc] & kGdscCollapse) != 0u;
      if (collapsed) return forceGdscDownTimeout ? 0u : kGdscCfgDown;
      return forceGdscUpTimeout ? 0u : kGdscCfgUp;
    }
    if (pa == kDispCc + kCcMdssGdsc && !cfg.gdscCfgOff) {
      const bool collapsed = (regs[pa] & kGdscCollapse) != 0u;
      if (collapsed) return forceGdscDownTimeout ? (regs[pa] | (1u << 31)) : (regs[pa] & ~(1u << 31));
      return forceGdscUpTimeout ? (regs[pa] & ~(1u << 31)) : (regs[pa] | (1u << 31));
    }
    for (unsigned p = 0; p < 2u; ++p) {
      if ((cfg.pllMask & (1u << p)) && pa == kDispCc + cfg.pllBase[p] + kPllMode) {
        const uint32_t v = regs[pa];
        const bool run = (regs[kDispCc + cfg.pllBase[p] + kPllOpmode] & kPllRun) != 0u;
        if (run) {
          ++pllLockPolls;
          pllLockReads.push_back(pa);
          if (forcePllNoLock) return v & ~kPllLockDet;
          return v | kPllLockDet;
        }
        return v;
      }
    }
    for (unsigned r = 0; r < kRcgCount; ++r) {
      if (cfg.rcg[r] && pa == kDispCc + cfg.rcg[r]) {
        return regs[pa] & ~(kRcgUpdate | kRcgRootOff);
      }
    }
    const auto it = regs.find(pa);
    return it != regs.end() ? it->second : 0u;
  }

  bool wr(uint64_t pa, uint32_t v)
  {
    if (!storeAllowed(pa, cfg)) {
      refused.push_back(pa);
      return false;
    }
    if (corruptDpuOnWrite && pa == corruptDpuAddr) {
      regs[pa] = corruptDpuVal;
      return true;
    }
    ++writeSeq;
    if (pa == slices::ctlReg(0u, kCtlFlush)) lastCtlFlushWriteIdx = writeSeq;
    for (unsigned i = 0; i < 2u; ++i) {
      if (pa == slices::intfReg(i + 1u, kIntfEn)) intfEnWriteIdx[i] = writeSeq;
    }
    for (unsigned l = 0; l < 2u; ++l) {
      if (pa == kDsi[l] + kDsiCheck01d4) {
        ++dsi01d4WriteCount[l];
        dsi01d4CtrlAtWrite[l] = regs[kDsi[l] + kDsiCtrl];
        if (dsi01d4ReadOnly && l == 0u) return true;   // simulate RO/non-latching 0x1d4 on dsi0
      }
      if (dsi01d4ClearOnShadow && pa == kDsi[l] + slices::kDsiShadow[2] && v == 1u) {
        regs[kDsi[l] + kDsiCheck01d4] = 0u;
      }
      if (pa == kDsi[l] + slices::kDsiSwReset && v == 1u) {
        // Distinguish swReset() (clk == kDsiEnableClocks) from resetHosts() (clk has kDsiResetClocks bits).
        const bool isHostReset = (regs[kDsi[l] + kDsiClkCtrl] & (1u << 8)) != 0u;
        if (dsi01d4ClearOnSwReset && !isHostReset) regs[kDsi[l] + kDsiCheck01d4] = 0u;
        if (dsi01d4ClearOnHostReset && isHostReset) regs[kDsi[l] + kDsiCheck01d4] = 0u;
      }
    }
    regs[pa] = v;
    for (unsigned i = 0; i < 3u; ++i) {
      if (pa == pinIo(kO81Pins[i])) pinLog.push_back({kO81Pins[i], (v & kPinOut) != 0u});
    }
    if (pa == kDsi[0] + slices::kDsiTpgCtrl) tpgWordIdx = 0;
    // Capture DCS command byte sent on DSI0 FIFO (word 0 is header; word 1 byte 0 is cmd for long writes).
    if (pa == kDsi[0] + slices::kDsiTpgFifo && dcsLog.size() < 256u) {
      if (tpgWordIdx == 0u) {
        lastDsiCmd[0] = (v & 0x40000000u) ? 0x100u : (v & 0xffu);
      } else if (tpgWordIdx == 1u && lastDsiCmd[0] == 0x100u) {
        lastDsiCmd[0] = v & 0xffu;
      }
      ++tpgWordIdx;
    }
    if (forceGdscUpTimeout && pa >= kMdp && pa < kMdp + kMdpBytes) sawDpuWriteAfterGdscFail = true;
    if (pa == kDispCc + cfg.rcg[kRcgMdp] + 4u && v == 0u) {
      mdpBranchOffBeforePark = (regs[kDispCc + kCcMdp] & kCbcrEnable) == 0u;
    }
    if (pa == kDsi[0] + slices::kDsiTrigDma && v == 1u) {
      dcsLog.push_back(uint8_t(lastDsiCmd[0]));
      if (forceDcsFailCmd >= 0 && int(lastDsiCmd[0]) == forceDcsFailCmd) {
        // Omit kIntDmaDone to simulate a failed DCS transfer on this command.
        regs[kDsi[0] + kDsiIntrCtrl] &= ~panel::kIntDmaDone;
      }
    }
    // Auto-clear RCG update bit.
    for (unsigned r = 0; r < kRcgCount; ++r) {
      if (cfg.rcg[r] && pa == kDispCc + cfg.rcg[r]) {
        regs[pa] = v & ~kRcgUpdate;
      }
    }
    return true;
  }

  bool vddio(bool on)
  {
    vddioLog.push_back(on);
    vddioState = on;
    return true;
  }
  bool dispRscMmcxVote(bool on)
  {
    if (!on && forceRscDropFail) return false;
    rscVoteLog.push_back(on);
    rscVoteState = on;
    if (!on && wipeOnRscDrop) {
      // Simulate MMCX collapse losing DISPCC PLL & DPU state.
      for (unsigned p = 0; p < 2u; ++p) {
        regs[kDispCc + cfg.pllBase[p] + kPllMode] = kPllPcalNotDone;
        regs[kDispCc + cfg.pllBase[p] + kPllOpmode] = 0u;
        for (unsigned k = 0; k < kPllWordCount; ++k) regs[kDispCc + cfg.pllBase[p] + kPllWords[k]] = 0u;
      }
      for (unsigned r = 0; r < kRcgCount; ++r) {
        if (!cfg.rcg[r]) continue;
        for (unsigned k = 0; k < 3u; ++k) regs[kDispCc + cfg.rcg[r] + 8u + 4u * k] = 0u;
      }
      for (unsigned k = 0; k < kDpu.n; ++k) regs[kMdss + kDpu.off[k]] = 0u;
      regs[slices::intfReg(1u, kIntfEn)] = 0u;
      regs[slices::intfReg(2u, kIntfEn)] = 0u;
      regs[kMdp + kTopIntrEn] = 0u;
      regs[kMdp + kTopIntr2En] = 0u;
    }
    return true;
  }

  void delayUs(uint32_t d) { us += d; }
  void sleepMs(uint32_t ms) { us += uint64_t(ms) * 1000u; }
  uint64_t nowUs() const { return us; }
  uintptr_t irqOff() { return 0; }
  void irqRestore(uintptr_t) {}
};

void seedSm8635State(MockIo &io, const ColdConfig &cfg)
{
  io.cfg = cfg;
  for (unsigned g : kO81Pins) {
    io.regs[pinCfg(g)] = kPinOe;
    io.regs[pinIo(g)] = kPinOut;
  }
  io.regs[kDispCc + kCcAhb] = kCbcrEnable;
  io.regs[kDispCc + kCcMdp] = kCbcrEnable;
  io.regs[kDispCc + kCcVsync] = kCbcrEnable;
  io.regs[kDispCc + cfg.mdpLut] = kCbcrEnable;
  io.regs[kDispCc + kCcEsc0] = kCbcrEnable;
  io.regs[kDispCc + cfg.esc1] = kCbcrEnable;
  io.regs[kDispCc + kCcByte0] = kCbcrEnable;
  io.regs[kDispCc + kCcByte1] = kCbcrEnable;
  io.regs[kDispCc + kCcPclk0] = kCbcrEnable;
  io.regs[kDispCc + kCcPclk1] = kCbcrEnable;
  io.regs[kDispCc + kCcMdssGdsc] = 0xf822f800u;
  io.regs[kGcc + kGccDispHfAxi] = kCbcrEnable;
  io.regs[kDispCc + cfg.rcg[kRcgMdp] + 4u] = 0x00000105u;   // live winZ22/winZ23-16k: PLL0, half-div 5
  io.regs[kDispCc + cfg.rcg[kRcgMdp] + 8u] = 0x11u;
  io.regs[kDispCc + cfg.rcg[kRcgMdp] + 12u] = 0x22u;
  io.regs[kDispCc + cfg.rcg[kRcgMdp] + 16u] = 0x33u;
  io.regs[kDispCc + cfg.rcg[kRcgAhb] + 4u] = (4u << kRcgSrcShift) | 1u;   // PLL1 (exercises dual-PLL restore)
  io.regs[kDispCc + cfg.rcg[kRcgAhb] + 8u] = 0x44u;
  io.regs[kDispCc + cfg.rcg[kRcgAhb] + 12u] = 0x55u;
  io.regs[kDispCc + cfg.rcg[kRcgAhb] + 16u] = 0x66u;
  for (unsigned p = 0; p < 2u; ++p) {
    io.regs[kDispCc + cfg.pllBase[p] + kPllMode] = 0xe0000005u;   // live winZ22-16k pll@0000 LOCKED
    io.regs[kDispCc + cfg.pllBase[p] + kPllOpmode] = kPllRun;
    for (unsigned k = 0; k < kPllWordCount; ++k) {
      io.regs[kDispCc + cfg.pllBase[p] + kPllWords[k]] =
          (k == 0u) ? 0x0044005du : (k == kPllUserCtlWord) ? 0x00000001u : (0x100u + 0x10u * p + k);
    }
  }
  for (unsigned l = 0; l < 2u; ++l) {
    io.regs[kDsi[l] + kDsiCtrl] = 0x1f3u;   // enabled + video + 4 data + clk lane
    io.regs[kDsi[l] + slices::kDsiTrigCtrl] = panel::kTrigDmaSw;
    io.regs[kDsi[l] + kDsiClkCtrl] = kDsiEnableClocks;
    io.regs[kDsi[l] + kDsiIntrCtrl] = kDsiIntrMasks;
    io.regs[kDsi[l] + kDsiActiveH] = (459u << 16) | 32u;
    io.regs[kDsi[l] + kDsiTotal] = (2309u << 16) | 571u;
    io.regs[kDsiPhy[l] + kPhyCtrl0] = 0x7fu;
    io.regs[kDsiPll[l] + kPllStatusOne] = 1u;
  }
  // Minimal active CTL0 routing INTF1+INTF2 with VIG0+VIG1 staged via CTL_LAYER0.
  io.regs[kMdss + kMdssUbwcStatic] = kMdssUbwcStaticVal;
  io.regs[kMdss + kMdssUbwcCtrl2] = kMdssUbwcCtrl2Val;
  io.regs[kMdss + kMdssUbwcPredMode] = kMdssUbwcPredModeVal;
  io.regs[kMdp + kCtlBase + kCtlIntfActive] = slices::kIntfFlushDsi;
  io.regs[kMdp + kCtlBase + kCtlIntfMaster] = slices::kDsiIntfMaster;
  io.regs[kMdp + kCtlBase + kCtlFetchActive] = 0x00030000u;
  io.regs[kMdp + kCtlBase + kCtlLayerBase] = 0x0100002du;
  io.regs[slices::intfReg(1u, kIntfEn)] = 1u;
  io.regs[slices::intfReg(2u, kIntfEn)] = 1u;
  io.regs[kMdp + kTopIntrEn] = 0x14000000u;
  io.regs[kMdp + kTopIntr2En] = 0x00000055u;
}

void testZeroSm8750ConstantsInSources()
{
  const char *paths[] = {
      "drivers/soc/display/PianoDpu/DpuCold.h",
      "drivers/soc/display/PianoDpu/DpuColdLink.h",
  };
  const char *forbidden[] = {
      "TAYCAN_ELU",
      "csot_xn242",
      "dispcc-sm8750",
      "sm8750",
      "SM8750",
      "V7_2",
      "3nm",
      "0x8150",
      "0x8360",
      "0x8198",
      "0x81b4",
      "0x8020",
      "0x8048",
      "0xe07c",
      "0xe05c",
      "0xc00c",
      "0xc008",
  };
  for (const char *path : paths) {
    std::ifstream in(path);
    CHECK(in.good());
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    for (const char *bad : forbidden) {
      if (text.find(bad) != std::string::npos) {
        fprintf(stderr, "FAIL: forbidden SM8750 token '%s' found in %s\n", bad, path);
        ++gFailures;
      }
    }
  }
}

void testSm8635AndO81Constants()
{
  CHECK(kO81ResetGpio == 2u);
  CHECK(kO81VspGpio == 74u);
  CHECK(kO81VsnGpio == 75u);
  CHECK(kO81ResetSeq[0].high == false && kO81ResetSeq[0].ms == 10u);
  CHECK(kO81ResetSeq[1].high == true && kO81ResetSeq[1].ms == 3u);
  CHECK(kO81ResetSeq[2].high == false && kO81ResetSeq[2].ms == 3u);
  CHECK(kO81ResetSeq[3].high == true && kO81ResetSeq[3].ms == 15u);
  CHECK(kDcsDeepStandby == 0x4fu);
  CHECK(kO81VdoBpp == 30u);
  CHECK(kO81ClockRateHz == 1189190000ULL);
  CHECK(kDispRsc == 0x0af20000ULL);
  CHECK(kDispRscTcsOffset == 0x1c00u);
  CHECK(kDispRscTcsStride == 0x150u);
  CHECK(kCcMdssGdsc == 0x9000u);
  CHECK(kCcMdssCoreInt2Gdsc == 0xb000u);
  CHECK(kCcAhb == 0x80a4u);
  CHECK(kCcMdp == 0x800cu);
  CHECK(kCcMdpRcg == 0x80d8u);
  CHECK(kCcMiscCmd == 0xf000u);
  CHECK(kVbifBytes == 0x1074u);

  // Verify DpuColdLink.h matches live O81 120 Hz FDT timings & clockrate.
  Image im{};
  CHECK(image(kModes[0], &im));
  CHECK(im.timing.htotal == 572u);
  CHECK(im.timing.vtotal == 2310u);
  CHECK(im.rate.pclkHz == kBoardLinkPixelClockHz);
  CHECK(im.rate.byteHz == 148648500ULL);
  const uint64_t diff = im.rate.bitHz > kO81TargetBitRateHz ? im.rate.bitHz - kO81TargetBitRateHz : kO81TargetBitRateHz - im.rate.bitHz;
  CHECK(diff <= 4000ULL);   // within 4 kHz of FDT 1,189,190,000 Hz
  CHECK(!kDsiPhyV52PllWordsVerified);

  // Verify DPU 10.0.1 word list excludes nonexistent DPU 12.0 CTL_LAYER_ACTIVE and dsc1 enc1.
  bool sawLayer0 = false, sawLayerActive = false, sawDsc1Enc1 = false;
  const uint32_t ctl0LayerActive = uint32_t(kMdp - kMdss) + kCtlBase + kCtlLayerActive;
  const uint32_t ctl0Layer0 = uint32_t(kMdp - kMdss) + kCtlBase + kCtlLayerBase;
  const uint32_t dsc1Enc1 = uint32_t(kMdp - kMdss) + kDscBase + kDscStride + kDscEnc[1];
  for (unsigned k = 0; k < kDpu.n; ++k) {
    if (kDpu.off[k] == ctl0Layer0) sawLayer0 = true;
    if (kDpu.off[k] == ctl0LayerActive) sawLayerActive = true;
    if (kDpu.off[k] == dsc1Enc1) sawDsc1Enc1 = true;
  }
  CHECK(sawLayer0);
  CHECK(!sawLayerActive);
  CHECK(!sawDsc1Enc1);
}

void testTwoLevelPanelSleepArgsAndGates()
{
  CHECK(resolvePanelSleepLevel(0u) == kPanelSleepOff);
  CHECK(resolvePanelSleepLevel(1u) == kPanelSleepLight);
  CHECK(resolvePanelSleepLevel(2u) == kPanelSleepCold);
  CHECK(resolvePanelSleepLevel(3u) == kPanelSleepLight);
  CHECK(resolvePanelSleepLevel(99u) == kPanelSleepLight);

  // Verify default SliceArgs keeps piano-dpu-panel=0 and idleRefresh=0.
  auto readNoneNum = [](const char *, void *, uint32_t) { return false; };
  auto readNoneStr = [](const char *, char *, uint32_t) { return false; };
  const slices::SliceArgs def = slices::readStartupArgs(readNoneNum, readNoneStr);
  CHECK(def.panel == 0u);
  CHECK(!def.panelTrace);
  CHECK(def.idleRefresh == 0u);

  auto makeReader = [](uint32_t panelVal) {
    return [panelVal](const char *name, void *buf, uint32_t bytes) {
      if (strcmp(name, "piano-dpu-panel") == 0 && bytes == sizeof(uint32_t)) {
        memcpy(buf, &panelVal, sizeof(uint32_t));
        return true;
      }
      return false;
    };
  };
  const slices::SliceArgs lv1 = slices::readStartupArgs(makeReader(1u), readNoneStr);
  CHECK(lv1.panel == 1u && lv1.panelTrace);
  const slices::SliceArgs lv2 = slices::readStartupArgs(makeReader(2u), readNoneStr);
  CHECK(lv2.panel == 2u && !lv2.panelTrace);
  const slices::SliceArgs lv3 = slices::readStartupArgs(makeReader(3u), readNoneStr);
  CHECK(lv3.panel == 1u && !lv3.panelTrace);

  // Default ColdConfig MUST now pass all 4 SM8635 hardware-verification gates (winZ23-16k decoded).
  const ColdConfig liveCfg{};
  CHECK(kCliffsPllOffsetsVerified);
  CHECK(kCliffsAuxClocksVerified);
  CHECK(kCliffsGdscCfgVerified);
  CHECK(kO81InitCommandsVerified);
  CHECK(liveCfg.pllBase[0] == 0x0000u && liveCfg.pllBase[1] == 0x1000u && liveCfg.pllMask == 0x3u);
  CHECK(liveCfg.rcg[kRcgPclk0] == 0x80a8u);
  CHECK(liveCfg.rcg[kRcgPclk1] == 0x80c0u);
  CHECK(liveCfg.rcg[kRcgMdp] == 0x80d8u);
  CHECK(liveCfg.rcg[kRcgVsync] == 0x80f0u);
  CHECK(liveCfg.rcg[kRcgByte0] == 0x8108u);
  CHECK(liveCfg.rcg[kRcgByte1] == 0x8124u);
  CHECK(liveCfg.rcg[kRcgEsc0] == 0x8140u);
  CHECK(liveCfg.rcg[kRcgEsc1] == 0x8158u);
  CHECK(liveCfg.rcg[kRcgAhb] == 0x82e8u);
  CHECK(liveCfg.byteDiv[0] == 0x8120u && liveCfg.byteDiv[1] == 0x813cu);
  CHECK(liveCfg.byteIntf[0] == 0x802cu && liveCfg.byteIntf[1] == 0x8034u);
  CHECK(liveCfg.esc1 == 0x803cu);
  CHECK(liveCfg.mdpLut == 0u);
  CHECK(liveCfg.aonCount == 0u);
  CHECK(liveCfg.gdscCfgOff == 0x9004u);
  CHECK(fullColdAvailable(liveCfg));
  CHECK(fullColdGateReason(liveCfg) == nullptr);

  // Verify zero overlap among all 9 RCG [base, base+0x10] windows and both byteDiv registers.
  for (unsigned i = 0; i < kRcgCount; ++i) {
    const uint32_t a0 = liveCfg.rcg[i], a1 = a0 + 0x10u;
    for (unsigned j = i + 1u; j < kRcgCount; ++j) {
      const uint32_t b0 = liveCfg.rcg[j], b1 = b0 + 0x10u;
      CHECK(a1 < b0 || b1 < a0);
    }
    for (uint32_t div : liveCfg.byteDiv) {
      CHECK(div < a0 || div > a1);
    }
  }

  // Incomplete ColdConfig (missing AHB RCG) MUST still fail closed.
  ColdConfig brokenCfg = liveCfg;
  brokenCfg.rcg[kRcgAhb] = 0u;
  CHECK(!fullColdAvailable(brokenCfg));
  CHECK(fullColdGateReason(brokenCfg) != nullptr);
  MockIo io;
  Snapshot snap;
  const char *why = nullptr;
  CHECK(!capture(io, brokenCfg, kMdssDepth, snap, &why));
  CHECK(why != nullptr);

  // Store guard allows verified SM8635 offsets and rejects ambiguous/idle/non-CBCR/DP/RSCC/AON words.
  const ColdConfig testCfg = makeTestCfg();
  CHECK(storeAllowed(pinIo(2u), testCfg));
  CHECK(storeAllowed(pinIo(74u), testCfg));
  CHECK(storeAllowed(pinIo(75u), testCfg));
  CHECK(!storeAllowed(pinIo(98u), testCfg));
  CHECK(!storeAllowed(pinIo(117u), testCfg));
  CHECK(!storeAllowed(pinIo(118u), testCfg));
  CHECK(!storeAllowed(kRegDma, testCfg));
  CHECK(!storeAllowed(kSmmu, testCfg));
  CHECK(!storeAllowed(kGcc + kGccDispAhb, testCfg));
  CHECK(storeAllowed(kGcc + kGccDispHfAxi, testCfg));
  CHECK(storeAllowed(kDispCc + kCcByte0Intf, testCfg));
  CHECK(storeAllowed(kDispCc + kCcByte1Intf, testCfg));
  CHECK(storeAllowed(kDispCc + kCcEsc1, testCfg));
  CHECK(storeAllowed(kDispCc + kCcByte0Div, testCfg));
  CHECK(storeAllowed(kDispCc + kCcByte1Div, testCfg));
  CHECK(storeAllowed(kDispCc + kCcEsc0Rcg, testCfg));
  CHECK(storeAllowed(kDispCc + kCcEsc1Rcg, testCfg));
  CHECK(storeAllowed(kDispCc + kCcAhbRcg, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x8010u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x8014u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x801cu, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x8020u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x8040u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x8170u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0x82d0u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0xc008u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0xc00cu, testCfg));
  CHECK(!storeAllowed(kDispCc + 0xe040u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0xe054u, testCfg));
  CHECK(!storeAllowed(kDispCc + 0xe074u, testCfg));
}

void testFullColdOffOnAndSnapshotVerify()
{
  const ColdConfig cfg = makeTestCfg();
  MockIo io;
  seedSm8635State(io, cfg);

  Snapshot snap;
  const char *why = nullptr;
  CHECK(capture(io, cfg, kMdssDepth, snap, &why));
  CHECK(snap.valid && snap.ccUse == 0x3u);

  const Report off = powerOff(io, cfg, snap);
  CHECK(off.ok);
  CHECK(off.reached == kMdssDepth);
  CHECK(off.rscVoteDropped);
  CHECK(io.mdpBranchOffBeforePark);
  CHECK(!io.rscVoteState && !io.vddioState);
  CHECK(io.dcsLog.size() == 3u && io.dcsLog[0] == 0x28u && io.dcsLog[1] == 0x10u && io.dcsLog[2] == 0x4fu);
  CHECK(io.pinLog.size() == 3u);
  CHECK(io.pinLog[0].first == 2u && !io.pinLog[0].second);
  CHECK(io.pinLog[1].first == 75u && !io.pinLog[1].second);
  CHECK(io.pinLog[2].first == 74u && !io.pinLog[2].second);
  CHECK(io.refused.empty());

  io.dcsLog.clear();
  io.pinLog.clear();
  const Report on = powerOn(io, cfg, snap, kMdssDepth);
  CHECK(on.ok);
  CHECK(io.rscVoteState && io.vddioState);
  CHECK(on.pllChecked && on.dsiChecked && on.dpuChecked);
  CHECK(!on.snapshotMismatch && !on.fallbackToLight);
  CHECK(on.diffs == 0u && on.dpuDiffer == 0u && on.pllDiffer[0] == 0u && on.pllDiffer[1] == 0u);
  CHECK(io.pinLog.size() == 6u);
  // VSP 74 high, VSN 75 high, then 4-step O81 reset sequence (0, 1, 0, 1).
  CHECK(io.pinLog[0].first == 74u && io.pinLog[0].second);
  CHECK(io.pinLog[1].first == 75u && io.pinLog[1].second);
  CHECK(io.pinLog[2].first == 2u && !io.pinLog[2].second);
  CHECK(io.pinLog[3].first == 2u && io.pinLog[3].second);
  CHECK(io.pinLog[4].first == 2u && !io.pinLog[4].second);
  CHECK(io.pinLog[5].first == 2u && io.pinLog[5].second);
  // 106 O81 init cmds + 0x11 sleep-out + 0x29 display-on.
  CHECK(io.dcsLog.size() == kO81InitCommandCount120 + 2u);
  CHECK(io.dcsLog[0] == 0xffu);
  CHECK(io.dcsLog[kO81InitCommandCount120 - 2u] == 0xb3u);
  CHECK(io.dcsLog[kO81InitCommandCount120 - 1u] == 0xb2u);
  CHECK(io.dcsLog[kO81InitCommandCount120] == 0x11u && io.dcsLog[kO81InitCommandCount120 + 1u] == 0x29u);
  CHECK(io.regs[kDispCc + cfg.pllBase[0] + kPllWords[0]] == 0x0044005du);   // CAL_L=0x44, L=0x5d preserved
  CHECK(io.regs[kDispCc + cfg.pllBase[0] + kPllUserCtl] == 0x00000001u);    // exact USER_CTL bit 0 preserved (not 0x7)
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgMdp] + 8u] == 0x11u);
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgMdp] + 12u] == 0x22u);
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgMdp] + 16u] == 0x33u);
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgAhb] + 8u] == 0x44u);
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgAhb] + 12u] == 0x55u);
  CHECK(io.regs[kDispCc + cfg.rcg[kRcgAhb] + 16u] == 0x66u);
  // Active DSI INTF1/2 engines must be restored strictly AFTER CTL_FLUSH.
  CHECK(snap.intfEn[0] == 1u && snap.intfEn[1] == 1u);
  CHECK(io.regs[slices::intfReg(1u, kIntfEn)] == 1u);
  CHECK(io.regs[slices::intfReg(2u, kIntfEn)] == 1u);
  CHECK(io.lastCtlFlushWriteIdx > 0u);
  CHECK(io.intfEnWriteIdx[0] > io.lastCtlFlushWriteIdx);
  CHECK(io.intfEnWriteIdx[1] > io.lastCtlFlushWriteIdx);
  // interruptsOn() restores top interrupt enables captured before collapse.
  CHECK(io.regs[kMdp + kTopIntrEn] == 0u && io.regs[kMdp + kTopIntr2En] == 0u);
  interruptsOn(io, snap);
  CHECK(io.regs[kMdp + kTopIntrEn] == 0x14000000u);
  CHECK(io.regs[kMdp + kTopIntr2En] == 0x00000055u);
  CHECK(io.refused.empty());
}

void testO81TablesAndDtsProvenance()
{
  // Verify structured off-command and timing-switch tables.
  CHECK(kO81OffCommands[0].cmd == 0x28u && kO81OffCommands[0].waitMs == 20u);
  CHECK(kO81OffCommands[1].cmd == 0x10u && kO81OffCommands[1].waitMs == 100u);
  CHECK(kO81OffCommands[2].cmd == 0x4fu && kO81OffCommands[2].waitMs == 0u);
  CHECK(kO81TimingSwitch120[0].reg == 0xffu && kO81TimingSwitch120[0].val == 0x10u);
  CHECK(kO81TimingSwitch120[1].reg == 0xfbu && kO81TimingSwitch120[1].val == 0x01u);
  CHECK(kO81TimingSwitch120[2].reg == 0xb2u && kO81TimingSwitch120[2].val == 0x91u);
  CHECK(kO81TimingSwitch120[3].reg == 0xb3u && kO81TimingSwitch120[3].val == 0x40u);
  CHECK(kO81TimingSwitch144[2].reg == 0xb2u && kO81TimingSwitch144[2].val == 0x00u);
  CHECK(kO81TimingSwitch144[3].reg == 0xb3u && kO81TimingSwitch144[3].val == 0x00u);
  CHECK(kO81TimingSwitch90[2].reg == 0xb2u && kO81TimingSwitch90[2].val == 0x00u);
  CHECK(kO81TimingSwitch90[3].reg == 0xb3u && kO81TimingSwitch90[3].val == 0x80u);

  // Verify every single command in kO81InitCommands120 encodes cleanly with panel::dcsWrite().
  const OnCommands oc = o81OnCommands120();
  CHECK(oc.count == 106u);
  const uint8_t *p = oc.data;
  size_t off = 0;
  for (unsigned i = 0; i < oc.count; ++i) {
    CHECK(off < sizeof(kO81InitCommands120));
    const unsigned len = p[0];
    CHECK(len >= 1u && len <= 28u);
    CHECK(off + 1u + len <= sizeof(kO81InitCommands120));
    panel::Packet pkt;
    CHECK(panel::dcsWrite(p + 1u, len, &pkt));
    off += 1u + len;
    p += 1u + len;
  }
  CHECK(off == sizeof(kO81InitCommands120));
  // Verify exact tail writes: 0xb3 0x40, 0xb2 0x91.
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 6] == 2u);
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 5] == 0xb3u);
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 4] == 0x40u);
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 3] == 2u);
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 2] == 0xb2u);
  CHECK(kO81InitCommands120[sizeof(kO81InitCommands120) - 1] == 0x91u);

  // If the extracted CSOT O81 DTS path is provided via MUYU_O81_DTS, verify byte-for-byte parity.
  const char *dtsPath = getenv("MUYU_O81_DTS");
  std::ifstream in(dtsPath && dtsPath[0] ? dtsPath : "");
  if (dtsPath && dtsPath[0] && in.good()) {
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    const size_t t120 = text.find("timing@120");
    CHECK(t120 != std::string::npos);
    const size_t key = text.find("qcom,mdss-dsi-on-command = [", t120);
    CHECK(key != std::string::npos);
    const size_t open = text.find('[', key);
    const size_t close = text.find(']', open);
    CHECK(open != std::string::npos && close != std::string::npos);
    std::istringstream hs(text.substr(open + 1, close - open - 1));
    std::vector<uint8_t> dtsRaw;
    std::string tok;
    while (hs >> tok) dtsRaw.push_back(uint8_t(strtoul(tok.c_str(), nullptr, 16)));
    CHECK(dtsRaw.size() == 998u);

    std::vector<uint8_t> rebuilt;
    const uint8_t *q = kO81InitCommands120;
    for (unsigned i = 0; i < kO81InitCommandCount120; ++i) {
      const unsigned len = q[0];
      const uint8_t ack = (q[1] == 0xdfu || q[1] == 0x88u || q[1] == 0x67u || q[1] == 0xb2u) ? 0x00u : 0x40u;
      rebuilt.insert(rebuilt.end(), {0x39u, 0x00u, 0x00u, ack, 0x00u, uint8_t(len >> 8), uint8_t(len & 0xffu)});
      rebuilt.insert(rebuilt.end(), q + 1u, q + 1u + len);
      q += 1u + len;
    }
    // Append trailing DCS 0x11 (wait 120 ms) and 0x29 (wait 0 ms) from DTS.
    rebuilt.insert(rebuilt.end(), {0x39u, 0x00u, 0x00u, 0x00u, 0x78u, 0x00u, 0x01u, 0x11u});
    rebuilt.insert(rebuilt.end(), {0x39u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0x29u});
    CHECK(rebuilt == dtsRaw);
  }
}

void testSnapshotMismatchAndRollback()
{
  const ColdConfig cfg = makeTestCfg();

  // 1. DPU snapshot mismatch after wake -> ok=false, fallbackToLight=true, diff captured.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.corruptDpuOnWrite = true;
    io.corruptDpuAddr = kMdp + kCtlBase + kCtlIntfMaster;
    io.corruptDpuVal = 0x12345678u;
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.snapshotMismatch);
    CHECK(on.fallbackToLight);
    CHECK(on.dpuDiffer == 1u && on.diffs == 1u);
    CHECK(on.diff[0].block == 2u && on.diff[0].now == 0x12345678u);
    CHECK(strcmp(on.mismatchDomain, "dpu") == 0);
    CHECK(on.mismatchAddr == uint32_t(kMdp - kMdss) + kCtlBase + kCtlIntfMaster);
    CHECK(on.mismatchGot == 0x12345678u);
    CHECK(on.mismatchCount == 1u);
    CHECK(strcmp(on.mismatches[0].domain, "dpu") == 0);
    CHECK(on.mismatches[0].addr == on.mismatchAddr);
    CHECK(on.mismatches[0].want == on.mismatchWant);
    CHECK(on.mismatches[0].got == 0x12345678u);
    char sum[256];
    char reason[256];
    CHECK(formatMismatchSummary(on, sum, sizeof sum) > 0u);
    CHECK(strstr(sum, "dpu addr=0x") != nullptr);
    CHECK(strstr(sum, "got=0x12345678 (count=1)") != nullptr);
    CHECK(formatFailReason(on, on.failed, reason, sizeof reason) > 0u);
    CHECK(strstr(reason, "post-wake snapshot mismatch: dpu addr=0x") != nullptr);
    CHECK(strstr(reason, "got=0x12345678 (count=1)") != nullptr);
  }

  // 2. Lucid EVO PLL snapshot mismatch -> ok=false, fallbackToLight=true.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.corruptPllOnRead = true;
    io.corruptPllAddr = kDispCc + cfg.pllBase[0] + kPllWords[0];
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.snapshotMismatch && on.fallbackToLight);
    CHECK(on.pllDiffer[0] >= 1u);
    CHECK(strcmp(on.mismatchDomain, "pll") == 0);
    CHECK(on.mismatchAddr == cfg.pllBase[0] + kPllWords[0]);
    CHECK(on.mismatchGot == io.corruptPllVal);
    CHECK(on.mismatchCount == on.pllDiffer[0]);
  }

  // 2b. Multi-mismatch capture across dsi0/dsi1/pll/dpu (6 diffs -> first 4 persisted, count=6).
  {
    Report r;
    recordDiffAt(r, 0u, 0u, 0x024u, 0x024u, 0x00001111u, 0x00002222u);
    recordDiffAt(r, 0u, 1u, 0x028u, 0x028u, 0x00003333u, 0x00004444u);
    recordDiffAt(r, 1u, 0u, 0x010u, 0x0010u, 0x0044005du, 0x00000000u);
    recordDiffAt(r, 2u, 0u, 0x01004u, 0x01004u, 0xaaaaaaaau, 0xbbbbbbbbu);
    recordDiffAt(r, 2u, 0u, 0x01008u, 0x01008u, 0xccccccccu, 0xddddddddu);
    recordDiffAt(r, 2u, 0u, 0x0100cu, 0x0100cu, 0xeeeeeeeeu, 0xffffffffu);
    CHECK(r.snapshotMismatch);
    CHECK(r.mismatchCount == 6u);
    CHECK(strcmp(r.mismatchDomain, "dsi0") == 0);
    CHECK(r.mismatchAddr == 0x024u && r.mismatchWant == 0x1111u && r.mismatchGot == 0x2222u);
    CHECK(strcmp(r.mismatches[0].domain, "dsi0") == 0 && r.mismatches[0].addr == 0x024u);
    CHECK(strcmp(r.mismatches[1].domain, "dsi1") == 0 && r.mismatches[1].addr == 0x028u);
    CHECK(strcmp(r.mismatches[2].domain, "pll") == 0 && r.mismatches[2].addr == 0x0010u);
    CHECK(strcmp(r.mismatches[3].domain, "dpu") == 0 && r.mismatches[3].addr == 0x01004u);
    char sum[384];
    formatMismatchSummary(r, sum, sizeof sum);
    CHECK(strstr(sum, "dsi0 addr=0x00000024 want=0x00001111 got=0x00002222 (count=6)") != nullptr);
    CHECK(strstr(sum, "; dsi1 addr=0x00000028 want=0x00003333 got=0x00004444") != nullptr);
    CHECK(strstr(sum, "; pll addr=0x00000010 want=0x0044005d got=0x00000000") != nullptr);
    CHECK(strstr(sum, "; dpu addr=0x00001004 want=0xaaaaaaaa got=0xbbbbbbbb") != nullptr);
    CHECK(strstr(sum, "0x00001008") == nullptr);
    char small[32];
    formatMismatchSummary(r, small, sizeof small);
    CHECK(strlen(small) == sizeof small - 1u);
    Report clean;
    CHECK(formatMismatchSummary(clean, sum, sizeof sum) == 0u && sum[0] == '\0');
    CHECK(formatFailReason(clean, "no snapshot", sum, sizeof sum) > 0u && strcmp(sum, "no snapshot") == 0);
  }

  // 2c. verifyPllSnapshot reports kPllOpmode when only opmode prevents pllRunning().
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    io.regs[kDispCc + cfg.pllBase[0] + kPllOpmode] = kPllStandby;
    Report r;
    CHECK(!verifyPllSnapshot(io, cfg, snap, r));
    CHECK(r.mismatchCount == 1u);
    CHECK(strcmp(r.mismatchDomain, "pll") == 0);
    CHECK(r.mismatchAddr == cfg.pllBase[0] + kPllOpmode);
    CHECK(r.mismatchWant == kPllRun && r.mismatchGot == kPllStandby);
  }

  // 2d. SleepReply & WakeReply classification keeps awake skips / wake lockBusyOnly retries safe.
  {
    CHECK(panel::classifySleepReply(true, true, false, false) == panel::SleepReply::kOk);
    CHECK(panel::classifySleepReply(false, false, false, true) == panel::SleepReply::kBusy);
    CHECK(panel::classifySleepReply(false, false, false, false) == panel::SleepReply::kNotReady);
    CHECK(panel::classifySleepReply(false, false, true, false) == panel::SleepReply::kIoError);
    CHECK(panel::classifySleepReply(false, true, false, true) == panel::SleepReply::kIoError);
    CHECK(panel::classifyWakeReply(true, false, false, false) == panel::SleepReply::kOk);
    CHECK(panel::classifyWakeReply(false, true, true, true) == panel::SleepReply::kBusy);
    CHECK(panel::classifyWakeReply(false, true, false, true) == panel::SleepReply::kIoError);
    CHECK(panel::classifyWakeReply(false, true, true, false) == panel::SleepReply::kIoError);
    CHECK(panel::classifyWakeReply(false, false, true, true) == panel::SleepReply::kIoError);
  }

  // 3. Rollback on GDSC collapse timeout during powerOffWithRollback.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    io.forceGdscDownTimeout = true;
    const Report off = powerOffWithRollback(io, cfg, snap);
    CHECK(!off.ok);
    CHECK(off.rollbackAttempted);
    CHECK(off.rollbackOk);
    CHECK(off.fallbackToLight);
    CHECK(io.rscVoteState && io.vddioState);
  }

  // 4. Lucid EVO PLL lock timeout fails cleanly without leaving OUTCTRL asserted or PLL in RUN, and marks fallbackToLight.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.forcePllNoLock = true;
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.fallbackToLight);
    CHECK(!(io.regs[kDispCc + cfg.pllBase[0] + kPllMode] & kPllOutctrl));
    CHECK(io.regs[kDispCc + cfg.pllBase[0] + kPllOpmode] == kPllStandby);
  }

  // 5. MDSS GDSC power-up timeout fails cleanly, marks fallbackToLight, and never writes DPU registers behind dead GDSC.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.forceGdscUpTimeout = true;
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.fallbackToLight);
    CHECK(!io.sawDpuWriteAfterGdscFail);
  }

  // 6. O81 init command failure during wake aborts before 0x11/0x29 and marks fallbackToLight.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.dcsLog.clear();
    io.forceDcsFailCmd = 0x91;   // DSC PPS command inside the 106-command O81 table
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.fallbackToLight);
    CHECK(on.dcsFailed >= 1u);
    CHECK(on.lastDcs == 0x91u);
    CHECK(!io.dcsLog.empty() && io.dcsLog.back() == 0x91u);
    CHECK(io.dcsLog.size() < kO81InitCommandCount120);
  }

  // 7. INTF timing engine failing to assert INTF_STATUS bit 0 after cold wake fails cleanly with fallbackToLight.
  {
    MockIo io;
    seedSm8635State(io, cfg);
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    io.forceIntfNoStart = true;
    const Report on = powerOn(io, cfg, snap, kMdssDepth);
    CHECK(!on.ok);
    CHECK(on.fallbackToLight);
    CHECK(strstr(on.failed, "INTF timing engine") != nullptr);
  }
}

void testLiveWinZ23DispccRoundTrip()
{
  const ColdConfig cfg{};   // real default SM8635 config (allowUnverified=false)
  MockIo io;
  seedSm8635State(io, cfg);

  // Overwrite dispcc state with verbatim winZ23-16k MuyuDispccProbe readout.
  io.regs[kDispCc + 0x9000u] = 0xf822f800u;
  io.regs[kDispCc + 0x9004u] = 0x04070000u;
  io.regs[kDispCc + 0xb000u] = 0x0022f801u;
  io.regs[kDispCc + 0xb004u] = 0x04088000u;

  // PLL0 active & locked (1800 MHz), PLL1 standby (untouched).
  const uint32_t pll0[11] = {0xe0000005u, 0x00000001u, 0x0044005du, 0x0000c000u, 0x00000001u, 0x00000005u,
                             0x20485699u, 0x00182261u, 0x82aa299cu, 0x00000000u, 0x00000003u};
  const uint32_t pll1[11] = {0x00000100u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000001u, 0x00000805u,
                             0x20485699u, 0x00182261u, 0x82aa299cu, 0x00000000u, 0x00000000u};
  const uint32_t pllOffs[11] = {0x00u, 0x04u, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u, 0x24u, 0x28u, 0x2cu, 0x30u};
  for (unsigned i = 0; i < 11u; ++i) {
    io.regs[kDispCc + 0x0000u + pllOffs[i]] = pll0[i];
    io.regs[kDispCc + 0x1000u + pllOffs[i]] = pll1[i];
  }

  // Exact RCG2s & byte dividers.
  io.regs[kDispCc + kCcPclk0Rcg + 4u] = 0x00002100u;
  io.regs[kDispCc + kCcPclk0Rcg + 8u] = 0x00000002u;
  io.regs[kDispCc + kCcPclk0Rcg + 12u] = 0x000000feu;
  io.regs[kDispCc + kCcPclk0Rcg + 16u] = 0x000000fdu;
  io.regs[kDispCc + kCcPclk1Rcg + 4u] = 0x00002100u;
  io.regs[kDispCc + kCcPclk1Rcg + 8u] = 0x00000002u;
  io.regs[kDispCc + kCcPclk1Rcg + 12u] = 0x000000feu;
  io.regs[kDispCc + kCcPclk1Rcg + 16u] = 0x000000fdu;
  io.regs[kDispCc + kCcMdpRcg + 4u] = 0x00000105u;
  io.regs[kDispCc + kCcMdpRcg + 8u] = 0u;
  io.regs[kDispCc + kCcMdpRcg + 12u] = 0u;
  io.regs[kDispCc + kCcMdpRcg + 16u] = 0u;
  io.regs[kDispCc + kCcVsyncRcg + 4u] = 0x00000001u;
  io.regs[kDispCc + kCcByte0Rcg + 4u] = 0x00000201u;
  io.regs[kDispCc + kCcByte0Div] = 0x00000001u;
  io.regs[kDispCc + kCcByte1Rcg + 4u] = 0x00000201u;
  io.regs[kDispCc + kCcByte1Div] = 0x00000001u;
  io.regs[kDispCc + kCcEsc0Rcg] = 0u;
  io.regs[kDispCc + kCcEsc0Rcg + 4u] = 0u;
  io.regs[kDispCc + kCcEsc1Rcg] = 0u;
  io.regs[kDispCc + kCcEsc1Rcg + 4u] = 0u;
  io.regs[kDispCc + kCcAhbRcg + 4u] = 0x00000001u;
  io.regs[kDispCc + kCcAhbRcg + 8u] = 0u;
  io.regs[kDispCc + kCcAhbRcg + 12u] = 0u;
  io.regs[kDispCc + kCcAhbRcg + 16u] = 0u;

  // Ambiguous non-CBCR words & RSCC/AON words (must stay completely untouched).
  io.regs[kDispCc + 0x8010u] = 0x00010c00u;
  io.regs[kDispCc + 0x8014u] = 0x03c82020u;
  io.regs[kDispCc + 0x801cu] = 0x00010c00u;
  io.regs[kDispCc + 0x8020u] = 0x03c82020u;
  io.regs[kDispCc + 0xc008u] = 0x00000001u;
  io.regs[kDispCc + 0xc00cu] = 0x00000001u;
  io.regs[kDispCc + 0xe040u] = 0x00000001u;
  io.regs[kDispCc + 0xe054u] = 0x00000001u;
  io.regs[kDispCc + 0xe074u] = 0x00000001u;

  // Only PLL0 is active (AHB runs off TCXO src=0).
  Snapshot snap;
  const char *why = nullptr;
  CHECK(capture(io, cfg, kMdssDepth, snap, &why));
  CHECK(snap.valid);
  CHECK(snap.ccUse == 0x1u);

  io.wipeOnRscDrop = true;
  const Report off = powerOff(io, cfg, snap);
  CHECK(off.ok && off.rscVoteDropped && io.refused.empty());
  CHECK(io.regs[kDispCc + 0x8010u] == 0x00010c00u);
  CHECK(io.regs[kDispCc + 0x8014u] == 0x03c82020u);
  CHECK(io.regs[kDispCc + 0x801cu] == 0x00010c00u);
  CHECK(io.regs[kDispCc + 0x8020u] == 0x03c82020u);
  CHECK(io.regs[kDispCc + 0xc008u] == 0x00000001u);
  CHECK(io.regs[kDispCc + 0xc00cu] == 0x00000001u);
  CHECK(io.regs[kDispCc + 0xe040u] == 0x00000001u);

  const Report on = powerOn(io, cfg, snap, kMdssDepth);
  CHECK(on.ok && !on.snapshotMismatch && !on.fallbackToLight && io.refused.empty());
  CHECK(io.regs[kDispCc + kCcPclk0Rcg + 4u] == 0x00002100u);
  CHECK(io.regs[kDispCc + kCcPclk0Rcg + 8u] == 0x00000002u);
  CHECK(io.regs[kDispCc + kCcPclk0Rcg + 12u] == 0x000000feu);
  CHECK(io.regs[kDispCc + kCcPclk0Rcg + 16u] == 0x000000fdu);
  CHECK(io.regs[kDispCc + kCcPclk1Rcg + 4u] == 0x00002100u);
  CHECK(io.regs[kDispCc + kCcPclk1Rcg + 8u] == 0x00000002u);
  CHECK(io.regs[kDispCc + kCcPclk1Rcg + 12u] == 0x000000feu);
  CHECK(io.regs[kDispCc + kCcPclk1Rcg + 16u] == 0x000000fdu);
  CHECK(io.regs[kDispCc + kCcMdpRcg + 4u] == 0x00000105u);
  CHECK(io.regs[kDispCc + kCcVsyncRcg + 4u] == 0x00000001u);
  CHECK(io.regs[kDispCc + kCcByte0Rcg + 4u] == 0x00000201u);
  CHECK(io.regs[kDispCc + kCcByte0Div] == 0x00000001u);
  CHECK(io.regs[kDispCc + kCcByte1Rcg + 4u] == 0x00000201u);
  CHECK(io.regs[kDispCc + kCcByte1Div] == 0x00000001u);
  CHECK(io.regs[kDispCc + kCcAhbRcg + 4u] == 0x00000001u);
  CHECK(io.regs[kDispCc + 0x0000u + kPllUserCtl] == 0x00000001u);
  CHECK(io.regs[kDispCc + 0x0000u + 0x10u] == 0x0044005du);
  CHECK(io.regs[kDispCc + 0x0000u + 0x14u] == 0x0000c000u);
  CHECK(io.regs[kDispCc + 0x8010u] == 0x00010c00u);
  CHECK(io.regs[kDispCc + 0xc008u] == 0x00000001u);
  CHECK(io.regs[kDispCc + 0xe074u] == 0x00000001u);
}

void testDsi01d4ProbeAndRecovery()
{
  const ColdConfig cfg = makeTestCfg();
  const uint32_t kWinZ26Val = 0x000e0000u;

  auto runCase = [&](bool onShadow, bool onSwReset, bool onHostReset, bool readOnly, Report &out, MockIo &io) {
    seedSm8635State(io, cfg);
    io.regs[kDsi[0] + kDsiCheck01d4] = kWinZ26Val;
    io.regs[kDsi[1] + kDsiCheck01d4] = 0u;
    Snapshot snap;
    const char *why = nullptr;
    CHECK(capture(io, cfg, kMdssDepth, snap, &why));
    CHECK(powerOff(io, cfg, snap).ok);
    // Simulate power collapse clearing 0x1d4 on DSI0.
    io.regs[kDsi[0] + kDsiCheck01d4] = 0u;
    io.regs[kDsi[1] + kDsiCheck01d4] = 0u;
    io.dsi01d4WriteCount[0] = io.dsi01d4WriteCount[1] = 0u;
    io.dsi01d4ClearOnShadow = onShadow;
    io.dsi01d4ClearOnSwReset = onSwReset;
    io.dsi01d4ClearOnHostReset = onHostReset;
    io.dsi01d4ReadOnly = readOnly;
    out = powerOn(io, cfg, snap, kMdssDepth);
  };

  // H1: cleared by swReset() (20 ms pulse) -> re-restored strictly under ~kCtrlRun, passes truthfully.
  {
    MockIo io;
    Report on;
    runCase(false, true, false, false, on, io);
    CHECK(on.ok && !on.snapshotMismatch && !on.fallbackToLight);
    CHECK(on.dsi01d4[0].captured && on.dsi01d4[0].reRestored);
    CHECK(on.dsi01d4[0].snap == kWinZ26Val && on.dsi01d4[0].preWrite == 0u);
    CHECK(on.dsi01d4[0].postWrite == kWinZ26Val && on.dsi01d4[0].postShadow == kWinZ26Val);
    CHECK(on.dsi01d4[0].postSwReset == 0u && on.dsi01d4[0].postHostReset == 0u);
    CHECK(on.dsi01d4[0].postRestore == kWinZ26Val);
    CHECK((io.dsi01d4CtrlAtWrite[0] & panel::kCtrlRun) == 0u);
    CHECK(io.regs[kDsi[0] + kDsiCheck01d4] == kWinZ26Val);
    CHECK(on.dsi01d4[1].captured && !on.dsi01d4[1].reRestored);
    CHECK(io.dsi01d4WriteCount[0] == 2u && io.dsi01d4WriteCount[1] == 1u);
    char buf[192];
    CHECK(formatDsi01d4Probe(on, buf, sizeof buf) > 0u);
    CHECK(strstr(buf, "d0(s=e0000 pre=0 pw=e0000 sh=e0000 sw=0 hr=0 rr=e0000 r=1)") != nullptr);
    CHECK(strstr(buf, "d1(s=0 pre=0 pw=0 sh=0 sw=0 hr=0 rr=0 r=0)") != nullptr);
  }

  // H2: survives swReset(), cleared by resetHosts() (1 us pulse) -> re-restored cleanly.
  {
    MockIo io;
    Report on;
    runCase(false, false, true, false, on, io);
    CHECK(on.ok && !on.snapshotMismatch && !on.fallbackToLight);
    CHECK(on.dsi01d4[0].postSwReset == kWinZ26Val && on.dsi01d4[0].postHostReset == 0u);
    CHECK(on.dsi01d4[0].reRestored && on.dsi01d4[0].postRestore == kWinZ26Val);
    CHECK((io.dsi01d4CtrlAtWrite[0] & panel::kCtrlRun) == 0u);
  }

  // Shadow pulse clear: cleared by kDsiShadow[2] -> re-restored cleanly.
  {
    MockIo io;
    Report on;
    runCase(true, false, false, false, on, io);
    CHECK(on.ok && !on.snapshotMismatch && !on.fallbackToLight);
    CHECK(on.dsi01d4[0].postWrite == kWinZ26Val && on.dsi01d4[0].postShadow == 0u);
    CHECK(on.dsi01d4[0].reRestored && on.dsi01d4[0].postRestore == kWinZ26Val);
  }

  // H3: read-only / non-writable -> never masked, never rewritten, fails honestly with full probe.
  {
    MockIo io;
    Report on;
    runCase(false, false, false, true, on, io);
    CHECK(!on.ok && on.snapshotMismatch && on.fallbackToLight);
    CHECK(on.dsi01d4[0].captured && !on.dsi01d4[0].reRestored);
    CHECK(on.dsi01d4[0].postWrite == 0u && on.dsi01d4[0].postRestore == 0u);
    CHECK(io.dsi01d4WriteCount[0] == 1u);
    CHECK(on.mismatchCount == 1u && strcmp(on.mismatchDomain, "dsi0") == 0);
    CHECK(on.mismatchAddr == kDsiCheck01d4 && on.mismatchWant == kWinZ26Val && on.mismatchGot == 0u);
    char small[24];
    CHECK(formatDsi01d4Probe(on, small, sizeof small) == sizeof small - 1u);
    Report empty;
    CHECK(formatDsi01d4Probe(empty, small, sizeof small) == 0u && small[0] == '\0');
  }
}

}  // namespace

int main()
{
  testZeroSm8750ConstantsInSources();
  testSm8635AndO81Constants();
  testO81TablesAndDtsProvenance();
  testTwoLevelPanelSleepArgsAndGates();
  testFullColdOffOnAndSnapshotVerify();
  testLiveWinZ23DispccRoundTrip();
  testSnapshotMismatchAndRollback();
  testDsi01d4ProbeAndRecovery();
  if (gFailures) {
    fprintf(stderr, "FAILED: %d check(s)\n", gFailures);
    return 1;
  }
  printf("DpuCold SM8635 + CSOT O81 host unit tests: ALL PASSED\n");
  return 0;
}
