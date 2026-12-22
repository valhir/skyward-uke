// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for drivers/soc/display/PianoDpu/DpuIdleRefresh.h (S1 default-OFF idle refresh).

#include <stdint.h>
#include <stdio.h>

#include "../DpuIdleRefresh.h"
#include "../DpuSlices.h"

namespace {
int gFailures = 0;

void expect(bool cond, const char *msg, int line) {
  if (!cond) {
    fprintf(stderr, "FAIL line %d: %s\n", line, msg);
    ++gFailures;
  }
}
#define CHECK(c) expect((c), #c, __LINE__)

using namespace pianodpu::idlerefresh;

void testPanelModeTable() {
  CHECK((sizeof(kPanelModes) / sizeof(kPanelModes[0])) == 7u);
  CHECK(kConfirmedModeMask == (kMode144 | kMode120 | kMode90 | kMode60 | kMode50 | kMode48 | kMode30));
  CHECK(vtotalFor120Family(120u) == 2310u);
  CHECK(vtotalFor120Family(60u) == 4620u);
  CHECK(vtotalFor120Family(50u) == 5544u);
  CHECK(vtotalFor120Family(30u) == 9240u);
  CHECK(vtotalFor120Family(144u) == 0u);  // HFP mode, not VFP-only at htotal=572
  CHECK(vtotalFor120Family(90u) == 0u);
  CHECK(vtotalFor120Family(48u) == 0u);
  CHECK(modeBitForHz(75u) == 0u);
}

void testDefaultOff() {
  Config cfg;  // default constructed
  CHECK(!cfg.enabled);
  CHECK(!cfg.allow30Hz);
  CHECK(cfg.baseHz == 120u);
  CHECK(cfg.idleHz == 60u);
  CHECK(cfg.deepIdleHz == 30u);

  StateMachine sm(cfg);
  CHECK(sm.state() == State::Disabled);
  CHECK(sm.currentHz() == 120u);
  auto d = sm.decide(100000u);
  CHECK(d.action == Action::None);
  CHECK(d.targetHz == 120u);
  CHECK(d.state == State::Disabled);
  CHECK(d.nextEvalMs == 0u);
}

void testDrop120To60AndInstantWake() {
  Config cfg;
  cfg.enabled = true;
  cfg.idleTo60Ms = 1000u;
  cfg.dwellMs = 200u;
  StateMachine sm(cfg);
  sm.reset(1000u);

  // Before threshold
  auto d = sm.decide(1500u);
  CHECK(d.action == Action::None);
  CHECK(d.targetHz == 120u);
  CHECK(d.nextEvalMs == 2000u);

  // At threshold -> drop to 60 Hz
  d = sm.decide(2000u);
  CHECK(d.action == Action::SwitchNow);
  CHECK(d.targetHz == 60u);
  CHECK(d.state == State::Idle60);
  sm.onSwitchApplied(60u, 2000u);
  CHECK(sm.currentHz() == 60u);
  CHECK(sm.stats().dropsTo60 == 1u);

  // Blinking cursor swap stays at 60 Hz
  sm.onBlinkSwap();
  CHECK(sm.stats().blinkSwapsIgnored == 1u);
  d = sm.decide(5000u);
  CHECK(d.action == Action::None);
  CHECK(d.targetHz == 60u);

  // Instant wake on dirty frame even inside dwell window (2010 ms < 2000 + 200)
  d = sm.onDirtyFrame(2010u);
  CHECK(d.action == Action::SwitchNow);
  CHECK(d.targetHz == 120u);
  CHECK(d.reason == WakeReason::DirtyFrame);
  sm.onSwitchApplied(120u, 2010u);
  CHECK(sm.stats().wakesTo120 == 1u);
  CHECK(sm.stats().wakesFromDirty == 1u);

  // Drop again after 1000 ms, then wake from input
  d = sm.decide(3010u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 3010u);
  d = sm.onInputEvent(3020u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Input);
  sm.onSwitchApplied(120u, 3020u);
  CHECK(sm.stats().wakesFromInput == 1u);

  // Drop again, then wake from cursor move
  d = sm.decide(4020u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 4020u);
  d = sm.onCursorMove(4025u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Cursor);
  sm.onSwitchApplied(120u, 4025u);
  CHECK(sm.stats().wakesFromCursor == 1u);
}

void testOptional30HzAndPowerModeHints() {
  Config cfg;
  cfg.enabled = true;
  cfg.allow30Hz = true;
  cfg.supportedMask = kMode120 | kMode60 | kMode30;
  cfg.idleTo60Ms = 1000u;
  cfg.idleTo30Ms = 4000u;
  cfg.dwellMs = 200u;
  cfg.hold120InHighPower = true;
  StateMachine sm(cfg);
  sm.reset(0u);

  auto d = sm.decide(1000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 1000u);

  d = sm.decide(2500u);
  CHECK(d.action == Action::None && d.targetHz == 60u && d.nextEvalMs == 4000u);

  d = sm.decide(4000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 30u && d.state == State::DeepIdle30);
  sm.onSwitchApplied(30u, 4000u);
  CHECK(sm.stats().dropsTo30 == 1u);

  // Instant jump directly 30 -> 120 Hz on cursor move (bypassing 60 Hz & dwell)
  d = sm.onCursorMove(4010u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u);
  sm.onSwitchApplied(120u, 4010u);

  // Low Power Mode halves idleTo60Ms (1000 -> 500 ms)
  sm.onPowerModeChanged(PowerMode::Low, 4010u);
  d = sm.decide(4510u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 4510u);

  // High Power Mode with hold120InHighPower immediately restores 120 Hz
  d = sm.onPowerModeChanged(PowerMode::High, 4520u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::PowerMode);
  sm.onSwitchApplied(120u, 4520u);
  d = sm.decide(20000u);
  CHECK(d.action == Action::None && d.targetHz == 120u);
}

void testFaultLatchDisableAndSuppression() {
  Config cfg;
  cfg.enabled = true;
  cfg.idleTo60Ms = 1000u;
  StateMachine sm(cfg);
  sm.reset(0u);

  auto d = sm.decide(1000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 1000u);

  // Suppressing forces immediate return to 120 Hz
  d = sm.setSuppressed(true, 1100u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Suppressed);
  sm.onSwitchApplied(120u, 1100u);
  CHECK(sm.decide(5000u).action == Action::None);

  // Unsuppress and drop again, then disable -> clean return to 120 Hz
  sm.setSuppressed(false, 5000u);
  d = sm.decide(6000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 6000u);
  d = sm.setEnabled(false, 6100u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Disabled);
  sm.onSwitchApplied(120u, 6100u);

  // Re-enable, drop, then fault -> permanently latches Faulted and reverts to 120 Hz
  sm.setEnabled(true, 7000u);
  d = sm.decide(8000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 8000u);
  d = sm.onSwitchFailed(8010u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::FaultRevert);
  sm.onSwitchApplied(120u, 8010u);
  CHECK(sm.faulted());
  CHECK(sm.setEnabled(true, 9000u).action == Action::None);
  CHECK(sm.decide(20000u).action == Action::None);
  CHECK(sm.stats().switchesFailed == 1u);
}

void testDwellWhenBypassDisabledAndCursorOptOut() {
  Config cfg;
  cfg.enabled = true;
  cfg.idleTo60Ms = 1000u;
  cfg.dwellMs = 200u;
  cfg.instantWakeBypassDwell = false;
  cfg.cursorWakesTo120 = false;
  StateMachine sm(cfg);
  sm.reset(0u);

  sm.decide(1000u);
  sm.onSwitchApplied(60u, 1000u);

  // Cursor does not wake when cursorWakesTo120=false
  CHECK(sm.onCursorMove(1500u).action == Action::None);

  // Input waits for dwellEnd when instantWakeBypassDwell=false
  auto d = sm.onInputEvent(1050u);
  CHECK(d.action == Action::None && d.nextEvalMs == 1200u);
  d = sm.decide(1200u);
  CHECK(d.action == Action::None);  // activity updated, still at 60 until explicit wake
  d = sm.onInputEvent(1200u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u);
}

void testSysctlModesVrrCoordinationAndOneFrameSnap() {
  // Sysctl mode parser accepts only 0 (off), 1 (120<->60), 2 (120<->60<->30).
  uint32_t parsed = 99u;
  CHECK(parseSysctlMode(0, &parsed) && parsed == kSysctlOff);
  CHECK(parseSysctlMode(1, &parsed) && parsed == kSysctl60);
  CHECK(parseSysctlMode(2, &parsed) && parsed == kSysctl30);
  CHECK(!parseSysctlMode(-1, &parsed) && !parseSysctlMode(3, &parsed) && !parseSysctlMode(42, &parsed));

  // Default sysctl 0 is a strict no-op (never drops below 120 Hz).
  StateMachine sm;
  sm.reset(0u);
  auto d = applySysctlMode(sm, kSysctlOff, 0u, false, 0u);
  CHECK(d.action == Action::None && sm.state() == State::Disabled && sm.currentHz() == 120u);
  CHECK(sm.decide(100000u).action == Action::None && sm.currentHz() == 120u);

  // Mode 1 (vrrMinHz=0 live A/B): drops 120 -> 60, never 30.
  d = applySysctlMode(sm, kSysctl60, 0u, false, 0u);
  CHECK(d.action == Action::None && sm.state() == State::Active120);
  d = sm.decide(1000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 1000u);
  CHECK(sm.decide(10000u).action == Action::None && sm.currentHz() == 60u);

  // Mode 2 (vrrMinHz=0): drops further 60 -> 30 when idle, then 1-frame snap back to 120 on swap/touch/cursor.
  d = applySysctlMode(sm, kSysctl30, 0u, false, 1000u);
  CHECK(d.action == Action::None && d.nextEvalMs == 4000u);
  d = sm.decide(4000u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 30u);
  sm.onSwitchApplied(30u, 4000u);

  // 1-frame snap back to 120 Hz on swap (dirty frame) even immediately (1 ms after drop, bypassing dwell).
  d = sm.onDirtyFrame(4001u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::DirtyFrame);
  sm.onSwitchApplied(120u, 4001u);

  // Re-drop 120 -> 60 -> 30, then 1-frame snap back on touch (input).
  CHECK(sm.decide(5001u).targetHz == 60u);
  sm.onSwitchApplied(60u, 5001u);
  CHECK(sm.decide(8001u).targetHz == 30u);
  sm.onSwitchApplied(30u, 8001u);
  d = sm.onInputEvent(8002u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Input);
  sm.onSwitchApplied(120u, 8002u);

  // Re-drop 120 -> 60 -> 30, then 1-frame snap back on cursor move.
  CHECK(sm.decide(9002u).targetHz == 60u);
  sm.onSwitchApplied(60u, 9002u);
  CHECK(sm.decide(12002u).targetHz == 30u);
  sm.onSwitchApplied(30u, 12002u);
  d = sm.onCursorMove(12003u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Cursor);
  sm.onSwitchApplied(120u, 12003u);

  // Stepping sysctl 2 -> 1 while at 30 Hz raises back to 60 Hz; 1 -> 0 snaps back to 120 Hz.
  CHECK(sm.decide(13003u).targetHz == 60u);
  sm.onSwitchApplied(60u, 13003u);
  CHECK(sm.decide(16003u).targetHz == 30u);
  sm.onSwitchApplied(30u, 16003u);
  d = applySysctlMode(sm, kSysctl60, 0u, false, 16004u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
  sm.onSwitchApplied(60u, 16004u);
  d = applySysctlMode(sm, kSysctlOff, 0u, false, 16005u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u && d.reason == WakeReason::Disabled);
  sm.onSwitchApplied(120u, 16005u);

  // Coordination with native-gop-display-vrr-min-hz:
  //   vrrMinHz=60 clamps mode 2 to 60 Hz floor (no 30 Hz drop).
  d = applySysctlMode(sm, kSysctl30, 60u, false, 20000u);
  CHECK(sm.decide(21000u).targetHz == 60u);
  sm.onSwitchApplied(60u, 21000u);
  CHECK(sm.decide(30000u).action == Action::None && sm.currentHz() == 60u);
  //   vrrMinHz=30 allows mode 2 to drop to 30 Hz.
  d = applySysctlMode(sm, kSysctl30, 30u, false, 21000u);
  CHECK(sm.decide(24000u).targetHz == 30u);
  sm.onSwitchApplied(30u, 24000u);
  //   vrrMinHz=90 suppresses even 60 Hz drop (snaps back to 120 Hz).
  d = applySysctlMode(sm, kSysctl30, 90u, false, 24001u);
  CHECK(d.action == Action::SwitchNow && d.targetHz == 120u);
  sm.onSwitchApplied(120u, 24001u);
  CHECK(sm.decide(40000u).action == Action::None && sm.currentHz() == 120u);

  // HFP 144 Hz mode suppresses idle refresh completely (never writes 120-family VFP, even when disabled/suppressed/woken).
  sm.onSwitchApplied(144u, 40000u);
  d = applySysctlMode(sm, kSysctl30, 0u, true, 40000u);
  CHECK(d.action == Action::None && sm.state() == State::Disabled && sm.currentHz() == 144u);
  CHECK(sm.decide(50000u).action == Action::None && sm.currentHz() == 144u);
  CHECK(sm.setEnabled(false, 50001u).action == Action::None);
  CHECK(sm.setSuppressed(true, 50002u).action == Action::None);
  CHECK(sm.onDirtyFrame(50003u).action == Action::None);
  CHECK(sm.onInputEvent(50004u).action == Action::None);
  CHECK(sm.onCursorMove(50005u).action == Action::None);
  CHECK(sm.onSwitchFailed(50006u).action == Action::None);
}

// SM8635 DPU 10.0.1 (CSOT O81, INTF1 0x0ae36000 / INTF2 0x0ae37000):
// INTF_FRAME_LINE_COUNT_EN (+0x0a8) can read back 0/0 while FRAME_COUNT (+0x0ac) and LINE_COUNT (+0x0b0) advance.
struct MockIntfIo {
  uint64_t us = 0;
  bool countEnReadsZero = true;
  bool intf1Moves = true;
  bool intf2Moves = true;
  uint32_t countEnWrites[2] = {};
  uint32_t countEnReg[2] = {};
  uint32_t vtotal = pianodpu::slices::kVtotal120;
  uint32_t lineNs = pianodpu::slices::kLineNs;

  uint32_t frameAt(bool moves) const { return moves ? uint32_t((us * 1000ull) / (uint64_t(vtotal) * lineNs)) : 0u; }
  uint32_t lineAt(bool moves) const { return moves ? uint32_t(((us * 1000ull) / lineNs) % vtotal) : 0u; }

  uint32_t rd(uint64_t pa) const
  {
    for (unsigned i = 0; i < 2u; ++i) {
      if (pa == pianodpu::slices::intfReg(i + 1u, pianodpu::kIntfCountEn))
        return countEnReadsZero ? 0u : countEnReg[i];
      if (pa == pianodpu::slices::intfReg(i + 1u, pianodpu::kIntfFrameCount))
        return frameAt(i == 0u ? intf1Moves : intf2Moves);
      if (pa == pianodpu::slices::intfReg(i + 1u, pianodpu::kIntfLineCount))
        return lineAt(i == 0u ? intf1Moves : intf2Moves);
    }
    return 0u;
  }
  bool wr(uint64_t pa, uint32_t v)
  {
    for (unsigned i = 0; i < 2u; ++i) {
      if (pa == pianodpu::slices::intfReg(i + 1u, pianodpu::kIntfCountEn)) {
        ++countEnWrites[i];
        countEnReg[i] = v;
        return true;
      }
    }
    return false;
  }
  void delayUs(uint32_t d) { us += d; }
  void sleepMs(uint32_t ms) { us += uint64_t(ms) * 1000u; }
  uint64_t nowUs() const { return us; }
  uintptr_t irqOff() { return 0; }
  void irqRestore(uintptr_t) {}
};

void testIntfCounterOffsetsAndZeroCountEnReadback()
{
  // Verify SM8635 DPU 10.0.1 INTF bases against muyu-live-fdt.dtb (mdss_dsi0/1 mdp_intf_base).
  CHECK(pianodpu::slices::intfReg(1u, 0u) == 0x0ae36000ULL);
  CHECK(pianodpu::slices::intfReg(2u, 0u) == 0x0ae37000ULL);
  CHECK(pianodpu::kIntfCountEn == 0x0a8u);
  CHECK(pianodpu::kIntfFrameCount == 0x0acu);
  CHECK(pianodpu::kIntfLineCount == 0x0b0u);

  auto makePath = []() {
    pianodpu::slices::LivePath p;
    p.ok = true;
    for (unsigned i = 0; i < 2u; ++i) {
      p.link[i].countEn = 0u;
      p.link[i].htotal = pianodpu::kBoardLinkHtotal120;
      p.link[i].vtotal = pianodpu::slices::kVtotal120;
    }
    return p;
  };

  // Case 1: COUNT_EN reads back 0/0, but INTF1/INTF2 advance in lockstep (winZ19-16k-r2 CSOT O81).
  {
    MockIntfIo io;
    auto p = makePath();
    const auto ci = pianodpu::slices::initCounters(io, p);
    CHECK(!ci.enabled);             // COUNT_EN readback is 0/0 (legacy countersOn() failed here!)
    CHECK(ci.moving);               // Live motion verified -> idle_refresh works!
    CHECK(ci.countEn[0] == 0u && ci.countEn[1] == 0u);
    CHECK(io.countEnWrites[0] == 1u && io.countEnWrites[1] == 1u);
    CHECK(ci.lineMoved[0] && ci.lineMoved[1]);
    CHECK(ci.frameDelta[0] >= 2 && ci.frameDelta[1] >= 2);
  }

  // Case 2: Both counters genuinely stuck at 0/0 -> fail closed!
  {
    MockIntfIo io;
    io.intf1Moves = false;
    io.intf2Moves = false;
    auto p = makePath();
    const auto ci = pianodpu::slices::initCounters(io, p);
    CHECK(!ci.enabled && !ci.moving);
  }

  // Case 3: Only INTF1 moves, INTF2 stuck -> fail closed (lockstep required)!
  {
    MockIntfIo io;
    io.intf2Moves = false;
    auto p = makePath();
    const auto ci = pianodpu::slices::initCounters(io, p);
    CHECK(!ci.moving);
  }

  // Case 4: winZ19-16k-r2 profile (vrr-min-hz=24, machdep.piano_dpu_idle_refresh=1) enables 120 <-> 60 only.
  {
    StateMachine sm;
    sm.reset(0u);
    auto d = applySysctlMode(sm, kSysctl60, 24u, false, 0u);
    CHECK(d.action == Action::None && sm.state() == State::Active120);
    d = sm.decide(1000u);
    CHECK(d.action == Action::SwitchNow && d.targetHz == 60u);
    sm.onSwitchApplied(60u, 1000u);
    CHECK(sm.decide(10000u).action == Action::None && sm.currentHz() == 60u);
  }
}

}  // namespace

int main() {
  testPanelModeTable();
  testDefaultOff();
  testDrop120To60AndInstantWake();
  testOptional30HzAndPowerModeHints();
  testFaultLatchDisableAndSuppression();
  testDwellWhenBypassDisabledAndCursorOptOut();
  testSysctlModesVrrCoordinationAndOneFrameSnap();
  testIntfCounterOffsetsAndZeroCountEnReadback();
  if (gFailures) {
    fprintf(stderr, "FAILED: %d check(s)\n", gFailures);
    return 1;
  }
  printf("DpuIdleRefresh host unit tests: ALL PASSED\n");
  return 0;
}
