// SPDX-License-Identifier: BSD-2-Clause-Patent
// Per-surface WIMG cache with deterministic rotating spot-check fail-safe for PianoDpu.
// Pure C++ (no kernel headers) so host unit tests exercise the exact logic.
#pragma once

#include <stdint.h>
#include "DpuClean.h"

namespace pianodpu {
namespace flip {

struct WimgCacheStats {
  uint64_t hits = 0;
  uint64_t misses = 0;
  uint64_t fullScans = 0;
  uint64_t spotChecks = 0;
  uint64_t spotMismatches = 0;
  uint64_t invalidations = 0;
  uint64_t smmuGenerations = 0;
  uint64_t latchedDisables = 0;
};

class WimgCache {
 public:
  static constexpr unsigned kMaxEntries = 8;
  static constexpr unsigned kDefaultSpotK = 4;
  static constexpr unsigned kMaxSpotK = 256;
  static constexpr uint64_t kPageOutMask = 0x0000fffffffff000ull;

  struct Entry {
    bool valid = false;
    uint32_t generation = 0;
    uint64_t smmuGeneration = 0;
    uint64_t pagesHash = 0;
    const void *cookie = nullptr;
    const uint64_t *ptes = nullptr;
    unsigned count = 0;
    unsigned spotCursor = 0;
    CleanPages result{};
  };

  struct Candidate {
    bool found = false;
    unsigned slot = 0;
    uint32_t generation = 0;
    unsigned spotStart = 0;
    unsigned spotCount = 0;
    CleanPages result{};
  };

  // Hash the full physical page list once at import/map time (never per-flip).
  static uint64_t hashPages(const uint64_t *pages, unsigned count)
  {
    if (!pages || !count) return 0;
    uint64_t h = 14695981039346656037ull ^ uint64_t(count);
    for (unsigned i = 0; i < count; ++i) {
      uint64_t v = (pages[i] & kPageOutMask) + 0x9e3779b97f4a7c15ull;
      v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
      v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
      v = v ^ (v >> 31);
      h ^= v;
      h *= 1099511628211ull;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h ? h : 1ull;
  }

  void setSpotK(unsigned k)
  {
    spotK_ = k < 1 ? 1 : (k > kMaxSpotK ? kMaxSpotK : k);
  }

  unsigned spotK() const { return spotK_; }

  bool latchedDisabled() const { return latchedDisabled_; }

  uint64_t smmuGeneration() const { return smmuGeneration_; }

  // Must be called on every SMMU map / unmap / remap / bank context transition.
  uint64_t bumpSmmuGeneration(const uint64_t *ptes = nullptr, bool clearAll = false)
  {
    ++smmuGeneration_;
    stats_.smmuGenerations = smmuGeneration_;
    if (clearAll) {
      invalidateAll();
    } else if (ptes) {
      invalidatePtes(ptes);
    }
    return smmuGeneration_;
  }

  Candidate find(const void *cookie, const uint64_t *ptes, unsigned count, uint64_t pagesHash)
  {
    Candidate out{};
    if (latchedDisabled_ || !cookie || !ptes || !count || !pagesHash) return out;
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      Entry &e = entries_[i];
      if (e.valid && e.ptes == ptes && e.cookie == cookie && e.count == count &&
          e.pagesHash == pagesHash && e.smmuGeneration == smmuGeneration_ && e.result.allWriteCombined()) {
        const unsigned k = spotK_ ? spotK_ : 1u;
        const unsigned checks = k < count ? k : count;
        const unsigned start = e.spotCursor % count;
        e.spotCursor = (start + checks) % count;
        out.found = true;
        out.slot = i;
        out.generation = e.generation;
        out.spotStart = start;
        out.spotCount = checks;
        out.result = e.result;
        return out;
      }
    }
    return out;
  }

  void recordHit(unsigned checkedPages = 1)
  {
    stats_.spotChecks += checkedPages;
    ++stats_.hits;
  }

  // Fail-safe: any single spot-check mismatch globally latches the cache off and clears all entries.
  void recordMismatch(unsigned checkedPages = 1)
  {
    stats_.spotChecks += checkedPages;
    ++stats_.spotMismatches;
    if (!latchedDisabled_) {
      latchedDisabled_ = true;
      ++stats_.latchedDisables;
    }
    invalidateAll();
  }

