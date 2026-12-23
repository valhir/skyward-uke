// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for RootPower.h suspend/resume IRQ gating, abort-path rollback,
// and unclocked MMIO entry guards (hostInterrupt / native_ufs_dme_get).
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "UfsReset.h"

namespace {

using IOReturn = int;
using IOLock = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnError = -1;
constexpr uint32_t kUfsIrqUtrcs = 0x1U;
constexpr uint32_t kUfsHibern8Status = 0x60U;
constexpr uint32_t kUfsFatalStatus = 0x71880U;

enum class Event : uint8_t {
  IrqDisable,
  IrqEnable,
  GateClocks,
  RestoreClocks,
  LinkRestore,
  ColdRebuild,
  DmeHibern8Enter,
  DmeHibern8Exit,
  Nop,
  Panic,
};

struct MockState {
  std::vector<Event> events;
  uint32_t regs[0x100 / 4] = {};
  uint64_t nowUs = 1000;
  bool clocksUp = true;
  bool gdscCollapsed = false;
  bool phyResetPending = false;
  bool lastColdPhy = false;
  bool failIrqDisable = false;
  bool failIrqEnable = false;
  bool failGateClocks = false;
  bool gateFailLeavesClocksDown = false;
  bool failRestoreClocks = false;
  bool failHibern8Enter = false;
  bool failSync = false;
  bool failDrain = false;
  bool hcRetained = true;
  bool panicked = false;
  bool held = false;
  bool qosPaused = false;
  bool ah8Monitored = false;
  bool ah8Enabled = false;
  int storeModeVal = 2;
  uint32_t txFsm = 2;  // 2 = active, 1 = HIBERN8
  uint32_t ahitReadbackOverride = 0xffffffffU;
  unsigned mmioReadsWhileUnclocked = 0;
  unsigned mmioWritesWhileUnclocked = 0;
  std::string lastPanic;

