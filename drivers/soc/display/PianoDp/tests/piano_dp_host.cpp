// SPDX-License-Identifier: BSD-2-Clause-Patent
// Comprehensive ASan/UBSan host unit tests for PianoDp (SM8635 / muyu).
#define PIANO_DP_FAKE_HW 1

#include "../DpFake.h"
#include "DpFakeHw.h"
#include "../PianoDpBoard.h"
#include "../PianoDpCore.h"
#include "../Wcd939xAuxSwitch.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace pianodp;

namespace {

void testBoardConstants() {
    // Non-overlapping sde_dp windows & DT typo check (actual base 0x0af54000, not 0xae154000).
    assert(board::kDpAhbBase == 0x0af54000ULL);
    assert(board::kDpAhbBase + board::kDpAhbSize <= board::kDpAuxBase);
    assert(board::kDpAuxBase + board::kDpAuxSize <= board::kDpLinkBase);
    assert(board::kDpLinkBase + board::kDpLinkSize <= board::kDpP0Base);
    assert(board::kDpP0Base + board::kDpP0Size <= board::kDpP1Base);

    // QMP Combo PHY sub-windows inside 0x088e8000..0x088eb000.
    assert(board::kUsb3DpComBase == board::kQmpPhyBase);
    assert(board::kDpPllBase + board::kDpPllSize <= board::kDpLnTx0Base);
    assert(board::kDpLnTx0Base + board::kDpLnTx0Size <= board::kDpLnTx1Base);
    assert(board::kDpLnTx1Base + board::kDpLnTx1Size <= board::kDpPhyBase);
    assert(board::kDpPhyBase + board::kDpPhySize <= board::kQmpPhyBase + board::kQmpPhySize);

    // SM8635 caps, GPIOs, I2C, SMMU, IRQ.
    assert(board::kQmpPhyVersion == 0x600u);
    assert(strcmp(board::kQmpPllRevision, "4nm-v1.1") == 0);
    assert(board::kDpMaxPclkKhz == 675000u);
    assert(board::kDpMaxLclkKhz == 540000u);
    assert(board::kUsb0PhyPsGpio == 122u);
    assert(board::kWcdUsbssResetGpio == 119u);
    assert(board::kWcdUsbssI2cAddr == 0x0eu);
    assert(board::kWcdUsbssSupplyUv == 1800000u);
    assert(board::kWcdUsbssIrq[0] == 0x00u && board::kWcdUsbssIrq[1] == 0xb6u &&
           board::kWcdUsbssIrq[2] == 0x01u && board::kWcdUsbssIrq[3] == 0x03u);
    assert(board::kWcdUsbssSdamSize == 0x51u);
    assert(board::kSmmuDpuSid == 0x1c00u);
    assert(board::kSmmuDpuMask == 0x02u);
    assert(board::kDpMdpParentGicSpi == 0x53u);
    assert(board::kDpChildIrq == 0x0cu);

    // Verbatim aux-cfg0..9 values from live-fdt.dts.
    constexpr uint8_t kExpVal[10] = {0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xb7, 0x03};
    for (size_t i = 0; i < board::kDpAuxCfgCount; ++i) {
        assert(board::kDpAuxCfg[i].off == 0x20u + i * 4u);
        assert(board::kDpAuxCfg[i].val == kExpVal[i]);
    }
    // DPU 10.0.1 cliffs addresses aligned with PianoDpu/DpuHw.h.
    assert(board::kDpuCtl1MdssOff == 0x17000u);
    assert(board::kDpuIntf0MdssOff == 0x35000u);
    assert(board::kDpuLm2MdssOff == 0x47000u);
    assert(board::kDpuLm3MdssOff == 0x48000u);
    assert(board::kDpuDma3MdssOff == 0x2b000u);
    assert(board::kDpuDma4MdssOff == 0x2d000u);
}

void testDpFakeD6Compatibility() {
    FakeArgs a;
    FakeConfig off = fakeConfig(a);
    assert(!off.armed);

    a.dp = 1;
    a.plug = 10;
    a.unplug = 5;
    a.cycles = 3;
    a.mode = "2560x1440@60";
    a.mm = "600x340";
    FakeConfig c = fakeConfig(a);
    assert(c.armed && !c.atBoot);
    assert(c.width == 2560u && c.height == 1440u && c.hz == 60u);
    assert(c.widthMm == 600u && c.heightMm == 340u);
    assert(plugEvents(c) == 5u);
    assert(plugStep(c, 0).connect && plugStep(c, 0).atS == 10u);
    assert(!plugStep(c, 1).connect && plugStep(c, 1).atS == 15u);
    assert(plugStep(c, 4).connect && plugStep(c, 4).atS == 30u && plugStep(c, 4).plugNumber == 3u);
    assert(!plugStep(c, 5).valid);

    // Invalid mode/mm fall back cleanly to defaults.
    a.mode = "1921x1080@60"; // odd width rejected
    a.mm = "50x50";
    FakeConfig bad = fakeConfig(a);
    assert(bad.armed && bad.width == 1920u && bad.widthMm == 527u);
    assert(strcmp(kFakeUuid, "4E474F50-4449-5350-0001-0000000000D6") == 0);
}

void testWcd939xAuxSwitch() {
    FakeDpHardware hw;
    Wcd939xAuxSwitch sw;
    sw.bind(hw.makeWcdIo());

    // Cannot switch before init.
    assert(sw.setMode(Wcd939xMode::DpNormal) == Wcd939xStatus::NotReady);

    // Normal init powers l7 (1.8 V), pulses GPIO 119 reset, writes page 0x04 to 0x00,
    // sets 0x0419 bit 4 to exit standby with 12 ms settle, and leaves Isolated (0x0407 & 0xcc == 0x00).
    assert(sw.init() == Wcd939xStatus::Ok);
    assert(sw.isProbed() && sw.isSupplyOn() && sw.isStandbyExited());
    assert(hw.wcdSupplyUv == 1800000u);
    assert(hw.wcdResetPulses == 1u && !hw.wcdResetAsserted);
    assert(hw.wcdPage == wcd939x_reg::kPageUsbss && sw.curPage() == wcd939x_reg::kPageUsbss);
    assert(hw.wcdPageWrites == 1u);
    assert((hw.wcdPagedRegs[wcd939x_reg::kRegStandbyCtrl] & wcd939x_reg::kStandbyExitBit) != 0u);
    assert(hw.wcdMaxSingleDelayUs >= wcd939x_reg::kStandbySettleUs);
    assert(sw.mode() == Wcd939xMode::Isolated);
    assert((sw.lastStatus1() & wcd939x_reg::kStatus1SbuMask) == wcd939x_reg::kStatus1SbuOpen);

    // Cross-page helper switches page on demand and caches repeated same-page accesses.
    const uint32_t pageWritesBefore = hw.wcdPageWrites;
    assert(sw.writeReg16(0x0210u, 0x5au) == Wcd939xStatus::Ok);
    assert(hw.wcdPage == 0x02u && hw.wcdPagedRegs[0x0210u] == 0x5au && hw.wcdPageWrites == pageWritesBefore + 1u);
    uint8_t rv = 0u;
    assert(sw.readReg16(0x0210u, &rv) == Wcd939xStatus::Ok && rv == 0x5au);
    assert(hw.wcdPageWrites == pageWritesBefore + 1u);

    // Switch to CC1 DP Normal: writes page 0x04 back, configures 0x0403/0x0404, verifies 0x0407 & 0xcc == 0x48.
    assert(sw.configureDp(true, false) == Wcd939xStatus::Ok);
    assert(sw.mode() == Wcd939xMode::DpNormal);
    assert(hw.wcdPage == wcd939x_reg::kPageUsbss);
    assert((hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSettingsEnable] & wcd939x_reg::kEnSbuMask) == wcd939x_reg::kEnSbuMask);
    assert(hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSelect0] == (wcd939x_reg::kSelUsb | wcd939x_reg::kSelSbuNormal));
    assert((sw.lastStatus1() & wcd939x_reg::kStatus1SbuMask) == wcd939x_reg::kStatus1SbuNormal);

    // Flip to CC2 DP Flipped: MUST break-before-make (pre-isolate 0x0403 first), then verify 0x0407 & 0xcc == 0x84.
    hw.wcdSawPreIsolate = false;
    assert(sw.configureDp(true, true) == Wcd939xStatus::Ok);
    assert(sw.mode() == Wcd939xMode::DpFlipped);
    assert(hw.wcdSawPreIsolate);
    assert(hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSelect0] == (wcd939x_reg::kSelUsb | wcd939x_reg::kSelSbuFlipped));
    assert((sw.lastStatus1() & wcd939x_reg::kStatus1SbuMask) == wcd939x_reg::kStatus1SbuFlipped);

    // Readback mismatch (e.g. hardware stuck at 0x48 when 0x84 expected) returns ReadbackFail and fails closed.
    hw.wcdOverrideStatus1 = true;
    hw.wcdForcedStatus1 = 0x48u;
    assert(sw.configureDp(true, true) == Wcd939xStatus::ReadbackFail);
    assert(sw.mode() == Wcd939xMode::Isolated);
    assert(sw.curEnable() == 0u);
    assert(hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSettingsEnable] == 0u);
    hw.wcdForcedStatus1 = 0x84u;
    assert(sw.configureDp(true, false) == Wcd939xStatus::ReadbackFail);
    assert(sw.mode() == Wcd939xMode::Isolated);
    hw.wcdOverrideStatus1 = false;

    // Re-enter DP Normal, then USB-only disconnects SBU (0x0407 & 0xcc == 0x00).
    assert(sw.configureDp(true, false) == Wcd939xStatus::Ok);
    hw.wcdSawPreIsolate = false;
    assert(sw.configureDp(false, false) == Wcd939xStatus::Ok);
    assert(sw.mode() == Wcd939xMode::UsbOnly);
    assert(hw.wcdSawPreIsolate);
    assert((hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSettingsEnable] & wcd939x_reg::kEnSbuMask) == 0u);
    assert((sw.lastStatus1() & wcd939x_reg::kStatus1SbuMask) == wcd939x_reg::kStatus1SbuOpen);

    // Re-enter DP, then sleep isolate clears 0x0419 bit 4, drops l7, and asserts reset.
    assert(sw.configureDp(true, false) == Wcd939xStatus::Ok);
    assert(sw.sleepIsolate() == Wcd939xStatus::Ok);
    assert(sw.isSleeping() && !sw.isProbed() && !sw.isSupplyOn() && !sw.isStandbyExited());
    assert((hw.wcdPagedRegs[wcd939x_reg::kRegStandbyCtrl] & wcd939x_reg::kStandbyExitBit) == 0u);
    assert(hw.wcdResetAsserted && !hw.wcdSupplyOn);
    assert(sw.mode() == Wcd939xMode::Isolated);
    assert(sw.setMode(Wcd939xMode::DpNormal) == Wcd939xStatus::NotReady);

    // Wake resumes cleanly: re-writes page 0x04, re-exits standby + 12 ms settle, stays Isolated.
    hw.wcdMaxSingleDelayUs = 0u;
    const uint32_t pageWritesPreWake = hw.wcdPageWrites;
    assert(sw.wakeResume() == Wcd939xStatus::Ok);
    assert(!sw.isSleeping() && sw.isProbed() && sw.isSupplyOn() && sw.isStandbyExited());
    assert(hw.wcdPageWrites > pageWritesPreWake);
    assert(hw.wcdMaxSingleDelayUs >= wcd939x_reg::kStandbySettleUs);
    assert(sw.mode() == Wcd939xMode::Isolated);

    // I2C failure fails closed to Isolated.
    assert(sw.configureDp(true, false) == Wcd939xStatus::Ok);
    hw.wcdFailI2c = true;
    assert(sw.configureDp(true, true) == Wcd939xStatus::I2cError);
    assert(sw.mode() == Wcd939xMode::Isolated);
    assert(sw.curEnable() == 0u);
    hw.wcdFailI2c = false;

    // Supply failure on init returns SupplyError.
    assert(sw.sleepIsolate() == Wcd939xStatus::Ok);
    hw.wcdFailSupply = true;
    assert(sw.wakeResume() == Wcd939xStatus::SupplyError);
    assert(!sw.isProbed());
    hw.wcdFailSupply = false;

    // Reset failure on init returns ResetError.
    hw.wcdFailReset = true;
    assert(sw.init() == Wcd939xStatus::ResetError);
    assert(!sw.isProbed());
    hw.wcdFailReset = false;

    // Cold init with SBU already enabled in silicon must pre-isolate first (break-before-make).
    hw.wcdPagedRegs[wcd939x_reg::kRegSwitchSettingsEnable] =
        static_cast<uint8_t>(wcd939x_reg::kEnDevice | wcd939x_reg::kEnSbuMask);
    hw.wcdSawPreIsolate = false;
    Wcd939xAuxSwitch coldSw;
    coldSw.bind(hw.makeWcdIo());
    assert(coldSw.init() == Wcd939xStatus::Ok);
    assert(hw.wcdSawPreIsolate);
    assert(coldSw.mode() == Wcd939xMode::Isolated);
}

