// SPDX-License-Identifier: BSD-2-Clause-Patent
// Per-surface WIMG cache with 1-page random spot-check safety net for PianoDpu.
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
};

class WimgCache {
 public:
  static constexpr unsigned kMaxEntries = 8;

  struct Entry {
    bool valid = false;
    uint32_t generation = 0;
    const void *cookie = nullptr;
    const uint64_t *ptes = nullptr;
    unsigned count = 0;
    uint64_t firstPa = 0;
    uint64_t lastPa = 0;
    CleanPages result{};
  };

  struct Candidate {
    bool found = false;
    unsigned slot = 0;
    uint32_t generation = 0;
    unsigned spotIndex = 0;
    CleanPages result{};
  };

  static unsigned pickSpotIndex(uint64_t seq, unsigned count)
  {
    if (count <= 1) return 0;
    // SplitMix64 finalizer gives good uniform spread across pages on every flip.
    uint64_t x = seq + 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    x = x ^ (x >> 31);
    return unsigned(x % uint64_t(count));
  }

  Candidate find(const void *cookie, const uint64_t *ptes, unsigned count, uint64_t firstPa, uint64_t lastPa)
  {
    Candidate out{};
    if (!cookie || !ptes || !count) return out;
    for (unsigned i = 0; i < kMaxEntries; ++i) {
      const Entry &e = entries_[i];
      if (e.valid && e.ptes == ptes && e.cookie == cookie && e.count == count && e.firstPa == firstPa &&
          e.lastPa == lastPa && e.result.allWriteCombined()) {
        out.found = true;
        out.slot = i;
        out.generation = e.generation;
        out.spotIndex = pickSpotIndex(++spotSeq_, count);
        out.result = e.result;
        return out;
      }
    }
    return out;
  }

  void recordHit()
  {
    ++stats_.spotChecks;
    ++stats_.hits;
  }

  void recordMismatch(unsigned slot, uint32_t generation)
  {
    ++stats_.spotChecks;
    ++stats_.spotMismatches;
    if (slot < kMaxEntries && entries_[slot].valid && entries_[slot].generation == generation) {
      entries_[slot] = {};
      ++stats_.invalidations;
    }
  }

  void recordMiss() { ++stats_.misses; }

  void recordFullScan() { ++stats_.fullScans; }

  void store(const void *cookie, const uint64_t *ptes, unsigned count, uint64_t firstPa, uint64_t lastPa,
             const CleanPages &result)
  {
    if (!cookie || !ptes || !count) return;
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
    entries_[target] = {true, nextGen, cookie, ptes, count, firstPa, lastPa, result};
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
  CleanPages lookupOrScan(bool enabled, const void *cookie, const uint64_t *ptes, unsigned count, bool verifiedBacking,
                          Page page, Attribute attribute, unsigned mask, unsigned writeCombined,
                          bool *mismatchOut = nullptr, unsigned *spotIndexOut = nullptr)
  {
    if (mismatchOut) *mismatchOut = false;
    if (spotIndexOut) *spotIndexOut = 0;
    const uint64_t firstPa = count ? page(0) : 0;
    const uint64_t lastPa = count ? page(count - 1) : 0;
    if (enabled && verifiedBacking && cookie && ptes && count) {
      const Candidate c = find(cookie, ptes, count, firstPa, lastPa);
      if (c.found) {
        unsigned attr = 0;
        const bool ok = attribute(page(c.spotIndex), attr) && (attr & mask) == writeCombined;
        if (spotIndexOut) *spotIndexOut = c.spotIndex;
        if (ok) {
          recordHit();
          return c.result;
        }
        if (mismatchOut) *mismatchOut = true;
        recordMismatch(c.slot, c.generation);
      } else {
        recordMiss();
      }
    }
    recordFullScan();
    const CleanPages scanned = cachePages(count, page, attribute, mask, writeCombined);
    if (enabled && cookie && ptes && count && scanned.allWriteCombined()) {
      store(cookie, ptes, count, firstPa, lastPa, scanned);
    } else if (enabled && ptes && !scanned.allWriteCombined()) {
      // Clear any stale entry for this slot if the surface is no longer uniformly WC.
      for (unsigned i = 0; i < kMaxEntries; ++i) {
        if (entries_[i].valid && entries_[i].ptes == ptes) {
          entries_[i] = {};
          ++stats_.invalidations;
        }
      }
    }
    return scanned;
  }

 private:
  Entry entries_[kMaxEntries]{};
  WimgCacheStats stats_{};
  uint64_t spotSeq_ = 0;
  uint32_t generation_ = 0;
  unsigned nextEvict_ = 0;
};

}  // namespace flip
}  // namespace pianodpu
