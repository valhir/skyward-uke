// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for drivers/soc/ufs/UfsReset.h (resetAndRestore, snapshot, linkRestore).
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "UfsReset.h"

namespace {

struct FakeResetPort {
  std::map<unsigned, uint32_t> regs;
  std::map<uint16_t, uint32_t> localAttrs;
  std::map<uint16_t, uint32_t> peerAttrs;
  std::vector<uint32_t> uicLog;
  int failHceStopRemaining = 0;
  int failLinkStartupRemaining = 0;
  int failStartQueueRemaining = 0;
  int failNopRemaining = 0;
  uint32_t fDeviceInitPolls = 2;
  uint32_t bCurrentPowerMode = 0x11;
  int turFailuresBeforeGood = 1;
  unsigned failedCalls = 0;
  bool ssuSent = false;
  bool sawAdaptInitial = false;
  bool sawAdaptNo = false;
  uint32_t lastFailedStepIs = 0;
  std::string lastFailedStep;

  void seedDefault (uint32_t gear = 5)
  {
    regs[0x30] = 0x0f;  // DP + UTRLRDY + UTMRLRDY + UCRDY
    regs[0x34] = 1;
    for (unsigned i = 0; i < ufs_reset::kVendors; ++i) regs[ufs_reset::kVendor[i]] = 0x100 + i;
    for (unsigned i = 0; i < ufs_reset::kLocals; ++i) localAttrs[ufs_reset::kLocal[i].id] = 0x20 + i;
    localAttrs[ufs_reset::kAttrTxGear] = gear;
    localAttrs[ufs_reset::kAttrRxGear] = gear;
    localAttrs[ufs_reset::kAttrPwrMode] = 0x11;
    for (unsigned i = 0; i < ufs_reset::kPeers; ++i) peerAttrs[ufs_reset::kPeer[i]] = 0x40 + i;
  }

