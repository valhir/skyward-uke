// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, NativeKeyStoreEvents contributors. All rights reserved.
//
// Software AppleKeyStore service adapted from UniXNU/AppleKeyStoreState (pins/keystore.lock.toml).
// Provides the device/system keybag (handles 0 and -3) for bluetoothd link keys and one deterministic
// software keybag per user UID (UID >= 500, handles -uid and session alias -2) for secd's Data Protection
// Keychain and applekeystored's user.kb load/unlock lifecycle. All wrapping uses a software 8-byte truncated
// SHA-256 MAC and SHA-256 counter-mode XOR stream keyed from /chosen/unique-chip-id (with UID and class
// domain separation for user bags) — not hardware SEP protection and not RFC 3394 AES Key Wrap.
//
// Access is governed by a capability whitelist table (kClientPolicy). Unlisted callers (loginwindow,
// keybagd, opendirectoryd, APFS, LocalAuthenticationRemoteService, authd, SecurityAgent) receive
// kIOReturnNotReady on open(), and unauthorized -uid device-state queries return kIOReturnNotFound
// (matching upstream AppleKeyStoreState) so LocalAuthentication stays on OpenDirectory / acm_fastsim=1.
#ifdef MUYU_KEYSTORE_HOST_TEST
#include <sched.h>
#include "tests/KeyStoreHostFixture.h"
#else
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/crypto/sha2.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include "KeybagStore.h"
#endif

namespace erhai_aks {
constexpr uint32_t kSelCreateBag = 2, kSelSaveBag = 3, kSelUnloadBag = 4, kSelSetSystem = 5, kSelLoadBag = 6;
constexpr uint32_t kSelLockState = 7, kSelWrapKey = 10, kSelUnwrapKey = 11, kSelUnlockBag = 12, kSelLockBag = 13;
constexpr uint32_t kSelGetSystem = 14, kSelDeviceState = 17, kSelBagUuid = 23, kSelGetConfiguration = 31;
constexpr uint32_t kSelExtendedDeviceState = 35, kSelGeneration = 40, kSelCacheFlow = 160;

constexpr size_t kMinChipIdBytes = 8, kTagBytes = 8, kMaxKeyBytes = 256, kUserBlobBytes = 24;
constexpr uint64_t kSystemHandle = 0, kLockedState = 1, kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4, kUnlockedState = 0, kMinUserUid = 500;
constexpr int32_t kStagingHandle = 1, kSessionHandle = -2, kSystemKeychainHandle = -6;
constexpr IOReturn kAksError = static_cast<IOReturn>(0xe00002bc);
constexpr IOReturn kAksNotFound = static_cast<IOReturn>(0xe00002f0);  // kIOReturnNotFound -> MobileKeyBag -8

// Capabilities granted by kClientPolicy on open().
constexpr uint32_t kCapState = 1u << 0;  // read-only system keybag state
constexpr uint32_t kCapKeys  = 1u << 1;  // wrap/unwrap keys and own session/user keybag crypto
constexpr uint32_t kCapBags  = 1u << 2;  // create/save/load/set_system/unlock/lock/unload user keybags

struct ClientRule {
    const char *entitlement;
    const char *requiredAlso;
    bool requireAdmin;
    uint32_t caps;
};

// Entitlement-to-capability policy table (evaluated additively in open(); add rows here without changing structure).
// Verified against macOS 27.3 (26C5035r) OS volume:
//   - access-keychain-keys: secd (UID 501 / root), securityd_system, coreauthd
//   - domain.select + config.set.user_uuid (root): matches only /usr/libexec/applekeystored
//     (excludes keybagd which lacks domain.select, and opendirectoryd/loginwindow/storagekitd which lack config.set.user_uuid)
//   - BluetoothServices (root): bluetoothd
constexpr ClientRule kClientPolicy[] = {
    {"com.apple.keystore.access-keychain-keys", nullptr, false, kCapState | kCapKeys},
    {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid", true, kCapState | kCapBags},
    {"com.apple.BluetoothServices", nullptr, true, kCapState},
};

void wipe(void *buf, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i)
        p[i] = 0;
}

void putLe32(uint8_t out[4], uint32_t v)
{
    out[0] = static_cast<uint8_t>(v);
    out[1] = static_cast<uint8_t>(v >> 8);
    out[2] = static_cast<uint8_t>(v >> 16);
    out[3] = static_cast<uint8_t>(v >> 24);
}

uint32_t getLe32(const uint8_t in[4])
{
    return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
           (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

bool normHandle(uint64_t raw, int32_t &out)
{
    uint64_t hi = raw >> 32;
    if (hi != 0 && hi != 0xffffffffULL)
        return false;
    out = static_cast<int32_t>(static_cast<uint32_t>(raw));
    return !(hi == 0xffffffffULL && out >= 0);
}

bool isSystemBag(uint64_t raw)
{
    int32_t h = 0;
    return normHandle(raw, h) && (h == 0 || h == -3);
}

// AKSHandle.systemKeychain (-6): read-only state/config only (must not enter isSystemBag crypto/UUID/flow paths).
bool isSystemKeychainBag(uint64_t raw)
{
    int32_t h = 0;
    return normHandle(raw, h) && h == kSystemKeychainHandle;
}

size_t readUniqueChipId(uint8_t *out, size_t capacity)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t len = data ? data->getLength() : 0;
    const uint8_t *bytes = len ? static_cast<const uint8_t *>(data->getBytesNoCopy()) : nullptr;
    uint8_t nonZero = 0;
    if (bytes && len >= kMinChipIdBytes && len <= capacity) {
        for (size_t i = 0; i < len; ++i) {
            out[i] = bytes[i];
            nonZero |= bytes[i];
        }
    } else {
        len = 0;
    }
    if (chosen)
        chosen->release();
    return nonZero ? len : 0;
}

bool deviceKey(uint8_t key[SHA256_DIGEST_LENGTH])
{
    uint8_t id[32];
    size_t n = readUniqueChipId(id, sizeof(id));
    if (!n)
        return false;
    static const char kDomain[] = "UniXNU AppleKeyStore v1";
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, kDomain, sizeof(kDomain) - 1);
    SHA256_Update(&ctx, id, n);
    SHA256_Final(key, &ctx);
    wipe(id, sizeof(id));
    return true;
}

bool userBagUuid(uint32_t uid, uint8_t uuid[16])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH], ule[4];
    if (!deviceKey(dev))
        return false;
    const uint8_t label = 'V';
    putLe32(ule, uid);
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, ule, sizeof(ule));
    SHA256_Final(digest, &ctx);
    memcpy(uuid, digest, 16);
    wipe(dev, sizeof(dev));
    wipe(digest, sizeof(digest));
    return true;
}

bool userClassKey(uint32_t uid, uint32_t keyclass, uint8_t key[SHA256_DIGEST_LENGTH])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], uuid[16], ule[4], cle[4];
    if (!deviceKey(dev) || !userBagUuid(uid, uuid)) {
        wipe(dev, sizeof(dev));
        return false;
    }
    const uint8_t label = 'K';
    putLe32(ule, uid);
    putLe32(cle, keyclass);
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, ule, sizeof(ule));
    SHA256_Update(&ctx, uuid, sizeof(uuid));
    SHA256_Update(&ctx, cle, sizeof(cle));
    SHA256_Final(key, &ctx);
    wipe(dev, sizeof(dev));
    wipe(uuid, sizeof(uuid));
    return true;
}

bool encodeUserBlob(uint32_t uid, uint8_t blob[kUserBlobBytes])
{
    uint8_t dev[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH];
    if (!deviceKey(dev))
        return false;
    memcpy(blob, "UKB2", 4);
    putLe32(blob + 4, 1);
    putLe32(blob + 8, uid);
    putLe32(blob + 12, 0);
    const uint8_t label = 'B';
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, dev, sizeof(dev));
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, blob, 16);
    SHA256_Final(digest, &ctx);
    memcpy(blob + 16, digest, kTagBytes);
    wipe(dev, sizeof(dev));
    wipe(digest, sizeof(digest));
    return true;
}

