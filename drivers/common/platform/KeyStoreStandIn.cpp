// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, NativeKeyStoreEvents contributors. All rights reserved.
//
// Software AppleKeyStore service upgraded to UniXNU/AppleKeyStoreState (2051df3,
// BSD-2-Clause-Patent) with MinimalAppleSEP (2662e83) companion bridge support:
//   - Device/system keybag (handles 0, -3, -6) with backward-compatible
//     legacy SHA-256 wrap/unwrap AND opt-in (`aks-keybag=1`) RFC 3394 AES-256 Key Wrap
//     ('UXKW') + Argon2id v1.3 / PBKDF2-SHA-256 dual-slot ('UXKB') keybag persistence via
//     NativeKeyStoreKeybagFile.h (VNODE_LOOKUP_NOFOLLOW_ANY + F_FULLFSYNC).
//   - Optional persistent Data-volume identity safeguard (`aks-data-identity=1|2`) via
//     NativeKeyStoreIdentityFile.h (VNODE_LOOKUP_NOFOLLOW_ANY, root 0600, single link).
//   - Per-UID software keybags (UID >= 500, handles -uid and session alias -2) for secd's
//     Data Protection Keychain and applekeystored's user.kb load/unlock lifecycle.
//   - macOS Lock Screen soft screen-lock (sel 8, sel 32, sel 9; gated by aks-screen-lock=0|1).
//   - Selectors 15, 34, 42 (aks_verify_password -> MinimalAppleSEP when sep>=3 or KeybagEngine
//     when aks-keybag=1), 43 (aks_ref_key_* gated by aks-refkey=0|1), 57, 74, 76, 78, 84
//     (aks_fv_owners_exist sub-ops 11/16/17/25/26), 85, 88, 94, 105, 107, 139, 142.
//
// Access is governed by a capability whitelist table (kClientPolicy). By default
// (`aks-keybag=0` and `sep<3`), unlisted callers receive kIOReturnNotReady on open(), and
// unauthorized -uid device-state queries return kIOReturnNotFound so LocalAuthentication stays
// on OpenDirectory / acm_fastsim=1.
#ifdef MUYU_KEYSTORE_HOST_TEST
#define NATIVE_AKS_HOST_TEST 1
#include <sched.h>
#include "tests/KeyStoreHostFixture.h"
#include "NativeKeyStoreCrypto.h"
#include "NativeKeyStoreKeybag.h"
#include "NativeKeyStoreKeybagFile.h"
#include "NativeKeyStoreIdentityFile.h"
#include "NativeKeyStorePasscodePolicy.h"
#include "NativeKeyStoreRefKey.h"
#include "MinimalAppleSEPAbi.h"
#else
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include "NativeKeyStoreCrypto.h"
#include "NativeKeyStoreKeybag.h"
#include "NativeKeyStoreKeybagFile.h"
#include "NativeKeyStoreIdentityFile.h"
#include "NativeKeyStorePasscodePolicy.h"
#include "NativeKeyStoreRefKey.h"
#include "MinimalAppleSEPAbi.h"
#endif

#ifndef MUYU_KEYSTORE_HOST_TEST
extern "C" void muyu_fp_publish_platform_properties(void) __attribute__((weak_import));
extern "C" int32_t minimal_sep_verify_aks_password_kernel(int32_t handle,
                                                          uint32_t aksLockState,
                                                          uint32_t isAcm,
                                                          const uint8_t *rawIn,
                                                          size_t rawLen) __attribute__((weak_import));
extern "C" int32_t minimal_sep_query_keybag_state_kernel(int32_t handle,
                                                         MinimalSepKeybagState *outState)
    __attribute__((weak_import));
extern "C" void minimal_sep_aks_audit_kernel(uint32_t aksSelector, int32_t aksRc)
    __attribute__((weak_import));
#endif

// Exported C hooks (AppleKeyStoreState 2051df3 contract).
extern "C" int native_aks_keybag_enabled(void);
extern "C" int native_aks_passcode_reset(void);
extern "C" void native_aks_keybag_lock(void);
extern "C" void native_aks_keybag_unlock(void);
extern "C" int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len);
extern "C" uint64_t native_aks_keybag_now_seconds(void);
extern "C" void *native_aks_keybag_alloc_scratch(size_t bytes);
extern "C" void native_aks_keybag_free_scratch(void *ptr, size_t bytes);
extern "C" bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096]);
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1);
extern "C" int32_t native_aks_verify_passcode_kernel(const uint8_t *passcode, size_t len);
extern "C" int32_t native_aks_set_passcode_kernel(const uint8_t *oldPass, size_t oldLen,
                                                  const uint8_t *newPass, size_t newLen,
                                                  uint32_t kdfId);
extern "C" int32_t native_aks_remove_passcode_kernel(const uint8_t *oldPass, size_t oldLen);
extern "C" int32_t native_aks_enroll_ownership_kernel(const uint8_t tag[32]);
extern "C" void native_aks_query_keybag_state(bool *hasPasscodeOut, bool *lockedOut,
                                              uint32_t *failedOut, uint32_t *blockedSecOut);
#ifndef MUYU_KEYSTORE_HOST_TEST
extern "C" void native_aks_keybag_try_load(void);
#endif

#ifdef MUYU_KEYSTORE_HOST_TEST
struct KeyStoreHostControls {
    int keybagEnabled = 0;
    int passcodeReset = 0;
    int softScreenLock = 1;
    int refKeyEnabled = 0;
    uint32_t lockState = 0;
    uint32_t sepMode = 0;
    uint64_t nowSeconds = 1000;
    int (*copyinFn)(uint64_t uaddr, void *dst, size_t len) = nullptr;
    bool (*writeSlotFn)(uint32_t slotIndex, const uint8_t slotData[4096]) = nullptr;
    int32_t (*sepVerifyFn)(int32_t handle, uint32_t aksLockState, uint32_t isAcm,
                           const uint8_t *rawIn, size_t rawLen) = nullptr;
    int32_t (*sepQueryStateFn)(int32_t handle, MinimalSepKeybagState *outState) = nullptr;
};
inline KeyStoreHostControls gHostAks{};
#endif

namespace erhai_aks {

using unixnu::aks_crypto::Sha256;

constexpr uint32_t kSelCreateBag = 2, kSelSaveBag = 3, kSelUnloadBag = 4, kSelSetSystem = 5, kSelLoadBag = 6;
constexpr uint32_t kSelLockState = 7, kSelLockDevice = 8, kSelUnlockDevice = 9;
constexpr uint32_t kSelWrapKey = 10, kSelUnwrapKey = 11, kSelUnlockBag = 12, kSelLockBag = 13;
constexpr uint32_t kSelGetSystem = 14, kSelChangeSecret = 15, kSelDeviceState = 17, kSelBagUuid = 23;
constexpr uint32_t kSelGetConfiguration = 31, kSelLockDeviceNow = 32, kSelStashCreate = 34;
constexpr uint32_t kSelExtendedDeviceState = 35, kSelGeneration = 40;
constexpr uint32_t kSelVerifyPassword = 42, kSelRefKey = 43, kSelRemotePeerGetState = 57;
constexpr uint32_t kSelFvNewAccessToken = 74, kSelFvNewVerifier = 76, kSelFvGetSize = 78;
constexpr uint32_t kSelFvOwnersExist = 84, kSelFvGetBlobState = 85;
constexpr uint32_t kSelChangeSecretEpilogue = 88, kSelSeSupportInRm = 94;
constexpr uint32_t kSelChangeSecretEpilogueIos = 105, kSelSeSupportInRmIsSet = 107;
constexpr uint32_t kSelMementoGetState = 139, kSelGetInternalState = 142, kSelCacheFlow = 160;

constexpr uint64_t kFvOpDeleteVerifier = 11, kFvOpGrantOwnership = 16, kFvOpOwnersExist = 17;
constexpr uint64_t kFvOpLockVolumeBag = 25, kFvOpSidpStatus = 26;
constexpr uint32_t kVerifierMagic = 0x56465855u;     // 'UXFV' little-endian
constexpr uint32_t kAccessTokenMagic = 0x54415855u;  // 'UXAT' little-endian
constexpr size_t kVerifierPayloadBytes = 4u + 32u + 32u;
constexpr size_t kMaxPasscodeBytes = 256, kMaxPackedVerifyBytes = 528, kMaxFvDerInBytes = 512;

constexpr size_t kMinChipIdBytes = 8, kTagBytes = 8, kMaxKeyBytes = 256, kUserBlobBytes = 24;
constexpr size_t kSha256Bytes = 32;
constexpr uint64_t kSystemHandle = 0, kLockedState = 1, kUnlockedSinceBoot = 4;
constexpr uint32_t kStateFlags = 4, kUnlockedState = 0, kMinUserUid = 500;
constexpr int32_t kStagingHandle = 1, kSessionHandle = -2, kSystemKeychainHandle = -6;
constexpr IOReturn kAksError = static_cast<IOReturn>(0xe00002bc);
constexpr IOReturn kAksUnsupported = static_cast<IOReturn>(0xe00002c7);
constexpr IOReturn kAksNotPermitted = static_cast<IOReturn>(0xe00002e2);
constexpr IOReturn kAksNotFound = static_cast<IOReturn>(0xe00002f0);  // kIOReturnNotFound -> MobileKeyBag -8

// Capabilities granted by kClientPolicy on open().
constexpr uint32_t kCapState      = 1u << 0;  // read-only system keybag state
constexpr uint32_t kCapKeys       = 1u << 1;  // wrap/unwrap keys, ref-key, own session/user bag crypto
constexpr uint32_t kCapBags       = 1u << 2;  // create/save/load/set_system/unlock/lock/unload user keybags
constexpr uint32_t kCapVerify     = 1u << 3;  // sel 42 verify password (when sep>=3 or aks-keybag=1)
constexpr uint32_t kCapScreenLock = 1u << 4;  // sel 8/32/9 macOS soft screen-lock

struct ClientRule {
    const char *entitlement;
    const char *requiredAlso;
    bool requireAdmin;
    bool requireAuthMode;  // only active when aks-keybag=1 or sep>=3
    uint32_t caps;
};

// Entitlement-to-capability policy table (evaluated additively in open()).
// Verified against macOS 27.3 (26C5035r) OS volume:
//   - access-keychain-keys: secd (UID 501 / root), securityd_system, coreauthd
//   - domain.select + config.set.user_uuid (root): matches only /usr/libexec/applekeystored
//   - BluetoothServices (root): bluetoothd
//   - Opt-in auth modes (aks-keybag=1 or sep>=3):
//       * device.verify: LocalAuthenticationRemoteService (kCapState | kCapVerify only)
//       * console + domain.console (root): loginwindow (kCapState | kCapScreenLock only)
constexpr ClientRule kClientPolicy[] = {
    {"com.apple.keystore.access-keychain-keys", nullptr, false, false,
     kCapState | kCapKeys | kCapVerify | kCapScreenLock},
    {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid", true, false,
     kCapState | kCapBags | kCapScreenLock},
    {"com.apple.BluetoothServices", nullptr, true, false, kCapState},
    {"com.apple.keystore.device.verify", nullptr, false, true, kCapState | kCapVerify},
    {"com.apple.keystore.console", "com.apple.keystore.domain.console", true, true,
     kCapState | kCapScreenLock},
};

volatile uint32_t gSoftDeviceLocked = 0;
unixnu::aks_keybag::KeybagEngine gKeybag;

struct KeybagLockGuard {
    KeybagLockGuard() { native_aks_keybag_lock(); }
    ~KeybagLockGuard() { native_aks_keybag_unlock(); }
    KeybagLockGuard(const KeybagLockGuard &) = delete;
    KeybagLockGuard &operator=(const KeybagLockGuard &) = delete;
};

struct KeybagSnapshot {
    bool initialized = false;
    bool corrupted = false;
    bool hasPasscode = false;
    uint8_t salt[unixnu::aks_keybag::kSaltBytes] = {};
    unixnu::aks_keybag::KdfParams kdf;
};

KeybagSnapshot snapshotKeybag()
{
    KeybagLockGuard guard;
    KeybagSnapshot s;
    s.initialized = gKeybag.isInitialized();
    s.corrupted = gKeybag.isCorrupted();
    s.hasPasscode = gKeybag.hasPasscode();
    if (s.initialized && s.hasPasscode) {
        memcpy(s.salt, gKeybag.activeSalt(), sizeof(s.salt));
        s.kdf = gKeybag.activeKdfParams();
    }
    return s;
}

bool keybagModeEnabled()
{
    return native_aks_keybag_enabled() > 0;
}

bool passcodeResetRequested()
{
    return native_aks_passcode_reset() > 0;
}

bool softScreenLockEnabled()
{
#ifdef MUYU_KEYSTORE_HOST_TEST
    return gHostAks.softScreenLock != 0;
#else
    static int cached = -2;
    if (cached == -2) {
        int mode = 1;  // enabled by default on macOS
        unsigned value = 1;
        if (PE_parse_boot_argn("aks-screen-lock", &value, sizeof(value)))
            mode = (value != 0) ? 1 : 0;
        cached = mode;
    }
    return cached > 0;
#endif
}

bool refKeyEnabled()
{
#ifdef MUYU_KEYSTORE_HOST_TEST
    return gHostAks.refKeyEnabled != 0;
#else
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;  // disabled by default on macOS, opt-in via aks-refkey=1
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-refkey", &value, sizeof(value)))
            mode = (value != 0) ? 1 : 0;
        cached = mode;
    }
    return cached > 0;
#endif
}