  uint32_t read32 (unsigned off) { return regs[off]; }
  void write32 (unsigned off, uint32_t v)
  {
    regs[off] = v;
    if (off == 0x34 && v == 0 && failHceStopRemaining <= 0) {
      // Simulate controller reset clearing vendor registers.
      for (unsigned i = 0; i < ufs_reset::kVendors; ++i) regs[ufs_reset::kVendor[i]] = 0;
    }
  }
  void delayUs (unsigned) {}
  void sleepMs (unsigned) {}
  bool waitRegister (unsigned off, uint32_t mask, uint32_t val, unsigned)
  {
    if (off == 0x34 && val == 0 && failHceStopRemaining > 0) {
      --failHceStopRemaining;
      return false;
    }
    return (regs[off] & mask) == val;
  }
  bool uic (uint32_t cmd, uint32_t arg1, uint32_t arg3, uint32_t *val, uint32_t follow, const char **why)
  {
    uicLog.push_back (cmd);
    const uint16_t attr = static_cast<uint16_t> (arg1 >> 16);
    if (cmd == 0x01) { if (val) *val = localAttrs[attr]; return true; }
    if (cmd == 0x03) { if (val) *val = peerAttrs[attr]; return true; }
    if (cmd == 0x02) {
      if (attr == ufs_reset::kAttrAdapt) {
        if (arg3 == 1) sawAdaptInitial = true;
        if (arg3 == 3) sawAdaptNo = true;
      }
      if (attr == ufs_reset::kAttrPwrMode) assert (follow == ufs_reset::kIsUpms);
      localAttrs[attr] = arg3;
      return true;
    }
    if (cmd == 0x04) { peerAttrs[attr] = arg3; return true; }
    if (cmd == 0x16) {
      if (failLinkStartupRemaining > 0) {
        --failLinkStartupRemaining;
        *why = "link startup failed";
        return false;
      }
      regs[0x30] |= 1;  // DP
      return true;
    }
    *why = "unexpected uic";
    return false;
  }
  bool startQueue (const char **why)
  {
    if (failStartQueueRemaining > 0) { --failStartQueueRemaining; *why = "queue"; return false; }
    return true;
  }
  bool nop (uint32_t)
  {
    if (failNopRemaining > 0) { --failNopRemaining; return false; }
    return true;
  }
  bool query (uint8_t opcode, uint8_t idn, uint32_t *val)
  {
    if (opcode == 0x06 && idn == 0x01) return true;
    if (opcode == 0x05 && idn == 0x01) {
      *val = fDeviceInitPolls ? (fDeviceInitPolls-- > 1 ? 1U : 0U) : 0U;
      return true;
    }
    if (opcode == 0x03 && idn == 0x02) { *val = bCurrentPowerMode; return true; }
    return false;
  }
  int scsi (uint8_t lun, const uint8_t *cdb, unsigned len, uint32_t *status)
  {
    *status = 0;
    if (lun == 0xd0 && len == 6 && cdb[0] == 0x1b) { ssuSent = true; bCurrentPowerMode = 0x11; return 0; }
    if (lun == 0 && len == 6 && cdb[0] == 0x00) {
      if (turFailuresBeforeGood > 0) { --turFailuresBeforeGood; *status = 2; return 1; }
      return 0;
    }
    return -1;
  }
  void failed (unsigned, const char *step, const char *) { ++failedCalls; lastFailedStep = step; }
};

void testHappyPathAndVendorRestore ()
{
  FakeResetPort port;
  port.seedDefault (5);  // HS-G5 -> expects PA_INITIAL_ADAPT (1)
  port.bCurrentPowerMode = 0x22;  // forces START STOP UNIT wake
  const ufs_reset::Snapshot snap = ufs_reset::take (port);
  assert (snap.taken);
  assert (snap.localOk == ((1U << ufs_reset::kLocals) - 1U));
  assert (snap.peerOk == ((1U << ufs_reset::kPeers) - 1U));

  const char *step = "", *why = "";
  bool stopped = false;
  unsigned attempts = 0;
  assert (ufs_reset::resetAndRestore (port, snap, &step, &why, &stopped, &attempts));
  assert (stopped && attempts == 1 && port.failedCalls == 0);
  assert (port.sawAdaptInitial && !port.sawAdaptNo);
  assert (port.ssuSent);
  for (unsigned i = 0; i < ufs_reset::kVendors; ++i) {
    assert (port.regs[ufs_reset::kVendor[i]] == snap.vendor[i]);
  }
}

void testLowGearUsesNoAdapt ()
{
  FakeResetPort port;
  port.seedDefault (3);  // HS-G3 -> expects PA_NO_ADAPT (3)
  const ufs_reset::Snapshot snap = ufs_reset::take (port);
  const char *step = "", *why = "";
  bool stopped = false;
  unsigned attempts = 0;
  assert (ufs_reset::resetAndRestore (port, snap, &step, &why, &stopped, &attempts));
  assert (port.sawAdaptNo && !port.sawAdaptInitial);
}

void testNoSnapshotFailsWithoutStopping ()
{
  FakeResetPort port;
  port.seedDefault ();
  ufs_reset::Snapshot empty;
  const char *step = "", *why = "";
  bool stopped = true;
  unsigned attempts = 0;
  assert (!ufs_reset::resetAndRestore (port, empty, &step, &why, &stopped, &attempts));
  assert (!stopped && attempts == ufs_reset::kHostResets);
}

void testRetrySucceedsAndExhaustionTracksStopped ()
{
  {
    FakeResetPort port;
    port.seedDefault ();
    const ufs_reset::Snapshot snap = ufs_reset::take (port);
    port.failStartQueueRemaining = 2;
    port.failLinkStartupRemaining = 1;
    port.failNopRemaining = 3;
    const char *step = "", *why = "";
    bool stopped = false;
    unsigned attempts = 0;
    assert (ufs_reset::resetAndRestore (port, snap, &step, &why, &stopped, &attempts));
    assert (stopped && attempts == 3 && port.failedCalls == 2);
  }
  {
    FakeResetPort port;
    port.seedDefault ();
    const ufs_reset::Snapshot snap = ufs_reset::take (port);
    port.failHceStopRemaining = ufs_reset::kHostResets;
    const char *step = "", *why = "";
    bool stopped = false;
    unsigned attempts = 0;
    assert (!ufs_reset::resetAndRestore (port, snap, &step, &why, &stopped, &attempts));
    assert (!stopped && attempts == ufs_reset::kHostResets && port.failedCalls == ufs_reset::kHostResets);
  }
}

void testLinkRestoreFallback ()
{
  struct FakeLink {
    bool up;
    unsigned recovers = 0;
    bool recoverOk = true;
    bool linkUp () { return up; }
    bool recover () { ++recovers; return recoverOk; }
  };
  FakeLink a { true };
  assert (ufs_reset::linkRestore (a) && a.recovers == 0);
  FakeLink b { false, 0, true };
  assert (ufs_reset::linkRestore (b) && b.recovers == 1);
  FakeLink c { false, 0, false };
  assert (!ufs_reset::linkRestore (c) && c.recovers == 1);
}

}  // namespace

int main ()
{
  testHappyPathAndVendorRestore ();
  testLowGearUsesNoAdapt ();
  testNoSnapshotFailsWithoutStopping ();
  testRetrySucceedsAndExhaustionTracksStopped ();
  testLinkRestoreFallback ();
  return 0;
}