bool decodeUserBlob(const uint8_t *blob, size_t len, uint32_t &uidOut)
{
    if (!blob || len != kUserBlobBytes || memcmp(blob, "UKB2", 4) != 0 ||
        getLe32(blob + 4) != 1 || getLe32(blob + 12) != 0)
        return false;
    uint32_t uid = getLe32(blob + 8);
    if (uid != 0 && uid < kMinUserUid)
        return false;
    uint8_t expected[kUserBlobBytes];
    if (!encodeUserBlob(uid, expected))
        return false;
    uint8_t diff = 0;
    for (size_t i = 16; i < kUserBlobBytes; ++i)
        diff |= static_cast<uint8_t>(expected[i] ^ blob[i]);
    wipe(expected, sizeof(expected));
    if (diff)
        return false;
    uidOut = uid;
    return true;
}

// Per-UID software keybag table: one node per UID (no fixed bag cap, no dynamic handle pool), plus one fixed
// staging slot (handle 1) for applekeystored's two-step create/load -> set_system -> unload handshake.
class UserBagStore {
    struct Node {
        uint32_t uid;
        bool registered;
        bool unlocked;
        Node *next;
    };
    struct Staging {
        bool active;
        bool unlocked;
        uint32_t uid;
    };
    IOLock *fLock = nullptr;
    Node *fHead = nullptr;
    Staging fStaging{false, false, 0};
    uint32_t fActiveClients = 0;
    bool fStopping = false;

    Node *findLocked(uint32_t uid) const
    {
        for (Node *n = fHead; n; n = n->next) {
            if (n->uid == uid)
                return n;
        }
        return nullptr;
    }

    Node *ensureLocked(uint32_t uid, bool defaultUnlocked)
    {
        if (Node *n = findLocked(uid))
            return n;
        Node *n = static_cast<Node *>(IOMallocZero(sizeof(Node)));
        if (!n)
            return nullptr;
        n->uid = uid;
        n->registered = false;
        n->unlocked = defaultUnlocked;
        n->next = fHead;
        fHead = n;
        return n;
    }

public:
    bool init()
    {
        __atomic_store_n(&fStopping, false, __ATOMIC_RELAXED);
        fActiveClients = 0;
        fLock = IOLockAlloc();
        return fLock != nullptr;
    }

    void destroy()
    {
        // Never call IOLockFree() here: concurrent callers may have loaded fLock.
        // Only AppleKeyStore::free() calls freeLock() once IOKit guarantees zero callers.
        IOLock *lk = fLock;
        if (!lk)
            return;
        IOLockLock(lk);
        __atomic_store_n(&fStopping, true, __ATOMIC_RELEASE);
        if (fActiveClients != 0) {
            IOLockUnlock(lk);
            return;
        }
        Node *n = fHead;
        fHead = nullptr;
        fStaging = Staging{false, false, 0};
        IOLockUnlock(lk);
        while (n) {
            Node *next = n->next;
            IOFree(n, sizeof(Node));
            n = next;
        }
    }

    void freeLock()
    {
        IOLock *lk = fLock;
        if (!lk)
            return;
        IOLockLock(lk);
        __atomic_store_n(&fStopping, true, __ATOMIC_RELEASE);
        if (fActiveClients != 0) {
            IOLockUnlock(lk);
            return;
        }
        Node *n = fHead;
        fHead = nullptr;
        fStaging = Staging{false, false, 0};
        fLock = nullptr;
        IOLockUnlock(lk);
        while (n) {
            Node *next = n->next;
            IOFree(n, sizeof(Node));
            n = next;
        }
        IOLockFree(lk);
    }

    bool acquireClient()
    {
        IOLock *lk = fLock;
        if (!lk)
            return false;
        IOLockLock(lk);
        if (__atomic_load_n(&fStopping, __ATOMIC_RELAXED)) {
            IOLockUnlock(lk);
            return false;
        }
        ++fActiveClients;
        IOLockUnlock(lk);
        return true;
    }

    void releaseClient()
    {
        IOLock *lk = fLock;
        if (!lk)
            return;
        Node *toFree = nullptr;
        IOLockLock(lk);
        if (fActiveClients > 0)
            --fActiveClients;
        if (__atomic_load_n(&fStopping, __ATOMIC_RELAXED) && fActiveClients == 0) {
            toFree = fHead;
            fHead = nullptr;
            fStaging = Staging{false, false, 0};
        }
        IOLockUnlock(lk);
        while (toFree) {
            Node *next = toFree->next;
            IOFree(toFree, sizeof(Node));
            toFree = next;
        }
    }

    bool ready() const
    {
        return fLock != nullptr && !__atomic_load_n(&fStopping, __ATOMIC_ACQUIRE);
    }

    IOReturn createBag(int32_t &handleOut)
    {
        if (!fLock)
            return kAksError;
        uint8_t dev[SHA256_DIGEST_LENGTH];
        if (!deviceKey(dev))
            return kAksError;
        wipe(dev, sizeof(dev));
        IOLockLock(fLock);
        fStaging = Staging{true, true, 0};
        IOLockUnlock(fLock);
        handleOut = kStagingHandle;
        return kIOReturnSuccess;
    }

    IOReturn loadBag(const uint8_t *blob, size_t len, int32_t &handleOut)
    {
        if (!fLock)
            return kAksError;
        uint32_t uid = 0;
        if (!decodeUserBlob(blob, len, uid))
            return kAksError;
        IOLockLock(fLock);
        fStaging = Staging{true, false, uid};
        IOLockUnlock(fLock);
        handleOut = kStagingHandle;
        return kIOReturnSuccess;
    }

    IOReturn saveBag(uint64_t rawHandle, uint8_t blob[kUserBlobBytes])
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        uint32_t uid = 0;
        bool ok = false;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            ok = fStaging.active;
            uid = fStaging.uid;
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                Node *n = findLocked(static_cast<uint32_t>(neg));
                if (n && n->registered) {
                    ok = true;
                    uid = n->uid;
                }
            }
        }
        IOLockUnlock(fLock);
        if (!ok)
            return kAksError;
        return encodeUserBlob(uid, blob) ? kIOReturnSuccess : kAksError;
    }

    IOReturn setSystem(uint64_t rawHandle, uint64_t rawTarget, uint32_t callerUid)
    {
        int32_t h = 0, t = 0;
        if (!fLock || !normHandle(rawHandle, h) || !normHandle(rawTarget, t) || h != kStagingHandle)
            return kAksError;
        uint32_t uid = 0;
        if (t == 0)
            uid = 0;
        else if (t == -3)
            uid = callerUid;
        else if (t >= static_cast<int32_t>(kMinUserUid))
            uid = static_cast<uint32_t>(t);
        else
            return kAksError;
        IOLockLock(fLock);
        if (!fStaging.active || (uid != 0 && fStaging.uid != 0 && fStaging.uid != uid)) {
            IOLockUnlock(fLock);
            return kAksError;
        }
        IOReturn rc = kIOReturnSuccess;
        if (uid >= kMinUserUid) {
            Node *n = ensureLocked(uid, fStaging.unlocked);
            if (!n) {
                rc = kIOReturnNoMemory;
            } else {
                n->registered = true;
                n->unlocked = fStaging.unlocked;
                fStaging.uid = uid;
            }
        }
        IOLockUnlock(fLock);
        return rc;
    }

    IOReturn unloadBag(uint64_t rawHandle)
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        bool ok = false;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            ok = fStaging.active;
            fStaging = Staging{false, false, 0};
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                if (Node *n = findLocked(static_cast<uint32_t>(neg)); n && n->registered) {
                    n->registered = false;
                    n->unlocked = false;
                    ok = true;
                }
            }
        }
        IOLockUnlock(fLock);
        return ok ? kIOReturnSuccess : kAksError;
    }

    IOReturn setUnlocked(uint64_t rawHandle, bool unlocked)
    {
        int32_t h = 0;
        if (!fLock || !normHandle(rawHandle, h))
            return kAksError;
        IOReturn rc = kAksError;
        IOLockLock(fLock);
        if (h == kStagingHandle) {
            if (fStaging.active) {
                if (fStaging.uid >= kMinUserUid) {
                    Node *n = ensureLocked(fStaging.uid, unlocked);
                    if (!n) {
                        IOLockUnlock(fLock);
                        return kIOReturnNoMemory;
                    }
                    n->unlocked = unlocked;
                }
                fStaging.unlocked = unlocked;
                rc = kIOReturnSuccess;
            }
        } else if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg >= kMinUserUid && neg <= 0x7fffffffLL) {
                Node *n = ensureLocked(static_cast<uint32_t>(neg), unlocked);
                if (!n) {
                    rc = kIOReturnNoMemory;
                } else {
                    n->unlocked = unlocked;
                    rc = kIOReturnSuccess;
                }
            }
        }
        IOLockUnlock(fLock);
        return rc;
    }

    bool queryStaging(uint32_t &uidOut, bool &unlockedOut) const
    {
        if (!fLock)
            return false;
        IOLockLock(fLock);
        const bool ok = fStaging.active;
        if (ok) {
            uidOut = fStaging.uid;
            unlockedOut = fStaging.unlocked;
        }
        IOLockUnlock(fLock);
        return ok;
    }

    bool queryUser(uint32_t uid, bool requireRegistered, bool &unlockedOut) const
    {
        if (!fLock || uid < kMinUserUid)
            return false;
        IOLockLock(fLock);
        const Node *n = findLocked(uid);
        bool ok = false;
        if (requireRegistered) {
            if (n && n->registered) {
                unlockedOut = n->unlocked;
                ok = true;
            }
        } else {
            unlockedOut = n && n->unlocked;
            ok = true;
        }
        IOLockUnlock(fLock);
        return ok;
    }
};

