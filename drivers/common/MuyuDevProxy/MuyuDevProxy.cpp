// SPDX-License-Identifier: BSD-2-Clause-Patent
// MuyuDevProxy: gated, root-only development register proxy kext (Asahi m1n1 proxy concept).
//
// Activation gate (ALL must be false for default production safety):
//   - Misc.Debug.DevProxy=true (config hook placeholder until W6-2 wires MuyuConfig::get)
//   - boot-arg alias: muyu-devproxy=1  (or boot-arg Misc.Debug.DevProxy=true)
//   - ADT /chosen property: devproxy=1 (or devproxy=true / numeric non-zero)
//
// Security model:
//   - Root-only IOUserClient: IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator).
//   - MMIO read/write (8/16/32/64-bit): strictly inside DT-declared `reg` ranges,
//     EXCLUDING all DRAM / system memory / reserved-memory ranges.
//   - SPMI read: strictly read-only via observer channel and shared PianoSpmi lock.
//   - RPMh read: strictly read-only inside DT-declared RPMh TCS (32-bit, DRAM-excluded)
//     or dedicated AOP cmd-db region.
//   - Every MMIO write is audit-logged with caller pid, uid, address, width, value, and status.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <LogLine.h>
#include <PianoSpmi.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include "DevProxyPolicy.h"

namespace {

using namespace muyu::devproxy;

constexpr uint32_t kSpmiCoreApidMapOff = 0x2000u;
constexpr uint32_t kSpmiMaxApids = 1024u;
constexpr uint32_t kSpmiObsvStride = 0x20u;
constexpr uint32_t kMaxDtDepth = 8u;

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("MuyuDevProxy: ", fmt, ap);
  va_end(ap);
}

// Placeholder hook until W6-2 wires MuyuConfig::get("Misc.Debug.DevProxy").
bool readMuyuConfigEnabled()
{
  return false;
}

bool readAdtDevProxyFlag()
{
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  if (!chosen) return false;
  bool enabled = false;
  OSObject *obj = chosen->copyProperty("devproxy");
  if (OSNumber *n = OSDynamicCast(OSNumber, obj)) {
    enabled = n->unsigned32BitValue() != 0u;
  } else if (OSBoolean *b = OSDynamicCast(OSBoolean, obj)) {
    enabled = b->isTrue();
  } else if (OSString *s = OSDynamicCast(OSString, obj)) {
    enabled = isTrueString(s->getCStringNoCopy());
  } else if (OSData *d = OSDynamicCast(OSData, obj)) {
    const uint32_t len = d->getLength();
    const auto *bytes = static_cast<const uint8_t *>(d->getBytesNoCopy());
    if (bytes && len == 4u) {
      uint32_t v = 0u;
      memcpy(&v, bytes, sizeof(v));
      enabled = v != 0u;
    } else if (bytes && len == 1u) {
      enabled = bytes[0] != 0u && bytes[0] != '0';
    } else if (bytes && len > 0u) {
      char buf[16] = {};
      const size_t copy = len < sizeof(buf) - 1u ? len : sizeof(buf) - 1u;
      memcpy(buf, bytes, copy);
      enabled = isTrueString(buf, copy);
    }
  }
  OSSafeReleaseNULL(obj);
  chosen->release();
  return enabled;
}

uint32_t readGateSources()
{
  uint32_t alias = 0u;
  if (!PE_parse_boot_argn("muyu-devproxy", &alias, sizeof(alias))) alias = 0u;
  char cfgBuf[16] = {};
  const bool bootArgCfg =
      PE_parse_boot_argn("Misc.Debug.DevProxy", cfgBuf, sizeof(cfgBuf)) && isTrueString(cfgBuf, sizeof(cfgBuf));
  return evaluateGateSources(readMuyuConfigEnabled(), alias, bootArgCfg, readAdtDevProxyFlag());
}

uint32_t readDtCells(IORegistryEntry *entry, const char *propName, uint32_t fallback)
{
  if (!entry) return fallback;
  OSObject *obj = entry->copyProperty(propName);
  uint32_t val = fallback;
  if (OSData *d = OSDynamicCast(OSData, obj)) {
    if (d->getLength() == 4u) {
      const auto *b = static_cast<const uint8_t *>(d->getBytesNoCopy());
      val = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | uint32_t(b[3]);
    }
  } else if (OSNumber *n = OSDynamicCast(OSNumber, obj)) {
    val = n->unsigned32BitValue();
  }
  OSSafeReleaseNULL(obj);
  return (val == 1u || val == 2u) ? val : fallback;
}