  void reset () { *this = MockState {}; }
};

MockState gMock;

struct MockSlot {
  unsigned index = 0;
};
struct MockSlotPool {
  bool idle = true;
  bool isIdle () const { return idle; }
};
struct MockHost {
  bool ready = true;
  bool poisoned = false;
  uintptr_t hc = 1;
  IOLock *lock = nullptr;
};

MockHost gHost;
MockSlotPool gSlotPool;
IOLock *gSlotLock = nullptr;
void *gSlotWaitHead = nullptr;
bool gHostHeld = false;
bool gHostPanic = false;
uint64_t gHoldWaits = 0;
uint64_t gStoreRegionBlocks = 1024;

uint64_t mach_absolute_time () { return gMock.nowUs; }
uint64_t hostPowerMicros (uint64_t ticks) { return ticks; }
void IOSleep (uint32_t ms) { gMock.nowUs += uint64_t (ms) * 1000ULL; }
void IOLockLock (IOLock *) {}
void IOLockUnlock (IOLock *) {}
void IOLockWakeup (IOLock *, void *, bool) {}

void hostPowerLog (const char *, ...) {}
void hostPowerPanic (const char *text)
{
  gMock.panicked = true;
  gMock.lastPanic = text ? text : "";
  gMock.events.push_back (Event::Panic);
}

uint32_t read32 (uintptr_t, unsigned offset)
{
  if (!gMock.clocksUp) ++gMock.mmioReadsWhileUnclocked;
  assert (offset < sizeof (gMock.regs));
  return gMock.regs[offset >> 2];
}
void hostWrite (unsigned offset, uint32_t value)
{
  if (!gMock.clocksUp) ++gMock.mmioWritesWhileUnclocked;
  assert (offset < sizeof (gMock.regs));
  if (offset == 0x20) {
    gMock.regs[offset >> 2] &= ~value;  // W1C
    return;
  }
  if (offset == 0x18 && gMock.ahitReadbackOverride != 0xffffffffU) {
    gMock.regs[offset >> 2] = gMock.ahitReadbackOverride;
    return;
  }
  gMock.regs[offset >> 2] = value;
}

uint32_t hostOutstandingMask () { return gSlotPool.idle ? 0U : 1U; }
uint32_t hostFatalStatusMask () { return kUfsFatalStatus; }
int storeMode () { return gMock.storeModeVal; }
MockSlot ufsSlot (unsigned i) { return { i }; }
IOReturn hostSyncOn (MockSlot) { return gMock.failSync ? kIOReturnError : kIOReturnSuccess; }
void hostCpuQosQuiesce () { gMock.qosPaused = true; }
void hostCpuQosResume () { gMock.qosPaused = false; }
void hostAsyncDisarmTimeout () {}
bool hostAsyncRecovering () { return false; }
bool hostAsyncPoisoned () { return false; }
bool hostAh8MonitorEnabled () { return gMock.ah8Monitored; }
void hostAutoHibern8Notify (bool on) { gMock.ah8Enabled = on; }

bool hostLinkCommand (uint32_t cmd, uint32_t arg1, const char **why)
{
  assert (gMock.clocksUp);
  if (cmd == 0x01 && arg1 == 0x00410000U) {
    gMock.regs[0x9c >> 2] = gMock.txFsm;
    return true;
  }
  if (cmd == 0x17) {
    gMock.events.push_back (Event::DmeHibern8Enter);
    if (gMock.failHibern8Enter) {
      if (why) *why = "simulated DME_HIBERNATE_ENTER failure";
      return false;
    }
    gMock.txFsm = 1;
    return true;
  }
  if (cmd == 0x18) {
    gMock.events.push_back (Event::DmeHibern8Exit);
    gMock.txFsm = 2;
    return true;
  }
  if (why) *why = "unexpected UIC cmd";
  return false;
}

IOReturn hostNop ()
{
  assert (gMock.clocksUp);
  gMock.events.push_back (Event::Nop);
  return kIOReturnSuccess;
}

bool hostPowerSetIrqEnabled (bool on)
{
  gMock.events.push_back (on ? Event::IrqEnable : Event::IrqDisable);
  if (!on && gMock.failIrqDisable) return false;
  if (on && gMock.failIrqEnable) return false;
  return true;
}

bool hostPowerGateClocks (const char **why, uint32_t *gatedCount)
{
  gMock.events.push_back (Event::GateClocks);
  if (gMock.failGateClocks) {
    if (why) *why = "simulated clock gate failure";
    gMock.clocksUp = !gMock.gateFailLeavesClocksDown;
    *gatedCount = 0;
    return false;
  }
  gMock.clocksUp = false;
  *gatedCount = 9;
  return true;
}

bool hostPowerRestoreClocks (const char **why)
{
  gMock.events.push_back (Event::RestoreClocks);
  if (gMock.failRestoreClocks) {
    if (why) *why = "simulated clock restore failure";
    return false;
  }
  gMock.clocksUp = true;
  if (!gMock.hcRetained) {
    gMock.regs[0x34 >> 2] = 0;
  }
  return true;
}

bool hostPowerClocksUp () { return gMock.clocksUp; }
bool hostPowerGdscCollapsed () { return gMock.gdscCollapsed; }
bool hostPowerPhyResetPending () { return gMock.phyResetPending; }
void hostPowerClearPhyReset () { gMock.phyResetPending = false; }

bool hostColdRebuild (const char *, bool coldPhy, unsigned *attempts)
{
  assert (gMock.clocksUp);
  gMock.lastColdPhy = coldPhy;
  gMock.events.push_back (Event::ColdRebuild);
  gMock.txFsm = 2;
  gMock.regs[0x34 >> 2] = 1;
  if (attempts) *attempts = 1;
  return true;
}

#include "RootPower.h"

void initHealthyController ()
{
  gMock.reset ();
  gHost = MockHost {};
  gSlotPool = MockSlotPool {};
  gHostHeld = false;
  gHostPanic = false;
  gHoldWaits = 0;
  gPower = UfsPowerStatus {};
  gPanicClockBlocked = false;
  gPowerIrqActive = 0;
  gPowerVeto = nullptr;
  gMock.regs[0x34 >> 2] = 1U;           // HCE
  gMock.regs[0x50 >> 2] = 0x10000000U;  // UTRLBA
  gMock.regs[0x54 >> 2] = 0U;           // UTRLBAU
  gMock.regs[0x60 >> 2] = 1U;           // UTRLRSR
}

int indexOf (Event e, size_t start = 0)
{
  for (size_t i = start; i < gMock.events.size (); ++i) {
    if (gMock.events[i] == e) return static_cast<int> (i);
  }
  return -1;
}

// 1. Suspend disables IRQ strictly before gating clocks; resume restores clocks and link before enabling IRQ.
void testSuspendResumeIrqOrdering ()
{
  initHealthyController ();
  assert (hostSuspend ());
  assert (gPower.state == UfsPower::Suspended);
  assert (gPower.irqDisabled);
  assert (gPanicClockBlocked);
  assert (!gMock.clocksUp);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);