// Software key wrapping: 8-byte truncated SHA-256 MAC + SHA-256 counter-mode XOR stream.
void wrapTag(const uint8_t key[SHA256_DIGEST_LENGTH], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes])
{
    uint8_t digest[SHA256_DIGEST_LENGTH];
    const uint8_t label = 'T';
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
    SHA256_Update(&ctx, &label, 1);
    SHA256_Update(&ctx, plain, n);
    SHA256_Final(digest, &ctx);
    memcpy(tag, digest, kTagBytes);
    wipe(digest, sizeof(digest));
}

void wrapStream(const uint8_t key[SHA256_DIGEST_LENGTH], const uint8_t tag[kTagBytes],
                const uint8_t *in, uint8_t *out, size_t n)
{
    const uint8_t label = 'S';
    uint8_t digest[SHA256_DIGEST_LENGTH];
    for (size_t at = 0; at < n; at += SHA256_DIGEST_LENGTH) {
        uint8_t counter[4] = {
            static_cast<uint8_t>(at >> 5), static_cast<uint8_t>(at >> 13),
            static_cast<uint8_t>(at >> 21), static_cast<uint8_t>(at >> 29),
        };
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
        SHA256_Update(&ctx, &label, 1);
        SHA256_Update(&ctx, tag, kTagBytes);
        SHA256_Update(&ctx, counter, sizeof(counter));
        SHA256_Final(digest, &ctx);
        for (size_t i = 0; i < SHA256_DIGEST_LENGTH && at + i < n; ++i)
            out[at + i] = in[at + i] ^ digest[i];
    }
    wipe(digest, sizeof(digest));
}

IOReturn readInput(IOExternalMethodArguments *args, uint8_t *buf, size_t cap, size_t &outLen)
{
    if (args->structureInputDescriptor) {
        size_t n = args->structureInputDescriptor->getLength();
        if (!n || n > cap)
            return kIOReturnBadArgument;
        IOReturn rc = args->structureInputDescriptor->prepare();
        if (rc != kIOReturnSuccess)
            return rc;
        IOByteCount got = args->structureInputDescriptor->readBytes(0, buf, n);
        args->structureInputDescriptor->complete();
        if (got != n)
            return kIOReturnVMError;
        outLen = n;
        return kIOReturnSuccess;
    }
    size_t n = args->structureInputSize;
    if (!args->structureInput || !n || n > cap)
        return kIOReturnBadArgument;
    memcpy(buf, args->structureInput, n);
    outLen = n;
    return kIOReturnSuccess;
}

IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n)
{
    if (args->structureOutputDescriptor) {
        if (n > args->structureOutputDescriptor->getLength())
            return kIOReturnNoSpace;
        IOReturn rc = args->structureOutputDescriptor->prepare();
        if (rc != kIOReturnSuccess)
            return rc;
        IOByteCount written = args->structureOutputDescriptor->writeBytes(0, data, n);
        args->structureOutputDescriptor->complete();
        if (written != n)
            return kIOReturnVMError;
        args->structureOutputDescriptorSize = static_cast<uint32_t>(n);
        return kIOReturnSuccess;
    }
    if (!args->structureOutput || n > args->structureOutputSize)
        return kIOReturnNoSpace;
    memcpy(args->structureOutput, data, n);
    args->structureOutputSize = static_cast<uint32_t>(n);
    return kIOReturnSuccess;
}

struct DerWriter {
    uint8_t *p;
    size_t cap, n = 0;
    bool ok = true;
    void put(uint8_t b) { if (n < cap) p[n++] = b; else ok = false; }
    void len(size_t l)
    {
        if (l < 0x80) {
            put(static_cast<uint8_t>(l));
        } else if (l < 0x100) {
            put(0x81);
            put(static_cast<uint8_t>(l));
        } else if (l < 0x10000) {
            put(0x82);
            put(static_cast<uint8_t>(l >> 8));
            put(static_cast<uint8_t>(l));
        } else {
            ok = false;
        }
    }
};

// Strict canonical ASN.1 DER TLV validator (minimal length encoding, exact bounds, bounded depth).
constexpr unsigned kDerMaxDepth = 8u;

bool parseDerLength(const uint8_t *buf, size_t len, size_t &pos, size_t &outLen)
{
    if (!buf || pos >= len)
        return false;
    const uint8_t first = buf[pos++];
    if (first < 0x80) {
        outLen = first;
        return outLen <= len - pos;
    }
    if (first == 0x80 || first == 0xff)  // reject indefinite / reserved length form
        return false;
    const size_t octets = static_cast<size_t>(first & 0x7fu);
    if (octets > 4u || octets > len - pos)
        return false;
    if (buf[pos] == 0u)  // non-minimal leading zero byte
        return false;
    size_t value = 0;
    for (size_t i = 0; i < octets; ++i)
        value = (value << 8) | buf[pos++];
    if (value < 0x80u || value > len - pos)
        return false;
    outLen = value;
    return true;
}

bool validateDerTlv(const uint8_t *buf, size_t len, size_t &pos, unsigned depth)
{
    if (!buf || depth > kDerMaxDepth || pos >= len)
        return false;
    const uint8_t tag = buf[pos++];
    if ((tag & 0x1fu) == 0x1fu)  // high-tag-number form not expected in AKS payloads
        return false;
    size_t contentLen = 0;
    if (!parseDerLength(buf, len, pos, contentLen))
        return false;
    const size_t end = pos + contentLen;
    if (tag & 0x20u) {  // constructed (SEQUENCE / SET / context-specific constructed)
        if (depth == kDerMaxDepth)
            return false;
        while (pos < end) {
            if (!validateDerTlv(buf, end, pos, depth + 1u))
                return false;
        }
        return pos == end;
    }
    pos = end;
    return true;
}

bool validateDerSequence(const uint8_t *buf, size_t len)
{
    if (!buf || len < 2u || buf[0] != 0x30u)
        return false;
    size_t pos = 0;
    if (!validateDerTlv(buf, len, pos, 0u))
        return false;
    return pos == len;
}

// Minimal big-endian two's-complement ASN.1 DER INTEGER content for signed 64-bit values (including negative -uid handles).
size_t derIntegerContent(int64_t v, uint8_t out[9])
{
    uint64_t u = static_cast<uint64_t>(v);
    uint8_t raw[8];
    for (int i = 0; i < 8; ++i)
        raw[i] = static_cast<uint8_t>(u >> (56 - 8 * i));
    size_t start = 0;
    if (v >= 0) {
        while (start < 7 && raw[start] == 0)
            ++start;
        size_t n = 0;
        if (raw[start] & 0x80)
            out[n++] = 0;
        while (start < 8)
            out[n++] = raw[start++];
        return n;
    }
    while (start < 7 && raw[start] == 0xff && (raw[start + 1] & 0x80))
        ++start;
    size_t n = 0;
    while (start < 8)
        out[n++] = raw[start++];
    return n;
}

