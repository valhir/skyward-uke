// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../KeybagStore.h"

namespace {

using namespace muyu_keybag;

struct MockStorage {
    bool exists = false;
    bool readOnly = false;
    bool failSync = false;
    bool tornWrite = false;
    size_t tornBytes = 123;
    bool flipReadBack = false;
    bool flipOnNextReadBack = false;
    uint32_t writes = 0;
    uint32_t syncs = 0;
    uint64_t lastWriteOffset = 0;
    size_t lastWriteLen = 0;
    std::vector<uint8_t> file;

    static int32_t getSize(void *ctx, uint64_t *sizeOut)
    {
        auto *s = static_cast<MockStorage *>(ctx);
        if (!s->exists)
            return kErrNotFound;
        *sizeOut = s->file.size();
        return kOk;
    }

    static int32_t readAt(void *ctx, uint64_t offset, uint8_t *dst, size_t len)
    {
        auto *s = static_cast<MockStorage *>(ctx);
        if (!s->exists || offset > s->file.size() || len > s->file.size() - offset)
            return kErrIo;
        std::memcpy(dst, s->file.data() + offset, len);
        if (s->flipReadBack && s->flipOnNextReadBack && len > 0) {
            s->flipOnNextReadBack = false;
            dst[len - 1] ^= 0x01;
        }
        return kOk;
    }

    static int32_t writeAt(void *ctx, uint64_t offset, const uint8_t *src, size_t len, bool createFull)
    {
        auto *s = static_cast<MockStorage *>(ctx);
        if (s->readOnly)
            return kErrReadOnly;
        ++s->writes;
        s->lastWriteOffset = offset;
        s->lastWriteLen = len;
        if (createFull || !s->exists) {
            s->exists = true;
            if (s->file.size() < offset + len)
                s->file.resize(offset + len, 0);
        }
        if (offset > s->file.size() || len > s->file.size() - offset)
            return kErrIo;
        if (s->tornWrite) {
            const size_t n = s->tornBytes < len ? s->tornBytes : len;
            std::memcpy(s->file.data() + offset, src, n);
            return kErrIo;
        }
        std::memcpy(s->file.data() + offset, src, len);
        if (s->flipReadBack)
            s->flipOnNextReadBack = true;
        return kOk;
    }

    static int32_t sync(void *ctx)
    {
        auto *s = static_cast<MockStorage *>(ctx);
        ++s->syncs;
        return s->failSync ? kErrIo : kOk;
    }

    StorageOps ops()
    {
        StorageOps o{};
        o.ctx = this;
        o.readOnly = readOnly;
        o.getSize = &MockStorage::getSize;
        o.readAt = &MockStorage::readAt;
        o.writeAt = &MockStorage::writeAt;
        o.sync = &MockStorage::sync;
        return o;
    }
};

SlotHeader makeActiveHeader(uint64_t gen, uint32_t payloadBytes, uint32_t entryCount,
                            uint64_t updatedAt, const uint8_t *tag = nullptr)
{
    SlotHeader h{};
    h.generation = gen;
    h.flags = kFlagActive | (tag ? kFlagHasTag : 0u);
    h.payloadBytes = payloadBytes;
    h.entryCount = entryCount;
    h.updatedAtSec = updatedAt;
    if (tag)
        std::memcpy(h.deviceTag, tag, kDeviceTagBytes);
    return h;
}

}  // namespace

