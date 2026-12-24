// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-integer dual-slot persistent software keybag format and atomic commit engine for SM8635 (muyu).
// Clean-room implementation with zero kernel dependencies so it is directly host-tested under ASan/UBSan.
//
// File path on Data volume: /private/var/.muyu-aks-keybag-v1 (root-only, mode 0600, regular file).
// Layout: two fixed 4 KiB slots (8 KiB total). Active slot is never overwritten in place:
// commits always encode generation = activeGen + 1 into the inactive slot, sync, and verify.
// On boot/load, CRC-32 + header + padding checks select the highest valid generation, falling
// back cleanly to the surviving slot if the alternate slot is torn or corrupt.
#ifndef MUYU_KEYBAG_STORE_H
#define MUYU_KEYBAG_STORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace muyu_keybag {

inline constexpr const char *kKeybagPath = "/private/var/.muyu-aks-keybag-v1";
inline constexpr const char *kKeybagDir = "/private/var";

inline constexpr size_t kSlotSize = 4096u;
inline constexpr size_t kSlotCount = 2u;
inline constexpr size_t kDualSlotBytes = kSlotSize * kSlotCount;
inline constexpr size_t kHeaderBytes = 64u;
inline constexpr size_t kMaxPayloadBytes = kSlotSize - kHeaderBytes;
inline constexpr size_t kDeviceTagBytes = 16u;

inline constexpr uint32_t kMagic = 0x424b594du;  // "MYKB" little-endian
inline constexpr uint16_t kVersion = 1u;

inline constexpr uint32_t kFlagActive = 1u << 0;
inline constexpr uint32_t kFlagWiped = 1u << 1;
inline constexpr uint32_t kFlagHasTag = 1u << 2;
inline constexpr uint32_t kKnownFlagsMask = kFlagActive | kFlagWiped | kFlagHasTag;

// Offsets inside a 4 KiB slot (all little-endian pure integers, no struct layout assumptions).
inline constexpr size_t kOffMagic = 0u;         // u32
inline constexpr size_t kOffVersion = 4u;       // u16
inline constexpr size_t kOffHeaderBytes = 6u;   // u16
inline constexpr size_t kOffGeneration = 8u;    // u64
inline constexpr size_t kOffFlags = 16u;        // u32
inline constexpr size_t kOffPayloadBytes = 20u; // u32
inline constexpr size_t kOffSlotIndex = 24u;    // u32
inline constexpr size_t kOffEntryCount = 28u;   // u32
inline constexpr size_t kOffUpdatedAtSec = 32u; // u64
inline constexpr size_t kOffDeviceTag = 40u;    // 16 bytes
inline constexpr size_t kOffReserved = 56u;     // u32 (must be 0)
inline constexpr size_t kOffCrc32 = 60u;        // u32 (IEEE 802.3 CRC-32 with this field zeroed)
inline constexpr size_t kOffPayload = kHeaderBytes;

enum Status : int32_t {
    kOk = 0,
    kErrBadArg = -1,
    kErrCorrupt = -2,
    kErrIo = -3,
    kErrNoSpace = -4,
    kErrReadOnly = -5,
    kErrNotFound = -6,
    kErrOverflow = -7,
    kErrTagMismatch = -8,
};

struct SlotHeader {
    uint64_t generation = 0;
    uint32_t flags = 0;
    uint32_t payloadBytes = 0;
    uint32_t slotIndex = 0;
    uint32_t entryCount = 0;
    uint64_t updatedAtSec = 0;
    uint8_t deviceTag[kDeviceTagBytes]{};
    uint32_t crc32 = 0;
};

struct DualSlotState {
    bool loaded = false;
    int32_t activeSlot = -1;  // -1 = empty/uninitialized, 0 or 1 = active valid slot
    bool ambiguousTie = false;
    bool fellBack = false;    // true when one slot was invalid and the other survived
    SlotHeader activeHeader{};
};

// Injectable byte-range storage backend (implemented by XNU vnode I/O in kernel and
// fault-injectable memory store in host tests).
struct StorageOps {
    void *ctx = nullptr;
    bool readOnly = false;
    // Return 0 on success, kErrNotFound when absent, or negative Status on error.
    int32_t (*getSize)(void *ctx, uint64_t *sizeOut) = nullptr;
    // Read exactly `len` bytes at `offset`. Return 0 on success.
    int32_t (*readAt)(void *ctx, uint64_t offset, uint8_t *dst, size_t len) = nullptr;
    // Write exactly `len` bytes at `offset`. `createFull` indicates brand-new 8 KiB file creation.
    int32_t (*writeAt)(void *ctx, uint64_t offset, const uint8_t *src, size_t len, bool createFull) = nullptr;
    // Flush written data durably. Return 0 on success.
    int32_t (*sync)(void *ctx) = nullptr;
};