uint32_t aksDefaultLockState()
{
#ifdef MUYU_KEYSTORE_HOST_TEST
    return gHostAks.lockState;
#else
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        if (!PE_parse_boot_argn("aks-sls", &value, sizeof(value)) || value > 7u)
            value = 0;
        cached = static_cast<int>(value);
    }
    return static_cast<uint32_t>(cached);
#endif
}

uint32_t sepModeEnabled()
{
#ifdef MUYU_KEYSTORE_HOST_TEST
    return gHostAks.sepMode;
#else
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        if (!PE_parse_boot_argn("sep", &value, sizeof(value)))
            value = 0;
        cached = static_cast<int>(value);
    }
    return static_cast<uint32_t>(cached);
#endif
}

void wipe(void *buf, size_t n)
{
    unixnu::aks_crypto::wipeMemory(buf, n);
}

void putLe32(uint8_t out[4], uint32_t v)
{
    unixnu::aks_crypto::storeLe32(out, v);
}

uint32_t getLe32(const uint8_t in[4])
{
    return unixnu::aks_crypto::loadLe32(in);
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

// AKSHandle.systemKeychain (-6): device/system keychain bag alias (securityd_system).
bool isSystemKeychainBag(uint64_t raw)
{
    int32_t h = 0;
    return normHandle(raw, h) && h == kSystemKeychainHandle;
}

bool isPerUserBagHandle(int32_t h)
{
    return h < -3 && h != kSystemKeychainHandle;
}

#ifndef MUYU_KEYSTORE_HOST_TEST
extern "C" int muyu_xnu_copyin(uint64_t uaddr, void *kaddr, size_t len) __asm__("_copyin") __attribute__((weak_import));
extern "C" volatile dev_t native_owner_data_device __attribute__((weak_import));
extern "C" volatile int native_owner_data_stage __attribute__((weak_import));
extern "C" volatile int native_owner_data_status __attribute__((weak_import));
extern "C" volatile int native_owner_data_readonly __attribute__((weak_import));

bool muyuDataReady()
{
    return &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
           native_owner_data_stage >= 4 && native_owner_data_status == 0 &&
           native_owner_data_device != NODEV;
}

bool muyuDataReadOnly()
{
    return &native_owner_data_readonly && native_owner_data_readonly != 0;
}
#endif

size_t readUniqueChipId(uint8_t *out, size_t capacity)
{
#ifndef MUYU_KEYSTORE_HOST_TEST
    // Optional persistent /private/var/.unixnu-aks-identity-v1 safeguard via NativeKeyStoreIdentityFile.h:
    //   aks-data-identity=1 : load existing valid 0600 file read-only (VNODE_LOOKUP_NOFOLLOW_ANY)
    //   aks-data-identity=2 : load or create on verified Data device
    static uint8_t cachedFileId[unixnu::aks_identity::kIdentityBytes];
    static volatile uint32_t cachedFileValid = 0;
    unsigned fileMode = 0;
    if (capacity >= unixnu::aks_identity::kIdentityBytes &&
        PE_parse_boot_argn("aks-data-identity", &fileMode, sizeof(fileMode)) && fileMode >= 1u) {
        if (__atomic_load_n(&cachedFileValid, __ATOMIC_ACQUIRE) == 0u && muyuDataReady()) {
            const bool allowCreate = (fileMode >= 2u) && !muyuDataReadOnly();
            uint8_t loaded[unixnu::aks_identity::kIdentityBytes] = {};
            if (unixnu::aks_identity::loadOrCreateDataIdentity(
                    native_owner_data_device, loaded, allowCreate) == 0) {
                memcpy(cachedFileId, loaded, sizeof(cachedFileId));
                __atomic_store_n(&cachedFileValid, 1u, __ATOMIC_RELEASE);
            }
            wipe(loaded, sizeof(loaded));
        }
        if (__atomic_load_n(&cachedFileValid, __ATOMIC_ACQUIRE) != 0u) {
            memcpy(out, cachedFileId, sizeof(cachedFileId));
            return sizeof(cachedFileId);
        }
    }
#endif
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

bool deviceKey(uint8_t key[kSha256Bytes])
{
    uint8_t id[32];
    size_t n = readUniqueChipId(id, sizeof(id));
    if (!n)
        return false;
    static const char kDomain[] = "UniXNU AppleKeyStore v1";
    Sha256 ctx;
    ctx.update(kDomain, sizeof(kDomain) - 1);
    ctx.update(id, n);
    ctx.final(key);
    wipe(id, sizeof(id));
    return true;
}

bool userBagUuid(uint32_t uid, uint8_t uuid[16])
{
    uint8_t dev[kSha256Bytes], digest[kSha256Bytes], ule[4];
    if (!deviceKey(dev))
        return false;
    const uint8_t label = 'V';
    putLe32(ule, uid);
    Sha256 ctx;
    ctx.update(dev, sizeof(dev));
    ctx.update(&label, 1);
    ctx.update(ule, sizeof(ule));
    ctx.final(digest);
    memcpy(uuid, digest, 16);
    wipe(dev, sizeof(dev));
    wipe(digest, sizeof(digest));
    return true;
}

bool userClassKey(uint32_t uid, uint32_t keyclass, uint8_t key[kSha256Bytes])
{
    uint8_t dev[kSha256Bytes], uuid[16], ule[4], cle[4];
    if (!deviceKey(dev) || !userBagUuid(uid, uuid)) {
        wipe(dev, sizeof(dev));
        return false;
    }
    const uint8_t label = 'K';
    putLe32(ule, uid);
    putLe32(cle, keyclass);
    Sha256 ctx;
    ctx.update(dev, sizeof(dev));
    ctx.update(&label, 1);
    ctx.update(ule, sizeof(ule));
    ctx.update(uuid, sizeof(uuid));
    ctx.update(cle, sizeof(cle));
    ctx.final(key);
    wipe(dev, sizeof(dev));
    wipe(uuid, sizeof(uuid));
    return true;
}

bool encodeUserBlob(uint32_t uid, uint8_t blob[kUserBlobBytes])
{
    uint8_t dev[kSha256Bytes], digest[kSha256Bytes];
    if (!deviceKey(dev))
        return false;
    memcpy(blob, "UKB2", 4);
    putLe32(blob + 4, 1);
    putLe32(blob + 8, uid);
    putLe32(blob + 12, 0);
    const uint8_t label = 'B';
    Sha256 ctx;
    ctx.update(dev, sizeof(dev));
    ctx.update(&label, 1);
    ctx.update(blob, 16);
    ctx.final(digest);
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
    const bool eq = unixnu::aks_crypto::ctEqual(expected + 16, blob + 16, kTagBytes);
    wipe(expected, sizeof(expected));
    if (!eq)
        return false;
    uidOut = uid;
    return true;
}

void wrapTag(const uint8_t key[kSha256Bytes], const uint8_t *plain, size_t n, uint8_t tag[kTagBytes])
{
    uint8_t digest[kSha256Bytes];
    const uint8_t label = 'T';
    Sha256 ctx;
    ctx.update(key, kSha256Bytes);
    ctx.update(&label, 1);
    if (plain && n)
        ctx.update(plain, n);
    ctx.final(digest);
    memcpy(tag, digest, kTagBytes);
    wipe(digest, sizeof(digest));
}

void wrapStream(const uint8_t key[kSha256Bytes], const uint8_t tag[kTagBytes],
                const uint8_t *in, uint8_t *out, size_t n)
{
    const uint8_t label = 'S';
    uint8_t digest[kSha256Bytes];
    for (size_t at = 0; at < n; at += kSha256Bytes) {
        uint8_t counter[4] = {
            static_cast<uint8_t>(at >> 5), static_cast<uint8_t>(at >> 13),
            static_cast<uint8_t>(at >> 21), static_cast<uint8_t>(at >> 29),
        };
        Sha256 ctx;
        ctx.update(key, kSha256Bytes);
        ctx.update(&label, 1);
        ctx.update(tag, kTagBytes);
        ctx.update(counter, sizeof(counter));
        ctx.final(digest);
        for (size_t i = 0; i < kSha256Bytes && at + i < n; ++i)
            out[at + i] = static_cast<uint8_t>(in[at + i] ^ digest[i]);
    }
    wipe(digest, sizeof(digest));
}

void sha256Parts(const uint8_t *p0, size_t n0, const uint8_t *p1, size_t n1,
                 const uint8_t *p2, size_t n2, const uint8_t *p3, size_t n3,
                 uint8_t digestOut[32])
{
    Sha256 hash;
    if (p0 && n0) hash.update(p0, n0);
    if (p1 && n1) hash.update(p1, n1);
    if (p2 && n2) hash.update(p2, n2);
    if (p3 && n3) hash.update(p3, n3);
    hash.final(digestOut);
}

bool aksRandomBytes(uint8_t *dst, size_t len)
{
    if (!dst && len > 0)
        return false;
#ifndef MUYU_KEYSTORE_HOST_TEST
    if (len > 0)
        read_random(dst, static_cast<unsigned int>(len));
    return true;
#else
    static volatile uint64_t counter = 1;
    uint8_t key[32];
    if (!deviceKey(key))
        return false;
    static const char kDomain[] = "UXRK-RNG";
    for (size_t off = 0; off < len; off += 32) {
        uint64_t seq = __atomic_fetch_add(&counter, 1u, __ATOMIC_RELAXED);
        uint8_t seqLe[8];
        unixnu::aks_crypto::storeLe64(seqLe, seq);
        uint8_t digest[32];
        Sha256 hash;
        hash.update(key, sizeof(key));
        hash.update(kDomain, sizeof(kDomain) - 1);
        hash.update(seqLe, sizeof(seqLe));
        hash.final(digest);
        size_t take = (len - off < 32) ? (len - off) : 32;
        memcpy(dst + off, digest, take);
    }
    wipe(key, sizeof(key));
    return true;
#endif
}

bool kbRandomBytes(void *, uint8_t *dst, size_t len) { return aksRandomBytes(dst, len); }
bool kbDeviceKey(void *, uint8_t out[32]) { return deviceKey(out); }
uint64_t kbNowSeconds(void *) { return native_aks_keybag_now_seconds(); }
void *kbAllocScratch(void *, size_t bytes) { return native_aks_keybag_alloc_scratch(bytes); }
void kbFreeScratch(void *, void *ptr, size_t bytes) { native_aks_keybag_free_scratch(ptr, bytes); }
bool kbWriteSlot(void *, uint32_t slotIndex, const uint8_t slotData[4096])
{
    return native_aks_keybag_write_slot(slotIndex, slotData);
}

unixnu::aks_keybag::KeybagCallbacks makeKeybagCallbacks()
{
    unixnu::aks_keybag::KeybagCallbacks cb;
    cb.ctx = nullptr;
    cb.randomBytes = kbRandomBytes;
    cb.deviceKey = kbDeviceKey;
    cb.nowSeconds = kbNowSeconds;
    cb.allocScratch = kbAllocScratch;
    cb.freeScratch = kbFreeScratch;
    cb.writeSlot = kbWriteSlot;
    return cb;
}

void querySepLiveState(int32_t handle, uint32_t &failedOut, uint32_t &backoffOut)
{
    if (sepModeEnabled() < 3u)
        return;
    MinimalSepKeybagState st{};
    int32_t rc = kMinimalSepStatusUnsupported;
#ifdef MUYU_KEYSTORE_HOST_TEST
    if (gHostAks.sepQueryStateFn) {
        rc = gHostAks.sepQueryStateFn(handle, &st);
        if (rc != 0 || (handle == 0 && st.configured == 0)) {
            MinimalSepKeybagState st3{};
            if (gHostAks.sepQueryStateFn(kMinimalSepKeybagSession, &st3) == 0 && st3.configured != 0) {
                st = st3;
                rc = 0;
            }
        }
    }
#else
    if (&minimal_sep_query_keybag_state_kernel) {
        rc = minimal_sep_query_keybag_state_kernel(handle, &st);
        if (rc != 0 || (handle == 0 && st.configured == 0)) {
            MinimalSepKeybagState st3{};
            if (minimal_sep_query_keybag_state_kernel(kMinimalSepKeybagSession, &st3) == 0 &&
                st3.configured != 0) {
                st = st3;
                rc = 0;
            }
        }
    }
#endif
    if (rc == 0 && st.configured != 0) {
        failedOut = st.failedCount;
        backoffOut = st.backoffSec;
    }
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
        uint8_t dev[kSha256Bytes];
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
        if (t == 0 || t == kSystemKeychainHandle)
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
    if (first == 0x80 || first == 0xff)
        return false;
    const size_t octets = static_cast<size_t>(first & 0x7fu);
    if (octets > 4u || octets > len - pos)
        return false;
    if (buf[pos] == 0u)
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
    if ((tag & 0x1fu) == 0x1fu)
        return false;
    size_t contentLen = 0;
    if (!parseDerLength(buf, len, pos, contentLen))
        return false;
    const size_t end = pos + contentLen;
    if (tag & 0x20u) {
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

size_t encodeDeviceState(uint8_t *out, size_t capacity, int64_t ss, int64_t sls,
                         int64_t sb, int64_t sfa, int64_t bh)
{
    struct Entry { const char *key; int64_t value; };
    const Entry entries[] = {{"ss", ss}, {"sls", sls}, {"sb", sb}, {"sfa", sfa}, {"sgs", 0},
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

size_t encodeInternalState(uint8_t *out, size_t capacity, int64_t ss, int64_t sls,
                           int64_t sb, int64_t sfa, const uint8_t *userUuid16)
{
    struct Entry { const char *key; int64_t value; };
    const Entry entries[] = {
        {"ss", ss}, {"sls", sls}, {"sb", sb}, {"sfa", sfa}, {"sgs", 0},
        {"sas", 0}, {"sgpe", 0}, {"srcd", 0}, {"sms", 0}, {"bh", 0},
        {"lt", 0}, {"cxw", 0}, {"sllt", 0}, {"slpu", 0}, {"slpa", 0},
        {"slmu", 0}, {"slma", 0},
    };
    size_t total = 0;
    for (const Entry &e : entries)
        total += intEntrySize(e.key, e.value);
    if (userUuid16)
        total += octetEntrySize("uuuid", 16);
    DerWriter w{out, capacity};
    w.put(0x31);
    w.len(total);
    for (const Entry &e : entries)
        putIntEntry(w, e.key, e.value);
    if (userUuid16)
        putOctetEntry(w, "uuuid", userUuid16, 16);
    return w.ok ? w.n : 0;
}

size_t encodeFvBlobState(uint8_t *out, size_t capacity, const uint8_t kid16[16],
                         const uint8_t id16[16], uint32_t sfa, uint32_t sb)
{
    struct Entry { const char *key; int64_t value; };
    const Entry entries[] = {
        {"kt", 0}, {"f", 0}, {"kv", 1}, {"sr", 0},
        {"sfa", static_cast<int64_t>(sfa)}, {"sfao", 0},
        {"sb", static_cast<int64_t>(sb)}, {"sbo", 0},
        {"cap", 0}, {"refc", 0}, {"vgsg", 0},
    };
    size_t total = octetEntrySize("kid", 16) + octetEntrySize("id", 16);
    for (const Entry &e : entries)
        total += intEntrySize(e.key, e.value);
    DerWriter w{out, capacity};
    w.put(0x31);
    w.len(total);
    putIntEntry(w, "kt", 0);
    putOctetEntry(w, "kid", kid16, 16);
    putOctetEntry(w, "id", id16, 16);
    for (size_t i = 1; i < sizeof(entries) / sizeof(entries[0]); ++i)
        putIntEntry(w, entries[i].key, entries[i].value);
    return w.ok ? w.n : 0;
}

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

// ---- Exported AppleKeyStoreState C entry points (2051df3 contract) ----

extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1)
{
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    if (passcodeResetRequested())
        return gKeybag.reset(cb);
    return gKeybag.loadFromSlots(slot0, slot1, cb);
}

extern "C" int32_t native_aks_verify_passcode_kernel(const uint8_t *passcode, size_t len)
{
    if (!keybagModeEnabled())
        return static_cast<int32_t>(kAksUnsupported);
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized)
        return static_cast<int32_t>(kAksUnsupported);
    if (snap.corrupted)
        return unixnu::aks_keybag::kStatusNotPermitted;
    if (!snap.hasPasscode)
        return static_cast<int32_t>(kAksNotFound);
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey prep;
    // Slow KDF runs strictly outside KeybagLockGuard so concurrent wrap/unwrap stays non-blocking.
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, passcode, len, snap.salt, snap.kdf, prep))
        return static_cast<int32_t>(kIOReturnBadArgument);
    KeybagLockGuard guard;
    return gKeybag.verifyWithPrepared(prep, cb);
}

extern "C" int32_t native_aks_set_passcode_kernel(const uint8_t *oldPass, size_t oldLen,
                                                  const uint8_t *newPass, size_t newLen,
                                                  uint32_t kdfId)
{
    if (!keybagModeEnabled())
        return static_cast<int32_t>(kAksUnsupported);
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized)
        return static_cast<int32_t>(kAksUnsupported);
    if (snap.corrupted)
        return unixnu::aks_keybag::kStatusNotPermitted;
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey oldPrep;
    const unixnu::aks_keybag::PreparedKey *oldPtr = nullptr;
    if (snap.hasPasscode) {
        if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(
                cb, oldPass, oldLen, snap.salt, snap.kdf, oldPrep)) {
            return unixnu::aks_keybag::kStatusWrongPasscode;
        }
        oldPtr = &oldPrep;
    }
    uint8_t newSalt[unixnu::aks_keybag::kSaltBytes];
    if (!cb.randomBytes(cb.ctx, newSalt, sizeof(newSalt)))
        return static_cast<int32_t>(kAksError);
    unixnu::aks_keybag::KdfParams kp;
    kp.id = (kdfId == unixnu::aks_keybag::kKdfArgon2id)
                ? unixnu::aks_keybag::kKdfArgon2id
                : unixnu::aks_keybag::kKdfPbkdf2Sha256;
    unixnu::aks_keybag::PreparedKey newPrep;
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, newPass, newLen, newSalt, kp, newPrep)) {
        wipe(newSalt, sizeof(newSalt));
        return static_cast<int32_t>(kIOReturnBadArgument);
    }
    wipe(newSalt, sizeof(newSalt));
    KeybagLockGuard guard;
    return gKeybag.commitPasscodeChange(oldPtr, newPrep, cb);
}