bool containsSubstr(const char *haystack, const char *needle)
{
  if (!haystack || !needle) return false;
  const size_t nlen = strlen(needle);
  if (nlen == 0u) return true;
  const size_t hlen = strlen(haystack);
  if (hlen < nlen) return false;
  for (size_t i = 0u; i + nlen <= hlen; ++i) {
    if (memcmp(haystack + i, needle, nlen) == 0) return true;
  }
  return false;
}

bool propContainsToken(IORegistryEntry *entry, const char *propName, const char *token)
{
  if (!entry || !propName || !token) return false;
  OSObject *obj = entry->copyProperty(propName);
  bool found = false;
  if (OSString *s = OSDynamicCast(OSString, obj)) {
    found = containsSubstr(s->getCStringNoCopy(), token);
  } else if (OSData *d = OSDynamicCast(OSData, obj)) {
    const uint32_t len = d->getLength();
    const auto *b = static_cast<const uint8_t *>(d->getBytesNoCopy());
    const size_t tlen = strlen(token);
    if (b && tlen > 0u && len >= tlen) {
      for (uint32_t i = 0u; i + tlen <= len; ++i) {
        if (memcmp(b + i, token, tlen) == 0) {
          found = true;
          break;
        }
      }
    }
  }
  OSSafeReleaseNULL(obj);
  return found;
}

size_t readEntryReg(IORegistryEntry *entry, uint32_t parentAddrCells, uint32_t parentSizeCells,
                    Range *out, size_t maxOut)
{
  if (!entry || !out || maxOut == 0u) return 0u;
  OSObject *obj = entry->copyProperty("reg");
  size_t n = 0u;
  if (OSData *d = OSDynamicCast(OSData, obj)) {
    const char *name = entry->getName(gIODTPlane);
    n = parseBigEndianRegCells(static_cast<const uint8_t *>(d->getBytesNoCopy()),
                               d->getLength(), parentAddrCells, parentSizeCells,
                               out, maxOut, name ? name : "unnamed");
  }
  OSSafeReleaseNULL(obj);
  return n;
}

bool isMemoryNode(IORegistryEntry *entry)
{
  if (!entry) return false;
  const char *name = entry->getName(gIODTPlane);
  if (name && (strncmp(name, "memory", 6) == 0)) return true;
  return propContainsToken(entry, "device_type", "memory");
}

bool isReservedMemoryRoot(IORegistryEntry *entry)
{
  if (!entry) return false;
  const char *name = entry->getName(gIODTPlane);
  return name && strcmp(name, "reserved-memory") == 0;
}

bool isCmdDbNode(IORegistryEntry *entry)
{
  if (!entry) return false;
  const char *name = entry->getName(gIODTPlane);
  if (containsSubstr(name, "cmd_db") || containsSubstr(name, "cmd-db")) return true;
  return propContainsToken(entry, "compatible", "cmd-db");
}

bool isRpmhRscNode(IORegistryEntry *entry)
{
  if (!entry) return false;
  const char *name = entry->getName(gIODTPlane);
  if (name && strncmp(name, "rsc", 3) == 0) return true;
  return propContainsToken(entry, "compatible", "rpmh-rsc");
}

bool isSpmiNode(IORegistryEntry *entry)
{
  if (!entry) return false;
  const char *name = entry->getName(gIODTPlane);
  if (name && strncmp(name, "spmi", 4) == 0) return true;
  return propContainsToken(entry, "compatible", "spmi-pmic-arb");
}