void testAltModeAndUcsi() {
    uint8_t req[kAltModeReqBytes]{};
    assert(encodePanEnable(req) == kAltModeReqBytes);
    assert(le32(req + 0) == board::kPmicGlinkAltModeOwner);
    assert(le32(req + 8) == kAltModeOpWriteReq);
    assert(le32(req + 12) == kAltModeCmdPanEn);

    // Ack decode
    AltModeEvent ev;
    assert(decodeAltMode(req, sizeof(req), ev) == AltDecodeResult::Ack);

    // Wrong owner / short buffer ignored
    uint8_t bad[24]{};
    assert(decodeAltMode(bad, 8, ev) == AltDecodeResult::Ignored);
    assert(decodeAltMode(bad, 24, ev) == AltDecodeResult::Ignored);

    // Modern USBC_NOTIFY_IND: DP 4-lane, reversed CC2, HPD high + IRQ
    uint8_t notify[24]{};
    putLe32(notify + 0, board::kPmicGlinkAltModeOwner);
    putLe32(notify + 4, kAltModeMsgNotify);
    putLe32(notify + 8, kAltModeOpNotifyInd | (static_cast<uint32_t>(kDpSvid) << 16));
    notify[12] = 0u; // port 0
    notify[13] = kOriReverse;
    notify[14] = kMuxDp4Lane;
    notify[20] = static_cast<uint8_t>(kPinC | (1u << 6) | (1u << 7));
    assert(decodeAltMode(notify, sizeof(notify), ev) == AltDecodeResult::Notify);
    bool fourLane = false, rev = false;
    assert(altModeIsDpActive(ev, &fourLane, &rev));
    assert(fourLane && rev && ev.hpdState == 1u && ev.hpdIrq == 1u && ev.pinAssign == kPinC);

    // Short disconnect notice still decodes as Notify (so firmware gets PAN_ACK).
    uint8_t disc[12]{};
    putLe32(disc + 0, board::kPmicGlinkAltModeOwner);
    putLe32(disc + 8, kAltModeOpNotifyInd);
    assert(decodeAltMode(disc, sizeof(disc), ev) == AltDecodeResult::Notify);
    assert(!altModeIsDpActive(ev, &fourLane, &rev));

    // Legacy SC8180X_IND (0x13): USB3+DP2, normal CC1, HPD high.
    uint8_t leg[16]{};
    putLe32(leg + 0, board::kPmicGlinkAltModeOwner);
    putLe32(leg + 8, kAltModeOpLegacyInd);
    putLe32(leg + 12, (0u) | (0u << 8) | (kMuxUsb3Dp << 16) | ((kPinD | (1u << 6)) << 24));
    assert(decodeAltMode(leg, sizeof(leg), ev) == AltDecodeResult::Notify);
    assert(ev.isLegacy == 1u);
    assert(altModeIsDpActive(ev, &fourLane, &rev));
    assert(!fourLane && !rev && ev.hpdState == 1u);

    // PAN_ACK encoding.
    uint8_t ack[kAltModeReqBytes]{};
    assert(encodePanAck(ack, 2u) == kAltModeReqBytes);
    assert(le32(ack + 12) == kAltModeCmdPanAck && le32(ack + 16) == 2u);

    // UCSI SET_UOR(DFP) message format.
    uint8_t ucsi[kUcsiWriteMsgBytes]{};
    assert(encodeUcsiSetUorDfp(ucsi, 1u) == kUcsiWriteMsgBytes);
    assert(le32(ucsi + 0) == board::kPmicGlinkUcsiOwner);
    assert(le32(ucsi + 8) == kUcsiOpWrite);
    const uint64_t ctrl = static_cast<uint64_t>(le32(ucsi + 20)) |
                          (static_cast<uint64_t>(le32(ucsi + 24)) << 32);
    assert((ctrl & 0xffu) == kUcsiCmdSetUor);
    assert(((ctrl >> 16) & 0x7fu) == 1u);
    assert((ctrl & kUcsiUorDfp) != 0u);
}

