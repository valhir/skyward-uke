// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for DpuWimgCache.h (per-surface WIMG cache, rotating cursor spot-check, fail-safe latch).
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
  std::vector<uint64_t> ptes2(kPages);
  std::vector<unsigned> attrs2(kPages, kWc);
  for (unsigned i = 0; i < kPages; ++i) ptes2[i] = 0x20000000ull + uint64_t(i) * 4096ull;

  int cookieA = 1, cookieB = 2, cookieC = 3;

  unsigned attrReads = 0;
  std::vector<uint64_t> visitedPages;
  auto pageAt = [&](unsigned i) { return ptes[i]; };
  auto attrAt = [&](uint64_t pa, unsigned &out) {
    ++attrReads;
    visitedPages.push_back(pa);
    for (unsigned i = 0; i < ptes.size(); ++i) {
      if (ptes[i] == pa) {
        out = attrs[i];
        return true;
      }
    }
    return false;
  };
  auto pageAt2 = [&](unsigned i) { return ptes2[i]; };
  auto attrAt2 = [&](uint64_t pa, unsigned &out) {
    ++attrReads;
    for (unsigned i = 0; i < ptes2.size(); ++i) {
      if (ptes2[i] == pa) {
        out = attrs2[i];
        return true;
      }
    }
    return false;
  };

  uint64_t hash1 = WimgCache::hashPages(ptes.data(), kPages);
  uint64_t hash2 = WimgCache::hashPages(ptes2.data(), kPages);
  CHECK(hash1 != 0 && hash2 != 0 && hash1 != hash2);

  // 1. Disabled (default): every flip reads all pages and never populates cache.
  WimgCache off;
  attrReads = 0;
  CleanPages r = off.lookupOrScan(false, &cookieA, ptes.data(), kPages, hash1, false, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && r.wc == kPages && attrReads == kPages);
  attrReads = 0;
  r = off.lookupOrScan(false, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  CHECK(off.stats().hits == 0 && off.stats().fullScans == 2);

  // 2. Unverified backing (verifiedBacking == false) MUST NEVER write to cache.
  WimgCache cache;
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, false, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  // First verified flip MUST miss and perform a full scan (then populate cache).
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  CHECK(cache.stats().hits == 0 && cache.stats().misses == 1 && cache.stats().fullScans == 2);
  // Next verified flip hits and checks default spot_k = 4 pages.
  attrReads = 0;
  visitedPages.clear();
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == WimgCache::kDefaultSpotK);
  CHECK(cache.stats().hits == 1 && cache.stats().spotChecks == 4 && cache.stats().spotMismatches == 0);

  // Verify rotating cursor covers all 16 pages in ceil(16 / 4) = 4 flips.
  std::vector<bool> seen(kPages, false);
  for (uint64_t pa : visitedPages) {
    for (unsigned i = 0; i < kPages; ++i)
      if (ptes[i] == pa) seen[i] = true;
  }
  for (unsigned flip = 0; flip < 3; ++flip) {
    attrReads = 0;
    visitedPages.clear();
    r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
    CHECK(r.allWriteCombined() && attrReads == WimgCache::kDefaultSpotK);
    for (uint64_t pa : visitedPages) {
      for (unsigned i = 0; i < kPages; ++i)
        if (ptes[i] == pa) seen[i] = true;
    }
  }
  for (unsigned i = 0; i < kPages; ++i) CHECK(seen[i]);

  // 3. Remap triggers SMMU generation increment and invalidates cached entries.
  const uint64_t genBeforeRemap = cache.smmuGeneration();
  cache.bumpSmmuGeneration(ptes.data());
  CHECK(cache.smmuGeneration() == genBeforeRemap + 1);
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  // Also changing a middle page PA changes full-list hash and forces miss even without generation bump.
  ptes[5] += 4096ull;
  const uint64_t remappedHash = WimgCache::hashPages(ptes.data(), kPages);
  CHECK(remappedHash != hash1);
  cache.bumpSmmuGeneration(ptes.data());
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, remappedHash, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  ptes[5] -= 4096ull;
  cache.bumpSmmuGeneration(ptes.data());

  // 4. Release + physical page reuse (new cookie OR reused cookie pointer + new generation/hash) does not falsely hit.
  // Populate cache for cookieA with original ptes.
  (void)cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == WimgCache::kDefaultSpotK);
  // Release cookieA, unmap/remap same physical pages into same ptes slot under cookieC.
  cache.invalidateCookie(&cookieA);
  cache.bumpSmmuGeneration(ptes.data());
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieC, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  // Release cookieC and simulate allocator reusing the same pointer &cookieC for a new mapping of same pages.
  cache.invalidateCookie(&cookieC);
  cache.bumpSmmuGeneration(ptes.data());
  attrReads = 0;
  r = cache.lookupOrScan(true, &cookieC, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);

  // 5. Middle page (non-first, non-last) WIMG change is deterministically caught within ceil(n / k) flips
  //    and triggers global fail-safe disable (clears all entries, including unrelated cookieB).
  WimgCache failSafe;
  failSafe.setSpotK(4);
  // Populate both cookieA (ptes) and cookieB (ptes2).
  (void)failSafe.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  (void)failSafe.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  // Confirm cookieB hits before mismatch.
  attrReads = 0;
  r = failSafe.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == 4);

  // Corrupt middle page 9 (neither 0 nor kPages-1) on ptes.
  attrs[9] = kWb;
  bool sawMismatch = false;
  unsigned mismatchStep = 0;
  const unsigned maxSteps = (kPages + failSafe.spotK() - 1) / failSafe.spotK();  // ceil(16 / 4) = 4
  for (unsigned step = 0; step < maxSteps; ++step) {
    bool mismatch = false;
    unsigned badIdx = 0;
    attrReads = 0;
    r = failSafe.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc,
                              &mismatch, &badIdx);
    if (mismatch) {
      sawMismatch = true;
      mismatchStep = step;
      CHECK(badIdx == 9);
      CHECK(!r.allWriteCombined() && r.other == 1 && r.wc == kPages - 1);
      CHECK(failSafe.latchedDisabled());
      break;
    }
  }
  CHECK(sawMismatch && mismatchStep < maxSteps);
  CHECK(failSafe.stats().spotMismatches == 1 && failSafe.stats().latchedDisables == 1);

  // Unrelated cookieB MUST also fall back to full scan because fail-safe globally latched off.
  attrReads = 0;
  r = failSafe.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);
  // Even restoring attrs[9] = kWc, latchedDisabled remains active and never caches again.
  attrs[9] = kWc;
  (void)failSafe.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  attrReads = 0;
  r = failSafe.lookupOrScan(true, &cookieA, ptes.data(), kPages, hash1, true, pageAt, attrAt, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);

  // 6. Toggle-all invalidation clears cached entries cleanly.
  WimgCache toggle;
  (void)toggle.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  toggle.invalidateAll();
  attrReads = 0;
  r = toggle.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  CHECK(r.allWriteCombined() && attrReads == kPages);

  // 7. Non-WC surface never gets cached as a fast-path hit.
  attrs2[3] = kWb;
  (void)toggle.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  attrReads = 0;
  r = toggle.lookupOrScan(true, &cookieB, ptes2.data(), kPages, hash2, true, pageAt2, attrAt2, kMask, kWc);
  CHECK(!r.allWriteCombined() && r.other == 1 && attrReads == kPages);

  std::printf("wimg_cache_host: PASS (%u checks)\n", gChecks);
  return 0;
}
