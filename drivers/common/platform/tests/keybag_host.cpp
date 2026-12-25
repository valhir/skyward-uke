// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan verification for UniXNU/AppleKeyStoreState (2051df3) headers:
//   - NativeKeyStoreCrypto.h (SHA-256, HMAC-SHA-256, PBKDF2-SHA-256, AES-256, RFC 3394 KW, BLAKE2b, Argon2id v1.3)
//   - NativeKeyStoreKeybag.h (dual-slot 'UXKB', torn-write rollback, dual corruption fail-closed, backoff, 'UXKW')
//   - NativeKeyStoreKeybagFile.h (VNODE_LOOKUP_NOFOLLOW_ANY attrs + F_FULLFSYNC fallback policy)
//   - NativeKeyStoreIdentityFile.h (VNODE_LOOKUP_NOFOLLOW_ANY identity file attrs)
//   - NativeKeyStoreRefKey.h (selector 43 DER/ACL + 'UXRK'/'UXRC')
//   - NativeKeyStorePasscodePolicy.h (passcode-only policy + biometry/SEP rejection -14)
#define NATIVE_AKS_HOST_TEST 1
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../NativeKeyStoreCrypto.h"
#include "../NativeKeyStoreIdentityFile.h"
#include "../NativeKeyStoreKeybag.h"
#include "../NativeKeyStoreKeybagFile.h"
#include "../NativeKeyStorePasscodePolicy.h"
#include "../NativeKeyStoreRefKey.h"

namespace crypto = unixnu::aks_crypto;
namespace kb = unixnu::aks_keybag;
namespace kbf = unixnu::aks_keybag_file;
namespace idf = unixnu::aks_identity;
namespace refk = unixnu::aks_refkey;
namespace pol = unixnu::aks_policy;

namespace {

std::string toHex(const uint8_t *p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 0xf]);
    }
    return s;
}

std::vector<uint8_t> fromHex(const char *hex)
{
    auto nib = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        assert(false);
        return 0;
    };
    std::vector<uint8_t> out;
    size_t len = std::strlen(hex);
    assert((len % 2) == 0);
    for (size_t i = 0; i < len; i += 2) {
        out.push_back(static_cast<uint8_t>((nib(hex[i]) << 4) | nib(hex[i + 1])));
    }
    return out;
}