void collectDenyRanges(IORegistryEntry *node, uint32_t parentAddrCells, uint32_t parentSizeCells,
                       bool insideReserved, uint32_t depth, Policy &policy)
{
  if (!node || depth > kMaxDtDepth) return;
  const bool memNode = isMemoryNode(node);
  const bool resRoot = isReservedMemoryRoot(node);
  if (memNode || insideReserved) {
    Range decoded[8];
    const size_t n = readEntryReg(node, parentAddrCells, parentSizeCells, decoded, 8u);
    for (size_t i = 0u; i < n; ++i) {
      const uint32_t flags = insideReserved ? kFlagReservedMem : kFlagSystemDram;
      policy.addDeny(decoded[i].base, decoded[i].size, flags, decoded[i].name);
      if (insideReserved && isCmdDbNode(node)) {
        policy.addRpmh(decoded[i].base, decoded[i].size, kFlagRpmhCmdDb | kFlagReadOnly, decoded[i].name);
      }
    }
  }
  const uint32_t myAddr = readDtCells(node, "#address-cells", parentAddrCells);
  const uint32_t mySize = readDtCells(node, "#size-cells", parentSizeCells);
  OSIterator *it = node->getChildIterator(gIODTPlane);
  if (!it) return;
  while (OSObject *obj = it->getNextObject()) {
    if (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, obj)) {
      collectDenyRanges(child, myAddr, mySize, insideReserved || resRoot, depth + 1u, policy);
    }
  }
  it->release();
}

void collectAllowRanges(IORegistryEntry *node, uint32_t parentAddrCells, uint32_t parentSizeCells,
                        bool insideReserved, uint32_t depth, Policy &policy)
{
  if (!node || depth > kMaxDtDepth) return;
  const bool memNode = isMemoryNode(node);
  const bool resRoot = isReservedMemoryRoot(node);
  const bool skipSubtree = memNode || resRoot || insideReserved;
  if (!skipSubtree && depth > 0u) {
    Range decoded[8];
    const size_t n = readEntryReg(node, parentAddrCells, parentSizeCells, decoded, 8u);
    if (isRpmhRscNode(node)) {
      for (size_t i = 0u; i < n; ++i) {
        if (!policy.overlapsDeny(decoded[i].base, decoded[i].size)) {
          policy.addRpmh(decoded[i].base, decoded[i].size, kFlagRpmhTcs | kFlagReadOnly, decoded[i].name);
        }
      }
    } else if (isSpmiNode(node)) {
      for (size_t i = 0u; i < n; ++i) {
        if (policy.overlapsDeny(decoded[i].base, decoded[i].size)) continue;
        uint32_t sflag = kFlagReadOnly;
        if (i == 0u) sflag |= kFlagSpmiCore;
        else if (i == 1u) sflag |= kFlagSpmiCnfg;
        else if (i == 2u) sflag |= kFlagSpmiObsv;
        policy.addSpmiWindow(decoded[i].base, decoded[i].size, sflag, decoded[i].name);
      }
      if (policy.spmiCount >= 3u) policy.spmiReady = true;
    } else {
      for (size_t i = 0u; i < n; ++i) {
        // Never admit any DT reg range that overlaps DRAM or reserved-memory.
        if (!policy.overlapsDeny(decoded[i].base, decoded[i].size)) {
          policy.addAllow(decoded[i].base, decoded[i].size, kFlagNone, decoded[i].name);
        }
      }
    }
  }
  if (skipSubtree) return;
  const uint32_t myAddr = readDtCells(node, "#address-cells", parentAddrCells);
  const uint32_t mySize = readDtCells(node, "#size-cells", parentSizeCells);
  OSIterator *it = node->getChildIterator(gIODTPlane);
  if (!it) return;
  while (OSObject *obj = it->getNextObject()) {
    if (IORegistryEntry *child = OSDynamicCast(IORegistryEntry, obj)) {
      collectAllowRanges(child, myAddr, mySize, false, depth + 1u, policy);
    }
  }
  it->release();
}

void loadPolicyFromDeviceTree(Policy &policy)
{
  IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
  if (!root) return;
  const uint32_t rootAddr = readDtCells(root, "#address-cells", 2u);
  const uint32_t rootSize = readDtCells(root, "#size-cells", 2u);
  // Two-pass load: collect ALL DRAM / reserved-memory exclusions BEFORE admitting any allow range.
  collectDenyRanges(root, rootAddr, rootSize, false, 0u, policy);
  collectAllowRanges(root, rootAddr, rootSize, false, 0u, policy);
}