size_t intEntrySize(const char *key, int64_t value)
{
    uint8_t c[9];
    return 2 + (2 + strlen(key)) + (2 + derIntegerContent(value, c));
}

size_t octetEntrySize(const char *key, size_t valLen)
{
    return 2 + (2 + strlen(key)) + (2 + valLen);
}

void putIntEntry(DerWriter &w, const char *key, int64_t value)
{
    uint8_t c[9];
    size_t kl = strlen(key), il = derIntegerContent(value, c);
    w.put(0x30);
    w.len((2 + kl) + (2 + il));
    w.put(0x0c);
    w.put(static_cast<uint8_t>(kl));
    for (size_t i = 0; i < kl; ++i)
        w.put(static_cast<uint8_t>(key[i]));
    w.put(0x02);
    w.put(static_cast<uint8_t>(il));
    for (size_t i = 0; i < il; ++i)
        w.put(c[i]);
}

void putOctetEntry(DerWriter &w, const char *key, const uint8_t *val, size_t valLen)
{
    size_t kl = strlen(key);
    w.put(0x30);
    w.len((2 + kl) + (2 + valLen));
    w.put(0x0c);
    w.put(static_cast<uint8_t>(kl));
    for (size_t i = 0; i < kl; ++i)
        w.put(static_cast<uint8_t>(key[i]));
    w.put(0x04);
    w.put(static_cast<uint8_t>(valLen));
    for (size_t i = 0; i < valLen; ++i)
        w.put(val[i]);
}

size_t encodeDeviceState(uint8_t *out, size_t capacity, int64_t sls, int64_t bh)
{
    struct Entry { const char *key; int64_t value; };
    const Entry entries[] = {{"ss", kStateFlags}, {"sls", sls}, {"sb", 0}, {"sfa", 0}, {"sgs", 0},
                             {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", bh}};
    size_t total = 0;
    for (const Entry &e : entries)
        total += intEntrySize(e.key, e.value);
    DerWriter w{out, capacity};
    w.put(0x31);
    w.len(total);
    for (const Entry &e : entries)
        putIntEntry(w, e.key, e.value);
    return w.ok ? w.n : 0;
}

// DER SET of SEQUENCE{UTF8String, INTEGER|OCTET STRING} for aks_get_configuration (selector 31).
size_t encodeConfig(uint8_t *out, size_t capacity, const uint8_t *groupUuid, const uint8_t *userUuid)
{
    size_t total = intEntrySize("etp", 172800) + intEntrySize("epp", 604800) +
                   intEntrySize("mua", 10) + intEntrySize("cf", 1) + intEntrySize("bd", 5) +
                   intEntrySize("gp", 0) + intEntrySize("cpg", 0);
    if (groupUuid)
        total += octetEntrySize("guuid", 16);
    if (userUuid)
        total += octetEntrySize("uuuid", 16);
    DerWriter w{out, capacity};
    w.put(0x31);
    w.len(total);
    putIntEntry(w, "etp", 172800);
    putIntEntry(w, "epp", 604800);
    if (groupUuid)
        putOctetEntry(w, "guuid", groupUuid, 16);
    putIntEntry(w, "mua", 10);
    putIntEntry(w, "cf", 1);
    putIntEntry(w, "bd", 5);
    if (userUuid)
        putOctetEntry(w, "uuuid", userUuid, 16);
    putIntEntry(w, "gp", 0);
    putIntEntry(w, "cpg", 0);
    return w.ok ? w.n : 0;
}

bool hasEntitlement(task_t task, const char *name)
{
    if (!task)
        return false;
    OSObject *value = IOUserClient::copyClientEntitlement(task, name);
    const bool ok = value == kOSBooleanTrue;
    if (value)
        value->release();
    return ok;
}
}  // namespace erhai_aks
using namespace erhai_aks;

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
    UserBagStore *fStore = nullptr;
    uint32_t fCaps = 0;
    uint32_t fUid = 0;
    bool fStoreHeld = false;
    // Bit 0: closing; bits 1..31: number of in-flight externalMethod() calls.
    static constexpr uint32_t kCallClosing = 1u;
    uint32_t fCallState = 0;

    void waitClosingDrain()
    {
        __atomic_fetch_or(&fCallState, kCallClosing, __ATOMIC_ACQ_REL);
        while ((__atomic_load_n(&fCallState, __ATOMIC_ACQUIRE) >> 1) != 0) {
#ifdef MUYU_KEYSTORE_HOST_TEST
            sched_yield();
#else
            IOSleep(1);
#endif
        }
    }

    void releaseStoreClient()
    {
        waitClosingDrain();
        if (__atomic_exchange_n(&fStoreHeld, false, __ATOMIC_ACQ_REL)) {
            UserBagStore *store = __atomic_exchange_n(&fStore, nullptr, __ATOMIC_ACQ_REL);
            if (store)
                store->releaseClient();
        }
    }

    bool hasCap(uint32_t cap) const { return (fCaps & cap) != 0; }

    // Resolves a non-system user-bag handle into (uid, canonical handle, unlocked state).
    // Returns kIOReturnSuccess, kAksNotFound (unregistered or unauthorized -uid), or kAksError.
    IOReturn resolveUser(uint64_t raw, bool forCrypto, uint32_t &uidOut, int32_t &canonOut, bool &unlockedOut) const
    {
        int32_t h = 0;
        if (!fStore || !normHandle(raw, h))
            return kAksError;
        if (h == kStagingHandle) {
            if (!hasCap(kCapBags) || forCrypto)
                return kAksError;
            uint32_t uid = 0;
            bool unlocked = false;
            if (!fStore->queryStaging(uid, unlocked))
                return kAksError;
            uidOut = uid;
            canonOut = kStagingHandle;
            unlockedOut = unlocked;
            return kIOReturnSuccess;
        }
        if (h == kSessionHandle) {
            if (!hasCap(kCapKeys) || fUid < kMinUserUid)
                return kAksError;
            bool unlocked = false;
            if (!fStore->queryUser(fUid, false, unlocked))
                return kAksError;
            uidOut = fUid;
            canonOut = -static_cast<int32_t>(fUid);
            unlockedOut = unlocked;
            return kIOReturnSuccess;
        }
        if (h < -3) {
            int64_t neg = -static_cast<int64_t>(h);
            if (neg < kMinUserUid || neg > 0x7fffffffLL)
                return kAksNotFound;
            uint32_t uid = static_cast<uint32_t>(neg);
            if (hasCap(kCapBags) && !forCrypto) {
                bool unlocked = false;
                if (!fStore->queryUser(uid, true, unlocked))
                    return kAksNotFound;
                uidOut = uid;
                canonOut = h;
                unlockedOut = unlocked;
                return kIOReturnSuccess;
            }
            if (hasCap(kCapKeys) && fUid >= kMinUserUid && uid == fUid) {
                bool unlocked = false;
                if (!fStore->queryUser(uid, false, unlocked))
                    return kAksError;
                uidOut = uid;
                canonOut = h;
                unlockedOut = unlocked;
                return kIOReturnSuccess;
            }
            return kAksNotFound;
        }
        return kAksError;
    }

    bool resolveCryptoKey(uint64_t handle, uint64_t keyclass, uint8_t key[SHA256_DIGEST_LENGTH]) const
    {
        if (isSystemBag(handle))
            return deviceKey(key);
        uint32_t uid = 0;
        int32_t canon = 0;
        bool unlocked = false;
        return resolveUser(handle, true, uid, canon, unlocked) == kIOReturnSuccess && unlocked &&
               userClassKey(uid, static_cast<uint32_t>(keyclass), key);
    }

    IOReturn wrapKey(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
            return kIOReturnBadArgument;
        uint8_t plain[kMaxKeyBytes], key[SHA256_DIGEST_LENGTH], blob[kTagBytes + kMaxKeyBytes];
        size_t n = 0;
        IOReturn rc = readInput(args, plain, sizeof(plain), n);
        if (rc != kIOReturnSuccess)
            return rc;
        if (!resolveCryptoKey(args->scalarInput[0], args->scalarInput[1], key)) {
            wipe(plain, sizeof(plain));
            return kAksError;
        }
        wrapTag(key, plain, n, blob);
        wrapStream(key, blob, plain, blob + kTagBytes, n);
        wipe(key, sizeof(key));
        wipe(plain, sizeof(plain));
        rc = writeOutput(args, blob, kTagBytes + n);
        wipe(blob, sizeof(blob));
        if (rc == kIOReturnSuccess)
            args->scalarOutput[0] = args->scalarInput[1];
        return rc;
    }

    IOReturn unwrapKey(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 2 || !args->scalarInput || args->scalarOutputCount != 0)
            return kIOReturnBadArgument;
        uint8_t blob[kTagBytes + kMaxKeyBytes], plain[kMaxKeyBytes], key[SHA256_DIGEST_LENGTH], tag[kTagBytes];
        size_t n = 0;
        IOReturn rc = readInput(args, blob, sizeof(blob), n);
        if (rc != kIOReturnSuccess)
            return rc;
        if (n <= kTagBytes) {
            wipe(blob, sizeof(blob));
            return kIOReturnBadArgument;
        }
        if (!resolveCryptoKey(args->scalarInput[0], args->scalarInput[1], key)) {
            wipe(blob, sizeof(blob));
            return kAksError;
        }
        n -= kTagBytes;
        wrapStream(key, blob, blob + kTagBytes, plain, n);
        wrapTag(key, plain, n, tag);
        uint8_t diff = 0;
        for (size_t i = 0; i < kTagBytes; ++i)
            diff |= static_cast<uint8_t>(tag[i] ^ blob[i]);
        rc = diff ? kAksError : writeOutput(args, plain, n);
        wipe(key, sizeof(key));
        wipe(plain, sizeof(plain));
        wipe(blob, sizeof(blob));
        return rc;
    }

    IOReturn bagUuid(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 1 || !args->scalarInput)
            return kIOReturnBadArgument;
        if (!isSystemBag(args->scalarInput[0])) {
            uint32_t uid = 0;
            int32_t canon = 0;
            bool unlocked = false;
            if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                return kAksError;
            uint8_t uuid[16];
            if (!userBagUuid(uid, uuid))
                return kAksError;
            args->scalarOutputCount = 0;
            IOReturn rc = writeOutput(args, uuid, sizeof(uuid));
            wipe(uuid, sizeof(uuid));
            return rc;
        }
        uint8_t key[SHA256_DIGEST_LENGTH], digest[SHA256_DIGEST_LENGTH];
        if (!deviceKey(key))
            return kAksError;
        const uint8_t label = 'U';
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, key, SHA256_DIGEST_LENGTH);
        SHA256_Update(&ctx, &label, 1);
        SHA256_Final(digest, &ctx);
        wipe(key, sizeof(key));
        args->scalarOutputCount = 0;
        IOReturn rc = writeOutput(args, digest, 16);
        wipe(digest, sizeof(digest));
        return rc;
    }