inline uint16_t getLe16(const uint8_t *p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

inline void putLe16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

inline uint32_t getLe32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void putLe32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

inline uint64_t getLe64(const uint8_t *p)
{
    return static_cast<uint64_t>(getLe32(p)) |
           (static_cast<uint64_t>(getLe32(p + 4)) << 32);
}

inline void putLe64(uint8_t *p, uint64_t v)
{
    putLe32(p, static_cast<uint32_t>(v & 0xffffffffu));
    putLe32(p + 4, static_cast<uint32_t>(v >> 32));
}

inline void wipeBuffer(void *buf, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

inline bool isAllZero(const uint8_t *buf, size_t n)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < n; ++i) {
        acc |= buf[i];
    }
    return acc == 0;
}

inline bool constantTimeEqual(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

// IEEE 802.3 CRC-32 (reflected polynomial 0xEDB88320) using a compact 16-entry nibble table.
inline uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len)
{
    static constexpr uint32_t kNibble[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        crc = kNibble[crc & 0x0fu] ^ (crc >> 4);
        crc = kNibble[crc & 0x0fu] ^ (crc >> 4);
    }
    return crc;
}

// Computes CRC-32 across the entire 4 KiB slot with the CRC field [60..63] treated as zero.
inline uint32_t computeSlotCrc32(const uint8_t slot[kSlotSize])
{
    static constexpr uint8_t kZero4[4] = {0, 0, 0, 0};
    uint32_t crc = 0xffffffffu;
    crc = crc32Update(crc, slot, kOffCrc32);
    crc = crc32Update(crc, kZero4, sizeof(kZero4));
    crc = crc32Update(crc, slot + kOffPayload, kSlotSize - kOffPayload);
    return ~crc;
}

inline bool validHeaderFlags(uint32_t flags, uint32_t payloadBytes, uint32_t entryCount,
                             const uint8_t deviceTag[kDeviceTagBytes])
{
    if ((flags & ~kKnownFlagsMask) != 0) {
        return false;
    }
    const bool active = (flags & kFlagActive) != 0;
    const bool wiped = (flags & kFlagWiped) != 0;
    if (active == wiped) {  // must be exactly one of Active or Wiped
        return false;
    }
    if (wiped && (payloadBytes != 0 || entryCount != 0)) {
        return false;
    }
    if ((flags & kFlagHasTag) == 0 && !isAllZero(deviceTag, kDeviceTagBytes)) {
        return false;
    }
    return true;
}

inline int32_t encodeSlot(uint32_t slotIndex, const SlotHeader &hdr,
                          const uint8_t *payload, uint8_t outSlot[kSlotSize])
{
    if (!outSlot || slotIndex >= kSlotCount || hdr.generation == 0 ||
        hdr.payloadBytes > kMaxPayloadBytes || (hdr.payloadBytes > 0 && !payload)) {
        return kErrBadArg;
    }
    if (!validHeaderFlags(hdr.flags, hdr.payloadBytes, hdr.entryCount, hdr.deviceTag)) {
        return kErrBadArg;
    }
    memset(outSlot, 0, kSlotSize);
    putLe32(outSlot + kOffMagic, kMagic);
    putLe16(outSlot + kOffVersion, kVersion);
    putLe16(outSlot + kOffHeaderBytes, static_cast<uint16_t>(kHeaderBytes));
    putLe64(outSlot + kOffGeneration, hdr.generation);
    putLe32(outSlot + kOffFlags, hdr.flags);
    putLe32(outSlot + kOffPayloadBytes, hdr.payloadBytes);
    putLe32(outSlot + kOffSlotIndex, slotIndex);
    putLe32(outSlot + kOffEntryCount, hdr.entryCount);
    putLe64(outSlot + kOffUpdatedAtSec, hdr.updatedAtSec);
    memcpy(outSlot + kOffDeviceTag, hdr.deviceTag, kDeviceTagBytes);
    putLe32(outSlot + kOffReserved, 0u);
    if (hdr.payloadBytes > 0) {
        memcpy(outSlot + kOffPayload, payload, hdr.payloadBytes);
    }
    const uint32_t crc = computeSlotCrc32(outSlot);
    putLe32(outSlot + kOffCrc32, crc);
    return kOk;
}

