// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable 2.4 GHz Wi-Fi/AWDL & Bluetooth LE scan coexistence helper for Sm8750Bluetooth (WCN7850).
// Adapted from UniXNU/QcaBluetooth PR #7 (upstream commit 7489751: src/qbt_core.c & tests/coex_test.c).
//
// When 2.4 GHz Wi-Fi/AWDL coexistence is active:
// - Caps LE scan window to 10 ms (16 * 0.625 ms); preserves nonzero HCI minimum 4 (2.5 ms).
// - Enforces <= 10% passive duty cycle (interval >= 10 * window) and <= 20% active duty
//   cycle (interval >= 5 * window), for both legacy HCI_LE_Set_Scan_Parameters (0x200B)
//   and extended HCI_LE_Set_Extended_Scan_Parameters (0x2041, 1M and Coded PHYs).
// - Caches the host's last unclamped H4 command so clearing coexistence restores the exact
//   original parameters and swallows the single synthetic Command Complete event.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace sm8750bt {

inline constexpr uint16_t kHciOpLeSetScanParams = 0x200bu;
inline constexpr uint16_t kHciOpLeSetExtScanParams = 0x2041u;
inline constexpr uint16_t kCoexMaxScanWindowSlots = 16u;    // 10 ms in 0.625 ms units
inline constexpr uint16_t kCoexMinScanWindowSlots = 4u;     // 2.5 ms in 0.625 ms units
inline constexpr uint16_t kCoexLegacyMaxInterval = 0x4000u; // 10.24 s
inline constexpr uint16_t kCoexExtMaxInterval = 0xffffu;    // 40.96 s
inline constexpr size_t kCoexSavedCmdMax = 32u;             // H4 type + 2B op + 1B plen + <= 13B payload

// Clamp one (scan_type, interval_le, window_le) tuple in place.
// Returns true iff either interval or window was modified.
inline bool coexClampLeScanEntry(uint8_t scanType, uint8_t *intervalLe, uint8_t *windowLe, uint16_t maxInterval)
{
  if (!intervalLe || !windowLe) return false;
  const uint16_t origInt = uint16_t(intervalLe[0] | (uint16_t(intervalLe[1]) << 8));
  const uint16_t origWin = uint16_t(windowLe[0] | (uint16_t(windowLe[1]) << 8));
  uint16_t win = origWin;
  uint16_t ivl = origInt;

  if (win > kCoexMaxScanWindowSlots) win = kCoexMaxScanWindowSlots;
  if (win > 0u && win < kCoexMinScanWindowSlots) win = kCoexMinScanWindowSlots;

  uint32_t minIvl = (scanType == 0u) ? (uint32_t(win) * 10u) : (uint32_t(win) * 5u);
  if (minIvl > maxInterval) minIvl = maxInterval;
  if (ivl < minIvl) ivl = uint16_t(minIvl);
  if (win > ivl) win = ivl;

  if (ivl == origInt && win == origWin) return false;
  intervalLe[0] = uint8_t(ivl & 0xffu);
  intervalLe[1] = uint8_t(ivl >> 8);
  windowLe[0] = uint8_t(win & 0xffu);
  windowLe[1] = uint8_t(win >> 8);
  return true;
}

// Clamp an H4-stripped HCI command [op_lo, op_hi, plen, params...] in place when coexActive is true.
// Handles legacy 0x200B and extended 0x2041 (1M=0x01 and Coded=0x04 PHYs).
// Unknown PHY bits or malformed lengths are ignored safely and return false.
inline bool coexClampLeScanCmd(uint8_t *cmd, size_t len, bool coexActive)
{
  if (!coexActive || !cmd || len < 3u) return false;
  const uint16_t op = uint16_t(cmd[0] | (uint16_t(cmd[1]) << 8));
  const uint8_t plen = cmd[2];
  if (len != size_t(plen) + 3u) return false;

  if (op == kHciOpLeSetScanParams) {
    // type(1), interval(2), window(2), own(1), filter(1)
    if (plen != 7u) return false;
    return coexClampLeScanEntry(cmd[3], cmd + 4, cmd + 6, kCoexLegacyMaxInterval);
  }
  if (op == kHciOpLeSetExtScanParams) {
    // own(1), filter(1), phys(1), then 5 B per PHY bit (0x01=1M, 0x04=Coded)
    if (plen < 3u) return false;
    const uint8_t phys = cmd[5];
    if ((phys & ~0x05u) != 0u) return false;
    const unsigned count = ((phys & 0x01u) ? 1u : 0u) + ((phys & 0x04u) ? 1u : 0u);
    if (plen != 3u + count * 5u) return false;
    bool changed = false;
    size_t off = 6u;
    for (unsigned i = 0; i < count; ++i, off += 5u) {
      if (coexClampLeScanEntry(cmd[off], cmd + off + 1u, cmd + off + 3u, kCoexExtMaxInterval)) {
        changed = true;
      }
    }
    return changed;
  }
  return false;
}