public:
    void free() override
    {
        releaseStoreClient();
        IOUserClient::free();
    }

    void configure(UserBagStore *store, uint32_t caps, uint32_t uid)
    {
        fStore = store;
        fCaps = caps;
        fUid = uid;
        fStoreHeld = (store != nullptr);
    }

    IOReturn clientClose() override
    {
        releaseStoreClient();
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                            OSObject *, void *) override
    {
        if (!args)
            return kAksError;
        uint32_t callState = __atomic_load_n(&fCallState, __ATOMIC_ACQUIRE);
        for (;;) {
            if (callState & kCallClosing)
                return kIOReturnNotReady;
            if (__atomic_compare_exchange_n(&fCallState, &callState, callState + 2u, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                break;
            }
        }
        struct CallGuard {
            uint32_t *state;
            ~CallGuard() { __atomic_fetch_sub(state, 2u, __ATOMIC_RELEASE); }
        } callGuard{&fCallState};
        UserBagStore *const activeStore = __atomic_load_n(&this->fStore, __ATOMIC_ACQUIRE);
        if (!activeStore)
            return kIOReturnNotReady;
        switch (selector) {
        case 0: case 9: case 26: case 27: case 55: case 101: case 102:
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        case kSelCreateBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount > 7 || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            int32_t handle = 0;
            IOReturn rc = fStore ? fStore->createBag(handle) : kAksError;
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            return rc;
        }
        case kSelSaveBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            uint8_t blob[kUserBlobBytes];
            IOReturn rc = fStore ? fStore->saveBag(args->scalarInput[0], blob) : kAksError;
            if (rc == kIOReturnSuccess)
                rc = writeOutput(args, blob, sizeof(blob));
            wipe(blob, sizeof(blob));
            return rc;
        }
        case kSelUnloadBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->unloadBag(args->scalarInput[0]) : kAksError;
        case kSelSetSystem:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount < 2 || args->scalarInputCount > 5 || !args->scalarInput ||
                args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setSystem(args->scalarInput[0], args->scalarInput[1], fUid) : kAksError;
        case kSelLoadBag: {
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 0 || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            uint8_t blob[kUserBlobBytes];
            size_t n = 0;
            IOReturn rc = readInput(args, blob, sizeof(blob), n);
            if (rc != kIOReturnSuccess)
                return rc;
            int32_t handle = 0;
            rc = fStore ? fStore->loadBag(blob, n, handle) : kAksError;
            wipe(blob, sizeof(blob));
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            return rc;
        }
        case kSelUnlockBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount < 1 || args->scalarInputCount > 5 || !args->scalarInput ||
                args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setUnlocked(args->scalarInput[0], true) : kAksError;
        case kSelLockBag:
            if (!hasCap(kCapBags))
                return kIOReturnNotPermitted;
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            return fStore ? fStore->setUnlocked(args->scalarInput[0], false) : kAksError;
        case kSelCacheFlow: {
            if (args->scalarInputCount > 0) {
                if (!args->scalarInput)
                    return kAksError;
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (!isSystemBag(args->scalarInput[0]) &&
                    resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                    return kAksError;
            }
            args->scalarOutputCount = 0;
            return kIOReturnSuccess;
        }
        case kSelGetSystem: {
            if (args->scalarOutputCount < 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (args->scalarInputCount == 0) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                return kIOReturnSuccess;
            }
            if (args->scalarInputCount != 1 || !args->scalarInput)
                return kIOReturnBadArgument;
            int32_t req = 0;
            if (!normHandle(args->scalarInput[0], req))
                return kAksError;
            if (req == 0 || (req == -3 && fUid == 0)) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                return kIOReturnSuccess;
            }
            uint32_t targetUid = 0;
            if (req == -3 && fUid >= kMinUserUid)
                targetUid = fUid;
            else if (req >= static_cast<int32_t>(kMinUserUid))
                targetUid = static_cast<uint32_t>(req);
            else
                return kAksError;
            bool unlocked = false;
            bool ok = false;
            if (hasCap(kCapBags))
                ok = fStore && fStore->queryUser(targetUid, true, unlocked);
            else if (hasCap(kCapKeys) && fUid >= kMinUserUid && targetUid == fUid)
                ok = fStore && fStore->queryUser(targetUid, false, unlocked);
            if (!ok)
                return kAksNotFound;
            args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(-static_cast<int32_t>(targetUid)));
            args->scalarOutputCount = 1;
            return kIOReturnSuccess;
        }
        case kSelLockState: {
            if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 1 || !args->scalarOutput)
                return kIOReturnBadArgument;
            if (isSystemBag(args->scalarInput[0])) {
                args->scalarOutput[0] = kUnlockedSinceBoot;
                return kIOReturnSuccess;
            }
            uint32_t uid = 0;
            int32_t canon = 0;
            bool unlocked = false;
            if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                return kAksError;
            args->scalarOutput[0] = unlocked ? kUnlockedSinceBoot : kLockedState;
            return kIOReturnSuccess;
        }
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0)
                return kIOReturnBadArgument;
            int64_t sls = kUnlockedState, bh = 0;
            if (args->scalarInputCount == 1) {
                if (!args->scalarInput)
                    return kAksError;
                if (!isSystemBag(args->scalarInput[0]) && !isSystemKeychainBag(args->scalarInput[0])) {
                    uint32_t uid = 0;
                    int32_t canon = 0;
                    bool unlocked = false;
                    IOReturn rc = resolveUser(args->scalarInput[0], false, uid, canon, unlocked);
                    if (rc != kIOReturnSuccess)
                        return rc;
                    sls = unlocked ? kUnlockedState : kLockedState;
                    bh = canon;
                }
            }
            uint8_t der[160];
            size_t n = encodeDeviceState(der, sizeof(der), sls, bh);
            return n ? writeOutput(args, der, n) : kIOReturnNoSpace;
        }
        case kSelWrapKey:
            return hasCap(kCapKeys) ? wrapKey(args) : kIOReturnNotPermitted;
        case kSelUnwrapKey:
            return hasCap(kCapKeys) ? unwrapKey(args) : kIOReturnNotPermitted;
        case kSelBagUuid:
            return bagUuid(args);
        case kSelGetConfiguration: {
            if (args->scalarInputCount > 1 || args->scalarOutputCount != 0 ||
                (args->scalarInputCount == 1 && !args->scalarInput))
                return kIOReturnBadArgument;
            if (args->scalarInputCount == 1 &&
                !isSystemBag(args->scalarInput[0]) &&
                !isSystemKeychainBag(args->scalarInput[0])) {
                int32_t h = 0;
                if (!normHandle(args->scalarInput[0], h))
                    return kAksError;
                return h < -3 ? kAksNotFound : kAksError;
            }
            uint8_t key[SHA256_DIGEST_LENGTH], guuid[SHA256_DIGEST_LENGTH]{}, uuuid[SHA256_DIGEST_LENGTH]{};
            const uint8_t *gp = nullptr, *up = nullptr;
            if (deviceKey(key)) {
                const uint8_t gl = 'G', ul = 'U';
                SHA256_CTX ctx;
                SHA256_Init(&ctx);
                SHA256_Update(&ctx, key, sizeof(key));
                SHA256_Update(&ctx, &gl, 1);
                SHA256_Final(guuid, &ctx);
                SHA256_Init(&ctx);
                SHA256_Update(&ctx, key, sizeof(key));
                SHA256_Update(&ctx, &ul, 1);
                SHA256_Final(uuuid, &ctx);
                wipe(key, sizeof(key));
                gp = guuid;
                up = uuuid;
            }
            uint8_t der[192];
            size_t n = encodeConfig(der, sizeof(der), gp, up);
            if (gp) {
                wipe(guuid, sizeof(guuid));
                wipe(uuuid, sizeof(uuuid));
            }
            return n ? writeOutput(args, der, n) : kIOReturnNoSpace;
        }
        case kSelGeneration: {
            if (args->scalarInputCount != 2 || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1)
                return kIOReturnBadArgument;
            if (!isSystemBag(args->scalarInput[0])) {
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess)
                    return kAksError;
            }
            args->scalarOutput[0] = 0;
            return kIOReturnSuccess;
        }
        default:
            return kAksError;
        }
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