inline int32_t decodeSlot(const uint8_t slot[kSlotSize], uint32_t expectedSlotIndex,
                          SlotHeader *headerOut, uint8_t *payloadOut, size_t payloadCap)
{
    if (!slot || expectedSlotIndex >= kSlotCount) {
        return kErrBadArg;
    }
    if (getLe32(slot + kOffMagic) != kMagic ||
        getLe16(slot + kOffVersion) != kVersion ||
        getLe16(slot + kOffHeaderBytes) != kHeaderBytes) {
        return kErrCorrupt;
    }
    const uint64_t generation = getLe64(slot + kOffGeneration);
    const uint32_t flags = getLe32(slot + kOffFlags);
    const uint32_t payloadBytes = getLe32(slot + kOffPayloadBytes);
    const uint32_t slotIndex = getLe32(slot + kOffSlotIndex);
    const uint32_t entryCount = getLe32(slot + kOffEntryCount);
    const uint64_t updatedAtSec = getLe64(slot + kOffUpdatedAtSec);
    const uint32_t reserved = getLe32(slot + kOffReserved);
    const uint32_t storedCrc = getLe32(slot + kOffCrc32);

    if (generation == 0 || slotIndex != expectedSlotIndex || reserved != 0 ||
        payloadBytes > kMaxPayloadBytes) {
        return kErrCorrupt;
    }
    if (!validHeaderFlags(flags, payloadBytes, entryCount, slot + kOffDeviceTag)) {
        return kErrCorrupt;
    }
    // Enforce zero-filled trailing padding bytes to keep canonical slot images.
    const size_t padOff = kOffPayload + payloadBytes;
    if (padOff < kSlotSize && !isAllZero(slot + padOff, kSlotSize - padOff)) {
        return kErrCorrupt;
    }
    if (computeSlotCrc32(slot) != storedCrc) {
        return kErrCorrupt;
    }
    if (payloadOut) {
        if (payloadCap < payloadBytes) {
            return kErrNoSpace;
        }
        if (payloadBytes > 0) {
            memcpy(payloadOut, slot + kOffPayload, payloadBytes);
        }
    }
    if (headerOut) {
        headerOut->generation = generation;
        headerOut->flags = flags;
        headerOut->payloadBytes = payloadBytes;
        headerOut->slotIndex = slotIndex;
        headerOut->entryCount = entryCount;
        headerOut->updatedAtSec = updatedAtSec;
        memcpy(headerOut->deviceTag, slot + kOffDeviceTag, kDeviceTagBytes);
        headerOut->crc32 = storedCrc;
    }
    return kOk;
}

inline int32_t verifyDeviceTag(const SlotHeader &hdr, const uint8_t expectedTag[kDeviceTagBytes],
                               bool hasExpectedTag)
{
    if ((hdr.flags & kFlagHasTag) == 0) {
        return kOk;
    }
    if (!hasExpectedTag || !expectedTag) {
        return kErrTagMismatch;
    }
    return constantTimeEqual(hdr.deviceTag, expectedTag, kDeviceTagBytes) ? kOk : kErrTagMismatch;
}

// Select the active slot from an 8 KiB dual-slot image.
// Falls back cleanly to the surviving valid slot if the other slot is torn or corrupt.
inline int32_t selectActiveSlot(const uint8_t dualBuf[kDualSlotBytes], DualSlotState *stateOut)
{
    if (!dualBuf || !stateOut) {
        return kErrBadArg;
    }
    *stateOut = DualSlotState{};
    SlotHeader h0{}, h1{};
    const bool ok0 = decodeSlot(dualBuf, 0u, &h0, nullptr, 0u) == kOk;
    const bool ok1 = decodeSlot(dualBuf + kSlotSize, 1u, &h1, nullptr, 0u) == kOk;
    stateOut->loaded = true;
    if (!ok0 && !ok1) {
        stateOut->activeSlot = -1;
        return kErrCorrupt;
    }
    if (ok0 && !ok1) {
        stateOut->activeSlot = 0;
        stateOut->activeHeader = h0;
        stateOut->fellBack = !isAllZero(dualBuf + kSlotSize, kSlotSize);
        return 0;
    }
    if (!ok0 && ok1) {
        stateOut->activeSlot = 1;
        stateOut->activeHeader = h1;
        stateOut->fellBack = !isAllZero(dualBuf, kSlotSize);
        return 1;
    }
    if (h0.generation > h1.generation) {
        stateOut->activeSlot = 0;
        stateOut->activeHeader = h0;
        return 0;
    }
    if (h1.generation > h0.generation) {
        stateOut->activeSlot = 1;
        stateOut->activeHeader = h1;
        return 1;
    }
    // Equal generation in both slots: pick slot 0 deterministically and flag ambiguity if they differ.
    stateOut->ambiguousTie = (h0.flags != h1.flags || h0.payloadBytes != h1.payloadBytes ||
                              h0.entryCount != h1.entryCount ||
                              !constantTimeEqual(dualBuf + kOffPayload, dualBuf + kSlotSize + kOffPayload,
                                                 h0.payloadBytes));
    stateOut->activeSlot = 0;
    stateOut->activeHeader = h0;
    return 0;
}

