// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for WifiMsiIrq (WifiPbl.h): DesignWare PCIe iMSI status decode, W1C mask,
// empty-IRQ storm fallback, wake-flag gating, and idle watchdog sleep calculation.
#include "WifiCe.h"
#include "WifiDp.h"
#include "WifiHtt.h"
#include "WifiPbl.h"
#include <cstdio>
#include <map>
#include <memory>
#include <utility>
#include <vector>

using namespace pianowifi;

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static void testConstants()
{
  CHECK(kDwMsiAddrLo == 0x820u);
  CHECK(kDwMsiAddrHi == 0x824u);
  CHECK(kDwMsiEnable0 == 0x828u);
  CHECK(kDwMsiMask0 == 0x82cu);
  CHECK(kDwMsiStatus0 == 0x830u);
  CHECK(kDwMsiAddrLoParked == 0xfffff000u);
  CHECK(kDwMsiAddrHiParked == 0xffffffffu);
  CHECK(kDwMsiAllVectors == 0xffffffffu);
  CHECK(kDwMsiSpi == 141u);
  CHECK(kDwMsiIntid == 173u);
  CHECK(kDwMsiEmptyStormLimit == 100000u);
}

static void testStatusDecodeAndW1c()
{
  WifiMsiIrq st;
  const WifiMsiIrqAction a1 = msiIrqStatusClear(st, 1u << 1);
  CHECK(a1.clearBits == (1u << 1));
  CHECK(!a1.disableReceiver);
  CHECK(a1.wake);
  CHECK(st.irqs == 1u);
  CHECK(st.empty == 0u);
  CHECK(st.emptyRun == 0u);
  CHECK(st.vectors == (1u << 1));
  CHECK(!st.stormFallback);

  // Multiple latched vectors accumulated into sticky mask and returned verbatim for W1C.
  const uint32_t multi = (1u << 2) | (1u << 0x1bu) | (1u << 0x1cu);
  const WifiMsiIrqAction a2 = msiIrqStatusClear(st, multi);
  CHECK(a2.clearBits == multi);
  CHECK(!a2.disableReceiver);
  CHECK(a2.wake);
  CHECK(st.irqs == 2u);
  CHECK(st.empty == 0u);
  CHECK(st.vectors == ((1u << 1) | multi));
  CHECK(!st.stormFallback);

  // Reset clears all counters and flags.
  st.reset();
  CHECK(st.irqs == 0u && st.empty == 0u && st.emptyRun == 0u && st.vectors == 0u && !st.stormFallback);
}