#ifndef MUYU_KEYSTORE_HOST_TEST
extern "C" void native_aks_keybag_try_load(void);
#endif

class AppleKeyStore final : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore)
    UserBagStore fStore;

    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out)
    {
        if (out)
            *out = nullptr;
        if (!out || !task || !fStore.ready())
            return kIOReturnNotReady;
        const bool isAdmin =
            IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        uint32_t caps = 0;
        for (const ClientRule &rule : kClientPolicy) {
            if (rule.requireAdmin && !isAdmin)
                continue;
            if (!hasEntitlement(task, rule.entitlement))
                continue;
            if (rule.requiredAlso && !hasEntitlement(task, rule.requiredAlso))
                continue;
            caps |= rule.caps;
        }
        if (!caps)
            return kIOReturnNotReady;
#ifndef MUYU_KEYSTORE_HOST_TEST
        // Safe outside UserBagStore::fLock; no-op unless aks-keybag=1 and Data is mounted.
        native_aks_keybag_try_load();
#endif
        if (!fStore.acquireClient())
            return kIOReturnNotReady;
        AppleKeyStoreUserClient *client = new AppleKeyStoreUserClient;
        if (!client) {
            fStore.releaseClient();
            return kIOReturnNoMemory;
        }
        client->configure(&fStore, caps, static_cast<uint32_t>(kauth_getuid()));
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *out = client;
        return kIOReturnSuccess;
    }

public:
    bool start(IOService *provider) override
    {
        if (!IOService::start(provider) || !fStore.init())
            return false;
        setName("Native keystore state service");
        if (!setProperty("NativeKeyStoreEvents", true) || !setProperty("KeyOperationsAvailable", true)) {
            fStore.destroy();
            fStore.freeLock();
            IOService::stop(provider);
            return false;
        }
        registerService();
        return true;
    }

    void stop(IOService *provider) override
    {
        fStore.destroy();
        IOService::stop(provider);
    }

    void free() override
    {
        fStore.destroy();
        fStore.freeLock();
        IOService::free();
    }

    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override
    {
        return open(t, s, type, p, out);
    }

    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override
    {
        return open(t, s, type, nullptr, out);
    }
};
OSDefineMetaClassAndStructors(AppleKeyStore, IOService)

#ifndef MUYU_KEYSTORE_HOST_TEST
// Opt-in pure-integer dual-slot software keybag persistence (aks-keybag=1, default 0 for transition).
// File: /private/var/.muyu-aks-keybag-v1 (root-only, regular file, mode 0600, 2 x 4 KiB slots).
// Bind directly to XNU's _copyin symbol to avoid colliding with the copyin() fortify macro in libkern/copyio.h.
extern "C" int muyu_xnu_copyin(uint64_t uaddr, void *kaddr, size_t len) __asm__("_copyin") __attribute__((weak_import));
extern "C" volatile dev_t native_owner_data_device __attribute__((weak_import));
extern "C" volatile int native_owner_data_stage __attribute__((weak_import));
extern "C" volatile int native_owner_data_status __attribute__((weak_import));
extern "C" volatile int native_owner_data_readonly __attribute__((weak_import));
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1) __attribute__((weak_import));

namespace {
static IOLock *volatile gMuyuKeybagLock = nullptr;
static volatile uint32_t gMuyuKeybagLoadState = 0;  // 0=unloaded, 1=loading, 2=loaded, 3=failed
static muyu_keybag::DualSlotState gMuyuKeybagState{};

static IOLock *muyuKeybagLockGet()
{
    IOLock *lk = __atomic_load_n(&gMuyuKeybagLock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *created = IOLockAlloc();
        if (!created)
            return nullptr;
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&gMuyuKeybagLock, &expected, created, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = created;
        } else {
            IOLockFree(created);
            lk = expected;
        }
    }
    return lk;
}

static bool muyuKeybagDataReady()
{
    return &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
           native_owner_data_stage >= 4 && native_owner_data_status == 0 &&
           native_owner_data_device != NODEV;
}

static bool muyuKeybagDataReadOnly()
{
    return &native_owner_data_readonly && native_owner_data_readonly != 0;
}

static bool muyuKeybagMountMatches(vnode_t vp, bool requireWritable)
{
    mount_t mp = vnode_mount(vp);
    if (!mp)
        return false;
    if (requireWritable && (vfs_flags(mp) & MNT_RDONLY) != 0)
        return false;
    vnode_t devvp = vfs_devvp(mp);
    if (!devvp)
        return false;
    const dev_t actual = vnode_specrdev(devvp);
    vnode_put(devvp);
    return actual != NODEV && actual == native_owner_data_device;
}

