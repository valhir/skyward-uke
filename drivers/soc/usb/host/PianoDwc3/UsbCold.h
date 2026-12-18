// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "UsbHostSurvey.h"

namespace pianousbhost {
// Local clocks only. The rails, PM7550BA repeater and GPLL0 must be supplied.
// Never reset a running core or take an EUD session away from firmware.
template<class H> bool coldDevice(H &h)
{
  using namespace pianohw;
  if (h.glueClocked() || h.rd(kEudEnable) != 0) return false;
  const auto pll = h.rd(kGcc + kGccGpll0Mode);
  if (pll == ~0u || !(pll & kPllLockDet)) return false;
  auto set = [&](uint64_t pa, unsigned mask, unsigned value) {
    const auto old = h.rd(pa);
    if (old == ~0u) return false;
    h.wr(pa, (old & ~mask) | value);
    return true;
  };
  auto wait = [&](uint64_t pa, unsigned mask, unsigned value) {
    for (unsigned i = 0; i < 200; ++i) {
      const auto word = h.rd(pa);
      if (word == ~0u) return false;
      if ((word & mask) == value) return true;
      h.delayUs(10);
    }
    return false;
  };
  const auto domain = kGcc + kGccUsb30Gdsc;
  if (!set(domain, kGdscSwCollapse, 0) || !wait(domain, kGdscPwrOn | kGdscSwCollapse, kGdscPwrOn)) return false;
  auto root = [&](uint32_t cmd, uint32_t cfg) {
    return wait(kGcc + cmd, kRcgUpdate, 0) && set(kGcc + cmd + 4, kRcgCfgMask, cfg) &&
           set(kGcc + cmd, kRcgUpdate, kRcgUpdate) && wait(kGcc + cmd, kRcgUpdate, 0) &&
           wait(kGcc + cmd + 4, kRcgCfgMask, cfg);
  };
  if (!root(kGccUsb30MasterRcg, kRcgMasterCfg) || !root(kGccUsb30MockUtmiRcg, kRcgMockUtmiCfg)) return false;
  const unsigned branches[] = {kGccUsb30Master, kGccUsb30Sleep, kGccUsb30MockUtmi, kGccCfgNocUsb3Axi, kGccAggreUsb3Axi};
  for (auto branch : branches)
    if (!set(kGcc + branch, 1, 1) || !wait(kGcc + branch, kCbcrClkOff | 1, 1)) return false;
  if (!h.glueClocked() || prtcap(h.rd(kDwc3 + kGctl)) != kPrtcapDevice ||
      (h.rd(kDwc3 + kGsts) & kGstsCurmodMask) || (h.rd(kDwc3 + kDctl) & kDctlRunStop) ||
      !(h.rd(kDwc3 + kDsts) & kDstsDevCtrlHlt)) return false;
  if (!set(kTcsrUsb2ClkRef, 1, 1) || !wait(kTcsrUsb2ClkRef, 1, 1)) return false;
  const auto reset = kGcc + kGccQusb2PhyBcr;
  if (!set(reset, 1, 1)) return false;
  h.delayUs(100);
  if (!set(reset, 1, 0) || !wait(reset, 1, 0)) return false;
  h.delayUs(100);
  // phy-msm-snps-eusb2, xo_board 76.8 MHz / 2 (RPMH_CXO_PAD_CLK).
  // Apply the stock parameter override at 0x58 before releasing POR.
  constexpr struct { uint16_t off; uint8_t mask, bits; } seq[] = {
    {0x94,2,2},{0x50,2,2},{0x54,9,9},{0x130,4,4},{0x98,0x40,0},{0xb8,1,1},
    {0x54,0x70,0x40},{0x5c,0xff,0xc8},{0x60,0xff,0},{0x58,0xfe,2},
    {0x68,0xff,0x21},{0x6c,0xdf,0x50},{0x70,7,0},{0x64,0x10,0x10},{0x58,0xff,0},
    {0x64,12,12},{0x3c,1,1},{0x54,6,2},{0x50,2,0},{0x64,8,0}
  };
  for (auto w : seq) {
    if (!h.glueClocked() || !set(kEusb + w.off, w.mask, w.bits) || !h.glueClocked()) return false;
    const auto v = h.rd(kEusb + w.off);
    if (v == ~0u || (v & w.mask) != w.bits) return false;
  }
  return true;
}
}