void testDpcdAndEdid() {
    DpcdCaps caps;
    // Valid DP 1.4 HBR3 sink -> clamped to SM8635 max_lclk 540000 kHz.
    uint8_t dpcd[16] = {0x14, 0x1e, 0xc4, 0x81, 0x00, 0x00};
    assert(parseDpcd(dpcd, caps));
    assert(caps.rev == 0x14u);
    assert(caps.sinkLinkRateKhz == 810000u);
    assert(caps.maxLinkRateKhz == board::kDpMaxLclkKhz);
    assert(caps.maxLanes == 4u && caps.enhancedFrame && caps.tps3Supported && caps.tps4Supported);

    // Corrupt DPCD cases rejected.
    uint8_t zero[16]{};
    assert(!parseDpcd(zero, caps));
    uint8_t badLanes[16] = {0x14, 0x14, 0x03, 0x00}; // 3 lanes invalid
    assert(!parseDpcd(badLanes, caps));
    uint8_t badRate[16] = {0x14, 0x01, 0x04, 0x00};
    assert(!parseDpcd(badRate, caps));

    // Sink readiness gating.
    assert(!sinkReadyForDisplay(3, true, 1, 0, true, 1, false));   // downstream dongle with no sink
    assert(sinkReadyForDisplay(3, true, 1, 1, true, 1, false));    // live sink behind dongle
    assert(!sinkReadyForDisplay(3, true, 0, 1, false, 0, false));  // level 3 requires valid EDID
    assert(sinkReadyForDisplay(1, true, 0, 0, false, 0, false));   // level 1 accepts DPCD alone
    assert(sinkReadyForDisplay(3, true, 1, 0, false, 0, true));    // forceProbe bypasses

    // Valid EDID 1.4 + CEA-861 audio extension.
    FakeDpHardware hw;
    hw.setValidEdid1080p60(true);
    EdidInfo edid;
    assert(parseEdid(hw.edid, 256u, edid));
    assert(edid.valid && strcmp(edid.mfg, "PNO") == 0);
    assert(edid.productId == 0x1234u && edid.widthCm == 53u && edid.heightCm == 30u);
    assert(strcmp(edid.name, "PianoTestDP") == 0);
    assert(edid.audioSupported && edid.audioMaxCh == 2u && edid.audioLpcm48k);
    assert(edid.modeCount == 1u);
    assert(edid.modes[0].hActive == 1920u && edid.modes[0].vActive == 1080u);
    assert(edid.modes[0].refreshHz == 60u && edid.modes[0].preferred);

    // Corrupt checksum rejected.
    uint8_t badCsum[256];
    memcpy(badCsum, hw.edid, 256);
    badCsum[10] ^= 0x01u;
    assert(!parseEdid(badCsum, 256u, edid));

    // Corrupt magic rejected.
    uint8_t badMagic[128];
    memcpy(badMagic, hw.edid, 128);
    badMagic[0] = 0x55u;
    assert(!parseEdid(badMagic, 128u, edid));

    // Corrupt extension block is ignored safely while base block remains valid.
    uint8_t badExt[256];
    memcpy(badExt, hw.edid, 256);
    badExt[200] ^= 0xffu;
    assert(parseEdid(badExt, 256u, edid));
    assert(edid.valid && !edid.audioSupported && edid.modeCount == 1u);

    // Mode exceeding SM8635 max_pclk (675000 kHz) is filtered out.
    EdidInfo capped;
    DpTiming tooFast = default1080p60();
    tooFast.pixelClockKhz = 700000u;
    edidAddMode(capped, tooFast);
    assert(capped.modeCount == 0u);

    // Short buffer rejected.
    assert(!parseEdid(hw.edid, 64u, edid));

    // pickBestMode picks preferred when in budget, else highest fitting mode, else 1080p60 fallback.
    DpTiming picked;
    assert(pickBestMode(&edid, 4u, 540000u, picked));
    assert(picked.hActive == 1920u && picked.vActive == 1080u);
    assert(pickBestMode(nullptr, 2u, 270000u, picked));
    assert(picked.hActive == 1920u && picked.refreshHz == 60u);
}