extern "C" int32_t native_aks_remove_passcode_kernel(const uint8_t *oldPass, size_t oldLen)
{
    if (!keybagModeEnabled())
        return static_cast<int32_t>(kAksUnsupported);
    KeybagSnapshot snap = snapshotKeybag();
    if (!snap.initialized)
        return static_cast<int32_t>(kAksUnsupported);
    if (snap.corrupted)
        return unixnu::aks_keybag::kStatusNotPermitted;
    if (!snap.hasPasscode)
        return unixnu::aks_keybag::kStatusSuccess;
    auto cb = makeKeybagCallbacks();
    unixnu::aks_keybag::PreparedKey oldPrep;
    if (!unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(cb, oldPass, oldLen, snap.salt, snap.kdf, oldPrep))
        return unixnu::aks_keybag::kStatusWrongPasscode;
    KeybagLockGuard guard;
    return gKeybag.removePasscode(oldPrep, cb);
}

extern "C" int32_t native_aks_enroll_ownership_kernel(const uint8_t tag[32])
{
    if (!keybagModeEnabled())
        return static_cast<int32_t>(kAksUnsupported);
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    return gKeybag.enrollOwnershipTag(tag, cb);
}

extern "C" void native_aks_query_keybag_state(bool *hasPasscodeOut, bool *lockedOut,
                                              uint32_t *failedOut, uint32_t *blockedSecOut)
{
    auto cb = makeKeybagCallbacks();
    KeybagLockGuard guard;
    if (hasPasscodeOut)
        *hasPasscodeOut = gKeybag.isInitialized() && gKeybag.hasPasscode();
    if (lockedOut)
        *lockedOut = gKeybag.isInitialized() && gKeybag.isLocked();
    if (failedOut)
        *failedOut = gKeybag.isInitialized() ? gKeybag.failedAttempts() : 0u;
    if (blockedSecOut)
        *blockedSecOut = gKeybag.isInitialized() ? gKeybag.blockedRemainingSec(cb) : 0u;
}

class AppleKeyStoreUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient)
    UserBagStore *fStore = nullptr;
    uint32_t fCaps = 0;
    uint32_t fUid = 0;
    bool fStoreHeld = false;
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

    bool resolveCryptoKey(uint64_t handle, uint64_t keyclass, uint8_t key[kSha256Bytes]) const
    {
        if (isSystemBag(handle) || isSystemKeychainBag(handle))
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
        uint8_t plain[kMaxKeyBytes];
        size_t n = 0;
        IOReturn rc = readInput(args, plain, sizeof(plain), n);
        if (rc != kIOReturnSuccess)
            return rc;

        // When aks-keybag=1 is initialized with a passcode, system bag wraps use RFC 3394 'UXKW'.
        if ((isSystemBag(args->scalarInput[0]) || isSystemKeychainBag(args->scalarInput[0])) &&
            keybagModeEnabled()) {
            KeybagLockGuard guard;
            if (gKeybag.isInitialized() && gKeybag.hasPasscode()) {
                uint8_t kbBlob[unixnu::aks_keybag::kWrapMaxBlobBytes];
                size_t outLen = 0;
                const uint32_t pclass = static_cast<uint32_t>(args->scalarInput[1]);
                const int32_t krc = gKeybag.wrapKey(pclass, plain, n, kbBlob, sizeof(kbBlob), outLen);
                wipe(plain, sizeof(plain));
                if (krc != unixnu::aks_keybag::kStatusSuccess) {
                    wipe(kbBlob, sizeof(kbBlob));
                    return static_cast<IOReturn>(krc);
                }
                rc = writeOutput(args, kbBlob, outLen);
                wipe(kbBlob, sizeof(kbBlob));
                if (rc == kIOReturnSuccess)
                    args->scalarOutput[0] = args->scalarInput[1];
                return rc;
            }
        }

        uint8_t key[kSha256Bytes], blob[kTagBytes + kMaxKeyBytes];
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
        constexpr size_t kMaxInBlob = unixnu::aks_keybag::kWrapMaxBlobBytes > (kTagBytes + kMaxKeyBytes)
                                          ? unixnu::aks_keybag::kWrapMaxBlobBytes
                                          : (kTagBytes + kMaxKeyBytes);
        uint8_t blob[kMaxInBlob];
        size_t n = 0;
        IOReturn rc = readInput(args, blob, sizeof(blob), n);
        if (rc != kIOReturnSuccess)
            return rc;

        if ((isSystemBag(args->scalarInput[0]) || isSystemKeychainBag(args->scalarInput[0])) &&
            unixnu::aks_keybag::KeybagEngine::isKeybagBlob(blob, n)) {
            if (!keybagModeEnabled()) {
                wipe(blob, sizeof(blob));
                return kAksError;
            }
            uint8_t plain[unixnu::aks_keybag::kWrapMaxPlainBytes];
            size_t outLen = 0;
            int32_t krc = unixnu::aks_keybag::kStatusError;
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    wipe(blob, sizeof(blob));
                    return kAksError;
                }
                const uint32_t pclass = static_cast<uint32_t>(args->scalarInput[1]);
                krc = gKeybag.unwrapKey(pclass, blob, n, plain, sizeof(plain), outLen);
            }
            wipe(blob, sizeof(blob));
            if (krc != unixnu::aks_keybag::kStatusSuccess) {
                wipe(plain, sizeof(plain));
                return static_cast<IOReturn>(krc);
            }
            rc = writeOutput(args, plain, outLen);
            wipe(plain, sizeof(plain));
            return rc;
        }

        if (n <= kTagBytes || n > kTagBytes + kMaxKeyBytes) {
            wipe(blob, sizeof(blob));
            return kIOReturnBadArgument;
        }
        uint8_t plain[kMaxKeyBytes], key[kSha256Bytes], tag[kTagBytes];
        if (!resolveCryptoKey(args->scalarInput[0], args->scalarInput[1], key)) {
            wipe(blob, sizeof(blob));
            return kAksError;
        }
        n -= kTagBytes;
        wrapStream(key, blob, blob + kTagBytes, plain, n);
        wrapTag(key, plain, n, tag);
        const bool ok = unixnu::aks_crypto::ctEqual(tag, blob, kTagBytes);
        rc = ok ? writeOutput(args, plain, n) : kAksError;
        wipe(key, sizeof(key));
        wipe(plain, sizeof(plain));
        wipe(blob, sizeof(blob));
        return rc;
    }

    IOReturn bagUuid(IOExternalMethodArguments *args) const
    {
        if (args->scalarInputCount != 1 || !args->scalarInput)
            return kIOReturnBadArgument;
        if (!isSystemBag(args->scalarInput[0]) && !isSystemKeychainBag(args->scalarInput[0])) {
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
        uint8_t key[kSha256Bytes], digest[kSha256Bytes];
        if (!deviceKey(key))
            return kAksError;
        const uint8_t label = 'U';
        Sha256 ctx;
        ctx.update(key, kSha256Bytes);
        ctx.update(&label, 1);
        ctx.final(digest);
        wipe(key, sizeof(key));
        args->scalarOutputCount = 0;
        IOReturn rc = writeOutput(args, digest, 16);
        wipe(digest, sizeof(digest));
        return rc;
    }

    IOReturn refKeyCall(IOExternalMethodArguments *args) const
    {
        if (!hasCap(kCapKeys))
            return kIOReturnNotPermitted;
        if (!refKeyEnabled())
            return kAksUnsupported;
        if (args->scalarInputCount != 1 || !args->scalarInput || args->scalarOutputCount != 0)
            return kIOReturnBadArgument;
        constexpr size_t kRefBufBytes = 3584u;
        uint8_t *inBuf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kRefBufBytes));
        uint8_t *outRaw = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kRefBufBytes));
        if (!inBuf || !outRaw) {
            native_aks_keybag_free_scratch(inBuf, kRefBufBytes);
            native_aks_keybag_free_scratch(outRaw, kRefBufBytes);
            return kIOReturnNoMemory;
        }
        size_t inLen = 0;
        IOReturn rc = readInput(args, inBuf, kRefBufBytes, inLen);
        if (rc != kIOReturnSuccess) {
            native_aks_keybag_free_scratch(inBuf, kRefBufBytes);
            native_aks_keybag_free_scratch(outRaw, kRefBufBytes);
            return rc;
        }
        const unixnu::aks_refkey::CryptoOps crypto = {
            deviceKey,
            sha256Parts,
            wrapTag,
            wrapStream,
            aksRandomBytes,
            native_aks_keybag_alloc_scratch,
            native_aks_keybag_free_scratch,
        };
        unixnu::aks_refkey::DerBuf outBuf{outRaw, kRefBufBytes};
        const int32_t bag = static_cast<int32_t>(static_cast<uint32_t>(args->scalarInput[0]));
        const int32_t rrc = unixnu::aks_refkey::handleRefKeyMethod(crypto, bag, inBuf, inLen, outBuf);
        native_aks_keybag_free_scratch(inBuf, kRefBufBytes);
        if (rrc != unixnu::aks_refkey::kReturnSuccess) {
            native_aks_keybag_free_scratch(outRaw, kRefBufBytes);
            return static_cast<IOReturn>(rrc);
        }
        IOReturn writeRc = kIOReturnSuccess;
        if (outBuf.len > 0) {
            writeRc = writeOutput(args, outBuf.data, outBuf.len);
        } else if (args->structureOutputDescriptor) {
            args->structureOutputDescriptorSize = 0;
        } else {
            args->structureOutputSize = 0;
        }
        native_aks_keybag_free_scratch(outRaw, kRefBufBytes);
        return writeRc;
    }

    IOReturn verifyPasswordCall(IOExternalMethodArguments *args) const
    {
        if (!hasCap(kCapVerify))
            return kIOReturnNotPermitted;

        // Path 1: MinimalAppleSEP + MinimalAppleACM bridge (opt-in via sep>=3).
        // Invoked strictly outside any AKS lock to preserve acyclic order AKS -> ACM -> SEP.
        if (sepModeEnabled() >= 3u) {
            if (!args->scalarInput || args->scalarInputCount < 1u)
                return kIOReturnBadArgument;
            int32_t h = 0;
            if (!normHandle(args->scalarInput[0], h))
                return kAksError;
            const uint64_t s2 = (args->scalarInputCount > 2u) ? args->scalarInput[2] : 0u;
            const uint64_t s3 = (args->scalarInputCount > 3u) ? args->scalarInput[3] : 0u;
            const uint32_t isAcm = (args->scalarInputCount > 4u && args->scalarInput[4] != 0u) ? 1u : 0u;

            uint8_t buf[kMaxPackedVerifyBytes];
            memset(buf, 0, sizeof(buf));
            size_t len = 0;
            if (args->structureInput && args->structureInputSize > 0u) {
                if (args->structureInputSize > sizeof(buf))
                    return kIOReturnBadArgument;
                memcpy(buf, args->structureInput, args->structureInputSize);
                len = args->structureInputSize;
            } else if (args->structureInputDescriptor) {
                IOReturn rrc = readInput(args, buf, sizeof(buf), len);
                if (rrc != kIOReturnSuccess) {
                    wipe(buf, sizeof(buf));
                    return rrc;
                }
            } else if (args->scalarInputCount >= 4u && s2 != 0u && s3 > 0u) {
                if (s3 > sizeof(buf))
                    return kIOReturnBadArgument;
                if (native_aks_keybag_copyin(s2, buf, static_cast<size_t>(s3)) != 0) {
                    wipe(buf, sizeof(buf));
                    return kIOReturnBadArgument;
                }
                len = static_cast<size_t>(s3);
            }

            int32_t vrc = kMinimalSepStatusUnsupported;
#ifdef MUYU_KEYSTORE_HOST_TEST
            if (gHostAks.sepVerifyFn) {
                vrc = gHostAks.sepVerifyFn(h, aksDefaultLockState(), isAcm,
                                           len > 0u ? buf : nullptr, len);
            }
#else
            if (&minimal_sep_verify_aks_password_kernel) {
                vrc = minimal_sep_verify_aks_password_kernel(h, aksDefaultLockState(), isAcm,
                                                             len > 0u ? buf : nullptr, len);
            }
#endif
            wipe(buf, sizeof(buf));
            return static_cast<IOReturn>(vrc);
        }

        // Path 2: AppleKeyStoreState KeybagEngine device passcode verification (opt-in via aks-keybag=1).
        if (!keybagModeEnabled())
            return kAksUnsupported;
        if (args->scalarInputCount != 5u || !args->scalarInput)
            return kIOReturnBadArgument;
        int32_t h = 0;
        if (!normHandle(args->scalarInput[0], h))
            return kAksError;
        if (isPerUserBagHandle(h))
            return kAksNotFound;

        KeybagSnapshot snap = snapshotKeybag();
        if (!snap.initialized)
            return kAksUnsupported;
        if (snap.corrupted)
            return kAksNotPermitted;
        if (!snap.hasPasscode)
            return kAksNotFound;

        const uint64_t packedAddr = args->scalarInput[2];
        const uint64_t packedLen = args->scalarInput[3];
        if (packedAddr == 0u || packedLen < 4u || packedLen > kMaxPackedVerifyBytes)
            return kIOReturnBadArgument;
        uint8_t packed[kMaxPackedVerifyBytes];
        memset(packed, 0, sizeof(packed));
        if (native_aks_keybag_copyin(packedAddr, packed, static_cast<size_t>(packedLen)) != 0) {
            wipe(packed, sizeof(packed));
            return kIOReturnBadArgument;
        }
        const uint32_t passLen = getLe32(packed);
        if (passLen == 0u || passLen > kMaxPasscodeBytes || static_cast<uint64_t>(4u) + passLen > packedLen) {
            wipe(packed, sizeof(packed));
            return kIOReturnBadArgument;
        }
        auto cb = makeKeybagCallbacks();
        unixnu::aks_keybag::PreparedKey prep;
        const bool derived = unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(
            cb, packed + 4, passLen, snap.salt, snap.kdf, prep);
        wipe(packed, sizeof(packed));
        if (!derived)
            return kIOReturnBadArgument;
        KeybagLockGuard guard;
        return static_cast<IOReturn>(gKeybag.verifyWithPrepared(prep, cb));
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

        IOReturn rc = kAksError;
        switch (selector) {
        case 0: case 26: case 27: case 55: case 101: case 102:
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelLockDevice:
        case kSelLockDeviceNow: {
            if (!hasCap(kCapScreenLock)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            const bool kbActive = keybagModeEnabled();
            KeybagSnapshot snap = kbActive ? snapshotKeybag() : KeybagSnapshot{};
            const bool useKb = kbActive && snap.initialized && snap.hasPasscode;
            if (!softScreenLockEnabled() && !useKb) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t h = 0;
            if (!normHandle(args->scalarInput[0], h)) {
                rc = kAksError;
                break;
            }
            if (isPerUserBagHandle(h)) {
                rc = kAksNotFound;
                break;
            }
            if (h != 0 && h != -3 && h != kSystemKeychainHandle) {
                rc = kAksError;
                break;
            }
            if (useKb) {
                KeybagLockGuard guard;
                rc = static_cast<IOReturn>(gKeybag.lock());
                if (rc == kIOReturnSuccess)
                    __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);
                break;
            }
            __atomic_store_n(&gSoftDeviceLocked, 1u, __ATOMIC_RELEASE);
            rc = kIOReturnSuccess;
            break;
        }
        case kSelUnlockDevice: {
            args->scalarOutputCount = 0;
            auto unlockAccountBag = [&]() {
                if (!hasCap(kCapScreenLock))
                    return;
                uint32_t targetUid = 0;
                if (args->scalarInputCount >= 1u && args->scalarInput) {
                    int32_t h = 0;
                    if (!normHandle(args->scalarInput[0], h))
                        return;
                    if (isPerUserBagHandle(h)) {
                        const int64_t neg = -static_cast<int64_t>(h);
                        if (neg < kMinUserUid || neg > 0x7fffffffLL)
                            return;
                        targetUid = static_cast<uint32_t>(neg);
                    } else if (h == -3 && fUid >= kMinUserUid) {
                        targetUid = fUid;
                    }
                } else if (fUid >= kMinUserUid) {
                    targetUid = fUid;
                }
                if (targetUid < kMinUserUid)
                    return;
                if (!hasCap(kCapBags) && fUid >= kMinUserUid && targetUid != fUid)
                    return;
                activeStore->setUnlocked(
                    static_cast<uint64_t>(static_cast<int64_t>(-static_cast<int32_t>(targetUid))), true);
            };
            if (keybagModeEnabled()) {
                KeybagSnapshot snap = snapshotKeybag();
                if (snap.initialized && snap.hasPasscode) {
                    uint8_t pass[kMaxPasscodeBytes];
                    size_t passLen = 0;
                    if (args->structureInput && args->structureInputSize > 0u) {
                        if (args->structureInputSize > sizeof(pass)) {
                            rc = kIOReturnBadArgument;
                            break;
                        }
                        memcpy(pass, args->structureInput, args->structureInputSize);
                        passLen = args->structureInputSize;
                    } else if (args->structureInputDescriptor &&
                               args->structureInputDescriptor->getLength() > 0u) {
                        rc = readInput(args, pass, sizeof(pass), passLen);
                        if (rc != kIOReturnSuccess) {
                            wipe(pass, sizeof(pass));
                            break;
                        }
                    }
                    if (passLen == 0u) {
                        KeybagLockGuard guard;
                        rc = gKeybag.isLocked() ? kAksNotPermitted : kIOReturnSuccess;
                        break;
                    }
                    auto cb = makeKeybagCallbacks();
                    unixnu::aks_keybag::PreparedKey prep;
                    const bool derived = unixnu::aks_keybag::KeybagEngine::derivePasscodeKey(
                        cb, pass, passLen, snap.salt, snap.kdf, prep);
                    wipe(pass, sizeof(pass));
                    if (!derived) {
                        rc = kIOReturnBadArgument;
                        break;
                    }
                    {
                        KeybagLockGuard guard;
                        rc = static_cast<IOReturn>(gKeybag.unlockWithPrepared(prep, cb));
                    }
                    if (rc == kIOReturnSuccess) {
                        __atomic_store_n(&gSoftDeviceLocked, 0u, __ATOMIC_RELEASE);
                        // applekeystored loads the account's keybag locked; at login selector 9 alone carries the password.
                        unlockAccountBag();
                    }
                    break;
                }
            }
            if (!softScreenLockEnabled()) {
                rc = kIOReturnSuccess;
                break;
            }
            const bool hasPasscode =
                (args->scalarInputCount >= 3u && args->scalarInput &&
                 args->scalarInput[1] != 0u && args->scalarInput[2] != 0u) ||
                (args->structureInput && args->structureInputSize > 0u) ||
                (args->structureInputDescriptor && args->structureInputDescriptor->getLength() > 0u);
            if (__atomic_load_n(&gSoftDeviceLocked, __ATOMIC_ACQUIRE) != 0u && !hasPasscode) {
                rc = kAksNotPermitted;
                break;
            }
            if (hasPasscode) {
                __atomic_store_n(&gSoftDeviceLocked, 0u, __ATOMIC_RELEASE);
                unlockAccountBag();
            }
            rc = kIOReturnSuccess;
            break;
        }
        case kSelCreateBag: {
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount > 7u || !args->scalarOutput || args->scalarOutputCount != 1u) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t handle = 0;
            rc = activeStore->createBag(handle);
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            break;
        }
        case kSelSaveBag: {
            if (!hasCap(kCapBags) && !(keybagModeEnabled() && hasCap(kCapKeys))) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (keybagModeEnabled() && (isSystemBag(args->scalarInput[0]) || isSystemKeychainBag(args->scalarInput[0]))) {
                constexpr size_t kSz = unixnu::aks_keybag::kSlotSize;
                uint8_t *slotBuf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kSz));
                if (!slotBuf) {
                    rc = kIOReturnNoMemory;
                    break;
                }
                bool exported = false;
                {
                    KeybagLockGuard guard;
                    exported = gKeybag.exportActiveSlot(slotBuf);
                }
                rc = exported ? writeOutput(args, slotBuf, kSz) : kAksNotPermitted;
                native_aks_keybag_free_scratch(slotBuf, kSz);
                break;
            }
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            uint8_t blob[kUserBlobBytes];
            rc = activeStore->saveBag(args->scalarInput[0], blob);
            if (rc == kIOReturnSuccess)
                rc = writeOutput(args, blob, sizeof(blob));
            wipe(blob, sizeof(blob));
            break;
        }
        case kSelUnloadBag:
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            rc = activeStore->unloadBag(args->scalarInput[0]);
            break;
        case kSelSetSystem:
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount < 2u || args->scalarInputCount > 5u || !args->scalarInput ||
                args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            rc = activeStore->setSystem(args->scalarInput[0], args->scalarInput[1], fUid);
            break;
        case kSelLoadBag: {
            if (!hasCap(kCapBags) && !(keybagModeEnabled() && hasCap(kCapKeys))) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount != 0u || !args->scalarOutput || args->scalarOutputCount < 1u) {
                rc = kIOReturnBadArgument;
                break;
            }
            const size_t inSize = args->structureInputDescriptor
                                      ? args->structureInputDescriptor->getLength()
                                      : static_cast<size_t>(args->structureInputSize);
            if (keybagModeEnabled() && inSize == unixnu::aks_keybag::kSlotSize) {
                constexpr size_t kSz = unixnu::aks_keybag::kSlotSize;
                uint8_t *slotBuf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kSz));
                if (!slotBuf) {
                    rc = kIOReturnNoMemory;
                    break;
                }
                size_t got = 0;
                rc = readInput(args, slotBuf, kSz, got);
                if (rc == kIOReturnSuccess) {
                    if (!unixnu::aks_keybag::KeybagEngine::validateSlotBlob(slotBuf, got)) {
                        args->scalarOutputCount = 0;
                        rc = kAksNotPermitted;
                    } else {
                        args->scalarOutput[0] = kSystemHandle;
                        args->scalarOutputCount = 1;
                    }
                }
                native_aks_keybag_free_scratch(slotBuf, kSz);
                break;
            }
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarOutputCount != 1u) {
                rc = kIOReturnBadArgument;
                break;
            }
            uint8_t blob[kUserBlobBytes];
            size_t n = 0;
            rc = readInput(args, blob, sizeof(blob), n);
            if (rc != kIOReturnSuccess)
                break;
            int32_t handle = 0;
            rc = activeStore->loadBag(blob, n, handle);
            wipe(blob, sizeof(blob));
            if (rc == kIOReturnSuccess)
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(handle));
            break;
        }
        case kSelUnlockBag:
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount < 1u || args->scalarInputCount > 5u || !args->scalarInput ||
                args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            rc = activeStore->setUnlocked(args->scalarInput[0], true);
            break;
        case kSelLockBag:
            if (!hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            rc = activeStore->setUnlocked(args->scalarInput[0], false);
            break;
        case kSelCacheFlow: {
            if (args->scalarInputCount > 0u) {
                if (!args->scalarInput) {
                    rc = kAksError;
                    break;
                }
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (!isSystemBag(args->scalarInput[0]) &&
                    !isSystemKeychainBag(args->scalarInput[0]) &&
                    resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess) {
                    rc = kAksError;
                    break;
                }
            }
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelGetSystem: {
            if (args->scalarOutputCount < 1u || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (args->scalarInputCount == 0u) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                rc = kIOReturnSuccess;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t req = 0;
            if (!normHandle(args->scalarInput[0], req)) {
                rc = kAksError;
                break;
            }
            if (req == 0 || (req == -3 && fUid == 0)) {
                args->scalarOutput[0] = kSystemHandle;
                args->scalarOutputCount = 1;
                rc = kIOReturnSuccess;
                break;
            }
            uint32_t targetUid = 0;
            if (req == -3 && fUid >= kMinUserUid)
                targetUid = fUid;
            else if (req >= static_cast<int32_t>(kMinUserUid))
                targetUid = static_cast<uint32_t>(req);
            else {
                rc = kAksError;
                break;
            }
            bool unlocked = false;
            bool ok = false;
            if (hasCap(kCapBags))
                ok = activeStore->queryUser(targetUid, true, unlocked);
            else if (hasCap(kCapKeys) && fUid >= kMinUserUid && targetUid == fUid)
                ok = activeStore->queryUser(targetUid, false, unlocked);
            if (!ok) {
                rc = kAksNotFound;
                break;
            }
            args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(-static_cast<int32_t>(targetUid)));
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelLockState: {
            if (args->scalarInputCount != 1u || !args->scalarInput || args->scalarOutputCount != 1u || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (isSystemBag(args->scalarInput[0]) || isSystemKeychainBag(args->scalarInput[0])) {
                uint64_t outFlags = kUnlockedSinceBoot;
                if (keybagModeEnabled()) {
                    KeybagLockGuard guard;
                    if (gKeybag.isInitialized())
                        outFlags = static_cast<uint64_t>(gKeybag.stateFlags());
                }
                args->scalarOutput[0] = outFlags;
                rc = kIOReturnSuccess;
                break;
            }
            uint32_t uid = 0;
            int32_t canon = 0;
            bool unlocked = false;
            if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess) {
                rc = kAksError;
                break;
            }
            args->scalarOutput[0] = unlocked ? kUnlockedSinceBoot : kLockedState;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelDeviceState:
        case kSelExtendedDeviceState: {
            if (args->scalarInputCount > 1u || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            int64_t ss = kStateFlags;
            int64_t sls = static_cast<int64_t>(aksDefaultLockState());
            int64_t sb = 0, sfa = 0, bh = 0;
            bool isSysQuery = true;
            int32_t queryHandle = 0;
            if (args->scalarInputCount == 1u) {
                if (!args->scalarInput) {
                    rc = kAksError;
                    break;
                }
                if (!isSystemBag(args->scalarInput[0]) && !isSystemKeychainBag(args->scalarInput[0])) {
                    isSysQuery = false;
                    uint32_t uid = 0;
                    int32_t canon = 0;
                    bool unlocked = false;
                    rc = resolveUser(args->scalarInput[0], false, uid, canon, unlocked);
                    if (rc != kIOReturnSuccess)
                        break;
                    sls = unlocked ? kUnlockedState : kLockedState;
                    bh = canon;
                } else {
                    (void)normHandle(args->scalarInput[0], queryHandle);
                }
            }
            if (isSysQuery) {
                if (keybagModeEnabled()) {
                    auto cb = makeKeybagCallbacks();
                    KeybagLockGuard guard;
                    if (gKeybag.isInitialized()) {
                        ss = static_cast<int64_t>(gKeybag.stateFlags());
                        sls = static_cast<int64_t>(gKeybag.lockState());
                        sfa = static_cast<int64_t>(gKeybag.failedAttempts());
                        sb = static_cast<int64_t>(gKeybag.blockedRemainingSec(cb));
                    }
                }
                uint32_t sepFailed = static_cast<uint32_t>(sfa);
                uint32_t sepBackoff = static_cast<uint32_t>(sb);
                querySepLiveState(queryHandle, sepFailed, sepBackoff);
                sfa = static_cast<int64_t>(sepFailed);
                sb = static_cast<int64_t>(sepBackoff);
            }
            uint8_t der[160];
            size_t n = encodeDeviceState(der, sizeof(der), ss, sls, sb, sfa, bh);
            rc = n ? writeOutput(args, der, n) : kIOReturnNoSpace;
            break;
        }
        case kSelWrapKey:
            rc = hasCap(kCapKeys) ? wrapKey(args) : kIOReturnNotPermitted;
            break;
        case kSelUnwrapKey:
            rc = hasCap(kCapKeys) ? unwrapKey(args) : kIOReturnNotPermitted;
            break;
        case kSelBagUuid:
            rc = bagUuid(args);
            break;
        case kSelGetConfiguration: {
            if (args->scalarInputCount > 1u || args->scalarOutputCount != 0u ||
                (args->scalarInputCount == 1u && !args->scalarInput)) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (args->scalarInputCount == 1u &&
                !isSystemBag(args->scalarInput[0]) &&
                !isSystemKeychainBag(args->scalarInput[0])) {
                int32_t h = 0;
                if (!normHandle(args->scalarInput[0], h)) {
                    rc = kAksError;
                    break;
                }
                rc = h < -3 ? kAksNotFound : kAksError;
                break;
            }
            uint8_t key[kSha256Bytes], guuid[kSha256Bytes]{}, uuuid[kSha256Bytes]{};
            const uint8_t *gp = nullptr, *up = nullptr;
            if (deviceKey(key)) {
                const uint8_t gl = 'G', ul = 'U';
                Sha256 hg, hu;
                hg.update(key, sizeof(key));
                hg.update(&gl, 1);
                hg.final(guuid);
                hu.update(key, sizeof(key));
                hu.update(&ul, 1);
                hu.final(uuuid);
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
            rc = n ? writeOutput(args, der, n) : kIOReturnNoSpace;
            break;
        }
        case kSelGeneration: {
            if (args->scalarInputCount != 2u || !args->scalarInput || !args->scalarOutput || args->scalarOutputCount != 1u) {
                rc = kIOReturnBadArgument;
                break;
            }
            if (!isSystemBag(args->scalarInput[0])) {
                uint32_t uid = 0;
                int32_t canon = 0;
                bool unlocked = false;
                if (resolveUser(args->scalarInput[0], false, uid, canon, unlocked) != kIOReturnSuccess) {
                    rc = kAksError;
                    break;
                }
            }
            args->scalarOutput[0] = 0;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelChangeSecret: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (!hasCap(kCapKeys) && !hasCap(kCapBags)) {
                rc = kIOReturnNotPermitted;
                break;
            }
            if (args->scalarInputCount != 12u || !args->scalarInput ||
                args->scalarOutputCount < 1u || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t h = 0;
            if (!normHandle(args->scalarInput[0], h)) {
                rc = kAksError;
                break;
            }
            if (isPerUserBagHandle(h)) {
                rc = kAksNotFound;
                break;
            }
            if (args->scalarInput[8] != 0u) {
                rc = kAksUnsupported;
                break;
            }
            const int64_t oldLenSigned = static_cast<int64_t>(args->scalarInput[4]);
            const int64_t newLenSigned = static_cast<int64_t>(args->scalarInput[6]);
            if (oldLenSigned < 0 || oldLenSigned > static_cast<int64_t>(kMaxPasscodeBytes) ||
                newLenSigned < 0 || newLenSigned > static_cast<int64_t>(kMaxPasscodeBytes)) {
                rc = kIOReturnBadArgument;
                break;
            }
            const size_t oldLen = static_cast<size_t>(oldLenSigned);
            const size_t newLen = static_cast<size_t>(newLenSigned);
            uint8_t oldBuf[kMaxPasscodeBytes];
            uint8_t newBuf[kMaxPasscodeBytes];
            memset(oldBuf, 0, sizeof(oldBuf));
            memset(newBuf, 0, sizeof(newBuf));
            bool copyOk = true;
            if (oldLen > 0u) {
                if (args->scalarInput[3] == 0u ||
                    native_aks_keybag_copyin(args->scalarInput[3], oldBuf, oldLen) != 0)
                    copyOk = false;
            }
            if (copyOk && newLen > 0u) {
                if (args->scalarInput[5] == 0u ||
                    native_aks_keybag_copyin(args->scalarInput[5], newBuf, newLen) != 0)
                    copyOk = false;
            }
            if (!copyOk) {
                wipe(oldBuf, sizeof(oldBuf));
                wipe(newBuf, sizeof(newBuf));
                args->scalarOutputCount = 0;
                rc = kIOReturnBadArgument;
                break;
            }
            if (newLen == 0u) {
                rc = static_cast<IOReturn>(native_aks_remove_passcode_kernel(oldBuf, oldLen));
            } else {
                rc = static_cast<IOReturn>(native_aks_set_passcode_kernel(
                    oldBuf, oldLen, newBuf, newLen, unixnu::aks_keybag::kKdfArgon2id));
            }
            wipe(oldBuf, sizeof(oldBuf));
            wipe(newBuf, sizeof(newBuf));
            if (rc == kIOReturnSuccess) {
                args->scalarOutput[0] = 0;
                args->scalarOutputCount = 1;
            } else {
                args->scalarOutputCount = 0;
            }
            break;
        }
        case kSelVerifyPassword:
            rc = verifyPasswordCall(args);
            break;
        case kSelStashCreate: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 2u || !args->scalarInput ||
                args->scalarOutputCount < 1u || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t h = 0;
            if (!normHandle(args->scalarInput[0], h)) {
                args->scalarOutputCount = 0;
                rc = kAksError;
                break;
            }
            if (isPerUserBagHandle(h)) {
                args->scalarOutputCount = 0;
                rc = kAksNotFound;
                break;
            }
            KeybagLockGuard guard;
            if (!gKeybag.isInitialized() || gKeybag.isCorrupted()) {
                args->scalarOutputCount = 0;
                rc = kAksNotPermitted;
                break;
            }
            args->scalarOutput[0] = gKeybag.isLocked() ? 0u : 1u;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelRefKey:
            rc = refKeyCall(args);
            break;
        case kSelRemotePeerGetState:
            args->scalarOutputCount = 0;
            rc = kIOReturnNotReady;
            break;
        case kSelFvNewAccessToken: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 2u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    rc = kAksUnsupported;
                    break;
                }
                if (gKeybag.isCorrupted()) {
                    rc = kAksNotPermitted;
                    break;
                }
            }
            uint8_t devKey[32];
            if (!deviceKey(devKey)) {
                rc = kAksError;
                break;
            }
            uint8_t payload[kVerifierPayloadBytes];
            unixnu::aks_crypto::storeLe32(payload, kAccessTokenMagic);
            if (!aksRandomBytes(payload + 4, 32)) {
                wipe(devKey, sizeof(devKey));
                rc = kAksError;
                break;
            }
            unixnu::aks_crypto::hmacSha256(devKey, sizeof(devKey), payload, 36, payload + 36);
            wipe(devKey, sizeof(devKey));
            uint8_t der[2 + 2 + kVerifierPayloadBytes + 2 + 6];
            der[0] = 0x30;
            der[1] = static_cast<uint8_t>(2 + kVerifierPayloadBytes + 2 + 6);
            der[2] = 0x04;
            der[3] = static_cast<uint8_t>(kVerifierPayloadBytes);
            memcpy(der + 4, payload, kVerifierPayloadBytes);
            const size_t tail = 4 + kVerifierPayloadBytes;
            der[tail + 0] = 0x04; der[tail + 1] = 0x00;
            der[tail + 2] = 0x04; der[tail + 3] = 0x04;
            der[tail + 4] = 0x00; der[tail + 5] = 0x00; der[tail + 6] = 0x00; der[tail + 7] = 0x00;
            wipe(payload, sizeof(payload));
            rc = writeOutput(args, der, sizeof(der));
            wipe(der, sizeof(der));
            break;
        }
        case kSelFvNewVerifier: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 3u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    rc = kAksUnsupported;
                    break;
                }
                if (gKeybag.isCorrupted()) {
                    rc = kAksNotPermitted;
                    break;
                }
            }
            uint8_t devKey[32];
            if (!deviceKey(devKey)) {
                rc = kAksError;
                break;
            }
            uint8_t payload[kVerifierPayloadBytes];
            unixnu::aks_crypto::storeLe32(payload, kVerifierMagic);
            if (!aksRandomBytes(payload + 4, 32)) {
                wipe(devKey, sizeof(devKey));
                rc = kAksError;
                break;
            }
            unixnu::aks_crypto::hmacSha256(devKey, sizeof(devKey), payload, 36, payload + 36);
            wipe(devKey, sizeof(devKey));
            uint8_t der[2 + 2 + kVerifierPayloadBytes];
            der[0] = 0x30;
            der[1] = static_cast<uint8_t>(2 + kVerifierPayloadBytes);
            der[2] = 0x04;
            der[3] = static_cast<uint8_t>(kVerifierPayloadBytes);
            memcpy(der + 4, payload, kVerifierPayloadBytes);
            wipe(payload, sizeof(payload));
            rc = writeOutput(args, der, sizeof(der));
            wipe(der, sizeof(der));
            break;
        }
        case kSelFvGetSize: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 1u || !args->scalarInput ||
                args->scalarOutputCount < 1u || !args->scalarOutput) {
                rc = kIOReturnBadArgument;
                break;
            }
            args->scalarOutput[0] = static_cast<uint64_t>(kVerifierPayloadBytes);
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        }
        case kSelFvOwnersExist: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 4u || !args->scalarInput || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            const uint64_t subOp = args->scalarInput[0];
            if (subOp == kFvOpOwnersExist) {
                bool hasOwner = false;
                {
                    KeybagLockGuard guard;
                    if (!gKeybag.isInitialized()) {
                        rc = kAksUnsupported;
                        break;
                    }
                    hasOwner = gKeybag.hasOwnership();
                }
                uint8_t der[5] = {0x30, 0x03, 0x04, 0x01, static_cast<uint8_t>(hasOwner ? 1u : 0u)};
                if ((args->structureOutput && args->structureOutputSize >= sizeof(der)) ||
                    args->structureOutputDescriptor) {
                    rc = writeOutput(args, der, sizeof(der));
                    if (rc != kIOReturnSuccess)
                        break;
                }
                rc = hasOwner ? kIOReturnSuccess : kAksNotFound;
                break;
            }
            if (subOp == kFvOpDeleteVerifier) {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    rc = kAksUnsupported;
                    break;
                }
                rc = gKeybag.isCorrupted() ? kAksNotPermitted : kIOReturnSuccess;
                break;
            }
            if (subOp == kFvOpGrantOwnership) {
                const uint64_t inAddr = args->scalarInput[2];
                const uint64_t inLen = args->scalarInput[3];
                if (inLen > kMaxFvDerInBytes) {
                    rc = kIOReturnBadArgument;
                    break;
                }
                uint8_t derIn[kMaxFvDerInBytes];
                memset(derIn, 0, sizeof(derIn));
                if (inLen > 0u) {
                    if (inAddr == 0u ||
                        native_aks_keybag_copyin(inAddr, derIn, static_cast<size_t>(inLen)) != 0) {
                        rc = kIOReturnBadArgument;
                        break;
                    }
                }
                uint8_t ownerTag[32];
                unixnu::aks_crypto::sha256(derIn, static_cast<size_t>(inLen), ownerTag);
                wipe(derIn, sizeof(derIn));
                auto cb = makeKeybagCallbacks();
                {
                    KeybagLockGuard guard;
                    rc = static_cast<IOReturn>(gKeybag.enrollOwnershipTag(ownerTag, cb));
                }
                wipe(ownerTag, sizeof(ownerTag));
                uint8_t der[5] = {0x30, 0x03, 0x04, 0x01, 0x01};
                if (rc == kIOReturnSuccess &&
                    ((args->structureOutput && args->structureOutputSize >= sizeof(der)) ||
                     args->structureOutputDescriptor)) {
                    rc = writeOutput(args, der, sizeof(der));
                }
                break;
            }
            if (subOp == kFvOpLockVolumeBag) {
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    rc = kAksUnsupported;
                    break;
                }
                rc = gKeybag.hasPasscode() ? static_cast<IOReturn>(gKeybag.lock()) : kIOReturnSuccess;
                break;
            }
            if (subOp == kFvOpSidpStatus) {
                uint8_t der[9] = {0x30, 0x07, 0x04, 0x05, 0x30, 0x03, 0x04, 0x01, 0x00};
                if ((args->structureOutput && args->structureOutputSize >= sizeof(der)) ||
                    args->structureOutputDescriptor) {
                    rc = writeOutput(args, der, sizeof(der));
                    if (rc != kIOReturnSuccess)
                        break;
                }
                rc = kIOReturnSuccess;
                break;
            }
            rc = kAksUnsupported;
            break;
        }
        case kSelFvGetBlobState: {
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount != 0u || args->scalarOutputCount != 0u) {
                rc = kIOReturnBadArgument;
                break;
            }
            uint8_t inBlob[512];
            size_t inLen = 0;
            rc = readInput(args, inBlob, sizeof(inBlob), inLen);
            if (rc != kIOReturnSuccess)
                break;
            uint32_t sfa = 0, sb = 0;
            {
                auto cb = makeKeybagCallbacks();
                KeybagLockGuard guard;
                if (!gKeybag.isInitialized()) {
                    wipe(inBlob, sizeof(inBlob));
                    rc = kAksUnsupported;
                    break;
                }
                if (gKeybag.isCorrupted()) {
                    wipe(inBlob, sizeof(inBlob));
                    rc = kAksNotPermitted;
                    break;
                }
                sfa = gKeybag.failedAttempts();
                sb = gKeybag.blockedRemainingSec(cb);
            }
            uint8_t key[32], kid[32]{}, id[32]{};
            if (deviceKey(key)) {
                const uint8_t kl = 'K', il = 'I';
                Sha256 hk, hi;
                hk.update(key, 32); hk.update(&kl, 1); hk.final(kid);
                hi.update(key, 32); hi.update(&il, 1); hi.update(inBlob, inLen); hi.final(id);
                wipe(key, sizeof(key));
            }
            wipe(inBlob, sizeof(inBlob));
            uint8_t der[256];
            size_t n = encodeFvBlobState(der, sizeof(der), kid, id, sfa, sb);
            rc = n ? writeOutput(args, der, n) : kIOReturnNoSpace;
            break;
        }
        case kSelChangeSecretEpilogue:
        case kSelChangeSecretEpilogueIos:
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            args->scalarOutputCount = 0;
            {
                KeybagLockGuard guard;
                rc = (gKeybag.isInitialized() && !gKeybag.isCorrupted()) ? kIOReturnSuccess : kAksNotPermitted;
            }
            break;
        case kSelSeSupportInRm:
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            args->scalarOutputCount = 0;
            rc = kIOReturnSuccess;
            break;
        case kSelSeSupportInRmIsSet:
            if (!keybagModeEnabled()) {
                rc = kAksUnsupported;
                break;
            }
            if (!args->scalarOutput || args->scalarOutputCount < 1u) {
                rc = kIOReturnBadArgument;
                break;
            }
            args->scalarOutput[0] = 0;
            args->scalarOutputCount = 1;
            rc = kIOReturnSuccess;
            break;
        case kSelMementoGetState:
        case kSelGetInternalState: {
            if (!keybagModeEnabled() && sepModeEnabled() < 3u) {
                rc = kAksUnsupported;
                break;
            }
            if (args->scalarInputCount > 1u || args->scalarOutputCount != 0u ||
                (args->scalarInputCount == 1u && !args->scalarInput)) {
                rc = kIOReturnBadArgument;
                break;
            }
            int32_t queryHandle = 0;
            if (args->scalarInputCount == 1u) {
                if (!normHandle(args->scalarInput[0], queryHandle)) {
                    rc = kAksError;
                    break;
                }
                if (isPerUserBagHandle(queryHandle)) {
                    rc = kAksNotFound;
                    break;
                }
            }
            int64_t ss = kStateFlags;
            int64_t sls = static_cast<int64_t>(aksDefaultLockState());
            uint32_t sfa = 0, sb = 0;
            if (keybagModeEnabled()) {
                auto cb = makeKeybagCallbacks();
                KeybagLockGuard guard;
                if (gKeybag.isInitialized()) {
                    ss = static_cast<int64_t>(gKeybag.stateFlags());
                    sls = static_cast<int64_t>(gKeybag.lockState());
                    sfa = gKeybag.failedAttempts();
                    sb = gKeybag.blockedRemainingSec(cb);
                }
            }
            querySepLiveState(queryHandle, sfa, sb);
            uint8_t key[32], uuuid[32]{};
            const uint8_t *up = nullptr;
            if (deviceKey(key)) {
                const uint8_t ul = 'U';
                Sha256 hu;
                hu.update(key, 32);
                hu.update(&ul, 1);
                hu.final(uuuid);
                wipe(key, sizeof(key));
                up = uuuid;
            }
            uint8_t der[384];
            size_t n = encodeInternalState(der, sizeof(der), ss, sls, sb, sfa, up);
            if (up)
                wipe(uuuid, sizeof(uuuid));
            rc = n ? writeOutput(args, der, n) : kIOReturnNoSpace;
            break;
        }
        default:
            rc = kAksError;
            break;
        }