static bool muyuKeybagCheckDir(vfs_context_t ctx, bool requireWritable)
{
    vnode_t dir = NULLVP;
    if (vnode_lookup(muyu_keybag::kKeybagDir, VNODE_LOOKUP_NOFOLLOW, &dir, ctx) != 0)
        return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    const bool ok = vnode_isdir(dir) &&
                    vnode_getattr(dir, &va, ctx) == 0 &&
                    VATTR_IS_SUPPORTED(&va, va_uid) && VATTR_IS_SUPPORTED(&va, va_mode) &&
                    va.va_uid == 0 && (va.va_mode & 0022u) == 0 &&
                    muyuKeybagMountMatches(dir, requireWritable);
    vnode_put(dir);
    return ok;
}

static bool muyuKeybagCheckFile(vnode_t vp, vfs_context_t ctx, bool requireWritable, uint64_t *sizeOut)
{
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    VATTR_WANTED(&va, va_data_size);
    if (!vnode_isreg(vp) ||
        vnode_getattr(vp, &va, ctx) != 0 ||
        !VATTR_IS_SUPPORTED(&va, va_uid) || !VATTR_IS_SUPPORTED(&va, va_mode) ||
        !VATTR_IS_SUPPORTED(&va, va_data_size))
        return false;
    if (va.va_uid != 0 || (va.va_mode & 0077u) != 0)
        return false;
    if (!muyuKeybagMountMatches(vp, requireWritable))
        return false;
    if (sizeOut)
        *sizeOut = va.va_data_size;
    return true;
}

static int32_t muyuKeybagVfsGetSize(void *, uint64_t *sizeOut)
{
    if (!muyuKeybagDataReady() || !sizeOut)
        return muyu_keybag::kErrIo;
    vfs_context_t ctx = vfs_context_kernel();
    if (!muyuKeybagCheckDir(ctx, false))
        return muyu_keybag::kErrIo;
    vnode_t vp = NULLVP;
    const int err = vnode_lookup(muyu_keybag::kKeybagPath, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (err == ENOENT)
        return muyu_keybag::kErrNotFound;
    if (err != 0)
        return muyu_keybag::kErrIo;
    const bool ok = muyuKeybagCheckFile(vp, ctx, false, sizeOut);
    vnode_put(vp);
    return ok ? muyu_keybag::kOk : muyu_keybag::kErrIo;
}

static int32_t muyuKeybagVfsReadAt(void *, uint64_t offset, uint8_t *dst, size_t len)
{
    if (!muyuKeybagDataReady() || !dst || len == 0 ||
        offset > muyu_keybag::kDualSlotBytes || len > muyu_keybag::kDualSlotBytes - offset)
        return muyu_keybag::kErrBadArg;
    vfs_context_t ctx = vfs_context_kernel();
    if (!muyuKeybagCheckDir(ctx, false))
        return muyu_keybag::kErrIo;
    vnode_t vp = NULLVP;
    const int openErr = vnode_open(muyu_keybag::kKeybagPath, FREAD | O_NOFOLLOW, 0,
                                   VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
    if (openErr == ENOENT)
        return muyu_keybag::kErrNotFound;
    if (openErr != 0)
        return muyu_keybag::kErrIo;
    uint64_t fileSize = 0;
    int32_t rc = muyu_keybag::kOk;
    if (!muyuKeybagCheckFile(vp, ctx, false, &fileSize)) {
        rc = muyu_keybag::kErrIo;
    } else if (offset + len > fileSize) {
        rc = muyu_keybag::kErrCorrupt;
    } else {
        int resid = static_cast<int>(len);
        const int rdErr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(dst),
                                  static_cast<int>(len), static_cast<off_t>(offset),
                                  UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx),
                                  &resid, vfs_context_proc(ctx));
        if (rdErr != 0 || resid != 0)
            rc = muyu_keybag::kErrIo;
    }
    vnode_close(vp, FREAD, ctx);
    return rc;
}

static int32_t muyuKeybagVfsWriteAt(void *, uint64_t offset, const uint8_t *src,
                                    size_t len, bool createFull)
{
    if (!muyuKeybagDataReady() || !src || len == 0 ||
        offset > muyu_keybag::kDualSlotBytes || len > muyu_keybag::kDualSlotBytes - offset)
        return muyu_keybag::kErrBadArg;
    if (muyuKeybagDataReadOnly())
        return muyu_keybag::kErrReadOnly;
    vfs_context_t ctx = vfs_context_kernel();
    if (!muyuKeybagCheckDir(ctx, true))
        return muyu_keybag::kErrIo;
    const int fmode = FREAD | FWRITE | O_NOFOLLOW | (createFull ? O_CREAT : 0);
    const int cmode = createFull ? (S_IRUSR | S_IWUSR) : 0;
    vnode_t vp = NULLVP;
    if (vnode_open(muyu_keybag::kKeybagPath, fmode, cmode, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0)
        return muyu_keybag::kErrIo;
    uint64_t fileSize = 0;
    int32_t rc = muyu_keybag::kOk;
    if (!muyuKeybagCheckFile(vp, ctx, true, &fileSize)) {
        rc = muyu_keybag::kErrIo;
    } else if (createFull && fileSize > muyu_keybag::kDualSlotBytes) {
        rc = muyu_keybag::kErrCorrupt;
    } else if (!createFull && fileSize != muyu_keybag::kDualSlotBytes) {
        rc = muyu_keybag::kErrCorrupt;
    } else {
        int resid = static_cast<int>(len);
        const int wrErr = vn_rdwr(UIO_WRITE, vp,
                                  const_cast<caddr_t>(reinterpret_cast<const char *>(src)),
                                  static_cast<int>(len), static_cast<off_t>(offset),
                                  UIO_SYSSPACE, IO_NOAUTH | IO_SYNC, vfs_context_ucred(ctx),
                                  &resid, vfs_context_proc(ctx));
        if (wrErr != 0 || resid != 0)
            rc = muyu_keybag::kErrIo;
    }
    vnode_close(vp, FREAD | FWRITE, ctx);
    return rc;
}

static int32_t muyuKeybagVfsSync(void *)
{
    // Writes already pass IO_SYNC; reopen/verify read-back validates durable contents.
    return muyuKeybagDataReady() ? muyu_keybag::kOk : muyu_keybag::kErrIo;
}

static muyu_keybag::StorageOps muyuKeybagVfsOps()
{
    muyu_keybag::StorageOps ops{};
    ops.ctx = nullptr;
    ops.readOnly = muyuKeybagDataReadOnly();
    ops.getSize = muyuKeybagVfsGetSize;
    ops.readAt = muyuKeybagVfsReadAt;
    ops.writeAt = muyuKeybagVfsWriteAt;
    ops.sync = muyuKeybagVfsSync;
    return ops;
}
}  // namespace

extern "C" int native_aks_keybag_enabled(void)
{
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-keybag", &value, sizeof(value)))
            mode = (value != 0) ? 1 : 0;
        cached = mode;
    }
    return cached;
}

extern "C" int native_aks_passcode_reset(void)
{
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("passcode-reset", &value, sizeof(value)))
            mode = (value != 0) ? 1 : 0;
        cached = mode;
    }
    return cached;
}

extern "C" void native_aks_keybag_lock(void)
{
    if (IOLock *lk = muyuKeybagLockGet())
        IOLockLock(lk);
}

extern "C" void native_aks_keybag_unlock(void)
{
    if (IOLock *lk = __atomic_load_n(&gMuyuKeybagLock, __ATOMIC_ACQUIRE))
        IOLockUnlock(lk);
}

extern "C" int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len)
{
    if (len == 0)
        return 0;
    if (!dst || !&muyu_xnu_copyin)
        return 14;  // EFAULT
    return muyu_xnu_copyin(uaddr, dst, len);
}

extern "C" uint64_t native_aks_keybag_now_seconds(void)
{
    clock_sec_t sec = 0;
    clock_nsec_t nsec = 0;
    clock_get_system_nanotime(&sec, &nsec);
    return static_cast<uint64_t>(sec);
}

extern "C" void *native_aks_keybag_alloc_scratch(size_t bytes)
{
    if (!bytes || bytes > (32u * 1024u * 1024u))
        return nullptr;
    return IOMallocZero(bytes);
}

extern "C" void native_aks_keybag_free_scratch(void *ptr, size_t bytes)
{
    if (!ptr)
        return;
    if (bytes)
        erhai_aks::wipe(ptr, bytes);
    IOFree(ptr, bytes);
}

