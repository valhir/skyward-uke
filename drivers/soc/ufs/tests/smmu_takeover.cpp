// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for warm-reboot SMMU bank relocation in drivers/soc/ufs/SmmuTakeover.h
// (ported from UniXNU/ShengUfs PR #18 2fe240c, huanmeng).
#include <array>
#include <cassert>
#include <cstdint>

#include "SmmuTakeover.h"

int main ()
{
  constexpr unsigned kBanks = 70;
  constexpr unsigned kPages = 128;
  std::array<uint32_t, ((kPages + kBanks) * 4096) / 4> r {};

  auto reset = [&] () {
    r.fill (0);
    r[0x20 / 4] = (1U << 30) | 128U;  // IDR0: S1TS, 128 SMRGs
    r[0x24 / 4] = (6U << 28) | kBanks;  // IDR1: 128 global pages, 70 banks
    r[0x28 / 4] = (1U << 12) | 0x111U;  // IDR2: PTFSv8_4k, 36-bit IAS/OAS/UBS
  };
  auto leave = [&] (unsigned group, unsigned stream, unsigned bank, uint32_t sctlr, uint32_t cbar = 0x10000U) {
    r[(0x800 + 4 * group) / 4] = 0x80000000U | stream;
    r[(0xc00 + 4 * group) / 4] = bank;
    r[(0x1000 + 4 * bank) / 4] = cbar;
    r[(0x1800 + 4 * bank) / 4] = 1U;
    r[(kPages + bank) * 4096 / 4] = sctlr;
  };
  auto rd = [&] (unsigned at) { return r.at (at / 4); };
  auto settles = [&] (unsigned group, unsigned bank, unsigned startFromTop = 1) {
    const UfsSmmuPlan m = planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, startFromTop);
    if (m.error || m.slot != group || m.bank != bank) return false;
    bool ordered = true;
    auto wr = [&] (unsigned at, uint32_t v) {
      // The stream reaches the bank only once the bank is a 64-bit bypass.
      if (at == 0xc00 + 4 * group) {
        ordered = rd (0x1800 + 4 * bank) == 1 && rd (0x1000 + 4 * bank) == 0x10000 && rd ((kPages + bank) * 4096) == 0;
      }
      r.at (at / 4) = v;
    };
    const char *e = prepareUfsContext (m, rd, wr);
    if (!e) e = attachUfsStream (m, kUfsStream, rd, wr);
    return !e && ordered && rd (0x800 + 4 * group) == (0x80000000U | kUfsStream) &&
           rd (0xc00 + 4 * group) == bank && rd ((kPages + bank) * 4096) == 0;
  };

  // Top bank left by an earlier run that searched from the top: moves stream 0x60 to dedicated bank 68, leaves 69 alone.
  reset ();
  leave (5, kUfsStream, 69, 0);
  assert (settles (5, 68, 1));
  assert (rd ((kPages + 69) * 4096) == 0 && rd (0x1000 + 4 * 69) == 0x10000);

  // Shared with another stream on top bank: stream 0x60 moves, other stream stays untouched.
  reset ();
  leave (5, kUfsStream, 69, 0);
  leave (6, 0x1c00, 69, 0);
  assert (settles (5, 68, 1));
  assert (rd (0xc00 + 4 * 6) == 69);

  // Our own bank with stage-1 coherent DMA (CBAR=0x1f300, SCTLR=0x67) still on after warm reboot: reset cleanly.
  reset ();
  leave (5, kUfsStream, 68, 0x67, kSmmuCbarS1Coherent);
  assert (settles (5, 68, 1));

  // Same with startFromTop=0 (muyu default): top bank 69 left active with coherent CBAR while lower 7 banks busy -> resets 69.
  reset ();
  leave (5, kUfsStream, 69, 0x67, kSmmuCbarS1Coherent);
  for (unsigned k = 0; k < 7; ++k) leave (10 + k, 0x100 + k, 68 - k, 1);
  assert (settles (5, 69, 0));

  // Lower managed bank of ours with stage-1 still on: reset to dedicated bank.
  reset ();
  leave (5, kUfsStream, 66, 0x61);
  assert (settles (5, 68, 1));

  // Dedicated bank taken by another stream: falls through to next bank down.
  reset ();
  leave (5, kUfsStream, 69, 0);
  leave (6, 0x61, 68, 0);
  assert (settles (5, 67, 1));

  // Clean bypass on dedicated bank: reused in place without moving.
  reset ();
  leave (5, kUfsStream, 68, 0);
  assert (planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, 1).reuse);

  // Still refused: bank outside managed range (firmware / other OS), masked SMR, duplicate SMR.
  reset ();
  leave (5, kUfsStream, 1, 0);
  assert (planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, 1).error != nullptr);
  reset ();
  leave (5, kUfsStream, 69, 0);
  r[(0x800 + 4 * 5) / 4] |= 1U << 16;
  assert (planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, 1).error != nullptr);
  reset ();
  leave (5, kUfsStream, 69, 0);
  leave (6, kUfsStream, 69, 0);
  assert (planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, 1).error != nullptr);

  // Active stage-1 banks owned by other streams are never reset.
  reset ();
  leave (5, kUfsStream, 69, 0);
  for (unsigned k = 0; k < 8; ++k) leave (10 + k, 0x100 + k, 68 - k, 1);
  assert (planUfsSmmu (kUfsStream, 0x8cb5e9000ULL, 0x22000, rd, 1).error != nullptr);
  for (unsigned k = 0; k < 8; ++k) assert (rd ((kPages + 68 - k) * 4096) == 1);

  return 0;
}