Status mmioReadPhys(uint64_t physAddr, uint32_t width, uint64_t *outVal)
{
  if (!outVal || !isValidWidth(width)) return Status::BadWidth;
  IOMemoryDescriptor *desc =
      IOMemoryDescriptor::withPhysicalAddress(IOPhysicalAddress(physAddr), IOByteCount(width), kIODirectionIn);
  if (!desc) return Status::IoError;
  IOMemoryMap *map = desc->map(kIOMapInhibitCache | kIOMapReadOnly);
  if (!map) {
    desc->release();
    return Status::IoError;
  }
  const volatile void *ptr = reinterpret_cast<const volatile void *>(map->getVirtualAddress());
  uint64_t v = 0u;
  switch (width) {
    case 1u: v = *reinterpret_cast<const volatile uint8_t *>(ptr); break;
    case 2u: v = *reinterpret_cast<const volatile uint16_t *>(ptr); break;
    case 4u: v = *reinterpret_cast<const volatile uint32_t *>(ptr); break;
    case 8u: v = *reinterpret_cast<const volatile uint64_t *>(ptr); break;
    default: break;
  }
  map->release();
  desc->release();
  *outVal = v;
  return Status::Ok;
}

Status mmioWritePhys(uint64_t physAddr, uint32_t width, uint64_t val)
{
  if (!isValidWidth(width)) return Status::BadWidth;
  IOMemoryDescriptor *desc =
      IOMemoryDescriptor::withPhysicalAddress(IOPhysicalAddress(physAddr), IOByteCount(width), kIODirectionOut);
  if (!desc) return Status::IoError;
  IOMemoryMap *map = desc->map(kIOMapInhibitCache);
  if (!map) {
    desc->release();
    return Status::IoError;
  }
  volatile void *ptr = reinterpret_cast<volatile void *>(map->getVirtualAddress());
  switch (width) {
    case 1u: *reinterpret_cast<volatile uint8_t *>(ptr) = uint8_t(val); break;
    case 2u: *reinterpret_cast<volatile uint16_t *>(ptr) = uint16_t(val); break;
    case 4u: *reinterpret_cast<volatile uint32_t *>(ptr) = uint32_t(val); break;
    case 8u: *reinterpret_cast<volatile uint64_t *>(ptr) = val; break;
    default: break;
  }
  __asm__ volatile("dmb sy" ::: "memory");
  map->release();
  desc->release();
  return Status::Ok;
}

