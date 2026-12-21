// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable policy, ABI, and validation contract for MuyuDevProxy.
// Zero IOKit/kernel dependencies so the exact same rules compile into the kext
// and into ASan/UBSan host unit tests.
#ifndef MUYU_DEVPROXY_POLICY_H
#define MUYU_DEVPROXY_POLICY_H

#include <stddef.h>
#include <stdint.h>
#if defined(KERNEL)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#include <string.h>
#endif

namespace muyu::devproxy {

constexpr uint32_t kAbiVersion = 1u;
constexpr uint32_t kMaxAllowRanges = 256u;
constexpr uint32_t kMaxDenyRanges = 64u;
constexpr uint32_t kMaxRpmhRanges = 16u;
constexpr uint32_t kMaxSpmiWindows = 4u;
constexpr uint32_t kMaxRangeName = 48u;
constexpr uint32_t kSpmiMaxSid = 15u;
constexpr uint32_t kSpmiMaxPeriph = 0xffu;
constexpr uint32_t kSpmiMaxBytes = 8u;
constexpr uint32_t kSpmiRegSpace = 0x100u;

// External method selectors for MuyuDevProxyUserClient.
enum Selector : uint32_t {
  kSelGetInfo = 0,
  kSelGetRange = 1,
  kSelMmioRead = 2,
  kSelMmioWrite = 3,
  kSelSpmiRead = 4,
  kSelRpmhRead = 5,
  kSelGetAuditStats = 6,
  kSelCount = 7,
};

// Range table kinds (used by kSelGetRange and policy checks).
enum RangeKind : uint32_t {
  kRangeAllowMmio = 0,
  kRangeDenyDram = 1,
  kRangeRpmh = 2,
  kRangeSpmi = 3,
};

// Per-range flags.
enum RangeFlags : uint32_t {
  kFlagNone = 0u,
  kFlagReadOnly = 1u << 0,
  kFlagReservedMem = 1u << 1,
  kFlagSystemDram = 1u << 2,
  kFlagRpmhTcs = 1u << 3,
  kFlagRpmhCmdDb = 1u << 4,
  kFlagSpmiCore = 1u << 5,
  kFlagSpmiCnfg = 1u << 6,
  kFlagSpmiObsv = 1u << 7,
};

// Activation source bits reported by kSelGetInfo.
enum GateSource : uint32_t {
  kGateNone = 0u,
  kGateConfig = 1u << 0,     // Misc.Debug.DevProxy=true (MuyuConfig::get when wired)
  kGateBootArg = 1u << 1,    // muyu-devproxy=1 or Misc.Debug.DevProxy=true boot-arg
  kGateAdtProp = 1u << 2,    // /chosen devproxy=1 ADT property
};

enum class Status : int32_t {
  Ok = 0,
  Disabled = 1,
  PermissionDenied = 2,
  InvalidArg = 3,
  BadWidth = 4,
  Unaligned = 5,
  Overflow = 6,
  DramExcluded = 7,
  OutOfRange = 8,
  ReadOnly = 9,
  NotSupported = 10,
  IoError = 11,
  Timeout = 12,
};

inline const char *statusName(Status s)
{
  switch (s) {
    case Status::Ok: return "ok";
    case Status::Disabled: return "disabled";
    case Status::PermissionDenied: return "permission-denied";
    case Status::InvalidArg: return "invalid-arg";
    case Status::BadWidth: return "bad-width";
    case Status::Unaligned: return "unaligned";
    case Status::Overflow: return "overflow";
    case Status::DramExcluded: return "dram-excluded";
    case Status::OutOfRange: return "out-of-range";
    case Status::ReadOnly: return "read-only";
    case Status::NotSupported: return "not-supported";
    case Status::IoError: return "io-error";
    case Status::Timeout: return "timeout";
  }
  return "unknown";
}

struct Range {
  uint64_t base = 0;
  uint64_t size = 0;
  uint32_t flags = kFlagNone;
  uint32_t reserved = 0;
  char name[kMaxRangeName] = {};
};

struct InfoOut {
  uint32_t abiVersion = kAbiVersion;
  uint32_t gateSources = kGateNone;
  uint32_t allowCount = 0;
  uint32_t denyCount = 0;
  uint32_t rpmhCount = 0;
  uint32_t spmiCount = 0;
  uint32_t spmiReady = 0;
  uint32_t reserved = 0;
};

struct RangeOut {
  uint32_t kind = 0;
  uint32_t flags = 0;
  uint64_t base = 0;
  uint64_t size = 0;
  char name[kMaxRangeName] = {};
};

struct MmioReq {
  uint64_t addr = 0;
  uint64_t value = 0;
  uint32_t width = 0;
  uint32_t reserved = 0;
};

struct MmioResp {
  int32_t status = 0;
  uint32_t reserved = 0;
  uint64_t value = 0;
};

struct SpmiReadReq {
  uint32_t slaveId = 0;
  uint32_t periph = 0;
  uint32_t reg = 0;
  uint32_t byteCount = 0;
};

struct SpmiReadResp {
  int32_t status = 0;
  uint32_t spmiStatus = 0;
  uint8_t data[kSpmiMaxBytes] = {};
};

struct RpmhReadReq {
  uint64_t addr = 0;
  uint32_t width = 0;
  uint32_t reserved = 0;
};

struct RpmhReadResp {
  int32_t status = 0;
  uint32_t reserved = 0;
  uint64_t value = 0;
};

struct AuditStats {
  uint64_t mmioReads = 0;
  uint64_t mmioWrites = 0;
  uint64_t spmiReads = 0;
  uint64_t rpmhReads = 0;
  uint64_t deniedCount = 0;
};

struct AuditEntry {
  uint64_t addr = 0;
  uint64_t value = 0;
  uint32_t width = 0;
  uint32_t pid = 0;
  uint32_t uid = 0;
  int32_t status = 0;
  const char *op = "mmio-write";
};

inline void copyName(char dst[kMaxRangeName], const char *src)
{
  if (!dst) return;
  dst[0] = '\0';
  if (!src) return;
  size_t i = 0;
  while (i + 1u < kMaxRangeName && src[i] != '\0') {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = '\0';
}

inline bool isValidWidth(uint32_t width)
{
  return width == 1u || width == 2u || width == 4u || width == 8u;
}

// Overflow-safe check that `addr + size` does not wrap past UINT64_MAX.
// Guarantees `addr + size >= addr` in 64-bit arithmetic (strict fail-closed).
inline bool rangeFits64(uint64_t addr, uint64_t size)
{
  return size <= (UINT64_MAX - addr);
}

// Overflow-safe half-open interval overlap: [aBase, aBase+aSize) vs [bBase, bBase+bSize).
// Returns true if either interval is invalid/overflowing (fail-closed) when non-empty.
inline bool rangesOverlap(uint64_t aBase, uint64_t aSize, uint64_t bBase, uint64_t bSize)
{
  if (aSize == 0u || bSize == 0u) return false;
  if (!rangeFits64(aBase, aSize) || !rangeFits64(bBase, bSize)) return true;
  const uint64_t aLast = aBase + (aSize - 1u);
  const uint64_t bLast = bBase + (bSize - 1u);
  return aBase <= bLast && bBase <= aLast;
}

// Overflow-safe half-open containment: [addr, addr+size) subset of [base, base+containerSize).
inline bool isRangeContained(uint64_t addr, uint64_t size, uint64_t base, uint64_t containerSize)
{
  if (size == 0u || containerSize == 0u) return false;
  if (!rangeFits64(addr, size) || !rangeFits64(base, containerSize)) return false;
  if (addr < base || size > containerSize) return false;
  return (addr - base) <= (containerSize - size);
}

// Compute activation gate bitmask.
// Enables ONLY when at least one explicit devproxy flag is true.
inline uint32_t evaluateGateSources(bool configEnabled,
                                    uint32_t bootArgAlias,
                                    bool bootArgConfigTrue,
                                    bool adtPropEnabled)
{
  uint32_t mask = kGateNone;
  if (configEnabled) mask |= kGateConfig;
  if (bootArgAlias != 0u || bootArgConfigTrue) mask |= kGateBootArg;
  if (adtPropEnabled) mask |= kGateAdtProp;
  return mask;
}

inline bool isEnabled(uint32_t gateSources)
{
  return gateSources != kGateNone;
}

// Helper for case-insensitive ASCII check of boolean strings ("1", "true", "yes", "on").
inline bool isTrueString(const char *s, size_t maxLen = 32u)
{
  if (!s || maxLen == 0u) return false;
  auto lower = [](char c) -> char {
    return (c >= 'A' && c <= 'Z') ? char(c + ('a' - 'A')) : c;
  };
  auto eq = [&](const char *lit) -> bool {
    size_t i = 0;
    while (i < maxLen && lit[i] != '\0' && s[i] != '\0') {
      if (lower(s[i]) != lit[i]) return false;
      ++i;
    }
    return lit[i] == '\0' && (i == maxLen || s[i] == '\0');
  };
  return eq("1") || eq("true") || eq("yes") || eq("on");
}

inline Status checkPrivilege(bool hasAdminPrivilege)
{
  return hasAdminPrivilege ? Status::Ok : Status::PermissionDenied;
}

// Parse big-endian DT `reg` cell tuples into (base, size).
// Supports addrCells in {1, 2} and sizeCells in {1, 2}.
// Returns number of decoded pairs written (capped at maxOut).
inline size_t parseBigEndianRegCells(const uint8_t *bytes, size_t byteLen,
                                     uint32_t addrCells, uint32_t sizeCells,
                                     Range *out, size_t maxOut, const char *name)
{
  if (!bytes || !out || maxOut == 0u) return 0u;
  if ((addrCells != 1u && addrCells != 2u) || (sizeCells != 1u && sizeCells != 2u)) return 0u;
  const size_t tupleCells = size_t(addrCells) + size_t(sizeCells);
  const size_t tupleBytes = tupleCells * 4u;
  if (tupleBytes == 0u || byteLen < tupleBytes) return 0u;
  auto readU32BE = [bytes](size_t off) -> uint32_t {
    return (uint32_t(bytes[off]) << 24) |
           (uint32_t(bytes[off + 1u]) << 16) |
           (uint32_t(bytes[off + 2u]) << 8) |
           uint32_t(bytes[off + 3u]);
  };
  size_t count = 0u;
  for (size_t off = 0u; off + tupleBytes <= byteLen && count < maxOut; off += tupleBytes) {
    uint64_t base = 0u;
    uint64_t size = 0u;
    for (uint32_t i = 0u; i < addrCells; ++i) {
      base = (base << 32) | uint64_t(readU32BE(off + size_t(i) * 4u));
    }
    const size_t sizeOff = off + size_t(addrCells) * 4u;
    for (uint32_t i = 0u; i < sizeCells; ++i) {
      size = (size << 32) | uint64_t(readU32BE(sizeOff + size_t(i) * 4u));
    }
    if (size == 0u || !rangeFits64(base, size)) continue;
    Range r{};
    r.base = base;
    r.size = size;
    copyName(r.name, name);
    out[count++] = r;
  }
  return count;
}

class Policy {
 public:
  uint32_t gateSources = kGateNone;
  Range allow[kMaxAllowRanges] = {};
  uint32_t allowCount = 0;
  Range deny[kMaxDenyRanges] = {};
  uint32_t denyCount = 0;
  Range rpmh[kMaxRpmhRanges] = {};
  uint32_t rpmhCount = 0;
  Range spmi[kMaxSpmiWindows] = {};
  uint32_t spmiCount = 0;
  bool spmiReady = false;

  void reset()
  {
    gateSources = kGateNone;
    allowCount = 0u;
    denyCount = 0u;
    rpmhCount = 0u;
    spmiCount = 0u;
    spmiReady = false;
  }

  bool addDeny(uint64_t base, uint64_t size, uint32_t flags, const char *name)
  {
    if (size == 0u || !rangeFits64(base, size) || denyCount >= kMaxDenyRanges) return false;
    Range &r = deny[denyCount++];
    r.base = base;
    r.size = size;
    r.flags = flags;
    r.reserved = 0u;
    copyName(r.name, name);
    return true;
  }

  bool addAllow(uint64_t base, uint64_t size, uint32_t flags, const char *name)
  {
    if (size == 0u || !rangeFits64(base, size) || allowCount >= kMaxAllowRanges) return false;
    Range &r = allow[allowCount++];
    r.base = base;
    r.size = size;
    r.flags = flags;
    r.reserved = 0u;
    copyName(r.name, name);
    return true;
  }

  bool addRpmh(uint64_t base, uint64_t size, uint32_t flags, const char *name)
  {
    if (size == 0u || !rangeFits64(base, size) || rpmhCount >= kMaxRpmhRanges) return false;
    Range &r = rpmh[rpmhCount++];
    r.base = base;
    r.size = size;
    r.flags = flags | kFlagReadOnly;
    r.reserved = 0u;
    copyName(r.name, name);
    return true;
  }

  bool addSpmiWindow(uint64_t base, uint64_t size, uint32_t flags, const char *name)
  {
    if (size == 0u || !rangeFits64(base, size) || spmiCount >= kMaxSpmiWindows) return false;
    Range &r = spmi[spmiCount++];
    r.base = base;
    r.size = size;
    r.flags = flags | kFlagReadOnly;
    r.reserved = 0u;
    copyName(r.name, name);
    return true;
  }

  bool overlapsDeny(uint64_t addr, uint64_t size) const
  {
    for (uint32_t i = 0u; i < denyCount; ++i) {
      if (rangesOverlap(addr, size, deny[i].base, deny[i].size)) return true;
    }
    return false;
  }

  Status validateMmio(uint64_t addr, uint32_t width, bool isWrite, const Range **matched = nullptr) const
  {
    if (matched) *matched = nullptr;
    if (!isEnabled(gateSources)) return Status::Disabled;
    if (!isValidWidth(width)) return Status::BadWidth;
    if ((addr & uint64_t(width - 1u)) != 0u) return Status::Unaligned;
    if (!rangeFits64(addr, uint64_t(width))) return Status::Overflow;
    // Fail-closed: DRAM / system memory / reserved-memory exclusions ALWAYS win.
    if (overlapsDeny(addr, uint64_t(width))) return Status::DramExcluded;
    for (uint32_t i = 0u; i < allowCount; ++i) {
      if (isRangeContained(addr, uint64_t(width), allow[i].base, allow[i].size)) {
        if (isWrite && (allow[i].flags & kFlagReadOnly)) return Status::ReadOnly;
        if (matched) *matched = &allow[i];
        return Status::Ok;
      }
    }
    return Status::OutOfRange;
  }

  Status validateSpmiRead(uint32_t slaveId, uint32_t periph, uint32_t reg, uint32_t byteCount) const
  {
    if (!isEnabled(gateSources)) return Status::Disabled;
    if (!spmiReady || spmiCount == 0u) return Status::NotSupported;
    if (slaveId > kSpmiMaxSid || periph > kSpmiMaxPeriph) return Status::InvalidArg;
    if (byteCount == 0u || byteCount > kSpmiMaxBytes) return Status::InvalidArg;
    if (reg >= kSpmiRegSpace || byteCount > (kSpmiRegSpace - reg)) return Status::OutOfRange;
    // Verify none of the configured SPMI windows overlap excluded DRAM.
    for (uint32_t i = 0u; i < spmiCount; ++i) {
      if (overlapsDeny(spmi[i].base, spmi[i].size)) return Status::DramExcluded;
    }
    return Status::Ok;
  }

  Status validateRpmhRead(uint64_t addr, uint32_t width, bool isWrite, const Range **matched = nullptr) const
  {
    if (matched) *matched = nullptr;
    if (!isEnabled(gateSources)) return Status::Disabled;
    if (isWrite) return Status::ReadOnly;
    if (!isValidWidth(width)) return Status::BadWidth;
    if ((addr & uint64_t(width - 1u)) != 0u) return Status::Unaligned;
    if (!rangeFits64(addr, uint64_t(width))) return Status::Overflow;
    for (uint32_t i = 0u; i < rpmhCount; ++i) {
      const Range &r = rpmh[i];
      if (!isRangeContained(addr, uint64_t(width), r.base, r.size)) continue;
      // TCS register blocks are strictly 32-bit word accesses and must never overlap DRAM/reserved-memory.
      if (r.flags & kFlagRpmhTcs) {
        if (overlapsDeny(addr, uint64_t(width))) return Status::DramExcluded;
        if (width != 4u) return Status::BadWidth;
        if (matched) *matched = &r;
        return Status::Ok;
      }
      // AOP cmd-db is a dedicated read-only reserved-memory region explicitly declared in DT.
      // It is ONLY permitted through kSelRpmhRead (never via general MMIO R/W).
      if (r.flags & kFlagRpmhCmdDb) {
        if (matched) *matched = &r;
        return Status::Ok;
      }
      if (overlapsDeny(addr, uint64_t(width))) return Status::DramExcluded;
      if (matched) *matched = &r;
      return Status::Ok;
    }
    if (overlapsDeny(addr, uint64_t(width))) return Status::DramExcluded;
    return Status::OutOfRange;
  }

  bool getRange(uint32_t kind, uint32_t index, RangeOut *out) const
  {
    if (!out) return false;
    const Range *arr = nullptr;
    uint32_t count = 0u;
    switch (kind) {
      case kRangeAllowMmio: arr = allow; count = allowCount; break;
      case kRangeDenyDram: arr = deny; count = denyCount; break;
      case kRangeRpmh: arr = rpmh; count = rpmhCount; break;
      case kRangeSpmi: arr = spmi; count = spmiCount; break;
      default: return false;
    }
    if (index >= count) return false;
    out->kind = kind;
    out->flags = arr[index].flags;
    out->base = arr[index].base;
    out->size = arr[index].size;
    copyName(out->name, arr[index].name);
    return true;
  }
};

inline int formatAuditLog(const AuditEntry &entry, char *out, size_t outSize)
{
  if (!out || outSize == 0u) return 0;
  return snprintf(
      out, outSize,
      "AUDIT op=%s pid=%u uid=%u addr=0x%016llx width=%u value=0x%016llx status=%s(%d)",
      entry.op ? entry.op : "unknown",
      entry.pid,
      entry.uid,
      static_cast<unsigned long long>(entry.addr),
      entry.width,
      static_cast<unsigned long long>(entry.value),
      statusName(static_cast<Status>(entry.status)),
      entry.status);
}

}  // namespace muyu::devproxy

#endif  // MUYU_DEVPROXY_POLICY_H
