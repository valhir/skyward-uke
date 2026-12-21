// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for drivers/soc/display/PianoDpu/DpuIdleRefresh.h (S1 default-OFF idle refresh).

#include <stdint.h>
#include <stdio.h>

#include "../DpuIdleRefresh.h"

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

}  // namespace

int main() {
  testPanelModeTable();
  testDefaultOff();
  testDrop120To60AndInstantWake();
  testOptional30HzAndPowerModeHints();
  testFaultLatchDisableAndSuppression();
  testDwellWhenBypassDisabledAndCursorOptOut();
  if (gFailures) {
    fprintf(stderr, "FAILED: %d check(s)\n", gFailures);
    return 1;
  }
  printf("DpuIdleRefresh host unit tests: ALL PASSED\n");
  return 0;
}