void testTuMvidMsaMath() {
    TuParams tu;
    MsaParams msa;

    // 1080p60 @ HBR 2-lane
    const DpTiming fhd = default1080p60();
    assert(calcTuAndMvid(fhd, 270000u, 2u, tu));
    assert(tu.tuSize >= 32u && tu.tuSize <= 64u);
    assert(tu.delayStart <= 1023u);
    assert(tu.nvid == 0x8000u && tu.mvid > 0u && tu.mvid < 0x8000u);
    assert(calcMsaParams(fhd, msa));
    assert((msa.totalHorVer & 0xffffu) == 2200u);
    assert((msa.totalHorVer >> 16) == 1125u);
    assert((msa.activeHorVer & 0xffffu) == 1920u);
    assert((msa.activeHorVer >> 16) == 1080u);

    // 1440p60 @ HBR2 4-lane
    DpTiming qhd{241500u, 2560, 160, 48, 32, 1440, 41, 3, 5, 60, 0, 1, 1};
    assert(calcTuAndMvid(qhd, 540000u, 4u, tu));
    assert(tu.tuSize >= 32u && tu.tuSize <= 64u && tu.delayStart <= 1023u);

    // 4K60 @ HBR2 4-lane (594 MHz pclk, fits under 675 MHz cap and 4*540=2160 MB/s > 3*594=1782 MB/s)
    DpTiming uhd{594000u, 3840, 560, 176, 88, 2160, 90, 8, 10, 60, 0, 0, 1};
    assert(calcTuAndMvid(uhd, 540000u, 4u, tu));
    assert(tu.tuSize >= 32u && tu.tuSize <= 64u && tu.delayStart <= 1023u);
    assert(tu.mvid == static_cast<uint32_t>((594000ULL * 0x8000ULL + 270000ULL) / 540000ULL));

    // Reject oversubscribed link (4K60 cannot fit on 2-lane HBR2).
    assert(!calcTuAndMvid(uhd, 540000u, 2u, tu));

    // Reject HBR3 (810 MHz exceeds SM8635 max_lclk 540 MHz).
    assert(!calcTuAndMvid(fhd, 810000u, 4u, tu));

    // Reject invalid porch+sync > blank and zero/overflow timings.
    DpTiming badPorch = fhd;
    badPorch.hFrontPorch = 250u;
    badPorch.hSyncWidth = 100u;
    assert(!calcTuAndMvid(badPorch, 270000u, 2u, tu));
    assert(!calcMsaParams(badPorch, msa));
    DpTiming zeroPclk = fhd;
    zeroPclk.pixelClockKhz = 0u;
    assert(!calcTuAndMvid(zeroPclk, 270000u, 2u, tu));
    DpTiming overPclk = fhd;
    overPclk.pixelClockKhz = 675001u;
    assert(!calcTuAndMvid(overPclk, 540000u, 4u, tu));

    // Reject invalid lane count.
    assert(!calcTuAndMvid(fhd, 270000u, 3u, tu));
}