#ifndef MUYU_KEYSTORE_HOST_TEST
        if (rc != kIOReturnSuccess && &minimal_sep_aks_audit_kernel)
            minimal_sep_aks_audit_kernel(selector, static_cast<int32_t>(rc));
#endif
        return rc;
    }
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient)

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
        const bool authModeActive = keybagModeEnabled() || (sepModeEnabled() >= 3u);
        uint32_t caps = 0;
        for (const ClientRule &rule : kClientPolicy) {
            if (rule.requireAuthMode && !authModeActive)
                continue;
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
        // Safe outside UserBagStore::fLock and KeybagLockGuard; no-op unless aks-keybag=1 and Data is mounted.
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
#ifndef MUYU_KEYSTORE_HOST_TEST
        if (&muyu_fp_publish_platform_properties)
            muyu_fp_publish_platform_properties();
#endif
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

#ifdef MUYU_KEYSTORE_HOST_TEST
namespace {
std::mutex gHostKeybagMutex;
}

extern "C" int native_aks_keybag_enabled(void) { return gHostAks.keybagEnabled; }
extern "C" int native_aks_passcode_reset(void) { return gHostAks.passcodeReset; }
extern "C" void native_aks_keybag_lock(void) { gHostKeybagMutex.lock(); }
extern "C" void native_aks_keybag_unlock(void) { gHostKeybagMutex.unlock(); }
extern "C" int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len)
{
    if (len == 0)
        return 0;
    if (!dst || !gHostAks.copyinFn)
        return 14;
    return gHostAks.copyinFn(uaddr, dst, len);
}
extern "C" uint64_t native_aks_keybag_now_seconds(void) { return gHostAks.nowSeconds; }
extern "C" void *native_aks_keybag_alloc_scratch(size_t bytes)
{
    if (!bytes || bytes > (32u * 1024u * 1024u))
        return nullptr;
    return std::calloc(1, bytes);
}
extern "C" void native_aks_keybag_free_scratch(void *ptr, size_t bytes)
{
    if (!ptr)
        return;
    if (bytes)
        erhai_aks::wipe(ptr, bytes);
    std::free(ptr);
}
extern "C" bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096])
{
    if (!gHostAks.writeSlotFn || !slotData || slotIndex > 1u)
        return false;
    return gHostAks.writeSlotFn(slotIndex, slotData);
}
#else
namespace {
IOLock *volatile gMuyuKeybagLock = nullptr;
volatile uint32_t gMuyuKeybagLoadState = 0;  // 0=unloaded, 1=loading, 2=loaded, 3=failed

IOLock *muyuKeybagLockGet()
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

// Durable dual-slot write via NativeKeyStoreKeybagFile.h (VNODE_LOOKUP_NOFOLLOW_ANY + F_FULLFSYNC).
extern "C" bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096])
{
    if (native_aks_keybag_enabled() <= 0 || !muyuDataReady() || muyuDataReadOnly() ||
        !slotData || slotIndex > 1u)
        return false;
    return unixnu::aks_keybag_file::writeSlot(native_owner_data_device, slotIndex, slotData) == 0;
}