  const int idxEnter = indexOf (Event::DmeHibern8Enter);
  const int idxDis = indexOf (Event::IrqDisable);
  const int idxGate = indexOf (Event::GateClocks);
  assert (idxEnter >= 0 && idxDis > idxEnter && idxGate > idxDis);

  // While suspended, interrupt entry guard and MMIO guard must both reject access.
  assert (!hostPowerClocksUp ());
  assert (!hostPowerCanTouchMmio ());
  assert (!hostPowerInterruptEnter ());
  assert (hostPowerIrqActiveZero ());

  gMock.events.clear ();
  assert (hostResume ());
  assert (gPower.state == UfsPower::On);
  assert (!gPower.irqDisabled);
  assert (!gPanicClockBlocked);
  assert (gMock.clocksUp);
  assert (!gHostHeld);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);

  const int idxRestore = indexOf (Event::RestoreClocks);
  const int idxExit = indexOf (Event::DmeHibern8Exit);
  const int idxNop = indexOf (Event::Nop);
  const int idxEn = indexOf (Event::IrqEnable);
  assert (idxRestore >= 0 && idxExit > idxRestore && idxNop > idxExit && idxEn > idxNop);
}

// 2. Cold rebuild resume path (lost HC sentinel) still keeps IRQ masked through rebuild, then enables after.
void testColdRebuildResumeEnablesIrqLast ()
{
  initHealthyController ();
  gMock.gdscCollapsed = true;
  assert (hostSuspend ());
  gMock.events.clear ();
  gMock.hcRetained = false;

  assert (hostResume ());
  assert (gPower.state == UfsPower::On);
  assert (!gPower.irqDisabled);
  assert (!gPanicClockBlocked);
  const int idxRestore = indexOf (Event::RestoreClocks);
  const int idxCold = indexOf (Event::ColdRebuild);
  const int idxEn = indexOf (Event::IrqEnable);
  assert (idxRestore >= 0 && idxCold > idxRestore && idxEn > idxCold);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);
}

// 3. Abort when hostPowerGateClocks() fails with clocks still up: IRQ must be re-enabled and link restored.
void testGateFailureRollbackReenablesIrq ()
{
  initHealthyController ();
  gMock.failGateClocks = true;
  gMock.gateFailLeavesClocksDown = false;

  assert (!hostSuspend ());
  assert (gPower.state == UfsPower::On);
  assert (!gPower.irqDisabled);
  assert (!gPanicClockBlocked);
  assert (!gHostHeld);
  assert (!gMock.panicked);

  const int idxDis = indexOf (Event::IrqDisable);
  const int idxGate = indexOf (Event::GateClocks);
  const int idxExit = indexOf (Event::DmeHibern8Exit);
  const int idxNop = indexOf (Event::Nop);
  const int idxEn = indexOf (Event::IrqEnable);
  assert (idxDis >= 0 && idxGate > idxDis && idxExit > idxGate && idxNop > idxExit && idxEn > idxNop);
}

// 4. Abort when hostPowerSetIrqEnabled(false) fails: clocks must NEVER be gated, IRQ restored defensively.
void testIrqDisableFailureSkipsClockGate ()
{
  initHealthyController ();
  gMock.failIrqDisable = true;

  assert (!hostSuspend ());
  assert (gPower.state == UfsPower::On);
  assert (!gPower.irqDisabled);
  assert (!gPanicClockBlocked);
  assert (!gHostHeld);
  assert (gMock.clocksUp);
  assert (indexOf (Event::GateClocks) < 0);
  assert (indexOf (Event::IrqEnable) >= 0);
  assert (indexOf (Event::DmeHibern8Exit) >= 0);
}

// 5. Unrecoverable clock rollback failure panics with IRQ left masked (no unclocked IRQ SError).
void testGateRollbackDownPanicsWithIrqMasked ()
{
  initHealthyController ();
  gMock.failGateClocks = true;
  gMock.gateFailLeavesClocksDown = true;

  assert (!hostSuspend ());
  assert (gMock.panicked);
  assert (gPower.state == UfsPower::Failed);
  assert (gPower.irqDisabled);
  assert (indexOf (Event::IrqEnable) < 0);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);
}

