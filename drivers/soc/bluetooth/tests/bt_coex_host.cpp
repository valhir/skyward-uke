// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for BtCoex.h (ported from QcaBluetooth@7489751 tests/coex_test.c).
#include "BtCoex.h"
#include <cstdio>
#include <cstring>

using namespace sm8750bt;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++gChecks;                                                               \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
      ++gFailures;                                                           \
    }                                                                        \
  } while (0)

static uint16_t rd16(const uint8_t *p)
{
  return uint16_t(p[0] | (uint16_t(p[1]) << 8));
}

static void testLegacy200b()
{
  // Active: interval=48 (30 ms), window=48 (30 ms, 100%) -> window=16 (10 ms), interval=80 (50 ms, 20%).
  uint8_t active[10] = {0x0b, 0x20, 0x07, 0x01, 0x30, 0x00, 0x30, 0x00, 0x01, 0x00};
  CHECK(!coexClampLeScanCmd(active, sizeof(active), false));
  CHECK(coexClampLeScanCmd(active, sizeof(active), true));
  CHECK(rd16(active + 4) == 80u);
  CHECK(rd16(active + 6) == 16u);
  CHECK(!coexClampLeScanCmd(active, sizeof(active), true));

  // Passive: interval=64 (40 ms), window=32 (20 ms, 50%) -> window=16, interval=160 (100 ms, 10%).
  uint8_t passive[10] = {0x0b, 0x20, 0x07, 0x00, 0x40, 0x00, 0x20, 0x00, 0x00, 0x00};
  CHECK(coexClampLeScanCmd(passive, sizeof(passive), true));
  CHECK(rd16(passive + 4) == 160u);
  CHECK(rd16(passive + 6) == 16u);

  // Tiny nonzero window=1 is raised to HCI minimum 4 (2.5 ms).
  uint8_t tiny[10] = {0x0b, 0x20, 0x07, 0x01, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00};
  CHECK(coexClampLeScanCmd(tiny, sizeof(tiny), true));
  CHECK(rd16(tiny + 6) == 4u);
  CHECK(rd16(tiny + 4) == 20u);

  // Malformed length ignored safely.
  uint8_t bad[9] = {0x0b, 0x20, 0x06, 0x01, 0x30, 0x00, 0x30, 0x00, 0x01};
  CHECK(!coexClampLeScanCmd(bad, sizeof(bad), true));
}

static void testExtended2041()
{
  // Both 1M active and Coded passive PHYs.
  uint8_t ext[16] = {
      0x41, 0x20, 13,
      0x01, 0x00, 0x05,              // own=random, filter=0, phys=1M|Coded
      0x01, 0x20, 0x00, 0x20, 0x00,  // 1M: active, interval=32, window=32
      0x00, 0x50, 0x00, 0x30, 0x00,  // Coded: passive, interval=80, window=48
  };
  CHECK(coexClampLeScanCmd(ext, sizeof(ext), true));
  CHECK(rd16(ext + 7) == 80u && rd16(ext + 9) == 16u);
  CHECK(rd16(ext + 12) == 160u && rd16(ext + 14) == 16u);

  // Already compliant passive scan untouched.
  uint8_t ok[11] = {0x41, 0x20, 8, 0x01, 0x00, 0x01, 0x00, 200, 0, 10, 0};
  CHECK(!coexClampLeScanCmd(ok, sizeof(ok), true));

  // Unknown PHY bit ignored safely.
  uint8_t rfu[11] = {0x41, 0x20, 8, 0x01, 0x00, 0x02, 0x01, 0x10, 0x00, 0x10, 0x00};
  CHECK(!coexClampLeScanCmd(rfu, sizeof(rfu), true));
}

static void testStateCacheRestoreAndSwallow()
{
  BtCoexState s;
  s.setWifiCoex(true);

  const uint8_t orig[12] = {
      0x01, 0x41, 0x20, 0x08,        // H4 cmd 0x2041 plen=8
      0x01, 0x00, 0x01,              // 1M PHY
      0x01, 0x30, 0x00, 0x30, 0x00,  // active, interval=48, window=48
  };
  uint8_t tx[12];
  std::memcpy(tx, orig, sizeof(orig));
  CHECK(s.filterHostTx(tx, sizeof(tx)));
  CHECK(rd16(tx + 8) == 80u && rd16(tx + 10) == 16u);
  CHECK(s.clamps == 1u && s.restores == 0u);

  // Clear coex -> emits exact unclamped original command.
  s.setWifiCoex(false);
  uint8_t pending[kCoexSavedCmdMax] = {};
  CHECK(s.buildPendingUpdate(pending, sizeof(pending)) == sizeof(orig));
  CHECK(std::memcmp(pending, orig, sizeof(orig)) == 0);
  CHECK(s.restores == 1u);

  // First Command Complete for 0x2041 is swallowed; second passes through.
  const uint8_t ccEv[6] = {0x0e, 0x04, 0x01, 0x41, 0x20, 0x00};
  CHECK(s.shouldSwallowEvent(ccEv, sizeof(ccEv)));
  CHECK(!s.shouldSwallowEvent(ccEv, sizeof(ccEv)));

  // Re-enable coex -> re-applies clamped 0x2041.
  s.setWifiCoex(true);
  CHECK(s.buildPendingUpdate(pending, sizeof(pending)) == sizeof(orig));
  CHECK(rd16(pending + 8) == 80u && rd16(pending + 10) == 16u);
  CHECK(s.clamps == 2u);
  // Command Status (0x0f) also matches and clears swallow state.
  const uint8_t csEv[6] = {0x0f, 0x04, 0x00, 0x01, 0x41, 0x20};
  CHECK(s.shouldSwallowEvent(csEv, sizeof(csEv)));

  // Non-command ACL frame passes untouched.
  uint8_t acl[9] = {0x02, 0x01, 0x20, 0x04, 0x00, 0xde, 0xad, 0xbe, 0xef};
  CHECK(!s.filterHostTx(acl, sizeof(acl)));
}

int main()
{
  testLegacy200b();
  testExtended2041();
  testStateCacheRestoreAndSwallow();
  if (gFailures) {
    std::fprintf(stderr, "FAIL: bt_coex_host (%u/%u failed)\n", gFailures, gChecks);
    return 1;
  }
  std::printf("PASS: bt_coex_host (%u checks)\n", gChecks);
  return 0;
}