static void testEmptyStormFallback()
{
  // Exact default threshold: 100000 empty IRQs do not trigger fallback; 100001st does.
  WifiMsiIrq st;
  for (uint32_t i = 0; i < kDwMsiEmptyStormLimit; ++i) {
    const WifiMsiIrqAction a = msiIrqStatusClear(st, 0u);
    CHECK(a.clearBits == 0u);
    CHECK(!a.disableReceiver);
    CHECK(!a.wake);
    CHECK(!st.stormFallback);
  }
  CHECK(st.irqs == kDwMsiEmptyStormLimit);
  CHECK(st.empty == kDwMsiEmptyStormLimit);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit);

  // A real vector resets emptyRun before hitting the threshold.
  const WifiMsiIrqAction real = msiIrqStatusClear(st, 1u << 2);
  CHECK(real.clearBits == (1u << 2));
  CHECK(!real.disableReceiver);
  CHECK(real.wake);
  CHECK(st.emptyRun == 0u);
  CHECK(!st.stormFallback);

  // Now run past the threshold without any real vector.
  for (uint32_t i = 0; i < kDwMsiEmptyStormLimit; ++i) {
    const WifiMsiIrqAction a = msiIrqStatusClear(st, 0u);
    CHECK(!a.disableReceiver);
    CHECK(!st.stormFallback);
  }
  const WifiMsiIrqAction trip = msiIrqStatusClear(st, 0u);
  CHECK(trip.clearBits == 0u);
  CHECK(trip.disableReceiver);
  CHECK(trip.wake);
  CHECK(st.stormFallback);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit + 1u);

  // Subsequent empty IRQ stays in stormFallback without overflowing emptyRun.
  const WifiMsiIrqAction after = msiIrqStatusClear(st, 0u);
  CHECK(after.disableReceiver);
  CHECK(after.wake);
  CHECK(st.stormFallback);
  CHECK(st.emptyRun == kDwMsiEmptyStormLimit + 1u);
  CHECK(st.irqs == uint64_t(2u) * kDwMsiEmptyStormLimit + 3u);
  CHECK(st.empty == uint64_t(2u) * kDwMsiEmptyStormLimit + 2u);

  // Custom small limit works the same way.
  WifiMsiIrq small;
  CHECK(!msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(!msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(msiIrqStatusClear(small, 0u, 2u).disableReceiver);
  CHECK(small.stormFallback);
}

static void testWakeFlagGating()
{
  volatile uint32_t wake = 0;
  CHECK(!msiIrqConsumeWake(nullptr));
  msiIrqSignalWake(nullptr);
  msiIrqClearWake(nullptr);

  CHECK(!msiIrqConsumeWake(&wake));
  msiIrqSignalWake(&wake);
  CHECK(wake == 1u);
  CHECK(msiIrqConsumeWake(&wake));
  CHECK(wake == 0u);
  CHECK(!msiIrqConsumeWake(&wake));

  // Multiple signals coalesce to a single wakeup token.
  msiIrqSignalWake(&wake);
  msiIrqSignalWake(&wake);
  CHECK(msiIrqConsumeWake(&wake));
  CHECK(!msiIrqConsumeWake(&wake));

  // Explicit clear drops pending token.
  msiIrqSignalWake(&wake);
  msiIrqClearWake(&wake);
  CHECK(!msiIrqConsumeWake(&wake));
}

static void testWatchdogSleepUs()
{
  // Polled fallback (irqActive=false): always returns fallbackSleepUs unchanged.
  CHECK(msiIrqEffectiveSleepUs(false, false, true, 16u, 2000u) == 2000u);
  CHECK(msiIrqEffectiveSleepUs(false, true, false, 100u, 500u) == 500u);

  // Active traffic window or backoff disallowed (e.g. TX blocked / control busy): keep fallbackSleepUs.
  CHECK(msiIrqEffectiveSleepUs(true, true, true, 100u, 500u) == 500u);
  CHECK(msiIrqEffectiveSleepUs(true, false, false, 100u, 2000u) == 2000u);

  // Completely idle with IRQ active: jump straight to safety watchdog (idlePollMaxMs, clamped to [2, 100] ms).
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 16u, 2000u) == 16000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 100u, 2000u) == 100000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 0u, 500u) == 2000u);
  CHECK(msiIrqEffectiveSleepUs(true, false, true, 500u, 2000u) == 100000u);

  // dp_msi idle watchdog helper: preserves polled maxIdleMs when inactive, raises to 100 ms when live,
  // and keeps bgScan cap (32 ms) when a background scan is in flight.
  CHECK(msiIrqIdleWatchdogMs(false, false, 32u, 16u, 100u) == 16u);
  CHECK(msiIrqIdleWatchdogMs(false, true, 32u, 16u, 100u) == 16u);
  CHECK(msiIrqIdleWatchdogMs(true, false, 32u, 16u, 100u) == 100u);
  CHECK(msiIrqIdleWatchdogMs(true, true, 32u, 16u, 100u) == 32u);
  CHECK(msiIrqIdleWatchdogMs(true, true, 32u, 64u, 100u) == 64u);
}

struct MockIo {
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  static uint32_t rd(void *ctx, uint32_t addr)
  {
    auto *m = static_cast<MockIo *>(ctx);
    auto it = m->regs.find(addr);
    return it == m->regs.end() ? 0u : it->second;
  }
  static void wr(void *ctx, uint32_t addr, uint32_t val)
  {
    auto *m = static_cast<MockIo *>(ctx);
    m->regs[addr] = val;
    m->writes.push_back({addr, val});
  }
  ChipIo io() { return ChipIo{this, rd, wr}; }
};