void testQmpPhyStateMachine() {
    FakeDpHardware hw;
    QmpDpPhyDriver phy;
    phy.bind(hw.makePhyOps());
    assert(phy.state() == QmpDpPhyState::Off);

    // Must refuse PLL reset while link/pixel clocks are running.
    assert(!phy.initAux(true, false, true));
    assert(phy.state() == QmpDpPhyState::Off);

    // Valid AUX init writes all 10 verbatim DT aux-cfg0..9 entries.
    assert(phy.initAux(true, false, false));
    assert(phy.state() == QmpDpPhyState::AuxReady);
    assert(hw.auxCfgWriteCount == 10u);
    for (size_t i = 0; i < board::kDpAuxCfgCount; ++i) {
        assert(hw.auxCfgVals[i] == board::kDpAuxCfg[i].val);
    }

    // Rotate aux-cfg1 calibration.
    assert(phy.rotateAuxCal());
    assert(hw.auxCfgVals[1] == board::kDpAuxCfg1Cal[1]);

    // Reject HBR3 (exceeds SM8635 max_lclk 540000 kHz) and invalid lane count.
    assert(!phy.enablePll(810000u, 4u, false));
    assert(!phy.enablePll(270000u, 3u, false));
    assert(phy.state() == QmpDpPhyState::AuxReady);

    // Valid PLL lock & lane activation.
    assert(phy.enablePll(540000u, 4u, false));
    assert(phy.state() == QmpDpPhyState::PllLocked);
    assert(phy.activateLanes(false));
    assert(phy.state() == QmpDpPhyState::LanesActive);

    // Swing + pre-emphasis clamping: v + p <= 3.
    assert(phy.setSwingPre(3u, 2u));
    assert(phy.swingLevel() == 3u && phy.preEmphLevel() == 0u);
    assert(phy.setSwingPre(2u, 2u));
    assert(phy.swingLevel() == 2u && phy.preEmphLevel() == 1u);

    // powerOff(keepAux=true) returns to AuxReady; powerOff(false) goes to Off.
    phy.powerOff(true);
    assert(phy.state() == QmpDpPhyState::AuxReady && hw.phyBiasOn);
    phy.powerOff(false);
    assert(phy.state() == QmpDpPhyState::Off && !hw.phyBiasOn);

    // PLL lock timeout transitions to Fault.
    assert(phy.initAux(true, false, false));
    hw.phyFailPllLock = true;
    assert(!phy.enablePll(270000u, 4u, false));
    assert(phy.state() == QmpDpPhyState::Fault);
}