Status spmiObserverRead(const Policy &policy, const SpmiReadReq &req, SpmiReadResp *resp)
{
  if (!resp) return Status::InvalidArg;
  const Range *core = nullptr;
  const Range *obsv = nullptr;
  for (uint32_t i = 0u; i < policy.spmiCount; ++i) {
    if (policy.spmi[i].flags & kFlagSpmiCore) core = &policy.spmi[i];
    if (policy.spmi[i].flags & kFlagSpmiObsv) obsv = &policy.spmi[i];
  }
  if (!core || !obsv) return Status::NotSupported;

  IOMemoryDescriptor *coreDesc =
      IOMemoryDescriptor::withPhysicalAddress(IOPhysicalAddress(core->base), IOByteCount(core->size), kIODirectionIn);
  IOMemoryDescriptor *obsvDesc =
      IOMemoryDescriptor::withPhysicalAddress(IOPhysicalAddress(obsv->base), IOByteCount(obsv->size), kIODirectionInOut);
  if (!coreDesc || !obsvDesc) {
    OSSafeReleaseNULL(coreDesc);
    OSSafeReleaseNULL(obsvDesc);
    return Status::IoError;
  }
  IOMemoryMap *coreMap = coreDesc->map(kIOMapInhibitCache | kIOMapReadOnly);
  IOMemoryMap *obsvMap = obsvDesc->map(kIOMapInhibitCache);
  if (!coreMap || !obsvMap) {
    OSSafeReleaseNULL(coreMap);
    OSSafeReleaseNULL(obsvMap);
    coreDesc->release();
    obsvDesc->release();
    return Status::IoError;
  }

  const uintptr_t coreVa = static_cast<uintptr_t>(coreMap->getVirtualAddress());
  const uintptr_t obsvVa = static_cast<uintptr_t>(obsvMap->getVirtualAddress());
  auto rdCore = [coreVa](uint32_t off) -> uint32_t {
    return *reinterpret_cast<const volatile uint32_t *>(coreVa + off);
  };
  const uint32_t version = rdCore(0x00u);
  const uint32_t count = rdCore(0x04u) & 0x7ffu;
  const bool v7 = version >= 0x70000000u && version < 0x80000000u && count > 0u && count <= kSpmiMaxApids;
  if (!v7 || core->size < kSpmiCoreApidMapOff + uint64_t(count) * 4u) {
    obsvMap->release();
    coreMap->release();
    obsvDesc->release();
    coreDesc->release();
    return Status::NotSupported;
  }

  const uint16_t ppid = uint16_t((req.slaveId << 8) | req.periph);
  int foundApid = -1;
  for (uint32_t i = 0u; i < count; ++i) {
    const uint32_t entry = rdCore(kSpmiCoreApidMapOff + i * 4u);
    if (entry && uint16_t((entry >> 8) & 0xfffu) == ppid) {
      foundApid = int(i);
      break;
    }
  }
  if (foundApid < 0 || uint64_t(foundApid) * kSpmiObsvStride + 0x20u > obsv->size) {
    obsvMap->release();
    coreMap->release();
    obsvDesc->release();
    coreDesc->release();
    return Status::OutOfRange;
  }

  const uintptr_t chVa = obsvVa + size_t(foundApid) * kSpmiObsvStride;
  uint32_t spmiStatus = 0u;
  const pianospmi::Result r = pianospmi::read(
      [chVa](uint32_t off) -> uint32_t {
        return *reinterpret_cast<const volatile uint32_t *>(chVa + off);
      },
      [chVa](uint32_t off, uint32_t v) {
        *reinterpret_cast<volatile uint32_t *>(chVa + off) = v;
      },
      [](unsigned us) { IODelay(us); },
      uint8_t(req.reg), resp->data, req.byteCount, &spmiStatus);
  resp->spmiStatus = spmiStatus;

  obsvMap->release();
  coreMap->release();
  obsvDesc->release();
  coreDesc->release();

  if (r == pianospmi::Result::ok) return Status::Ok;
  return r == pianospmi::Result::timeout ? Status::Timeout : Status::IoError;
}

}  // namespace

class MuyuDevProxy : public IOService {
  OSDeclareDefaultStructors(MuyuDevProxy)

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  void free() override;
  IOReturn newUserClient(task_t owningTask, void *security, UInt32 type,
                         OSDictionary *properties, IOUserClient **handler) override;
  IOReturn newUserClient(task_t owningTask, void *security, UInt32 type,
                         IOUserClient **handler) override;

  const Policy &policy() const { return *fPolicy; }
  IOLock *lock() const { return fLock; }
  AuditStats &stats() { return fStats; }

  void recordAuditWrite(const AuditEntry &entry)
  {
    char line[256] = {};
    formatAuditLog(entry, line, sizeof(line));
    note("%s", line);
  }

 private:
  IOReturn openClient(task_t owningTask, void *security, UInt32 type,
                      OSDictionary *properties, IOUserClient **handler);

  Policy *fPolicy = nullptr;
  AuditStats fStats;
  IOLock *fLock = nullptr;
};

class MuyuDevProxyUserClient : public IOUserClient {
  OSDeclareDefaultStructors(MuyuDevProxyUserClient)