int main()
{
    // 1. Path & layout constants.
    assert(std::strcmp(kKeybagPath, "/private/var/.muyu-aks-keybag-v1") == 0);
    assert(kSlotSize == 4096u);
    assert(kDualSlotBytes == 8192u);
    assert(kHeaderBytes == 64u);
    assert(kMaxPayloadBytes == 4032u);

    // 2. Known-answer IEEE 802.3 CRC-32 ("123456789" -> 0xCBF43926).
    const uint8_t crcVec[] = "123456789";
    assert((~crc32Update(0xffffffffu, crcVec, 9u)) == 0xcbf43926u);

    // 3. Little-endian integer round-trips.
    uint8_t le[8]{};
    putLe16(le, 0xbeefu);
    assert(getLe16(le) == 0xbeefu);
    putLe32(le, 0x12345678u);
    assert(getLe32(le) == 0x12345678u);
    putLe64(le, 0xfedcba9876543210ULL);
    assert(getLe64(le) == 0xfedcba9876543210ULL);
    putLe64(le, UINT64_MAX);
    assert(getLe64(le) == UINT64_MAX);

    // 4. Slot encode/decode round-trip across boundary payload lengths.
    const uint8_t tag[kDeviceTagBytes] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const uint8_t wrongTag[kDeviceTagBytes] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17};
    uint8_t slot[kSlotSize]{};
    uint8_t maxPayload[kMaxPayloadBytes]{};
    uint8_t outPayload[kMaxPayloadBytes]{};
    for (size_t i = 0; i < sizeof(maxPayload); ++i)
        maxPayload[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xffu);

    for (uint32_t slotIdx : {0u, 1u}) {
        for (uint32_t n : {0u, 1u, 33u, static_cast<uint32_t>(kMaxPayloadBytes)}) {
            SlotHeader h = makeActiveHeader(42u, n, n ? 3u : 0u, 1793325673ULL, tag);
            assert(encodeSlot(slotIdx, h, n ? maxPayload : nullptr, slot) == kOk);
            SlotHeader dec{};
            assert(decodeSlot(slot, slotIdx, &dec, outPayload, sizeof(outPayload)) == kOk);
            assert(dec.generation == 42u);
            assert(dec.flags == (kFlagActive | kFlagHasTag));
            assert(dec.payloadBytes == n);
            assert(dec.slotIndex == slotIdx);
            assert(dec.entryCount == (n ? 3u : 0u));
            assert(dec.updatedAtSec == 1793325673ULL);
            assert(verifyDeviceTag(dec, tag, true) == kOk);
            assert(verifyDeviceTag(dec, wrongTag, true) == kErrTagMismatch);
            assert(verifyDeviceTag(dec, nullptr, false) == kErrTagMismatch);
            if (n > 0)
                assert(std::memcmp(outPayload, maxPayload, n) == 0);
            // Cross-slot swap must fail.
            assert(decodeSlot(slot, slotIdx ^ 1u, &dec, nullptr, 0u) == kErrCorrupt);
        }
    }

    // 5. Reject malformed headers, flags, padding, oversized payloads, and bit flips.
    {
        SlotHeader h = makeActiveHeader(1u, 16u, 1u, 100u, nullptr);
        assert(encodeSlot(0u, h, maxPayload, slot) == kOk);
        assert(decodeSlot(slot, 0u, nullptr, outPayload, 15u) == kErrNoSpace);

        // Single-bit flips across header, CRC, payload, and trailing pad must all fail.
        for (size_t pos : {size_t(0), size_t(4), size_t(6), size_t(8), size_t(16), size_t(20),
                           size_t(24), size_t(28), size_t(32), size_t(40), size_t(56), size_t(60),
                           size_t(64), size_t(79), size_t(80), size_t(kSlotSize - 1)}) {
            slot[pos] ^= 0x01;
            assert(decodeSlot(slot, 0u, nullptr, nullptr, 0u) == kErrCorrupt);
            slot[pos] ^= 0x01;
        }
        assert(decodeSlot(slot, 0u, nullptr, nullptr, 0u) == kOk);

        // Invalid encode arguments.
        SlotHeader bad = h;
        bad.generation = 0;
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.payloadBytes = kMaxPayloadBytes + 1u;
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.flags = kFlagActive | kFlagWiped;
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.flags = 0u;
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.flags = kFlagActive | (1u << 15);
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.flags = kFlagWiped;
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        bad = h;
        bad.deviceTag[0] = 1u;  // tag bytes set without kFlagHasTag
        assert(encodeSlot(0u, bad, maxPayload, slot) == kErrBadArg);
        assert(encodeSlot(2u, h, maxPayload, slot) == kErrBadArg);
    }

    // 6. Dual-slot selection & fallback rules.
    {
        uint8_t dual[kDualSlotBytes]{};
        DualSlotState st{};
        assert(selectActiveSlot(dual, &st) == kErrCorrupt && st.activeSlot == -1);

        // Only slot 0 valid, slot 1 zero (fresh creation).
        assert(encodeSlot(0u, makeActiveHeader(1u, 8u, 1u, 10u), maxPayload, dual) == kOk);
        assert(selectActiveSlot(dual, &st) == 0 && !st.fellBack && st.activeHeader.generation == 1u);

        // Slot 1 corrupted (non-zero garbage) -> falls back to slot 0 with fellBack=true.
        dual[kSlotSize + 5] = 0xde;
        assert(selectActiveSlot(dual, &st) == 0 && st.fellBack && st.activeHeader.generation == 1u);

        // Both valid, slot 1 newer -> picks slot 1.
        assert(encodeSlot(1u, makeActiveHeader(2u, 12u, 2u, 20u), maxPayload, dual + kSlotSize) == kOk);
        assert(selectActiveSlot(dual, &st) == 1 && !st.fellBack && st.activeHeader.generation == 2u);

        // Corrupt slot 1 -> falls back to surviving slot 0!
        dual[kSlotSize + 70] ^= 0x80;
        assert(selectActiveSlot(dual, &st) == 0 && st.fellBack && st.activeHeader.generation == 1u);

        // Corrupt slot 0, restore valid slot 1 -> falls back to surviving slot 1!
        assert(encodeSlot(1u, makeActiveHeader(2u, 12u, 2u, 20u), maxPayload, dual + kSlotSize) == kOk);
        dual[12] ^= 0x04;
        assert(selectActiveSlot(dual, &st) == 1 && st.fellBack && st.activeHeader.generation == 2u);

        // Equal generation with identical payload -> slot 0, ambiguousTie=false.
        assert(encodeSlot(0u, makeActiveHeader(5u, 12u, 2u, 50u), maxPayload, dual) == kOk);
        assert(encodeSlot(1u, makeActiveHeader(5u, 12u, 2u, 50u), maxPayload, dual + kSlotSize) == kOk);
        assert(selectActiveSlot(dual, &st) == 0 && !st.ambiguousTie);

        // Equal generation with different payload -> slot 0, ambiguousTie=true.
        uint8_t altPayload[12]{};
        std::memcpy(altPayload, maxPayload, sizeof(altPayload));
        altPayload[0] ^= 0xff;
        assert(encodeSlot(1u, makeActiveHeader(5u, 12u, 2u, 50u), altPayload, dual + kSlotSize) == kOk);
        assert(selectActiveSlot(dual, &st) == 0 && st.ambiguousTie);
    }

    // 7. Atomic commit, alternating slots, torn-write fallback, sync failure, read-only, overflow, and wipe.
    {
        MockStorage store;
        DualSlotState st{};
        uint8_t scratch[kDualSlotBytes]{};
        uint8_t loaded[kDualSlotBytes]{};

        // Initial load sees ENOENT.
        assert(loadDualSlots(store.ops(), loaded, &st, tag, true) == kErrNotFound);
        assert(st.loaded && st.activeSlot == -1);

        // Read-only refuses initial commit with zero writes.
        store.readOnly = true;
        assert(commitDualSlot(store.ops(), maxPayload, 16u, 1u, kFlagActive | kFlagHasTag,
                              100u, tag, &st, scratch) == kErrReadOnly);
        assert(store.writes == 0);
        store.readOnly = false;

        // Commit gen 1 creates full 8 KiB file with slot 0 active.
        assert(commitDualSlot(store.ops(), maxPayload, 16u, 1u, kFlagActive | kFlagHasTag,
                              100u, tag, &st, scratch) == kOk);
        assert(store.file.size() == kDualSlotBytes && store.lastWriteOffset == 0 && store.lastWriteLen == kDualSlotBytes);
        assert(st.activeSlot == 0 && st.activeHeader.generation == 1u);

        // Commit gen 2 writes ONLY slot 1 (offset 4096, len 4096), never overwriting slot 0.
        uint8_t p2[24];
        std::memset(p2, 0x55, sizeof(p2));
        assert(commitDualSlot(store.ops(), p2, sizeof(p2), 2u, kFlagActive | kFlagHasTag,
                              200u, tag, &st, scratch) == kOk);
        assert(store.lastWriteOffset == kSlotSize && store.lastWriteLen == kSlotSize);
        assert(st.activeSlot == 1 && st.activeHeader.generation == 2u);

        // Simulated torn write (mid-header, 40 bytes) when trying to commit gen 3 into slot 0:
        // slot 1 MUST survive intact on reboot!
        store.tornWrite = true;
        store.tornBytes = 40u;
        uint8_t p3[32];
        std::memset(p3, 0x77, sizeof(p3));
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 3u, kFlagActive | kFlagHasTag,
                              300u, tag, &st, scratch) == kErrIo);
        assert(st.activeSlot == 1 && st.activeHeader.generation == 2u);
        store.tornWrite = false;

        DualSlotState rebootSt{};
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, tag, true) == kOk);
        assert(rebootSt.activeSlot == 1 && rebootSt.fellBack && rebootSt.activeHeader.generation == 2u);
        SlotHeader recoveredHdr{};
        assert(decodeSlot(loaded + kSlotSize, 1u, &recoveredHdr, outPayload, sizeof(outPayload)) == kOk);
        assert(recoveredHdr.payloadBytes == sizeof(p2) && std::memcmp(outPayload, p2, sizeof(p2)) == 0);

        // Simulated torn write (mid-payload, 70 bytes) also falls back cleanly to slot 1!
        store.tornWrite = true;
        store.tornBytes = 70u;
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 3u, kFlagActive | kFlagHasTag,
                              300u, tag, &st, scratch) == kErrIo);
        store.tornWrite = false;
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, tag, true) == kOk);
        assert(rebootSt.activeSlot == 1 && rebootSt.fellBack && rebootSt.activeHeader.generation == 2u);

        // Wrong device tag rejected on load.
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, wrongTag, true) == kErrTagMismatch);

        // Simulated sync failure leaves in-memory active state unchanged (gen 2, slot 1),
        // even though the alternate slot bytes reached storage.
        const auto fileBeforeSyncFail = store.file;
        store.failSync = true;
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 3u, kFlagActive | kFlagHasTag,
                              300u, tag, &st, scratch) == kErrIo);
        assert(st.activeSlot == 1 && st.activeHeader.generation == 2u);
        store.failSync = false;
        store.file = fileBeforeSyncFail;  // simulate power loss dropping unsynced write

        // Simulated read-back bit flip rejects commit without updating active state.
        const auto fileBeforeFlip = store.file;
        store.flipReadBack = true;
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 3u, kFlagActive | kFlagHasTag,
                              300u, tag, &st, scratch) == kErrCorrupt);
        assert(st.activeSlot == 1 && st.activeHeader.generation == 2u);
        store.flipReadBack = false;
        store.file = fileBeforeFlip;  // restore prior durable disk image

        // Normal commit gen 3 succeeds into slot 0 (recovering over torn slot 0).
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 3u, kFlagActive | kFlagHasTag,
                              300u, tag, &st, scratch) == kOk);
        assert(st.activeSlot == 0 && st.activeHeader.generation == 3u);

        // Wipe writes kFlagWiped tombstone into slot 1 with gen 4 so gen 3 CANNOT resurrect.
        assert(wipeDualSlot(store.ops(), 400u, tag, true, &st, scratch) == kOk);
        assert(st.activeSlot == 1 && st.activeHeader.generation == 4u);
        assert((st.activeHeader.flags & kFlagWiped) != 0);
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, tag, true) == kOk);
        assert(rebootSt.activeSlot == 1 && (rebootSt.activeHeader.flags & kFlagWiped) != 0);
        assert(rebootSt.activeHeader.generation == 4u);

        // UINT64_MAX generation overflow refuses write without modifying storage.
        SlotHeader maxGenHdr = makeActiveHeader(UINT64_MAX, 0u, 0u, 500u, tag);
        assert(encodeSlot(0u, maxGenHdr, nullptr, store.file.data()) == kOk);
        const uint32_t writesBefore = store.writes;
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 1u, kFlagActive | kFlagHasTag,
                              501u, tag, &st, scratch) == kErrOverflow);
        assert(store.writes == writesBefore);

        // Corrupt/truncated file sizes fail closed on load and non-recreate commit.
        store.file.resize(4096u);
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, tag, true) == kErrCorrupt);
        assert(commitDualSlot(store.ops(), p3, sizeof(p3), 1u, kFlagActive | kFlagHasTag,
                              502u, tag, &st, scratch, false) == kErrCorrupt);

        // Wipe recovers truncated file to a clean 8 KiB wiped dual-slot file.
        assert(wipeDualSlot(store.ops(), 503u, tag, true, &st, scratch) == kOk);
        assert(store.file.size() == kDualSlotBytes);
        assert(loadDualSlots(store.ops(), loaded, &rebootSt, tag, true) == kOk);
        assert((rebootSt.activeHeader.flags & kFlagWiped) != 0);
    }

    std::printf("keybag_host: all passed\n");
    return 0;
}