void testLinkTrainingAndFallback() {
    FakeDpHardware hw;
    hw.setValidDpcd14(0x14u, 4u, true);
    DpcdCaps caps;
    assert(parseDpcd(hw.dpcd, caps));

    QmpDpPhyDriver phy;
    phy.bind(hw.makePhyOps());
    assert(phy.initAux(true, false, false));

    TrainHooks hooks;
    hooks.ctx = &hw;
    hooks.enableLinkClks = [](void *c) { static_cast<FakeDpHardware *>(c)->linkClkOn = true; return true; };
    hooks.disableLinkClks = [](void *c) { static_cast<FakeDpHardware *>(c)->linkClkOn = false; };
    hooks.setPattern = [](void *, unsigned, uint8_t) { return true; };

    // 1. Immediate CR+EQ pass at HBR2 4-lane using TPS4.
    hw.reqSwing = 1u;
    hw.reqPre = 1u;
    hw.crPassAfterReads = 2u;
    hw.eqPassAfterReads = 2u;
    TrainResult r = trainLink(hw.makeAuxBus(), phy, hooks, caps, 540000u, 4u, false);
    assert(r.trained && r.crOk && r.eqOk);
    assert(r.rateKhz == 540000u && r.lanes == 4u && r.tpsUsed == 4u);
    assert(r.vLevel == 1u && r.pLevel == 1u);
    assert(hw.trainPat == 0x00u); // training pattern cleared

    // 2. Rate fallback: HBR2 fails -> trains at HBR 4-lane.
    hw.forceFailRateAboveKhz = 270000u;
    r = trainLink(hw.makeAuxBus(), phy, hooks, caps, 540000u, 4u, false);
    assert(r.trained && r.rateKhz == 270000u && r.lanes == 4u);
    assert(r.configsTried >= 2u);
    hw.forceFailRateAboveKhz = 0u;

    // 3. Lane fallback: 4 lanes fail -> trains at 2 lanes.
    hw.forceFailLanesAbove = 2u;
    r = trainLink(hw.makeAuxBus(), phy, hooks, caps, 540000u, 4u, false);
    assert(r.trained && r.lanes == 2u);
    hw.forceFailLanesAbove = 0u;

    // 4. Total CR failure: bounded retries, pattern cleared, clocks off, failure reported.
    hw.forceAlwaysCrFail = true;
    r = trainLink(hw.makeAuxBus(), phy, hooks, caps, 540000u, 4u, false);
    assert(!r.trained && !r.crOk);
    assert(r.failReason == TrainFailReason::CrFail);
    assert(hw.trainPat == 0x00u);
    assert(!hw.linkClkOn);
    hw.forceAlwaysCrFail = false;

    // 5. Total EQ failure: CR ok, EQ fail, bounded retries, pattern cleared.
    hw.forceAlwaysEqFail = true;
    r = trainLink(hw.makeAuxBus(), phy, hooks, caps, 270000u, 2u, false);
    assert(!r.trained && r.crOk && !r.eqOk);
    assert(r.failReason == TrainFailReason::EqFail);
    assert(hw.trainPat == 0x00u);
    assert(!hw.linkClkOn);

    // 6. AUX retry with timeout triggers aux-cfg1 calibration rotation.
    hw.forceAlwaysEqFail = false;
    hw.auxTimeoutInject = 4u;
    uint8_t buf[16]{};
    const uint8_t prevIdx = phy.auxCalIndex();
    assert(auxDpcdRead(hw.makeAuxBus(), &phy, kDpcdRev, buf, 16u, 10u));
    assert(phy.auxCalIndex() != prevIdx);

    // 7. Oversized DPCD TRAINING_AUX_RD_INTERVAL (> 4) is clamped to 16 ms max.
    static uint32_t maxEqDelayUs = 0u;
    maxEqDelayUs = 0u;
    AuxBus timedBus = hw.makeAuxBus();
    timedBus.delayUs = [](void *, uint32_t us) {
        if (us > maxEqDelayUs) maxEqDelayUs = us;
    };
    hw.crPassAfterReads = 1u;
    hw.eqPassAfterReads = 1u;
    r = trainLink(timedBus, phy, hooks, caps, 270000u, 2u, false, kLaneMapStraight, 0x7fu);
    assert(r.trained && maxEqDelayUs == 16000u);
}