 public:
  bool initWithTask(task_t owningTask, void *security, UInt32 type, OSDictionary *properties) override;
  bool start(IOService *provider) override;
  IOReturn clientClose() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                          IOExternalMethodDispatch *dispatch, OSObject *target, void *ref) override;

 private:
  static IOReturn sGetInfo(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sGetRange(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sMmioRead(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sMmioWrite(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sSpmiRead(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sRpmhRead(OSObject *target, void *ref, IOExternalMethodArguments *args);
  static IOReturn sGetAuditStats(OSObject *target, void *ref, IOExternalMethodArguments *args);

  static const IOExternalMethodDispatch sMethods[kSelCount];

  MuyuDevProxy *fOwner = nullptr;
  void *fSecurity = nullptr;
  uint32_t fClientPid = 0u;
  uint32_t fClientUid = 0u;
};

OSDefineMetaClassAndStructors(MuyuDevProxy, IOService)
OSDefineMetaClassAndStructors(MuyuDevProxyUserClient, IOUserClient)

const IOExternalMethodDispatch MuyuDevProxyUserClient::sMethods[kSelCount] = {
    [kSelGetInfo] = {&MuyuDevProxyUserClient::sGetInfo, 0, 0, 0, sizeof(InfoOut)},
    [kSelGetRange] = {&MuyuDevProxyUserClient::sGetRange, 2, 0, 0, sizeof(RangeOut)},
    [kSelMmioRead] = {&MuyuDevProxyUserClient::sMmioRead, 0, sizeof(MmioReq), 0, sizeof(MmioResp)},
    [kSelMmioWrite] = {&MuyuDevProxyUserClient::sMmioWrite, 0, sizeof(MmioReq), 0, sizeof(MmioResp)},
    [kSelSpmiRead] = {&MuyuDevProxyUserClient::sSpmiRead, 0, sizeof(SpmiReadReq), 0, sizeof(SpmiReadResp)},
    [kSelRpmhRead] = {&MuyuDevProxyUserClient::sRpmhRead, 0, sizeof(RpmhReadReq), 0, sizeof(RpmhReadResp)},
    [kSelGetAuditStats] = {&MuyuDevProxyUserClient::sGetAuditStats, 0, 0, 0, sizeof(AuditStats)},
};

IOService *MuyuDevProxy::probe(IOService *provider, SInt32 *score)
{
  const uint32_t gates = readGateSources();
  if (!isEnabled(gates)) return nullptr;
  if (!OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

bool MuyuDevProxy::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  const uint32_t gates = readGateSources();
  if (!isEnabled(gates)) {
    IOService::stop(provider);
    return false;
  }
  fPolicy = static_cast<Policy *>(IOMallocZero(sizeof(Policy)));
  if (!fPolicy) {
    IOService::stop(provider);
    return false;
  }
  fPolicy->reset();
  fPolicy->gateSources = gates;
  fLock = IOLockAlloc();
  if (!fLock) {
    IOFree(fPolicy, sizeof(Policy));
    fPolicy = nullptr;
    IOService::stop(provider);
    return false;
  }
  loadPolicyFromDeviceTree(*fPolicy);
  setProperty("IOUserClientClass", "MuyuDevProxyUserClient");
  setProperty("DevProxyAbiVersion", kAbiVersion, 32);
  setProperty("DevProxyGateSources", fPolicy->gateSources, 32);
  setProperty("DevProxyAllowRanges", fPolicy->allowCount, 32);
  setProperty("DevProxyDenyRanges", fPolicy->denyCount, 32);
  setProperty("DevProxyRpmhRanges", fPolicy->rpmhCount, 32);
  setProperty("DevProxySpmiReady", fPolicy->spmiReady);
  note("enabled (gates=0x%x allow=%u deny=%u rpmh=%u spmi=%u ready=%u)",
       fPolicy->gateSources, fPolicy->allowCount, fPolicy->denyCount,
       fPolicy->rpmhCount, fPolicy->spmiCount, fPolicy->spmiReady ? 1u : 0u);
  registerService();
  return true;
}

void MuyuDevProxy::stop(IOService *provider)
{
  IOService::stop(provider);
}

void MuyuDevProxy::free()
{
  if (fLock) {
    IOLockFree(fLock);
    fLock = nullptr;
  }
  if (fPolicy) {
    IOFree(fPolicy, sizeof(Policy));
    fPolicy = nullptr;
  }
  IOService::free();
}

IOReturn MuyuDevProxy::openClient(task_t owningTask, void *security, UInt32 type,
                                  OSDictionary *properties, IOUserClient **handler)
{
  if (handler) *handler = nullptr;
  if (!handler || !owningTask || !fPolicy || !isEnabled(fPolicy->gateSources)) return kIOReturnNotReady;
  const bool isAdmin =
      IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
  if (checkPrivilege(isAdmin) != Status::Ok) {
    if (fLock) {
      IOLockLock(fLock);
      ++fStats.deniedCount;
      IOLockUnlock(fLock);
    }
    note("AUDIT op=open pid=%d uid=%u status=permission-denied",
         proc_selfpid(), static_cast<unsigned>(kauth_getuid()));
    return kIOReturnNotPrivileged;
  }
  MuyuDevProxyUserClient *client = new MuyuDevProxyUserClient;
  if (!client) return kIOReturnNoMemory;
  if (!client->initWithTask(owningTask, security, type, properties) || !client->attach(this)) {
    client->release();
    return kIOReturnError;
  }
  if (!client->start(this)) {
    client->detach(this);
    client->release();
    return kIOReturnError;
  }
  *handler = client;
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxy::newUserClient(task_t t, void *s, UInt32 type,
                                     OSDictionary *p, IOUserClient **handler)
{
  return openClient(t, s, type, p, handler);
}

IOReturn MuyuDevProxy::newUserClient(task_t t, void *s, UInt32 type, IOUserClient **handler)
{
  return openClient(t, s, type, nullptr, handler);
}

bool MuyuDevProxyUserClient::initWithTask(task_t owningTask, void *security, UInt32 type,
                                          OSDictionary *properties)
{
  if (!IOUserClient::initWithTask(owningTask, security, type, properties)) return false;
  fSecurity = security;
  fClientPid = static_cast<uint32_t>(proc_selfpid());
  fClientUid = static_cast<uint32_t>(kauth_getuid());
  return true;
}

bool MuyuDevProxyUserClient::start(IOService *provider)
{
  fOwner = OSDynamicCast(MuyuDevProxy, provider);
  if (!fOwner || !IOUserClient::start(provider)) return false;
  return true;
}

IOReturn MuyuDevProxyUserClient::clientClose()
{
  terminate();
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                                IOExternalMethodDispatch *dispatch, OSObject *target,
                                                void *ref)
{
  if (!fOwner || selector >= kSelCount) return kIOReturnBadArgument;
  const bool isAdmin =
      IOUserClient::clientHasPrivilege(fSecurity, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
  if (checkPrivilege(isAdmin) != Status::Ok) return kIOReturnNotPrivileged;
  return IOUserClient::externalMethod(
      selector, args, const_cast<IOExternalMethodDispatch *>(&sMethods[selector]), this, nullptr);
}

IOReturn MuyuDevProxyUserClient::sGetInfo(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureOutput || args->structureOutputSize < sizeof(InfoOut)) {
    return kIOReturnBadArgument;
  }
  const Policy &p = self->fOwner->policy();
  InfoOut info{};
  info.abiVersion = kAbiVersion;
  info.gateSources = p.gateSources;
  info.allowCount = p.allowCount;
  info.denyCount = p.denyCount;
  info.rpmhCount = p.rpmhCount;
  info.spmiCount = p.spmiCount;
  info.spmiReady = p.spmiReady ? 1u : 0u;
  memcpy(args->structureOutput, &info, sizeof(info));
  args->structureOutputSize = sizeof(info);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sGetRange(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->scalarInput || args->scalarInputCount < 2u ||
      !args->structureOutput || args->structureOutputSize < sizeof(RangeOut)) {
    return kIOReturnBadArgument;
  }
  RangeOut out{};
  const uint32_t kind = static_cast<uint32_t>(args->scalarInput[0]);
  const uint32_t idx = static_cast<uint32_t>(args->scalarInput[1]);
  if (!self->fOwner->policy().getRange(kind, idx, &out)) return kIOReturnNotFound;
  memcpy(args->structureOutput, &out, sizeof(out));
  args->structureOutputSize = sizeof(out);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sMmioRead(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureInput || args->structureInputSize < sizeof(MmioReq) ||
      !args->structureOutput || args->structureOutputSize < sizeof(MmioResp)) {
    return kIOReturnBadArgument;
  }
  MmioReq req{};
  MmioResp resp{};
  memcpy(&req, args->structureInput, sizeof(req));
  Status st = self->fOwner->policy().validateMmio(req.addr, req.width, false);
  if (st == Status::Ok) {
    st = mmioReadPhys(req.addr, req.width, &resp.value);
  }
  IOLockLock(self->fOwner->lock());
  if (st == Status::Ok) ++self->fOwner->stats().mmioReads;
  else ++self->fOwner->stats().deniedCount;
  IOLockUnlock(self->fOwner->lock());
  resp.status = static_cast<int32_t>(st);
  memcpy(args->structureOutput, &resp, sizeof(resp));
  args->structureOutputSize = sizeof(resp);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sMmioWrite(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureInput || args->structureInputSize < sizeof(MmioReq) ||
      !args->structureOutput || args->structureOutputSize < sizeof(MmioResp)) {
    return kIOReturnBadArgument;
  }
  MmioReq req{};
  MmioResp resp{};
  memcpy(&req, args->structureInput, sizeof(req));
  Status st = self->fOwner->policy().validateMmio(req.addr, req.width, true);
  if (st == Status::Ok) {
    st = mmioWritePhys(req.addr, req.width, req.value);
  }
  IOLockLock(self->fOwner->lock());
  if (st == Status::Ok) ++self->fOwner->stats().mmioWrites;
  else ++self->fOwner->stats().deniedCount;
  IOLockUnlock(self->fOwner->lock());

  AuditEntry audit{};
  audit.addr = req.addr;
  audit.value = req.value;
  audit.width = req.width;
  audit.pid = self->fClientPid;
  audit.uid = self->fClientUid;
  audit.status = static_cast<int32_t>(st);
  audit.op = "mmio-write";
  self->fOwner->recordAuditWrite(audit);

  resp.status = static_cast<int32_t>(st);
  resp.value = req.value;
  memcpy(args->structureOutput, &resp, sizeof(resp));
  args->structureOutputSize = sizeof(resp);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sSpmiRead(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureInput || args->structureInputSize < sizeof(SpmiReadReq) ||
      !args->structureOutput || args->structureOutputSize < sizeof(SpmiReadResp)) {
    return kIOReturnBadArgument;
  }
  SpmiReadReq req{};
  SpmiReadResp resp{};
  memcpy(&req, args->structureInput, sizeof(req));
  Status st = self->fOwner->policy().validateSpmiRead(req.slaveId, req.periph, req.reg, req.byteCount);
  if (st == Status::Ok) {
    st = spmiObserverRead(self->fOwner->policy(), req, &resp);
  }
  IOLockLock(self->fOwner->lock());
  if (st == Status::Ok) ++self->fOwner->stats().spmiReads;
  else ++self->fOwner->stats().deniedCount;
  IOLockUnlock(self->fOwner->lock());
  resp.status = static_cast<int32_t>(st);
  memcpy(args->structureOutput, &resp, sizeof(resp));
  args->structureOutputSize = sizeof(resp);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sRpmhRead(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureInput || args->structureInputSize < sizeof(RpmhReadReq) ||
      !args->structureOutput || args->structureOutputSize < sizeof(RpmhReadResp)) {
    return kIOReturnBadArgument;
  }
  RpmhReadReq req{};
  RpmhReadResp resp{};
  memcpy(&req, args->structureInput, sizeof(req));
  Status st = self->fOwner->policy().validateRpmhRead(req.addr, req.width, false);
  if (st == Status::Ok) {
    st = mmioReadPhys(req.addr, req.width, &resp.value);
  }
  IOLockLock(self->fOwner->lock());
  if (st == Status::Ok) ++self->fOwner->stats().rpmhReads;
  else ++self->fOwner->stats().deniedCount;
  IOLockUnlock(self->fOwner->lock());
  resp.status = static_cast<int32_t>(st);
  memcpy(args->structureOutput, &resp, sizeof(resp));
  args->structureOutputSize = sizeof(resp);
  return kIOReturnSuccess;
}

IOReturn MuyuDevProxyUserClient::sGetAuditStats(OSObject *target, void *, IOExternalMethodArguments *args)
{
  auto *self = static_cast<MuyuDevProxyUserClient *>(target);
  if (!self->fOwner || !args->structureOutput || args->structureOutputSize < sizeof(AuditStats)) {
    return kIOReturnBadArgument;
  }
  AuditStats snap{};
  IOLockLock(self->fOwner->lock());
  snap = self->fOwner->stats();
  IOLockUnlock(self->fOwner->lock());
  memcpy(args->structureOutput, &snap, sizeof(snap));
  args->structureOutputSize = sizeof(snap);
  return kIOReturnSuccess;
}