static uint32_t getLe32(const uint8_t *p)
{
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static void testSrngMsiConstantsAndGating()
{
  // Verified WCN7850 SRNG R0 MSI1/MSI2 offsets and enable bit (SM8635 qca_cld3_kiwi_v2 MMIO trace).
  CHECK(kRingMsi1BaseLo == 0x48u);
  CHECK(kRingMsi1BaseHi == 0x4cu);
  CHECK(kRingMsi1Data == 0x50u);
  CHECK(kDstRingProducerInt2 == 0x54u);
  CHECK(kRingMsi1Enable == (1u << 8));
  CHECK(kRingMiscEnable == 0x40u);
  CHECK(kRingMiscLoopCountDisable == 0x02u);

  // Safe batch/timer thresholds encoded in PRODUCER_INT_SETUP (+0x24).
  CHECK(kDstIntReoRx == 0x00400000u);
  CHECK(kDstIntWbmTx == 0x00200000u);
  CHECK(kDstIntRelOrExc == 0x00010008u);
  CHECK(kDstIntReoStatus == 0x0001001cu);
  CHECK(kDstIntCeStatus == 0x00000004u);

  // Vector encoding preserves high base bits and replaces low 5 vector bits.
  CHECK(msiEncodeData(0x4d40u, 0x13u) == 0x4d53u);
  CHECK(msiEncodeData(0x4d5fu, 0x0eu) == 0x4d4eu);
  CHECK(msiEncodeData(0x4d40u, 0x3cu) == 0x4d5cu);
  CHECK(msiEncodeData(0u, 0x04u) == 0x04u);

  // All assigned CE/DP vectors sit cleanly inside [3..31] without colliding with MHI ER[0/1] (1/2) or WAKE (13).
  uint32_t used = 0;
  auto checkVec = [&](uint32_t v, bool allowShared = false) {
    CHECK(v >= 3u && v <= 31u && v != 13u);
    if (!allowShared) CHECK((used & (1u << v)) == 0u);
    used |= (1u << v);
  };
  checkVec(kMsiVecCeBase + 1u);
  checkVec(kMsiVecCeBase + 2u);
  checkVec(kMsiVecCeBase + 7u);
  checkVec(kMsiVecTxComp0);
  checkVec(kMsiVecTxComp4);
  checkVec(kMsiVecTxComp2);
  for (uint32_t i = 0; i < 8u; ++i) checkVec(kMsiVecReoBase + i);
  checkVec(kMsiVecReoStatus);
  checkVec(kMsiVecRel3);
  checkVec(kMsiVecReoExc, true);   // intentionally shared with rel3 (0x1c)
  checkVec(kMsiVecTxComp5);

  // Opt-in gating: requires dp_msi=1 AND irq=1 AND attached=1 AND msiBus != 0.
  CHECK(!dpMsiShouldEnable(false, true, true, 0x98000000ull));
  CHECK(!dpMsiShouldEnable(true, false, true, 0x98000000ull));
  CHECK(!dpMsiShouldEnable(true, true, false, 0x98000000ull));
  CHECK(!dpMsiShouldEnable(true, true, true, 0ull));
  CHECK(dpMsiShouldEnable(true, true, true, 0x98000000ull));
}

static void testCeSrngMsiProgramming()
{
  constexpr size_t kArenaBytes = 4u << 20;
  std::vector<uint8_t> memOff(kArenaBytes), memOffRepeat(kArenaBytes), memOn(kArenaBytes);
  Arena arenaOff, arenaOffRepeat, arenaOn;
  arenaInit(arenaOff, memOff.data(), 0x99000000ull, kArenaBytes);
  arenaInit(arenaOffRepeat, memOffRepeat.data(), 0x99000000ull, kArenaBytes);
  arenaInit(arenaOn, memOn.data(), 0x99000000ull, kArenaBytes);

  auto ceOff = std::make_unique<Ce>();
  auto ceOffRepeat = std::make_unique<Ce>();
  auto ceOn = std::make_unique<Ce>();
  CHECK(cePlan(*ceOff, arenaOff, kCePipeMaskWithHtt));
  CHECK(cePlan(*ceOffRepeat, arenaOffRepeat, kCePipeMaskWithHtt));
  CHECK(cePlan(*ceOn, arenaOn, kCePipeMaskWithHtt));

  // Default (dp_msi=0): zero MSI writes, kDstRingProducerInt == 0, bit-identical to explicit ceConfigureMsi(false).
  MockIo ioOff, ioOffRepeat;
  ceProgram(*ceOff, ioOff.io());
  ceConfigureMsi(*ceOffRepeat, false, 0x98001000ull, 0x4d40u);
  ceProgram(*ceOffRepeat, ioOffRepeat.io());
  CHECK(ceOff->msiRings == 0u && !ceOff->msiEnabled);
  CHECK(ceOffRepeat->msiRings == 0u && !ceOffRepeat->msiEnabled);
  CHECK(ioOff.writes == ioOffRepeat.writes);
  for (unsigned i = 0; i < kCeHostPipeCount; ++i) {
    const CePipe &p = ceOff->pipes[i];
    if (!p.hasDst) continue;
    CHECK(ioOff.regs[p.status.r0 + kDstRingProducerInt] == 0u);
    CHECK(ioOff.regs.count(p.status.r0 + kRingMsi1BaseLo) == 0u);
    CHECK(ioOff.regs.count(p.status.r0 + kRingMsi1BaseHi) == 0u);
    CHECK(ioOff.regs.count(p.status.r0 + kRingMsi1Data) == 0u);
    CHECK(ioOff.regs.count(p.status.r0 + kDstRingProducerInt2) == 0u);
  }

  // Opt-in (dp_msi=1): only CE1/2/7_DST_ST receive MSI1 registers; SRC and DST producer rings remain polled.
  constexpr uint64_t kMsiBus = 0x198001000ull;   // test 36-bit upper address masking too
  constexpr uint32_t kDataBase = 0x4d40u;
  MockIo ioOn;
  ceConfigureMsi(*ceOn, true, kMsiBus, kDataBase);
  ceProgram(*ceOn, ioOn.io());
  CHECK(ceOn->msiEnabled && ceOn->msiRings == 3u);
  CHECK(ioOn.writes.size() == ioOff.writes.size() + 3u * 4u);
  for (unsigned i = 0; i < kCeHostPipeCount; ++i) {
    const CePipe &p = ceOn->pipes[i];
    if (p.hasSrc) {
      CHECK(ioOn.regs.count(p.src.r0 + kRingMsi1BaseHi) == 0u);
      CHECK(ioOn.regs[p.src.r0 + kRingMisc] == (kRingMiscEnable | kRingMiscLoopCountDisable));
    }
    if (!p.hasDst) continue;
    CHECK(ioOn.regs.count(p.dst.r0 + kRingMsi1BaseHi) == 0u);
    CHECK(ioOn.regs[p.dst.r0 + kRingMisc] == (kRingMiscEnable | kRingMiscLoopCountDisable));
    CHECK(ioOn.regs[p.status.r0 + kRingMisc] == kRingMiscEnable);
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1BaseLo] == uint32_t(kMsiBus & 0xffffffffu));
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1BaseHi] == (uint32_t(kMsiBus >> 32) | kRingMsi1Enable));
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1Data] == msiEncodeData(kDataBase, kMsiVecCeBase + p.pipe));
    CHECK(ioOn.regs[p.status.r0 + kDstRingProducerInt] == kDstIntCeStatus);
    CHECK(ioOn.regs[p.status.r0 + kDstRingProducerInt2] == 0u);
  }

  // Storm-fallback disarm clears threshold + MSI1 registers on all CE DST-status rings.
  ceDisableMsi(*ceOn, ioOn.io());
  CHECK(!ceOn->msiEnabled && ceOn->msiRings == 0u);
  for (unsigned i = 0; i < kCeHostPipeCount; ++i) {
    const CePipe &p = ceOn->pipes[i];
    if (!p.hasDst) continue;
    CHECK(ioOn.regs[p.status.r0 + kDstRingProducerInt] == 0u);
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1BaseHi] == 0u);
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1BaseLo] == 0u);
    CHECK(ioOn.regs[p.status.r0 + kRingMsi1Data] == 0u);
  }
}