  void recordMiss() { ++stats_.misses; }

  void recordFullScan() { ++stats_.fullScans; }

  void store(const void *cookie, const uint64_t *ptes, unsigned count, uint64_t pagesHash,
             const CleanPages &result)
  {
    if (latchedDisabled_ || !cookie || !ptes || !count || !pagesHash || !result.allWriteCombined()) return;
    unsigned target = kMaxEntries;
    unsigned freeSlot = kMaxEntries;
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      if (entries_[i].valid && entries_[i].ptes == ptes) {
        target = i;
        break;
      }
      if (!entries_[i].valid && freeSlot == kMaxEntries) freeSlot = i;
    }
    if (target == kMaxEntries) {
      if (freeSlot != kMaxEntries) {
        target = freeSlot;
      } else {
        target = nextEvict_ % kMaxEntries;
        nextEvict_ = (target + 1) % kMaxEntries;
      }
    }
    const uint32_t nextGen = ++generation_;
    entries_[target] = {true, nextGen, smmuGeneration_, pagesHash, cookie, ptes, count, 0u, result};
  }

  void invalidateCookie(const void *cookie)
  {
    if (!cookie) return;
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      if (entries_[i].valid && entries_[i].cookie == cookie) {
        entries_[i] = {};
        ++stats_.invalidations;
      }
    }
  }

  void invalidatePtes(const uint64_t *ptes)
  {
    if (!ptes) return;
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      if (entries_[i].valid && entries_[i].ptes == ptes) {
        entries_[i] = {};
        ++stats_.invalidations;
      }
    }
  }

  void invalidateAll()
  {
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      if (entries_[i].valid) {
        entries_[i] = {};
        ++stats_.invalidations;
      }
    }
  }

  WimgCacheStats stats() const { return stats_; }

  template <class Page, class Attribute>
  CleanPages lookupOrScan(bool enabled, const void *cookie, const uint64_t *ptes, unsigned count,
                          uint64_t pagesHash, bool verifiedBacking, Page page, Attribute attribute,
                          unsigned mask, unsigned writeCombined, bool *mismatchOut = nullptr,
                          unsigned *mismatchIndexOut = nullptr)
  {
    if (mismatchOut) *mismatchOut = false;
    if (mismatchIndexOut) *mismatchIndexOut = 0;
    if (enabled && !latchedDisabled_ && verifiedBacking && cookie && ptes && count && pagesHash) {
      const Candidate c = find(cookie, ptes, count, pagesHash);
      if (c.found) {
        bool allOk = true;
        unsigned checked = 0;
        unsigned badIdx = 0;
        for (unsigned j = 0; j < c.spotCount; ++j) {
          const unsigned idx = (c.spotStart + j) % count;
          unsigned attr = 0;
          ++checked;
          if (!attribute(page(idx), attr) || (attr & mask) != writeCombined) {
            allOk = false;
            badIdx = idx;
            break;
          }
        }
        if (allOk) {
          recordHit(checked);
          return c.result;
        }
        if (mismatchOut) *mismatchOut = true;
        if (mismatchIndexOut) *mismatchIndexOut = badIdx;
        recordMismatch(checked);
      } else {
        recordMiss();
      }
    }
    recordFullScan();
    const CleanPages scanned = cachePages(count, page, attribute, mask, writeCombined);
    // Only cache verified backings (verifiedBacking == true).
    if (enabled && !latchedDisabled_ && verifiedBacking && cookie && ptes && count && pagesHash &&
        scanned.allWriteCombined()) {
      store(cookie, ptes, count, pagesHash, scanned);
    } else if (ptes && !scanned.allWriteCombined()) {
      // Clear any stale entry for this slot if the surface is no longer uniformly WC.
      invalidatePtes(ptes);
    }
    return scanned;
  }

 private:
  Entry entries_[kMaxEntries]{};
  WimgCacheStats stats_{};
  uint64_t smmuGeneration_ = 0;
  uint32_t generation_ = 0;
  unsigned spotK_ = kDefaultSpotK;
  unsigned nextEvict_ = 0;
  bool latchedDisabled_ = false;
};

}  // namespace flip
}  // namespace pianodpu