// 6. Early aborts (veto, sync failure, Hibern8 enter failure) never leave IRQ masked or clock block armed.
void testEarlyAbortsNeverMaskIrq ()
{
  // Veto
  initHealthyController ();
  gPowerVeto = "Data store not synced";
  assert (!hostSuspend ());
  assert (indexOf (Event::IrqDisable) < 0);
  assert (!gPower.irqDisabled && !gPanicClockBlocked && !gHostHeld);

  // Sync failure
  initHealthyController ();
  gMock.failSync = true;
  assert (!hostSuspend ());
  assert (indexOf (Event::IrqDisable) < 0);
  assert (!gPower.irqDisabled && !gPanicClockBlocked && !gHostHeld);

  // Hibern8 enter failure
  initHealthyController ();
  gMock.failHibern8Enter = true;
  assert (!hostSuspend ());
  assert (indexOf (Event::IrqDisable) < 0);
  assert (!gPower.irqDisabled && !gPanicClockBlocked && !gHostHeld);
}

// 7. Unclocked guards matching NativeUfs.cpp hostInterrupt() and native_ufs_dme_get().
static unsigned gMockIrqDispatches = 0;
void mockHostInterrupt ()
{
  if (!hostPowerClocksUp ()) return;
  if (!hostPowerInterruptEnter ()) return;
  ++gMockIrqDispatches;
  hostPowerInterruptLeave ();
}
int mockDmeGet (uint32_t attribute, uint32_t selector, uint32_t *value)
{
  (void) attribute;
  (void) selector;
  if (!gHost.ready || !value || gHostPanic || !hostPowerClocksUp ()) return 0;
  if (!hostPowerCanTouchMmio ()) return 0;
  *value = read32 (gHost.hc, 0x9c);
  return 1;
}

void testUnclockedEarlyReturns ()
{
  initHealthyController ();
  gMockIrqDispatches = 0;
  uint32_t v = 0x1234U;

  // Clocked & unblocked: both proceed.
  mockHostInterrupt ();
  assert (gMockIrqDispatches == 1);
  assert (mockDmeGet (0x41, 0, &v) == 1);

  // Clocks down: both return early with zero MMIO reads/writes.
  gMock.clocksUp = false;
  mockHostInterrupt ();
  assert (gMockIrqDispatches == 1);
  assert (mockDmeGet (0x41, 0, &v) == 0);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);

  // Clocks up, but gPanicClockBlocked armed (race window between IRQ mask and clock gate): both return early.
  gMock.clocksUp = true;
  gPanicClockBlocked = true;
  mockHostInterrupt ();
  assert (gMockIrqDispatches == 1);
  assert (mockDmeGet (0x41, 0, &v) == 0);
  assert (gMock.mmioReadsWhileUnclocked == 0);
  assert (gMock.mmioWritesWhileUnclocked == 0);
}

// 8. When phyResetPending is true after clock restore (e.g. mem_phy collapsed or START_CONTROL=0),
//    resume skips DME_HIBERNATE_EXIT even if HC registers look retained, runs cold PHY rebuild
//    with coldPhy=true, and clears phyResetPending once cold rebuild succeeds.
void testPhyResetPendingSkipsLinkUpAndClearsAfterColdRebuild ()
{
  initHealthyController ();
  gMock.gdscCollapsed = false;
  gMock.hcRetained = true;
  assert (hostSuspend ());
  gMock.events.clear ();
  gMock.phyResetPending = true;

  assert (hostResume ());
  assert (gPower.state == UfsPower::On);
  assert (!gMock.phyResetPending);
  assert (gMock.lastColdPhy);
  assert (indexOf (Event::DmeHibern8Exit) < 0);
  const int idxRestore = indexOf (Event::RestoreClocks);
  const int idxCold = indexOf (Event::ColdRebuild);
  const int idxEn = indexOf (Event::IrqEnable);
  assert (idxRestore >= 0 && idxCold > idxRestore && idxEn > idxCold);
}

}  // namespace

int main ()
{
  testSuspendResumeIrqOrdering ();
  testColdRebuildResumeEnablesIrqLast ();
  testGateFailureRollbackReenablesIrq ();
  testIrqDisableFailureSkipsClockGate ();
  testGateRollbackDownPanicsWithIrqMasked ();
  testEarlyAbortsNeverMaskIrq ();
  testUnclockedEarlyReturns ();
  testPhyResetPendingSkipsLinkUpAndClearsAfterColdRebuild ();
  std::puts ("power_suspend: PASS (8 tests)");
  return 0;
}