static void checkDpDstMsi(const MockIo &io, const CeRing &r, uint64_t bus, uint32_t dataBase, uint32_t vec,
                          uint32_t expectedInt)
{
  CHECK(io.regs.at(r.r0 + kRingMisc) == kRingMiscEnable);
  CHECK(io.regs.at(r.r0 + kRingMsi1BaseLo) == uint32_t(bus & 0xffffffffu));
  CHECK(io.regs.at(r.r0 + kRingMsi1BaseHi) == (uint32_t((bus >> 32) & 0xffu) | kRingMsi1Enable));
  CHECK(io.regs.at(r.r0 + kRingMsi1Data) == msiEncodeData(dataBase, vec));
  CHECK(io.regs.at(r.r0 + kDstRingProducerInt) == expectedInt);
  CHECK(io.regs.at(r.r0 + kDstRingProducerInt2) == 0u);
}

static void testDpSrngMsiProgramming(bool full23)
{
  constexpr size_t kArenaBytes = 16u << 20;
  std::vector<uint8_t> memOff(kArenaBytes), memOn(kArenaBytes);
  Arena arenaOff, arenaOn;
  arenaInit(arenaOff, memOff.data(), 0x9a000000ull, kArenaBytes);
  arenaInit(arenaOn, memOn.data(), 0x9a000000ull, kArenaBytes);

  auto dpOff = std::make_unique<Dp>();
  auto dpOn = std::make_unique<Dp>();
  CHECK(dpPlan(*dpOff, arenaOff, nullptr, RxLayout::Port, full23));
  CHECK(dpPlan(*dpOn, arenaOn, nullptr, RxLayout::Port, full23));

  MockIo ioOff, ioOn;
  dpProgram(*dpOff, ioOff.io());
  const uint32_t expectedRings = full23 ? 15u : 10u;   // WBM(3[+1]) + rel3 + exc + status + REO(4[+4])
  CHECK(dpOff->msiRings == 0u && !dpOff->msiEnabled);
  CHECK(ioOff.regs.count(dpOff->reo.r0 + kRingMsi1BaseHi) == 0u);
  CHECK(ioOff.regs[dpOff->reo.r0 + kDstRingProducerInt] == 0u);
  CHECK(ioOff.regs[dpOff->txComp.r0 + kDstRingProducerInt] == 0u);
  CHECK(ioOff.regs[dpOff->rel3.r0 + kDstRingProducerInt] == 0u);

  constexpr uint64_t kMsiBus = 0x98002000ull;
  constexpr uint32_t kDataBase = 0x4d40u;
  dpConfigureMsi(*dpOn, true, kMsiBus, kDataBase);
  dpProgram(*dpOn, ioOn.io());
  CHECK(dpOn->msiEnabled && dpOn->msiRings == expectedRings);
  CHECK(ioOn.writes.size() == ioOff.writes.size() + expectedRings * 4u);

  // TX completion rings, RX release, exception, status, and REO2SW1..4(+5..8).
  checkDpDstMsi(ioOn, dpOn->txComp, kMsiBus, kDataBase, kMsiVecTxComp0, kDstIntWbmTx);
  checkDpDstMsi(ioOn, dpOn->txCompExtra[0], kMsiBus, kDataBase, kMsiVecTxComp2, kDstIntWbmTx);
  checkDpDstMsi(ioOn, dpOn->txCompExtra[1], kMsiBus, kDataBase, kMsiVecTxComp4, kDstIntWbmTx);
  checkDpDstMsi(ioOn, dpOn->rel3, kMsiBus, kDataBase, kMsiVecRel3, kDstIntRelOrExc);
  checkDpDstMsi(ioOn, dpOn->reoExc, kMsiBus, kDataBase, kMsiVecReoExc, kDstIntRelOrExc);
  checkDpDstMsi(ioOn, dpOn->reoStatus, kMsiBus, kDataBase, kMsiVecReoStatus, kDstIntReoStatus);
  checkDpDstMsi(ioOn, dpOn->reo, kMsiBus, kDataBase, kMsiVecReoBase, kDstIntReoRx);
  for (uint32_t i = 0; i < kDpReoDstRings - 1; ++i)
    checkDpDstMsi(ioOn, dpOn->reoExtra[i], kMsiBus, kDataBase, kMsiVecReoBase + 1u + i, kDstIntReoRx);
  if (full23) {
    checkDpDstMsi(ioOn, dpOn->wbm2sw5, kMsiBus, kDataBase, kMsiVecTxComp5, kDstIntWbmTx);
    for (uint32_t i = 0; i < kDpFullReoExtraRings; ++i)
      checkDpDstMsi(ioOn, dpOn->reoFullExtra[i], kMsiBus, kDataBase, kMsiVecReoBase + kDpReoDstRings + i, kDstIntReoRx);
  }
  // Host-producer rings (TCL, idle, sw2wbm, reoCmd) never receive MSI1 registers.
  CHECK(ioOn.regs.count(dpOn->tcl.r0 + kRingMsi1BaseHi) == 0u);
  CHECK(ioOn.regs.count(dpOn->idle.r0 + kRingMsi1BaseHi) == 0u);
  CHECK(ioOn.regs.count(dpOn->sw2wbm.r0 + kRingMsi1BaseHi) == 0u);
  CHECK(ioOn.regs.count(dpOn->reoCmd.r0 + kRingMsi1BaseHi) == 0u);

  // Storm-fallback disarm clears all DP DST MSI registers and drops back to polled state.
  dpDisableMsi(*dpOn, ioOn.io());
  CHECK(!dpOn->msiEnabled && dpOn->msiRings == 0u);
  CHECK(ioOn.regs[dpOn->reo.r0 + kDstRingProducerInt] == 0u);
  CHECK(ioOn.regs[dpOn->reo.r0 + kRingMsi1BaseHi] == 0u);
  CHECK(ioOn.regs[dpOn->rel3.r0 + kRingMsi1BaseHi] == 0u);
  CHECK(ioOn.regs[dpOn->txComp.r0 + kRingMsi1BaseHi] == 0u);
}