inline int32_t loadDualSlots(const StorageOps &ops, uint8_t dualBuf[kDualSlotBytes],
                             DualSlotState *stateOut, const uint8_t expectedTag[kDeviceTagBytes] = nullptr,
                             bool hasExpectedTag = false)
{
    if (!ops.getSize || !ops.readAt || !dualBuf || !stateOut) {
        return kErrBadArg;
    }
    *stateOut = DualSlotState{};
    memset(dualBuf, 0, kDualSlotBytes);
    uint64_t size = 0;
    const int32_t szRc = ops.getSize(ops.ctx, &size);
    if (szRc == kErrNotFound) {
        stateOut->loaded = true;
        stateOut->activeSlot = -1;
        return kErrNotFound;
    }
    if (szRc != kOk) {
        return szRc;
    }
    if (size != kDualSlotBytes) {
        return kErrCorrupt;
    }
    const int32_t rdRc = ops.readAt(ops.ctx, 0u, dualBuf, kDualSlotBytes);
    if (rdRc != kOk) {
        wipeBuffer(dualBuf, kDualSlotBytes);
        return rdRc;
    }
    const int32_t sel = selectActiveSlot(dualBuf, stateOut);
    if (sel < 0) {
        wipeBuffer(dualBuf, kDualSlotBytes);
        return kErrCorrupt;
    }
    if (const int32_t tagRc = verifyDeviceTag(stateOut->activeHeader, expectedTag, hasExpectedTag); tagRc != kOk) {
        wipeBuffer(dualBuf, kDualSlotBytes);
        *stateOut = DualSlotState{};
        return tagRc;
    }
    return kOk;
}