void testDpu10AndUbwc() {
    DpuPlan plan;
    // 1080p60 -> single-LM (DMA3 -> LM_2).
    assert(planDpuMode(default1080p60(), plan));
    assert(plan.dualLm == 0u && plan.sliceLeft == 1920u && plan.sliceRight == 0u);
    assert(plan.fetchPipeActive == board::kDpuActiveDma3);
    assert(plan.merge3dActive == 0u);
    assert((plan.ctlFlushFlip & (board::kDpuFlushDma3 | board::kDpuFlushLm2 | board::kDpuFlushCtl)) != 0u);
    assert((plan.ctlFlushFlip & board::kDpuFlushDma4) == 0u);

    // 4K60 -> dual-LM (DMA3+DMA4 -> LM_2+LM_3 -> MERGE_3D_2).
    DpTiming uhd{594000u, 3840, 560, 176, 88, 2160, 90, 8, 10, 60, 0, 0, 1};
    assert(planDpuMode(uhd, plan));
    assert(plan.dualLm == 1u && plan.sliceLeft == 1920u && plan.sliceRight == 1920u);
    assert(plan.fetchPipeActive == (board::kDpuActiveDma3 | board::kDpuActiveDma4));
    assert(plan.merge3dActive == (1u << 2));
    assert((plan.ctlFlushStart & board::kDpuFlushMerge3d) != 0u);

    // Valid UBWC 4.0 descriptor for 1920x1080 BGRA.
    const uint32_t flagPitch = 128u;      // >= ceil(1920/16)=120, multiple of 64
    const uint32_t pixelOffset = 36864u;  // >= ceil(1080/4)*128 = 34560, multiple of 4096
    const uint32_t pixelPitch = 7680u;    // >= 1920*4=7680, multiple of 256
    const uint32_t totalBytes = pixelOffset + pixelPitch * 1080u;
    assert(ubwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch, 1920u, 1080u));
    assert(!ubwcCovers(totalBytes - 4096u, pixelOffset, pixelPitch, flagPitch, 1920u, 1080u));
    assert(!ubwcCovers(totalBytes, pixelOffset + 128u, pixelPitch, flagPitch, 1920u, 1080u)); // unaligned
    assert(!ubwcCovers(totalBytes, pixelOffset, pixelPitch - 256u, flagPitch, 1920u, 1080u));

    UbwcDesc u{1u, pixelOffset, pixelPitch, flagPitch, totalBytes};
    SsppFrameRegs regs;
    assert(computeSsppFrame(0u, 0u, 1920u, 1080u, 1920u, 1080u, 0x10000000u, pixelPitch,
                            false, &u, 16u, board::kDpuFetchCfgReset, regs));
    assert(regs.ubwcActive == 1u);
    assert(regs.src0Addr == 0x10000000u + pixelOffset);
    assert(regs.src2Addr == 0x10000000u);
    assert(regs.ubwcStaticCtrl == board::kDpuUbwcStaticRgb40);
    assert(((regs.fetchConfig >> 18) & 7u) == 3u); // HBB=16 -> enc=3

    // Overflow guard: iova + pixelOffset wraps 32-bit space -> rejected.
    assert(!computeSsppFrame(0u, 0u, 1920u, 1080u, 1920u, 1080u, 0xfffff000u, pixelPitch,
                             false, &u, 16u, board::kDpuFetchCfgReset, regs));
    // Solid-black forces linear even when UBWC descriptor is passed.
    assert(computeSsppFrame(0u, 0u, 1920u, 1080u, 1920u, 1080u, 0x10000000u, 7680u,
                            true, &u, 16u, board::kDpuFetchCfgReset, regs));
    assert(regs.ubwcActive == 0u && (regs.opMode & board::kDpuOpSolidFill));
}

void testIrqSettleAndResumeGuard() {
    uint8_t good[8] = {0x01, 0x00, 0x77, 0x77, 0x01, 0, 0, 0};
    assert(irqAction(true, good, 4u, 0u) == IrqAction::Keep);
    uint8_t badLink[8] = {0x01, 0x00, 0x11, 0x11, 0x00, 0, 0, 0};
    assert(irqAction(true, badLink, 4u, 50u) == IrqAction::Wait);
    assert(irqAction(true, badLink, 4u, kLinkSettleMs) == IrqAction::Lost);
    uint8_t noSink[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0, 0, 0};
    assert(irqAction(true, noSink, 4u, 1000u) == IrqAction::Wait);
    assert(irqAction(true, noSink, 4u, kIrqSettleMs) == IrqAction::Lost);

    assert(resumeAgain(false, 100u));
    assert(!resumeAgain(true, 1000u));
    assert(resumeAgain(true, kResumeGuardMs));
}