void testCryptoVectors()
{
    // SHA-256 ("abc")
    uint8_t dig[32];
    crypto::sha256(reinterpret_cast<const uint8_t *>("abc"), 3, dig);
    assert(toHex(dig, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // RFC 4231 HMAC-SHA-256 test case 2
    crypto::hmacSha256(reinterpret_cast<const uint8_t *>("Jefe"), 4,
                       reinterpret_cast<const uint8_t *>("what do ya want for nothing?"), 28, dig);
    assert(toHex(dig, 32) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    // PBKDF2-HMAC-SHA-256 (RFC 6070 pattern, 4096 iters)
    assert(crypto::pbkdf2HmacSha256(
        reinterpret_cast<const uint8_t *>("passwordPASSWORDpassword"), 24,
        reinterpret_cast<const uint8_t *>("saltSALTsaltSALTsaltSALTsaltSALTsalt"), 36,
        4096, dig, 32));
    assert(toHex(dig, 32) == "348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1");

    // FIPS 197 Appendix C.3 AES-256
    auto aesKey = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    auto aesPt  = fromHex("00112233445566778899aabbccddeeff");
    auto aesExp = fromHex("8ea2b7ca516745bfeafc49904b496089");
    uint8_t aesCt[16], aesDec[16];
    crypto::Aes256 aes(aesKey.data());
    aes.encryptBlock(aesPt.data(), aesCt);
    assert(std::memcmp(aesCt, aesExp.data(), 16) == 0);
    aes.decryptBlock(aesCt, aesDec);
    assert(std::memcmp(aesDec, aesPt.data(), 16) == 0);

    // RFC 3394 Section 4.6 (256-bit KEK, 256-bit key)
    auto kek = fromHex("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
    auto kwPt = fromHex("00112233445566778899AABBCCDDEEFF000102030405060708090A0B0C0D0E0F");
    auto kwExp = fromHex("28C9F404C4B810F4CBCCB35CFB87F8263F5786E2D80ED326CBC7F0E71A99F43BFB988B9B7A02DD21");
    uint8_t kwOut[40], kwDec[32];
    assert(crypto::aes256KeyWrap(kek.data(), kwPt.data(), 32, kwOut));
    assert(std::memcmp(kwOut, kwExp.data(), 40) == 0);
    assert(crypto::aes256KeyUnwrap(kek.data(), kwOut, 40, kwDec));
    assert(std::memcmp(kwDec, kwPt.data(), 32) == 0);
    // Tampered wrap must fail and wipe output buffer.
    kwOut[10] ^= 0x01;
    std::memset(kwDec, 0xaa, sizeof(kwDec));
    assert(!crypto::aes256KeyUnwrap(kek.data(), kwOut, 40, kwDec));
    for (uint8_t b : kwDec) assert(b == 0);

    // BLAKE2b-512 (RFC 7693)
    uint8_t b2[64];
    crypto::blake2b(nullptr, 0, b2, 64);
    assert(toHex(b2, 64) ==
           "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419"
           "d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce");
    crypto::blake2b(reinterpret_cast<const uint8_t *>("abc"), 3, b2, 64);
    assert(toHex(b2, 64) ==
           "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
           "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");

    // Single-lane (p=1) Argon2id v1.3 (t=3, m=32 KiB, out=32 B)
    uint8_t a2Pw[32], a2Salt[16], a2Sec[8], a2Ad[12], a2Out[32];
    std::memset(a2Pw, 0x01, sizeof(a2Pw));
    std::memset(a2Salt, 0x02, sizeof(a2Salt));
    std::memset(a2Sec, 0x03, sizeof(a2Sec));
    std::memset(a2Ad, 0x04, sizeof(a2Ad));
    std::vector<uint8_t> scratch(crypto::argon2idScratchBytes(32));
    assert(crypto::argon2id(a2Pw, sizeof(a2Pw), a2Salt, sizeof(a2Salt),
                            3, 32, scratch.data(), scratch.size(),
                            a2Out, sizeof(a2Out),
                            a2Sec, sizeof(a2Sec), a2Ad, sizeof(a2Ad)));
    assert(toHex(a2Out, 32) == "3c944a05c2fc9c7e9432e506c83e0a5e950a872e8d1e378ac99a8e4de6bbaba5");
}

struct MockEnv {
    uint8_t slots[2][kb::kSlotSize] = {};
    uint64_t now = 1000;
    uint64_t rngCounter = 1;
    bool failWrites = false;
    uint32_t writes = 0;
    uint8_t devId[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
};

bool mockRng(void *ctx, uint8_t *dst, size_t len)
{
    auto *e = static_cast<MockEnv *>(ctx);
    for (size_t off = 0; off < len; off += 32) {
        uint8_t in[16];
        crypto::storeLe64(in, ++e->rngCounter);
        crypto::storeLe64(in + 8, e->now);
        uint8_t d[32];
        crypto::sha256(in, sizeof(in), d);
        size_t take = (len - off < 32) ? (len - off) : 32;
        std::memcpy(dst + off, d, take);
    }
    return true;
}
bool mockDevKey(void *ctx, uint8_t out[32])
{
    auto *e = static_cast<MockEnv *>(ctx);
    crypto::sha256(e->devId, sizeof(e->devId), out);
    return true;
}
uint64_t mockNow(void *ctx) { return static_cast<MockEnv *>(ctx)->now; }
void *mockAlloc(void *, size_t n) { return std::calloc(1, n); }
void mockFree(void *, void *p, size_t n) { crypto::wipeMemory(p, n); std::free(p); }
bool mockWrite(void *ctx, uint32_t idx, const uint8_t data[kb::kSlotSize])
{
    auto *e = static_cast<MockEnv *>(ctx);
    if (e->failWrites || idx > 1) return false;
    std::memcpy(e->slots[idx], data, kb::kSlotSize);
    ++e->writes;
    return true;
}

kb::KeybagCallbacks makeCb(MockEnv &e)
{
    kb::KeybagCallbacks cb;
    cb.ctx = &e;
    cb.randomBytes = mockRng;
    cb.deviceKey = mockDevKey;
    cb.nowSeconds = mockNow;
    cb.allocScratch = mockAlloc;
    cb.freeScratch = mockFree;
    cb.writeSlot = mockWrite;
    return cb;
}

void testKeybagLifecycleAndCorruption()
{
    MockEnv env;
    auto cb = makeCb(env);
    kb::KeybagEngine engine;

    // Fresh empty slots -> passwordless (sls=3, ss=6)
    assert(engine.loadFromSlots(env.slots[0], env.slots[1], cb) == kb::kStatusSuccess);
    assert(!engine.hasPasscode() && !engine.isLocked());
    assert(engine.lockState() == kb::kLockDisabled);
    assert(engine.stateFlags() == (kb::kStateNoPasscode | kb::kStateUnlockedSinceBoot));

    assert(engine.initPasswordless(cb) == kb::kStatusSuccess);
    const uint8_t sampleKey[32] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    uint8_t blobA[kb::kWrapMaxBlobBytes], blobC[kb::kWrapMaxBlobBytes], blobP[kb::kWrapMaxBlobBytes];
    uint8_t plainOut[kb::kWrapMaxPlainBytes];
    size_t lenA = 0, lenC = 0, lenP = 0, pLen = 0;

    assert(engine.wrapKey(kb::kKeyClassA, sampleKey, sizeof(sampleKey), blobA, sizeof(blobA), lenA) == kb::kStatusSuccess);
    assert(kb::KeybagEngine::isKeybagBlob(blobA, lenA));
    assert(engine.wrapKey(kb::kKeyClassC, sampleKey, sizeof(sampleKey), blobC, sizeof(blobC), lenC) == kb::kStatusSuccess);
    assert(engine.wrapKey(kb::kKeyClassAkpu, sampleKey, sizeof(sampleKey), blobP, sizeof(blobP), lenP) == kb::kStatusNotFound);

    // Enable passcode with Argon2id
    const uint8_t pw1[] = "s3cr3t-pass";
    uint8_t salt1[kb::kSaltBytes];
    mockRng(&env, salt1, sizeof(salt1));
    kb::KdfParams a2Params{kb::kKdfArgon2id, 2, 32, 0};
    kb::PreparedKey prep1;
    assert(kb::KeybagEngine::derivePasscodeKey(cb, pw1, sizeof(pw1) - 1, salt1, a2Params, prep1));
    assert(engine.commitPasscodeChange(nullptr, prep1, cb) == kb::kStatusSuccess);
    assert(engine.hasPasscode() && !engine.isLocked() && engine.lockState() == kb::kLockUnlocked);
    assert(engine.wrapKey(kb::kKeyClassAkpu, sampleKey, sizeof(sampleKey), blobP, sizeof(blobP), lenP) == kb::kStatusSuccess);

    // Lock -> A & P blocked (0xe00002e2), C still readable
    assert(engine.lock() == kb::kStatusSuccess);
    assert(engine.isLocked() && engine.lockState() == kb::kLockLocked);
    assert(engine.unwrapKey(kb::kKeyClassA, blobA, lenA, plainOut, sizeof(plainOut), pLen) == kb::kStatusNotPermitted);
    assert(engine.unwrapKey(kb::kKeyClassAkpu, blobP, lenP, plainOut, sizeof(plainOut), pLen) == kb::kStatusNotPermitted);
    assert(engine.unwrapKey(kb::kKeyClassC, blobC, lenC, plainOut, sizeof(plainOut), pLen) == kb::kStatusSuccess);
    assert(pLen == sizeof(sampleKey) && std::memcmp(plainOut, sampleKey, sizeof(sampleKey)) == 0);

    // Wrong passcode escalation & backoff schedule; wrap/unwrap NEVER returns 0xe007c008
    const uint8_t badPw[] = "wrong!";
    kb::PreparedKey badPrep;
    assert(kb::KeybagEngine::derivePasscodeKey(cb, badPw, sizeof(badPw) - 1, engine.activeSalt(),
                                               engine.activeKdfParams(), badPrep));
    for (uint32_t i = 1; i <= 4; ++i) {
        assert(engine.unlockWithPrepared(badPrep, cb) == kb::kStatusWrongPasscode);
        assert(engine.blockedRemainingSec(cb) == 0);
    }
    assert(engine.unlockWithPrepared(badPrep, cb) == kb::kStatusBlocked);
    assert(engine.blockedRemainingSec(cb) == 60);
    int32_t unwrapRc = engine.unwrapKey(kb::kKeyClassA, blobA, lenA, plainOut, sizeof(plainOut), pLen);
    assert(unwrapRc == kb::kStatusNotPermitted && unwrapRc != kb::kStatusBlocked);
    assert(engine.unlockWithPrepared(prep1, cb) == kb::kStatusBlocked);

    assert(kb::backoffSecondsForFailures(4) == 0);
    assert(kb::backoffSecondsForFailures(5) == 60);
    assert(kb::backoffSecondsForFailures(6) == 300);
    assert(kb::backoffSecondsForFailures(7) == 900);
    assert(kb::backoffSecondsForFailures(8) == 900);
    assert(kb::backoffSecondsForFailures(9) == 3600);

    // Advance clock past backoff -> unlock succeeds and restores Class A & P
    env.now += 61;
    assert(engine.unlockWithPrepared(prep1, cb) == kb::kStatusSuccess);
    assert(!engine.isLocked() && engine.failedAttempts() == 0);
    assert(engine.unwrapKey(kb::kKeyClassA, blobA, lenA, plainOut, sizeof(plainOut), pLen) == kb::kStatusSuccess);
    assert(pLen == sizeof(sampleKey) && std::memcmp(plainOut, sampleKey, sizeof(sampleKey)) == 0);
    assert(engine.unwrapKey(kb::kKeyClassAkpu, blobP, lenP, plainOut, sizeof(plainOut), pLen) == kb::kStatusSuccess);
    assert(pLen == sizeof(sampleKey) && std::memcmp(plainOut, sampleKey, sizeof(sampleKey)) == 0);

    // Ownership enrollment
    assert(!engine.hasOwnership());
    uint8_t ownerTag[32]{};
    ownerTag[0] = 0x42;
    assert(engine.enrollOwnershipTag(ownerTag, cb) == kb::kStatusSuccess);
    assert(engine.hasOwnership());

    // Torn-write recovery: corrupt one slot, reload from surviving slot!
    uint8_t savedSlot0[kb::kSlotSize], savedSlot1[kb::kSlotSize];
    std::memcpy(savedSlot0, env.slots[0], kb::kSlotSize);
    std::memcpy(savedSlot1, env.slots[1], kb::kSlotSize);
    env.slots[0][100] ^= 0xff;
    kb::KeybagEngine rebooted;
    assert(rebooted.loadFromSlots(env.slots[0], env.slots[1], cb) == kb::kStatusSuccess);
    assert(rebooted.hasPasscode() && rebooted.isLocked());

    // Dual-slot corruption fails closed (0xe00002e2)
    env.slots[1][200] ^= 0xff;
    kb::KeybagEngine corrupt;
    assert(corrupt.loadFromSlots(env.slots[0], env.slots[1], cb) == kb::kStatusNotPermitted);
    assert(corrupt.isCorrupted());

    // Recovery reset clears dual corruption cleanly
    assert(corrupt.reset(cb) == kb::kStatusSuccess);
    assert(!corrupt.isCorrupted() && !corrupt.hasPasscode());

    // Restore valid slots, verify two-phase passcode change & removal
    std::memcpy(env.slots[0], savedSlot0, kb::kSlotSize);
    std::memcpy(env.slots[1], savedSlot1, kb::kSlotSize);
    const uint8_t pw2[] = "new-p@ss-2026";
    uint8_t salt2[kb::kSaltBytes];
    mockRng(&env, salt2, sizeof(salt2));
    kb::KdfParams pbkParams{kb::kKdfPbkdf2Sha256, 0, 0, 1000};
    kb::PreparedKey prep2;
    assert(kb::KeybagEngine::derivePasscodeKey(cb, pw2, sizeof(pw2) - 1, salt2, pbkParams, prep2));
    assert(engine.commitPasscodeChange(&prep1, prep2, cb) == kb::kStatusSuccess);
    assert(engine.verifyWithPrepared(prep2, cb) == kb::kStatusSuccess);
    assert(engine.removePasscode(prep2, cb) == kb::kStatusSuccess);
    assert(!engine.hasPasscode());
}

void testFileSafeguards()
{
    // NativeKeyStoreKeybagFile.h attribute checks + F_FULLFSYNC policy
    kbf::FileAttrs a;
    a.onExpectedDevice = true;
    a.isRegularFile = true;
    a.hasUid = a.hasMode = a.hasNlink = a.hasSize = true;
    a.uid = 0;
    a.mode = 0600;
    a.nlink = 1;
    a.size = kbf::kExpectedKeybagBytes;
    assert(kbf::validateKeybagAttrs(a, false) == 0);

    auto bad = a;
    bad.onExpectedDevice = false;
    assert(kbf::validateKeybagAttrs(bad, false) == 18);  // EXDEV
    bad = a; bad.isRegularFile = false;
    assert(kbf::validateKeybagAttrs(bad, false) == 18);
    bad = a; bad.uid = 501;
    assert(kbf::validateKeybagAttrs(bad, false) == 80);  // EAUTH
    bad = a; bad.mode = 0644;
    assert(kbf::validateKeybagAttrs(bad, false) == 80);
    bad = a; bad.nlink = 2;
    assert(kbf::validateKeybagAttrs(bad, false) == 80);
    bad = a; bad.size = 4096;
    assert(kbf::validateKeybagAttrs(bad, false) == 80);
    bad = a; bad.size = 0;
    assert(kbf::validateKeybagAttrs(bad, false) == 96);  // ENODATA
    assert(kbf::validateKeybagAttrs(bad, true) == 0);

    assert(kb::classifySyncError(0) == kb::SyncPolicy::FullOk);
    assert(kb::classifySyncError(22) == kb::SyncPolicy::FallbackFsync);  // EINVAL
    assert(kb::classifySyncError(25) == kb::SyncPolicy::FallbackFsync);  // ENOTTY
    assert(kb::classifySyncError(45) == kb::SyncPolicy::FallbackFsync);  // ENOTSUP
    assert(kb::classifySyncError(5) == kb::SyncPolicy::Error);           // EIO

    // NativeKeyStoreIdentityFile.h attribute checks
    idf::IdentityFileAttrs ia;
    ia.onExpectedDevice = true;
    ia.isRegularFile = true;
    ia.hasUid = ia.hasMode = ia.hasNlink = ia.hasSize = true;
    ia.uid = 0;
    ia.mode = 0600;
    ia.nlink = 1;
    ia.size = idf::kIdentityBytes;
    assert(idf::validateIdentityAttrs(ia, false) == 0);
    ia.size = 0;
    assert(idf::validateIdentityAttrs(ia, false) == 96);
    assert(idf::validateIdentityAttrs(ia, true) == 0);
    ia.size = 16;
    assert(idf::validateIdentityAttrs(ia, false) == 80);
    ia.size = idf::kIdentityBytes;
    ia.nlink = 2;
    assert(idf::validateIdentityAttrs(ia, false) == 80);
    ia.nlink = 1;
    ia.mode = 0640;
    assert(idf::validateIdentityAttrs(ia, false) == 80);
}

void testPasscodePolicyEngine()
{
    MockEnv env;
    pol::PasscodePolicyEngine policy;
    pol::PolicyCallbacks cb{};
    cb.ctx = &env;
    cb.randomBytes = mockRng;
    cb.nowSeconds = mockNow;
    cb.hasPasscode = [](void *) -> bool { return true; };
    cb.verifyPasscode = [](void *, const uint8_t *s, size_t n) -> int32_t {
        return (n == 4 && std::memcmp(s, "1234", 4) == 0) ? 0 : -10;
    };

    // Hardware-only commands & restricted env keys fail closed with -14.
    assert(policy.rejectIfHardwareOnly(pol::CommandOp::SepControl) == pol::kErrNotSupported);
    assert(policy.rejectIfHardwareOnly(pol::CommandOp::TrmLoad) == pol::kErrNotSupported);
    assert(pol::isRestrictedEnvKey("biometry_mode"));
    assert(pol::isRestrictedEnvKey("SEP_state"));
    assert(!pol::isRestrictedEnvKey("user_locale"));

    uint8_t handle[pol::kHandleBytes]{};
    assert(policy.createContext(cb, handle, 60) == pol::kErrSuccess);
    // Reject non-passcode credential type (e.g. biometry type=16) with -14.
    assert(policy.addCredential(handle, 16u, reinterpret_cast<const uint8_t *>("bio"), 3, cb) == pol::kErrNotSupported);
    assert(policy.addCredential(handle, pol::kCredPassphrase, reinterpret_cast<const uint8_t *>("1234"), 4, cb) == pol::kErrSuccess);
    assert(policy.containsCredential(handle, pol::kCredPassphrase, cb));

    pol::RequirementResult res = policy.verifyPolicy(handle, pol::RequirementKind::Biometry, cb);
    assert(res.status == pol::kErrNotSupported && res.state == pol::RequirementState::NotSatisfied);
    res = policy.verifyPolicy(handle, pol::RequirementKind::Companion, cb);
    assert(res.status == pol::kErrNotSupported && res.state == pol::RequirementState::NotSatisfied);
    res = policy.verifyPolicy(handle, pol::RequirementKind::Passcode, cb);
    assert(res.status == pol::kErrSuccess && res.state == pol::RequirementState::Satisfied);

    // Expiry invalidates context.
    env.now += 61;
    assert(!policy.containsCredential(handle, pol::kCredPassphrase, cb));
}

}  // namespace

int main()
{
    testCryptoVectors();
    testKeybagLifecycleAndCorruption();
    testFileSafeguards();
    testPasscodePolicyEngine();
    std::printf("keybag_host: all passed\n");
    return 0;
}