static void testHttBuildSrngSetupMsiBytes()
{
  auto makeRing = [](uint32_t htt, uint32_t kind, uint32_t radio, uint32_t entries, uint32_t words) {
    HttRing r;
    r.bus = 0x9b000000ull;
    r.headBus = 0x9c000000ull;
    r.tailBus = 0x9c000004ull;
    r.entries = entries;
    r.entryWords = words;
    r.htt = htt;
    r.kind = kind;
    r.radio = radio;
    r.w11 = kHttSrngW11RxdmaErr;
    r.w12 = kHttSrngW12RxdmaErr;
    r.planned = true;
    return r;
  };
  constexpr uint64_t kBus = 0x98004000ull;
  constexpr uint32_t kDataBase = 0x4d40u;
  uint8_t msg[kHttSrngSetupWords56 * 4] = {};

  // Non-MSI (default 52-byte message): W8..W10 stay zero.
  const HttRing err = makeRing(kHttRingRxdmaNonMonitorDest, kHttHwToSw, 1, 1024, 8);
  CHECK(httBuildSrngSetup(msg, sizeof msg, err, true, false, kBus, kDataBase) == kHttSrngSetupWords * 4u);
  CHECK(getLe32(msg + 32) == 0u && getLe32(msg + 36) == 0u && getLe32(msg + 40) == 0u);

  // 56-byte stock MSI mode: ERR_DST, TX_MON_DST, and MON_STATUS encode W8..W10; REFILL and MAC_BUF stay zero.
  CHECK(httBuildSrngSetup(msg, sizeof msg, err, true, true, kBus, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == uint32_t(kBus & 0xffffffffu));
  CHECK(getLe32(msg + 36) == uint32_t(kBus >> 32));
  CHECK(getLe32(msg + 40) == (kDataBase | kHttMsiVecErrDst));

  const HttRing txMon = makeRing(kHttRingTxMonDst, kHttHwToSw, 1, 2048, 4);
  CHECK(httBuildSrngSetup(msg, sizeof msg, txMon, true, true, kBus, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == uint32_t(kBus & 0xffffffffu) && getLe32(msg + 40) == (kDataBase | kHttMsiVecErrDst));

  const HttRing mon = makeRing(kHttRingRxdmaMonitorStatus, kHttSwToHw, 1, 1024, 2);
  CHECK(httBuildSrngSetup(msg, sizeof msg, mon, true, true, kBus, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == uint32_t(kBus & 0xffffffffu) && getLe32(msg + 40) == (kDataBase | kHttMsiVecMonStatus));

  const HttRing refill = makeRing(kHttRingHost1ToFwRxbuf, kHttSwToSw, 0, 16384, 2);
  CHECK(httBuildSrngSetup(msg, sizeof msg, refill, true, true, kBus, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == 0u && getLe32(msg + 36) == 0u && getLe32(msg + 40) == 0u);

  const HttRing macBuf = makeRing(kHttRingRxdmaHostBuf, kHttSwToHw, 1, 4096, 2);
  CHECK(httBuildSrngSetup(msg, sizeof msg, macBuf, true, true, kBus, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == 0u && getLe32(msg + 36) == 0u && getLe32(msg + 40) == 0u);

  // Zero msiBus suppresses W8..W10 even when stock56Msi=true.
  CHECK(httBuildSrngSetup(msg, sizeof msg, err, true, true, 0ull, kDataBase) == kHttSrngSetupWords56 * 4u);
  CHECK(getLe32(msg + 32) == 0u && getLe32(msg + 36) == 0u && getLe32(msg + 40) == 0u);
}

int main()
{
  testConstants();
  testStatusDecodeAndW1c();
  testEmptyStormFallback();
  testWakeFlagGating();
  testWatchdogSleepUs();
  testSrngMsiConstantsAndGating();
  testCeSrngMsiProgramming();
  testDpSrngMsiProgramming(false);
  testDpSrngMsiProgramming(true);
  testHttBuildSrngSetupMsiBytes();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("msi_irq_host: ok\n");
  return 0;
}