// Atomic dual-slot commit: writes the inactive slot with generation + 1, syncs, reads back,
// and verifies CRC-32 & header before updating stateInOut. Active slot is never overwritten in place.
inline int32_t commitDualSlot(const StorageOps &ops,
                              const uint8_t *payload, uint32_t payloadBytes,
                              uint32_t entryCount, uint32_t flags, uint64_t updatedAtSec,
                              const uint8_t deviceTag[kDeviceTagBytes],
                              DualSlotState *stateInOut,
                              uint8_t scratch8k[kDualSlotBytes],
                              bool recreateIfCorrupt = false)
{
    if (!ops.getSize || !ops.readAt || !ops.writeAt || !ops.sync || !stateInOut || !scratch8k) {
        return kErrBadArg;
    }
    if (ops.readOnly) {
        return kErrReadOnly;
    }
    if (payloadBytes > kMaxPayloadBytes || (payloadBytes > 0 && !payload)) {
        return kErrBadArg;
    }

    uint64_t fileSize = 0;
    const int32_t szRc = ops.getSize(ops.ctx, &fileSize);
    bool createFull = false;
    uint32_t targetSlot = 0u;
    uint64_t nextGen = 1u;

    if (szRc == kErrNotFound) {
        createFull = true;
        targetSlot = 0u;
        nextGen = 1u;
    } else if (szRc != kOk) {
        return szRc;
    } else if (fileSize != kDualSlotBytes) {
        if (!recreateIfCorrupt) {
            return kErrCorrupt;
        }
        createFull = true;
        targetSlot = 0u;
        nextGen = (stateInOut->activeSlot >= 0 && stateInOut->activeHeader.generation < UINT64_MAX)
                      ? (stateInOut->activeHeader.generation + 1u)
                      : 1u;
    } else {
        // Refresh current on-disk selection so we never overwrite the surviving active slot.
        if (const int32_t rdRc = ops.readAt(ops.ctx, 0u, scratch8k, kDualSlotBytes); rdRc != kOk) {
            wipeBuffer(scratch8k, kDualSlotBytes);
            return rdRc;
        }
        DualSlotState diskState{};
        const int32_t sel = selectActiveSlot(scratch8k, &diskState);
        if (sel < 0) {
            if (!recreateIfCorrupt) {
                wipeBuffer(scratch8k, kDualSlotBytes);
                return kErrCorrupt;
            }
            createFull = true;
            targetSlot = 0u;
            nextGen = 1u;
        } else {
            if (diskState.activeHeader.generation == UINT64_MAX) {
                wipeBuffer(scratch8k, kDualSlotBytes);
                return kErrOverflow;
            }
            targetSlot = (sel == 0) ? 1u : 0u;
            nextGen = diskState.activeHeader.generation + 1u;
        }
    }

    SlotHeader nextHdr{};
    nextHdr.generation = nextGen;
    nextHdr.flags = flags;
    nextHdr.payloadBytes = payloadBytes;
    nextHdr.slotIndex = targetSlot;
    nextHdr.entryCount = entryCount;
    nextHdr.updatedAtSec = updatedAtSec;
    if ((flags & kFlagHasTag) != 0) {
        if (!deviceTag) {
            wipeBuffer(scratch8k, kDualSlotBytes);
            return kErrBadArg;
        }
        memcpy(nextHdr.deviceTag, deviceTag, kDeviceTagBytes);
    }

    uint8_t *writeBuf = scratch8k;
    uint8_t *verifyBuf = scratch8k + kSlotSize;
    int32_t rc = kOk;

    if (createFull) {
        memset(scratch8k, 0, kDualSlotBytes);
        rc = encodeSlot(0u, nextHdr, payload, scratch8k);
        if (rc == kOk) {
            rc = ops.writeAt(ops.ctx, 0u, scratch8k, kDualSlotBytes, true);
        }
        if (rc == kOk) {
            rc = ops.sync(ops.ctx);
        }
        if (rc == kOk) {
            rc = ops.readAt(ops.ctx, 0u, verifyBuf, kSlotSize);
        }
    } else {
        rc = encodeSlot(targetSlot, nextHdr, payload, writeBuf);
        const uint64_t offset = static_cast<uint64_t>(targetSlot) * kSlotSize;
        if (rc == kOk) {
            rc = ops.writeAt(ops.ctx, offset, writeBuf, kSlotSize, false);
        }
        if (rc == kOk) {
            rc = ops.sync(ops.ctx);
        }
        if (rc == kOk) {
            rc = ops.readAt(ops.ctx, offset, verifyBuf, kSlotSize);
        }
    }

    if (rc == kOk) {
        SlotHeader readBack{};
        const uint32_t verifySlot = createFull ? 0u : targetSlot;
        rc = decodeSlot(verifyBuf, verifySlot, &readBack, nullptr, 0u);
        if (rc == kOk && (readBack.generation != nextHdr.generation ||
                          readBack.crc32 != getLe32(writeBuf + kOffCrc32))) {
            rc = kErrCorrupt;
        }
        if (rc == kOk) {
            stateInOut->loaded = true;
            stateInOut->activeSlot = static_cast<int32_t>(verifySlot);
            stateInOut->ambiguousTie = false;
            stateInOut->fellBack = false;
            stateInOut->activeHeader = readBack;
        }
    }

    wipeBuffer(scratch8k, kDualSlotBytes);
    return rc;
}

// Writes a wiped tombstone slot (generation = activeGen + 1) so the previous slot cannot resurrect.
inline int32_t wipeDualSlot(const StorageOps &ops, uint64_t updatedAtSec,
                            const uint8_t deviceTag[kDeviceTagBytes], bool withTag,
                            DualSlotState *stateInOut, uint8_t scratch8k[kDualSlotBytes])
{
    uint32_t flags = kFlagWiped;
    if (withTag && deviceTag) {
        flags |= kFlagHasTag;
    }
    return commitDualSlot(ops, nullptr, 0u, 0u, flags, updatedAtSec,
                          (flags & kFlagHasTag) ? deviceTag : nullptr,
                          stateInOut, scratch8k, true);
}

}  // namespace muyu_keybag

#endif