void testControllerHotplugAndSleepQuiesce() {
    // 1. Default piano-dp=0: complete no-op.
    {
        FakeDpHardware hw;
        hw.setValidDpcd14();
        hw.setValidEdid1080p60();
        DpController ctrl;
        ctrl.configure(0u, hw.makeWcdIo(), hw.makeAuxBus(), hw.makePhyOps(),
                       hw.makeVoteOps(), hw.makeScanoutOps());
        ctrl.setHotplugCb(FakeDpHardware::hotplugCb, &hw);
        AltModeEvent plug{kDpSvid, 0u, 0u, kOriNormal, kMuxDp4Lane, kPinC, 1u, 0u, 0u};
        assert(!ctrl.handleAltModeEvent(plug));
        assert(hw.wcdWrites == 0u && hw.auxReads == 0u && hw.dpuStarts == 0u && hw.hotplugEvents == 0u);
    }

    // 2. piano-dp=1: discovery only (no training, no hotplug).
    {
        FakeDpHardware hw;
        hw.setValidDpcd14();
        hw.setValidEdid1080p60();
        DpController ctrl;
        ctrl.configure(1u, hw.makeWcdIo(), hw.makeAuxBus(), hw.makePhyOps(),
                       hw.makeVoteOps(), hw.makeScanoutOps());
        ctrl.setHotplugCb(FakeDpHardware::hotplugCb, &hw);
        AltModeEvent plug{kDpSvid, 0u, 0u, kOriNormal, kMuxDp4Lane, kPinC, 1u, 0u, 0u};
        assert(ctrl.handleAltModeEvent(plug));
        assert(ctrl.status().dpcdOk && ctrl.status().edid.valid);
        assert(!ctrl.status().trained && !hw.dpuRunning && !hw.hotplugConnected);
    }

    // 3. piano-dp=2: train + TPG, no dispext0 hotplug.
    {
        FakeDpHardware hw;
        hw.setValidDpcd14();
        hw.setValidEdid1080p60();
        DpController ctrl;
        ctrl.configure(2u, hw.makeWcdIo(), hw.makeAuxBus(), hw.makePhyOps(),
                       hw.makeVoteOps(), hw.makeScanoutOps());
        ctrl.setHotplugCb(FakeDpHardware::hotplugCb, &hw);
        AltModeEvent plug{kDpSvid, 0u, 0u, kOriNormal, kMuxDp4Lane, kPinC, 1u, 0u, 0u};
        assert(ctrl.handleAltModeEvent(plug));
        assert(ctrl.status().trained && ctrl.status().tpgEnabled && !hw.hotplugConnected);
    }

    // 4. piano-dp=3: full hotplug connect, flip, idempotent notify, sleep quiesce ordering, wake, disconnect.
    {
        FakeDpHardware hw;
        hw.setValidDpcd14();
        hw.setValidEdid1080p60(true);
        DpController ctrl;
        ctrl.configure(3u, hw.makeWcdIo(), hw.makeAuxBus(), hw.makePhyOps(),
                       hw.makeVoteOps(), hw.makeScanoutOps());
        ctrl.setHotplugCb(FakeDpHardware::hotplugCb, &hw);

        AltModeEvent plug{kDpSvid, 0u, 0u, kOriReverse, kMuxDp4Lane, kPinC, 1u, 0u, 0u};
        assert(ctrl.handleAltModeEvent(plug));
        assert(hw.ucsiSentCount == 1u);
        assert(ctrl.auxSwitch().mode() == Wcd939xMode::DpFlipped);
        assert(ctrl.status().trained && ctrl.status().dpuActive);
        assert(hw.hotplugConnected && hw.dpuRunning && hw.hotplugEvents == 1u);

        // Flip linear and UBWC.
        assert(ctrl.flip(0x10000000u, 7680u, false, nullptr));
        assert(hw.dpuFlips == 1u && !hw.lastFlipUbwc);
        UbwcDesc u{1u, 36864u, 7680u, 128u, 36864u + 7680u * 1080u};
        assert(ctrl.flip(0x12000000u, 7680u, false, &u));
        assert(hw.dpuFlips == 2u && hw.lastFlipUbwc);

        // Redundant AltMode notify is idempotent (no DPU restart).
        assert(ctrl.handleAltModeEvent(plug));
        assert(hw.dpuStarts == 1u);

        // Sleep quiesce: verify strict ordering!
        hw.clearTrace();
        ctrl.sleepQuiesce();
        assert(!hw.hotplugConnected && !hw.dpuRunning);
        assert(!hw.pixelClkOn && !hw.linkClkOn && !hw.auxClkOn);
        assert(!hw.mdssGdscOn && !hw.usbGdscOn && !hw.phySuppliesOn);
        assert(hw.powerState == 0x02u); // sink D3 while cable stayed attached
        assert(!hw.wcdSupplyOn && hw.wcdResetAsserted);
        assert(ctrl.auxSwitch().mode() == Wcd939xMode::Isolated);
        assert(ctrl.status().sleeping == 1u && ctrl.status().sleepQuiesceCount == 1u);

        const int iHpOff = hw.findEvent(FakeDpHardware::EvHotplugOff);
        const int iDpuStop = hw.findEvent(FakeDpHardware::EvDpuStop);
        const int iPixOff = hw.findEvent(FakeDpHardware::EvPixelClkOff);
        const int iLnkOff = hw.findEvent(FakeDpHardware::EvLinkClkOff);
        const int iPhyOff = hw.findEvent(FakeDpHardware::EvPhyOff);
        const int iSinkD3 = hw.findEvent(FakeDpHardware::EvSinkD3);
        const int iAuxOff = hw.findEvent(FakeDpHardware::EvAuxClkOff);
        const int iVoteOff = hw.findEvent(FakeDpHardware::EvVotesOff);
        const int iSwIso = hw.findEvent(FakeDpHardware::EvAuxSwIsolate);
        const int iL7Off = hw.findEvent(FakeDpHardware::EvAuxSwL7Off);
        assert(iHpOff >= 0 && iDpuStop > iHpOff && iPixOff > iDpuStop &&
               iLnkOff > iPixOff && iPhyOff > iLnkOff && iSinkD3 > iPhyOff &&
               iAuxOff > iSinkD3 && iVoteOff > iAuxOff && iSwIso > iVoteOff && iL7Off > iSwIso);

        // Status formatter smoke check.
        char report[512]{};
        assert(formatStatus(report, sizeof(report), ctrl.status()) > 0u);

        // Wake re-discovers and re-connects attached display.
        assert(ctrl.sleepWake());
        assert(hw.hotplugConnected && hw.dpuRunning && ctrl.status().trained);

        // Unplug tears down cleanly to UsbOnly.
        AltModeEvent unplug{0u, 0u, 0u, kOriNone, kMuxUsb3Only, kPinHpdOut, 0u, 0u, 0u};
        assert(ctrl.handleAltModeEvent(unplug));
        assert(!hw.hotplugConnected && !hw.dpuRunning && !hw.mdssGdscOn && !hw.auxClkOn);
        assert(ctrl.auxSwitch().mode() == Wcd939xMode::UsbOnly);
    }
}

}  // namespace

int main() {
    testBoardConstants();
    testDpFakeD6Compatibility();
    testWcd939xAuxSwitch();
    testAltModeAndUcsi();
    testDpcdAndEdid();
    testTuMvidMsaMath();
    testQmpPhyStateMachine();
    testLinkTrainingAndFallback();
    testDpu10AndUbwc();
    testIrqSettleAndResumeGuard();
    testControllerHotplugAndSleepQuiesce();
    printf("PianoDp host tests passed (all suites, ASan/UBSan clean).\n");
    return 0;
}