extern "C" bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096])
{
    if (native_aks_keybag_enabled() <= 0 || !muyuKeybagDataReady() || !slotData ||
        slotIndex >= muyu_keybag::kSlotCount)
        return false;
    muyu_keybag::SlotHeader hdr{};
    if (muyu_keybag::decodeSlot(slotData, slotIndex, &hdr, nullptr, 0u) != muyu_keybag::kOk)
        return false;
    IOLock *lk = muyuKeybagLockGet();
    if (!lk)
        return false;
    IOLockLock(lk);
    if (gMuyuKeybagState.loaded && gMuyuKeybagState.activeSlot >= 0) {
        if (static_cast<int32_t>(slotIndex) == gMuyuKeybagState.activeSlot ||
            hdr.generation <= gMuyuKeybagState.activeHeader.generation) {
            IOLockUnlock(lk);
            return false;
        }
    }
    const muyu_keybag::StorageOps ops = muyuKeybagVfsOps();
    const uint64_t offset = static_cast<uint64_t>(slotIndex) * muyu_keybag::kSlotSize;
    int32_t rc = ops.writeAt(ops.ctx, offset, slotData, muyu_keybag::kSlotSize, false);
    if (rc == muyu_keybag::kOk)
        rc = ops.sync(ops.ctx);
    if (rc == muyu_keybag::kOk) {
        gMuyuKeybagState.loaded = true;
        gMuyuKeybagState.activeSlot = static_cast<int32_t>(slotIndex);
        gMuyuKeybagState.activeHeader = hdr;
        gMuyuKeybagState.ambiguousTie = false;
        gMuyuKeybagState.fellBack = false;
    }
    IOLockUnlock(lk);
    return rc == muyu_keybag::kOk;
}

extern "C" int32_t native_aks_keybag_persist_commit(const uint8_t *payload, uint32_t payloadBytes,
                                                    uint32_t entryCount, uint32_t flags,
                                                    const uint8_t deviceTag[16])
{
    if (native_aks_keybag_enabled() <= 0)
        return muyu_keybag::kErrReadOnly;
    if (!muyuKeybagDataReady())
        return muyu_keybag::kErrNotFound;
    uint8_t *scratch = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(muyu_keybag::kDualSlotBytes));
    if (!scratch)
        return muyu_keybag::kErrNoSpace;
    IOLock *lk = muyuKeybagLockGet();
    if (!lk) {
        native_aks_keybag_free_scratch(scratch, muyu_keybag::kDualSlotBytes);
        return muyu_keybag::kErrIo;
    }
    IOLockLock(lk);
    const muyu_keybag::StorageOps ops = muyuKeybagVfsOps();
    const int32_t rc = muyu_keybag::commitDualSlot(
        ops, payload, payloadBytes, entryCount, flags, native_aks_keybag_now_seconds(),
        deviceTag, &gMuyuKeybagState, scratch, false);
    IOLockUnlock(lk);
    native_aks_keybag_free_scratch(scratch, muyu_keybag::kDualSlotBytes);
    return rc;
}

extern "C" int32_t native_aks_keybag_persist_wipe(const uint8_t deviceTag[16], bool withTag)
{
    if (native_aks_keybag_enabled() <= 0 || native_aks_passcode_reset() <= 0)
        return muyu_keybag::kErrReadOnly;
    if (!muyuKeybagDataReady())
        return muyu_keybag::kErrNotFound;
    uint8_t *scratch = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(muyu_keybag::kDualSlotBytes));
    if (!scratch)
        return muyu_keybag::kErrNoSpace;
    IOLock *lk = muyuKeybagLockGet();
    if (!lk) {
        native_aks_keybag_free_scratch(scratch, muyu_keybag::kDualSlotBytes);
        return muyu_keybag::kErrIo;
    }
    IOLockLock(lk);
    const muyu_keybag::StorageOps ops = muyuKeybagVfsOps();
    const int32_t rc = muyu_keybag::wipeDualSlot(
        ops, native_aks_keybag_now_seconds(), deviceTag, withTag, &gMuyuKeybagState, scratch);
    IOLockUnlock(lk);
    native_aks_keybag_free_scratch(scratch, muyu_keybag::kDualSlotBytes);
    return rc;
}

extern "C" bool native_aks_keybag_persist_state(uint32_t *activeSlotOut, uint64_t *generationOut,
                                                uint32_t *flagsOut)
{
    IOLock *lk = __atomic_load_n(&gMuyuKeybagLock, __ATOMIC_ACQUIRE);
    if (!lk)
        return false;
    IOLockLock(lk);
    const bool valid = gMuyuKeybagState.loaded && gMuyuKeybagState.activeSlot >= 0;
    if (valid) {
        if (activeSlotOut)
            *activeSlotOut = static_cast<uint32_t>(gMuyuKeybagState.activeSlot);
        if (generationOut)
            *generationOut = gMuyuKeybagState.activeHeader.generation;
        if (flagsOut)
            *flagsOut = gMuyuKeybagState.activeHeader.flags;
    }
    IOLockUnlock(lk);
    return valid;
}

extern "C" void native_aks_keybag_try_load(void)
{
    if (__atomic_load_n(&gMuyuKeybagLoadState, __ATOMIC_ACQUIRE) != 0u)
        return;
    if (native_aks_keybag_enabled() <= 0 || !muyuKeybagDataReady())
        return;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gMuyuKeybagLoadState, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    // Heap-allocate the 8 KiB dual-slot image (never put 8 KiB on kernel stack).
    uint8_t *buf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(muyu_keybag::kDualSlotBytes));
    if (!buf) {
        __atomic_store_n(&gMuyuKeybagLoadState, 0u, __ATOMIC_RELEASE);
        return;
    }
    IOLock *lk = muyuKeybagLockGet();
    if (!lk) {
        native_aks_keybag_free_scratch(buf, muyu_keybag::kDualSlotBytes);
        __atomic_store_n(&gMuyuKeybagLoadState, 0u, __ATOMIC_RELEASE);
        return;
    }
    uint8_t devKey[SHA256_DIGEST_LENGTH]{};
    uint8_t expectedTag[muyu_keybag::kDeviceTagBytes]{};
    bool hasExpectedTag = false;
    if (erhai_aks::deviceKey(devKey)) {
        static const char kTagLabel[] = "Muyu AKS keybag tag v1";
        uint8_t digest[SHA256_DIGEST_LENGTH]{};
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        SHA256_Update(&ctx, devKey, sizeof(devKey));
        SHA256_Update(&ctx, kTagLabel, sizeof(kTagLabel) - 1);
        SHA256_Final(digest, &ctx);
        memcpy(expectedTag, digest, sizeof(expectedTag));
        hasExpectedTag = true;
        erhai_aks::wipe(devKey, sizeof(devKey));
        erhai_aks::wipe(digest, sizeof(digest));
    }
    IOLockLock(lk);
    const muyu_keybag::StorageOps ops = muyuKeybagVfsOps();
    muyu_keybag::DualSlotState loaded{};
    const int32_t rc = muyu_keybag::loadDualSlots(ops, buf, &loaded,
                                                  hasExpectedTag ? expectedTag : nullptr,
                                                  hasExpectedTag);
    erhai_aks::wipe(expectedTag, sizeof(expectedTag));
    if (rc == muyu_keybag::kOk || rc == muyu_keybag::kErrNotFound) {
        gMuyuKeybagState = loaded;
        IOLockUnlock(lk);
        if (&native_aks_keybag_load_slots)
            (void)native_aks_keybag_load_slots(buf, buf + muyu_keybag::kSlotSize);
        __atomic_store_n(&gMuyuKeybagLoadState, 2u, __ATOMIC_RELEASE);
    } else {
        // Any non-ENOENT error (bad perms/device/truncation/dual corruption) fails closed.
        gMuyuKeybagState = muyu_keybag::DualSlotState{};
        IOLockUnlock(lk);
        __atomic_store_n(&gMuyuKeybagLoadState, 3u, __ATOMIC_RELEASE);
    }
    native_aks_keybag_free_scratch(buf, muyu_keybag::kDualSlotBytes);
}
#endif