// Tracks the host's last unclamped LE scan command and coordinates synthetic clamp/restore
// updates with single Command Complete/Status event swallowing.
struct BtCoexState {
  bool wifiCoex = false;
  bool updatePending = false;
  uint16_t swallowOpcode = 0;
  uint8_t savedCmd[kCoexSavedCmdMax] = {};  // includes H4 indicator byte 0x01
  size_t savedLen = 0;
  uint32_t clamps = 0;
  uint32_t restores = 0;

  void setWifiCoex(bool active)
  {
    if (wifiCoex == active) return;
    wifiCoex = active;
    if (savedLen >= 4u) updatePending = true;
  }

  // Filter one complete outgoing H4 packet [type, payload...] in place before UART TX.
  // Returns true iff the command was clamped.
  bool filterHostTx(uint8_t *h4, size_t len)
  {
    if (!h4 || len < 4u || h4[0] != 0x01u) return false;
    const uint16_t op = uint16_t(h4[1] | (uint16_t(h4[2]) << 8));
    if (op != kHciOpLeSetScanParams && op != kHciOpLeSetExtScanParams) return false;
    if (len <= sizeof(savedCmd)) {
      memcpy(savedCmd, h4, len);
      savedLen = len;
    }
    // Host issued a fresh explicit scan command, superseding any queued synthetic update.
    updatePending = false;
    if (wifiCoex && coexClampLeScanCmd(h4 + 1, len - 1u, true)) {
      ++clamps;
      return true;
    }
    return false;
  }

  // Build the pending synthetic H4 command after a coex state toggle (clamp or restore).
  // Returns the number of bytes written to out (0 if no update needed or already compliant).
  size_t buildPendingUpdate(uint8_t *out, size_t cap)
  {
    if (!updatePending || savedLen < 4u || !out || cap < savedLen || swallowOpcode != 0u) return 0u;
    updatePending = false;
    memcpy(out, savedCmd, savedLen);
    const uint16_t op = uint16_t(out[1] | (uint16_t(out[2]) << 8));
    if (wifiCoex) {
      if (!coexClampLeScanCmd(out + 1, savedLen - 1u, true)) return 0u;
      ++clamps;
    } else {
      ++restores;
    }
    swallowOpcode = op;
    return savedLen;
  }

  // Returns true iff an incoming HCI event (without H4 indicator, starting at event code)
  // is the synthetic Command Complete (0x0e) or Command Status (0x0f) to swallow.
  bool shouldSwallowEvent(const uint8_t *ev, size_t len)
  {
    if (swallowOpcode == 0u || !ev || len < 5u) return false;
    if (ev[0] != 0x0eu && !(ev[0] == 0x0fu && len >= 6u)) return false;
    const size_t at = (ev[0] == 0x0eu) ? 3u : 4u;
    const uint16_t op = uint16_t(ev[at] | (uint16_t(ev[at + 1u]) << 8));
    if (op != swallowOpcode) return false;
    swallowOpcode = 0u;
    return true;
  }

  void reset()
  {
    wifiCoex = false;
    updatePending = false;
    swallowOpcode = 0u;
    savedLen = 0u;
    memset(savedCmd, 0, sizeof(savedCmd));
  }
};

}  // namespace sm8750bt