extern "C" void native_aks_keybag_try_load(void)
{
    if (__atomic_load_n(&gMuyuKeybagLoadState, __ATOMIC_ACQUIRE) != 0u)
        return;
    if (native_aks_keybag_enabled() <= 0 || !muyuDataReady())
        return;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gMuyuKeybagLoadState, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    // Heap-allocate the 8 KiB dual-slot image (never put 8 KiB on kernel stack).
    constexpr size_t kDual = unixnu::aks_keybag::kDualSlotBytes;
    uint8_t *buf = static_cast<uint8_t *>(native_aks_keybag_alloc_scratch(kDual));
    if (!buf) {
        __atomic_store_n(&gMuyuKeybagLoadState, 0u, __ATOMIC_RELEASE);
        return;
    }
    const int err = unixnu::aks_keybag_file::loadDualSlots(native_owner_data_device, buf);
    if (err == 0 || err == ENOENT) {
        (void)native_aks_keybag_load_slots(buf, buf + unixnu::aks_keybag::kSlotSize);
        __atomic_store_n(&gMuyuKeybagLoadState, 2u, __ATOMIC_RELEASE);
    } else {
        // Any non-ENOENT error (symlink/hardlink/bad perms/device/truncation) fails closed.
        __atomic_store_n(&gMuyuKeybagLoadState, 3u, __ATOMIC_RELEASE);
    }
    native_aks_keybag_free_scratch(buf, kDual);
}
#endif
