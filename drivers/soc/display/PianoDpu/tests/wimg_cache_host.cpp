// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for DpuWimgCache.h (per-surface WIMG cache + random 1-page spot check).
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "DpuWimgCache.h"

namespace {
unsigned gChecks = 0;
void check(bool ok, const char *expr, int line)
{
  ++gChecks;
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
  }
}
#define CHECK(x) check((x), #x, __LINE__)

constexpr unsigned kMask = 0x7u;
constexpr unsigned kWc = 0x2u;
constexpr unsigned kWb = 0x0u;
}  // namespace

int main()
{
  using pianodpu::flip::CleanPages;
  using pianodpu::flip::WimgCache;

  const unsigned kPages = 16;
  std::vector<uint64_t> ptes(kPages);
  std::vector<unsigned> attrs(kPages, kWc);
  for (unsigned i = 0; i < kPages; ++i) ptes[i] = 0x10000000ull + uint64_t(i) * 4096ull;
  int cookieA = 1, cookieB = 2;

  unsigned attrReads = 0;
  auto pageAt = [&](unsigned i) { return ptes[i]; };
  auto attrAt = [&](uint64_t pa, unsigned &out) {
    ++attrReads;
    for (unsigned i = 0; i < ptes.size(); ++i) {
      if (ptes[i] == pa) {
        out = attrs[i];
        return true;
      }
    }
    return false;
  };

  // 1. Disabled (default): every flip reads all pages.
  WimgCache off;
  attrReads = 0;
  CleanPages r = off.lookupOrScan(false, &cookieA, ptes.data(), kPages, false, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && r.wc == kPages && attrReads == kPages);
  attrReads = 0;
  r = off.lookupOrScan(false, &cookieA, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  CHECK(off.stats().hits == 0 && off.stats().fullScans == 2);

  // 2. Enabled: import (verifiedBacking=false) scans all pages; subsequent flips spot-check only 1 page.
  WimgCache cache;
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, false, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == 1);
  CHECK(cache.stats().hits == 1 && cache.stats().spotChecks == 1 && cache.stats().spotMismatches == 0);

  // 3. Release invalidation forces a full rescan on the next flip.
  cache.invalidateCookie(&cookieA);
  CHECK(cache.stats().invalidations == 1);
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  CHECK(cache.stats().misses == 1 && cache.stats().fullScans == 2);

  // 4. Remap invalidation (same ptes pointer, different cookie OR different PA/count).
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  ptes[kPages - 1] += 4096ull;
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  ptes[kPages - 1] -= 4096ull;

  // 5. Spot-check safety net: populate a valid WC entry, then corrupt one page and confirm
  //    spot-check catches it, counts mismatch, invalidates cache, and falls back to full scan.
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, false, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  bool sawMismatch = false;
  attrs[7] = kWb;
  for (unsigned step = 0; step < 256; ++step) {
    bool mismatch = false;
    unsigned spot = 0;
    attrReads = 0;
    r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc, &mismatch, &spot);
    if (mismatch) {
      sawMismatch = true;
      CHECK(spot == 7);
      CHECK(!r.allWriteCombined() && r.other == 1 && r.wc == kPages - 1);
      CHECK(attrReads == 1 + kPages);
      break;
    }
  }
  CHECK(sawMismatch);
  CHECK(cache.stats().spotMismatches == 1);

  // 6. Toggle-all invalidation clears cached entries cleanly.
  attrs[7] = kWc;
  (void)cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, false, pageAt, attrAt, kMask, kWc);
  cache.invalidateAll();
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);

  // 7. Non-WC surface never gets cached as a fast-path hit.
  attrs[3] = kWb;
  (void)cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, false, pageAt, attrAt, kMask, kWc);
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieB, ptes.data(), kPages, true, pageAt, attrAt, kMask, kWc);
  CHECK(!r.allWriteCombined() && r.other == 1 && attrReads == kPages);

  std::printf("wimg_cache_host: PASS (%u checks)\n", gChecks);
  return 0;
}
