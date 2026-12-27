// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <atomic>
#include <cassert>
#include <initializer_list>
#include <map>
#include <thread>
#include <vector>
#include "../KeyStoreStandIn.cpp"

namespace {
constexpr const char *kExpectedBlob =
    "deae15d1873f2b1701e41805bedb2770e9dabc838fde699ff49c8b5f74731fc54a32da1825f165deb081fc2b4ecaf1a0";
constexpr const char *kExpectedUuid = "1ed1f7c957a7fdc4b189dcc76e3b706f";
constexpr const char *kExpectedGuuid = "cfee8d6b9cd3956d0952702d873ca4fb";

std::string hex(const uint8_t *p, size_t n)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        out += kDigits[p[i] >> 4];
        out += kDigits[p[i] & 15];
    }
    return out;
}

bool decodeDerDict(const uint8_t *p, size_t n, std::map<std::string, int64_t> &ints,
                   std::map<std::string, std::string> *octets = nullptr,
                   std::vector<std::string> *order = nullptr)
{
    size_t i = 0;
    auto readLen = [&](size_t &l) {
        if (i >= n)
            return false;
        uint8_t b = p[i++];
        if (b < 0x80) { l = b; return true; }
        if (b != 0x81 || i >= n)
            return false;
        l = p[i++];
        return true;
    };
    size_t total = 0;
    if (n < 2 || p[i++] != 0x31 || !readLen(total) || i + total != n)
        return false;
    while (i < n) {
        size_t sl = 0, kl = 0, vl = 0;
        if (p[i++] != 0x30 || !readLen(sl) || i + sl > n)
            return false;
        size_t end = i + sl;
        if (p[i++] != 0x0c || !readLen(kl) || i + kl > end)
            return false;
        std::string key(reinterpret_cast<const char *>(p + i), kl);
        i += kl;
        if (i >= end)
            return false;
        uint8_t tag = p[i++];
        if (!readLen(vl) || i + vl != end)
            return false;
        if (tag == 0x02) {
            if (vl == 0 || vl > 8)
                return false;
            uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(p[i])));
            for (size_t k = 1; k < vl; ++k)
                v = (v << 8) | p[i + k];
            ints[key] = static_cast<int64_t>(v);
        } else if (tag == 0x04 && octets) {
            (*octets)[key] = hex(p + i, vl);
        } else {
            return false;
        }
        if (order)
            order->push_back(key);
        i = end;
    }
    return true;
}

bool decodeDerState(const uint8_t *p, size_t n, std::map<std::string, int64_t> &out)
{
    return decodeDerDict(p, n, out, nullptr, nullptr);
}

IOUserClient *openAs(AppleKeyStore *service, MockTask &task, uid_t uid)
{
    gCurrentUid = uid;
    IOUserClient *client = nullptr;
    IOReturn rc = service->newUserClient(&task, &task, 0, nullptr, &client);
    assert(rc == kIOReturnSuccess && client);
    return client;
}

void destroyService(AppleKeyStore *service)
{
    service->stop(nullptr);
    service->free();
    service->release();
}
}  // namespace

int main()
{
    auto *service = new AppleKeyStore;
    assert(service->start(nullptr) && service->publications == 1);

    // Real macOS 27.3 caller profiles (verified from 26C5035r OS volume).
    MockTask loginwindow{true, {"com.apple.keystore.console", "com.apple.keystore.domain.console",
                                "com.apple.keystore.config.set", "com.apple.keystore.stash.access"}};
    MockTask keybagd{true, {"com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.config.set.user_uuid",
                            "com.apple.keystore.stash.access", "com.apple.keystore.filevault"}};
    MockTask opendirectoryd{true, {"com.apple.keystore.domain.select", "com.apple.keystore.filevault"}};
    MockTask apfs{true, {"com.apple.keystore.filevault"}};
    MockTask laRemote{false, {"com.apple.keystore.console", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask authd{true, {"com.apple.keystore.console", "com.apple.keystore.filevault"}};
    MockTask securityAgent{false, {"com.apple.keystore.console"}};
    MockTask plainNonRoot{false, {}};
    MockTask userBt{false, {"com.apple.BluetoothServices"}};
    MockTask nonRootAksd{false, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid"}};

    MockTask bluetoothd{true, {"com.apple.BluetoothServices"}};
    MockTask systemSecd{true, {"com.apple.keystore.access-keychain-keys"}};
    MockTask coreauthd{true, {"com.apple.keystore.access-keychain-keys", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask userSecd{false, {"com.apple.keystore.access-keychain-keys"}};
    MockTask applekeystored{true, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid",
                                   "com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.device",
                                   "com.apple.keystore.filevault", "com.apple.keystore.stash.access"}};

    // Closed whitelist boundary: every unlisted caller (including non-root without entitlement and LA UI/daemons)
    // receives kIOReturnNotReady on open().
    for (MockTask *caller : {&loginwindow, &keybagd, &opendirectoryd, &apfs, &laRemote, &authd,
                             &securityAgent, &plainNonRoot, &userBt, &nonRootAksd}) {
        IOUserClient *out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, nullptr, &out) == kIOReturnNotReady && !out);
        out = reinterpret_cast<IOUserClient *>(1);
        assert(service->newUserClient(caller, caller, 0, &out) == kIOReturnNotReady && !out);
    }
    assert(service->newUserClient(nullptr, &systemSecd, 0, nullptr, nullptr) == kIOReturnNotReady);

    // 1. bluetoothd (root + BluetoothServices -> kCapState): system state only; -501 state returns NotFound;
    //    key wrap/unwrap and keybag management return NotPermitted.
    IOUserClient *btClient = openAs(service, bluetoothd, 0);
    for (uint64_t bag : {uint64_t(0), static_cast<uint64_t>(static_cast<uint32_t>(-3)),
                         static_cast<uint64_t>(static_cast<int64_t>(-3)),
                         static_cast<uint64_t>(static_cast<uint32_t>(-6)),
                         static_cast<uint64_t>(static_cast<int64_t>(-6))}) {
        uint64_t outScalar = 0;
        IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kIOReturnSuccess && outScalar == 4);
    }
    for (int64_t badBag : {int64_t(-2), int64_t(-501), int64_t(1)}) {
        uint64_t raw = static_cast<uint64_t>(badBag), outScalar = 0;
        IOExternalMethodArguments lockArgs{&raw, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kAksError);
    }
    {
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(btClient->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(btClient->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(btClient->externalMethod(11, &u) == kIOReturnNotPermitted);
        uint64_t wrapSk[2] = {static_cast<uint64_t>(static_cast<int64_t>(-6)), 7};
        IOExternalMethodArguments wSk{wrapSk, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(btClient->externalMethod(10, &wSk) == kIOReturnNotPermitted);
        IOExternalMethodArguments uSk{wrapSk, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(btClient->externalMethod(11, &uSk) == kIOReturnNotPermitted);
        for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
            IOExternalMethodArguments b{wrapIn, 1, &wrapOut, 1};
            assert(btClient->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
        }
    }
    assert(btClient->clientClose() == kIOReturnSuccess && btClient->terminated);
    btClient->release();

    // 2. coreauthd (root UID 0 + access-keychain-keys -> kCapState | kCapKeys):
    //    querying -501 device state returns kIOReturnNotFound (keeping LocalAuthentication on OpenDirectory/acm_fastsim).
    {
        IOUserClient *ca = openAs(service, coreauthd, 0);
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(ca->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t uid501 = 501, sysOut = 0;
        IOExternalMethodArguments gs{&uid501, 1, &sysOut, 1};
        assert(ca->externalMethod(14, &gs) == kIOReturnNotFound);
        ca->release();
    }

    // 3. System secd (root UID 0 + access-keychain-keys): system keybag works and remains bit-for-bit compatible
    //    with upstream 58e5461 / existing Bluetooth link-key blobs.
    IOUserClient *secd = openAs(service, systemSecd, 0);
    assert(secd->externalMethod(7, nullptr) == kAksError);

    for (uint32_t sel : {0u, 9u, 26u, 27u, 55u, 101u, 102u, 160u}) {
        IOExternalMethodArguments h{};
        assert(secd->externalMethod(sel, &h) == kIOReturnSuccess);
    }
    for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
        uint64_t hIn[2] = {1, 501}, hOut = 0;
        IOExternalMethodArguments b{hIn, 1, &hOut, 1};
        assert(secd->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
    }
    uint64_t sysOut = 99, devBag = static_cast<uint64_t>(static_cast<int64_t>(-3));
    uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-2));
    IOExternalMethodArguments getSys{&devBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &getSys) == kIOReturnSuccess && sysOut == 0);
    IOExternalMethodArguments badSys{&userBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &badSys) == kAksError);
    IOExternalMethodArguments badCache{&userBag, 1};
    assert(secd->externalMethod(160, &badCache) == kAksError);

    uint8_t stateBuf[256]{};
    for (uint32_t sel : {17u, 35u}) {
        uint64_t bag0 = 0;
        IOExternalMethodArguments s{&bag0, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &s) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, s.structureOutputSize, decoded));
        assert(decoded.size() == 10 && decoded["sls"] == 0 && decoded["ss"] == 4 && decoded["bh"] == 0);

        IOMemoryDescriptor desc;
        IOExternalMethodArguments d{&bag0, 1, nullptr, 0, nullptr, 0, &desc, 0};
        assert(secd->externalMethod(sel, &d) == kIOReturnSuccess && d.structureOutputDescriptorSize == s.structureOutputSize);
        assert(desc.length == 0x8000 && desc.prepared == 1 && desc.completed == 1 && desc.wireCount == 0);

        // AKSHandle.systemKeychain (-6, both 64-bit sign-extended and 32-bit zero-extended) returns unlocked state.
        for (uint64_t skBag : {static_cast<uint64_t>(static_cast<int64_t>(-6)),
                               static_cast<uint64_t>(static_cast<uint32_t>(-6))}) {
            IOExternalMethodArguments sk{&skBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(sel, &sk) == kIOReturnSuccess);
            std::map<std::string, int64_t> skDecoded;
            assert(decodeDerState(stateBuf, sk.structureOutputSize, skDecoded));
            assert(skDecoded.size() == 10 && skDecoded["sls"] == 0 && skDecoded["ss"] == 4 && skDecoded["bh"] == 0);
        }

        // -4/-5/-7/-501 (sign-extended and 32-bit zero-extended) still return kIOReturnNotFound.
        for (uint64_t missingBag : {static_cast<uint64_t>(static_cast<int64_t>(-4)),
                                    static_cast<uint64_t>(static_cast<int64_t>(-5)),
                                    static_cast<uint64_t>(static_cast<int64_t>(-7)),
                                    static_cast<uint64_t>(static_cast<int64_t>(-501)),
                                    static_cast<uint64_t>(static_cast<uint32_t>(-501))}) {
            IOExternalMethodArguments nf{&missingBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(sel, &nf) == kIOReturnNotFound);
        }

        // Illegal upper 32 bits for -6 must be rejected by normHandle().
        for (uint64_t badHigh : {0x00000001fffffffaULL, 0x12345678fffffffaULL, 0xffffffff00000000ULL}) {
            IOExternalMethodArguments bh{&badHigh, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(sel, &bh) == kAksError);
        }

        IOExternalMethodArguments uState{&userBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &uState) == kAksError);
    }

    // Missing or all-zero unique-chip-id refuses key derivation with kAksError,
    // while sel 31 gracefully degrades to the 7 integer entries (73 bytes).
    gHasChosen = false;
    {
        uint64_t sysKeychain = static_cast<uint64_t>(static_cast<int64_t>(-6));
        IOExternalMethodArguments cfg{&sysKeychain, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(31, &cfg) == kIOReturnSuccess && cfg.structureOutputSize == 73);
        std::map<std::string, int64_t> ints;
        std::map<std::string, std::string> octs;
        std::vector<std::string> order;
        assert(decodeDerDict(stateBuf, cfg.structureOutputSize, ints, &octs, &order));
        assert(ints.size() == 7 && octs.empty());
        assert(order == (std::vector<std::string>{"etp", "epp", "mua", "cf", "bd", "gp", "cpg"}));
        assert(ints["etp"] == 172800 && ints["epp"] == 604800 && ints["mua"] == 10 &&
               ints["cf"] == 1 && ints["bd"] == 5 && ints["gp"] == 0 && ints["cpg"] == 0);
    }
    gHasChosen = true;
    gChosenChipId.data.assign(8, 0);
    uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
    uint8_t plain40[40], blob[64]{}, back[64]{};
    for (size_t i = 0; i < sizeof(plain40); ++i)
        plain40[i] = static_cast<uint8_t>(i);
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
        IOExternalMethodArguments cfg{&devBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(31, &cfg) == kIOReturnSuccess && cfg.structureOutputSize == 73);
        std::map<std::string, int64_t> ints;
        std::map<std::string, std::string> octs;
        assert(decodeDerDict(stateBuf, cfg.structureOutputSize, ints, &octs));
        assert(ints.size() == 7 && octs.empty() && ints["gp"] == 0 && ints["cpg"] == 0);
    }

    // Upstream 58e5461 system-bag compatibility + identity binding + tamper rejection.
    gChosenChipId.data = {1, 2, 3, 4, 5, 6, 7, 8};
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == 48 && wrapOut == 7);
        assert(hex(blob, 48) == kExpectedBlob);

        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        for (size_t pos : {size_t(0), size_t(7), size_t(8), size_t(47)}) {
            blob[pos] ^= 1;
            IOExternalMethodArguments bad{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
            assert(secd->externalMethod(11, &bad) == kAksError);
            blob[pos] ^= 1;
        }

        // Changing /chosen/unique-chip-id invalidates previously wrapped blobs.
        gChosenChipId.data[0] = 9;
        IOExternalMethodArguments wrongId{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &wrongId) == kAksError);
        gChosenChipId.data[0] = 1;

        uint8_t uuid[16]{};
        uint64_t bag0 = 0;
        IOExternalMethodArguments idArgs{&bag0, 1, nullptr, 0, uuid, sizeof(uuid)};
        assert(secd->externalMethod(23, &idArgs) == kIOReturnSuccess && hex(uuid, 16) == kExpectedUuid);

        uint64_t genOut = 9;
        IOExternalMethodArguments genArgs{wrapIn, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kIOReturnSuccess && genOut == 0);

        // sel 31 (aks_get_configuration): 0, -3, -6 (sign/zero-ext), and no-scalar all return exact 127-byte DER SET.
        const std::vector<std::string> kConfigOrder{"etp", "epp", "guuid", "mua", "cf", "bd", "uuuid", "gp", "cpg"};
        for (uint64_t cfgBag : {uint64_t(0),
                                static_cast<uint64_t>(static_cast<int64_t>(-3)),
                                static_cast<uint64_t>(static_cast<uint32_t>(-3)),
                                static_cast<uint64_t>(static_cast<int64_t>(-6)),
                                static_cast<uint64_t>(static_cast<uint32_t>(-6))}) {
            IOExternalMethodArguments cfg{&cfgBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(31, &cfg) == kIOReturnSuccess && cfg.structureOutputSize == 127);
            std::map<std::string, int64_t> ints;
            std::map<std::string, std::string> octs;
            std::vector<std::string> order;
            assert(decodeDerDict(stateBuf, cfg.structureOutputSize, ints, &octs, &order));
            assert(order == kConfigOrder && ints.size() == 7 && octs.size() == 2);
            assert(ints["etp"] == 172800 && ints["epp"] == 604800 && ints["mua"] == 10 &&
                   ints["cf"] == 1 && ints["bd"] == 5 && ints["gp"] == 0 && ints["cpg"] == 0);
            assert(octs["guuid"] == kExpectedGuuid && octs["uuuid"] == hex(uuid, 16));
        }
        {
            IOExternalMethodArguments cfgNone{nullptr, 0, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(31, &cfgNone) == kIOReturnSuccess && cfgNone.structureOutputSize == 127);
            std::map<std::string, int64_t> ints;
            std::map<std::string, std::string> octs;
            assert(decodeDerDict(stateBuf, cfgNone.structureOutputSize, ints, &octs));
            assert(ints.size() == 7 && octs.size() == 2 && octs["uuuid"] == hex(uuid, 16));

            // 0x8000-byte OOL descriptor (spans 8 x 4 KiB pages on muyu): prepare/complete balanced and wireCount == 0.
            IOMemoryDescriptor cfgDesc;
            assert(cfgDesc.length == 0x8000);
            IOExternalMethodArguments cfgD{&devBag, 1, nullptr, 0, nullptr, 0, &cfgDesc, 0};
            assert(secd->externalMethod(31, &cfgD) == kIOReturnSuccess && cfgD.structureOutputDescriptorSize == 127);
            assert(cfgDesc.prepared == 1 && cfgDesc.completed == 1 && cfgDesc.wireCount == 0);
            std::map<std::string, int64_t> dInts;
            std::map<std::string, std::string> dOcts;
            assert(decodeDerDict(cfgDesc.bytes, cfgD.structureOutputDescriptorSize, dInts, &dOcts));
            assert(dInts.size() == 7 && dOcts["guuid"] == kExpectedGuuid && dOcts["uuuid"] == hex(uuid, 16));

            // prepare() failure and short writeBytes() return kIOReturnVMError without leaking a wire.
            IOMemoryDescriptor prepFail;
            prepFail.prepareResult = kIOReturnVMError;
            IOExternalMethodArguments cfgPF{&devBag, 1, nullptr, 0, nullptr, 0, &prepFail, 0};
            assert(secd->externalMethod(31, &cfgPF) == kIOReturnVMError);
            assert(prepFail.prepared == 0 && prepFail.completed == 0 && prepFail.wireCount == 0);
            assert(cfgPF.structureOutputDescriptorSize == 0);

            IOMemoryDescriptor shortWr;
            shortWr.maxWrite = 16;
            IOExternalMethodArguments cfgSW{&devBag, 1, nullptr, 0, nullptr, 0, &shortWr, 0};
            assert(secd->externalMethod(31, &cfgSW) == kIOReturnVMError);
            assert(shortWr.prepared == 1 && shortWr.completed == 1 && shortWr.wireCount == 0);
            assert(cfgSW.structureOutputDescriptorSize == 0);

            // Short descriptor returns kIOReturnNoSpace before prepare().
            IOMemoryDescriptor tinyDesc;
            tinyDesc.length = 32;
            IOExternalMethodArguments cfgTiny{&devBag, 1, nullptr, 0, nullptr, 0, &tinyDesc, 0};
            assert(secd->externalMethod(31, &cfgTiny) == kIOReturnNoSpace);
            assert(tinyDesc.prepared == 0 && tinyDesc.completed == 0 && tinyDesc.wireCount == 0);

            // Negative handle checks on sel 31.
            for (uint64_t missingBag : {static_cast<uint64_t>(static_cast<int64_t>(-4)),
                                        static_cast<uint64_t>(static_cast<int64_t>(-5)),
                                        static_cast<uint64_t>(static_cast<int64_t>(-7)),
                                        static_cast<uint64_t>(static_cast<int64_t>(-501)),
                                        static_cast<uint64_t>(static_cast<uint32_t>(-501))}) {
                IOExternalMethodArguments nf{&missingBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
                assert(secd->externalMethod(31, &nf) == kIOReturnNotFound);
            }
            for (uint64_t badHandle : {static_cast<uint64_t>(static_cast<int64_t>(-2)),
                                       static_cast<uint64_t>(static_cast<int64_t>(-1)),
                                       uint64_t(1),
                                       0x00000001fffffffaULL,
                                       0x12345678fffffffaULL,
                                       0xffffffff00000000ULL}) {
                IOExternalMethodArguments bh{&badHandle, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
                assert(secd->externalMethod(31, &bh) == kAksError);
            }

            // Parameter errors and small in-band output buffer on sel 31.
            uint64_t twoIn[2] = {0, 0}, outScalar = 0;
            IOExternalMethodArguments cfgTwo{twoIn, 2, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(31, &cfgTwo) == kIOReturnBadArgument);
            IOExternalMethodArguments cfgNull{nullptr, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(31, &cfgNull) == kIOReturnBadArgument);
            IOExternalMethodArguments cfgOutSc{&devBag, 1, &outScalar, 1, stateBuf, sizeof(stateBuf)};
            assert(secd->externalMethod(31, &cfgOutSc) == kIOReturnBadArgument);
            IOExternalMethodArguments cfgSmall{&devBag, 1, nullptr, 0, stateBuf, 32};
            assert(secd->externalMethod(31, &cfgSmall) == kIOReturnNoSpace);
        }
    }

    // Round-trip boundary lengths (1, 33, 256) and reject user bags & unsupported selectors for root secd.
    uint8_t large[257]{}, wrapped[300]{}, recovered[300]{};
    for (size_t n : {size_t(1), size_t(33), size_t(256)}) {
        for (size_t i = 0; i < n; ++i)
            large[i] = static_cast<uint8_t>(i * 5 + 1);
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, large, static_cast<uint32_t>(n)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == n + 8);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, recovered, sizeof(recovered), nullptr, 0, wrapped, w.structureOutputSize};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == n);
        assert(std::memcmp(recovered, large, n) == 0);
    }
    // AKSHandle.systemKeychain (-6, both 64-bit sign-extended and 32-bit zero-extended) aliases the system bag
    // for wrap/unwrap (securityd_system System.keychain), bagUuid, lockState, and cacheFlow; getSystem/generation stay rejected.
    for (uint64_t skBag : {static_cast<uint64_t>(static_cast<int64_t>(-6)),
                           static_cast<uint64_t>(static_cast<uint32_t>(-6))}) {
        uint64_t skWrap[2] = {skBag, 7}, skOut = 0, skLock = 0, skSys = 0, skGen = 0;
        uint8_t skBlob[64]{}, skBack[64]{}, skUuid[16]{};
        IOExternalMethodArguments wSk{skWrap, 2, &skOut, 1, skBlob, sizeof(skBlob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &wSk) == kIOReturnSuccess && wSk.structureOutputSize == 48 && skOut == 7);
        assert(std::memcmp(skBlob, blob, 48) == 0 && hex(skBlob, 48) == kExpectedBlob);

        IOExternalMethodArguments uSk{skWrap, 2, nullptr, 0, skBack, sizeof(skBack), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &uSk) == kIOReturnSuccess && uSk.structureOutputSize == 40);
        assert(std::memcmp(skBack, plain40, 40) == 0);

        IOExternalMethodArguments u0FromSk{wrapIn, 2, nullptr, 0, skBack, sizeof(skBack), nullptr, 0, skBlob, 48};
        assert(secd->externalMethod(11, &u0FromSk) == kIOReturnSuccess && u0FromSk.structureOutputSize == 40);
        assert(std::memcmp(skBack, plain40, 40) == 0);

        skBlob[47] ^= 1;
        IOExternalMethodArguments uBad{skWrap, 2, nullptr, 0, skBack, sizeof(skBack), nullptr, 0, skBlob, 48};
        assert(secd->externalMethod(11, &uBad) == kAksError);

        IOExternalMethodArguments idSk{&skBag, 1, nullptr, 0, skUuid, sizeof(skUuid)};
        assert(secd->externalMethod(23, &idSk) == kIOReturnSuccess && hex(skUuid, 16) == kExpectedUuid);

        IOExternalMethodArguments cfSk{&skBag, 1};
        assert(secd->externalMethod(160, &cfSk) == kIOReturnSuccess);

        IOExternalMethodArguments lkSk{&skBag, 1, &skLock, 1};
        assert(secd->externalMethod(7, &lkSk) == kIOReturnSuccess && skLock == kUnlockedSinceBoot);

        IOExternalMethodArguments sysSk{&skBag, 1, &skSys, 1};
        assert(secd->externalMethod(14, &sysSk) == kAksError);
        IOExternalMethodArguments genSk{skWrap, 2, &skGen, 1};
        assert(secd->externalMethod(40, &genSk) == kAksError);
    }
    for (uint64_t badBag : {static_cast<uint64_t>(static_cast<int64_t>(-2)),
                            static_cast<uint64_t>(static_cast<int64_t>(-4)),
                            static_cast<uint64_t>(static_cast<int64_t>(-5)),
                            static_cast<uint64_t>(static_cast<int64_t>(-7)),
                            static_cast<uint64_t>(static_cast<int64_t>(-501)),
                            uint64_t(1),
                            uint64_t(0x00000001fffffffaULL),
                            uint64_t(0x12345678fffffffaULL),
                            uint64_t(0xffffffff00000000ULL)}) {
        uint64_t userWrap[2] = {badBag, 7}, genOut = 0, sysOut2 = 0, lockOut2 = 0;
        IOExternalMethodArguments w{userWrap, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
        IOExternalMethodArguments u{userWrap, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kAksError);
        IOExternalMethodArguments idArgs{&userWrap[0], 1, nullptr, 0, back, 16};
        assert(secd->externalMethod(23, &idArgs) == kAksError);
        IOExternalMethodArguments genArgs{userWrap, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kAksError);
        IOExternalMethodArguments sysArgs{&userWrap[0], 1, &sysOut2, 1};
        assert(secd->externalMethod(14, &sysArgs) == kAksError);
        IOExternalMethodArguments cfArgs{&userWrap[0], 1};
        assert(secd->externalMethod(160, &cfArgs) == kAksError);
        IOExternalMethodArguments lkArgs{&userWrap[0], 1, &lockOut2, 1};
        assert(secd->externalMethod(7, &lkArgs) == kAksError);
    }
    for (uint32_t sel : {1u, 16u, 18u, 36u, 73u, 1000u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksError);
    }
    // Opt-in AppleKeyStoreState selectors fail closed when aks-keybag=0 / aks-refkey=0 / sep=0.
    for (uint32_t sel : {15u, 34u, 42u, 43u, 74u, 76u, 78u, 84u, 85u, 88u, 94u, 105u, 107u, 139u, 142u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksUnsupported);
    }
    {
        IOExternalMethodArguments peer{};
        assert(secd->externalMethod(57u, &peer) == kIOReturnNotReady);
    }

    // 4. Per-user session secd (UID 501 & UID 502): deterministic single bag per UID, class & UID isolation.
    IOUserClient *secd501 = openAs(service, userSecd, 501);
    IOUserClient *secd502 = openAs(service, userSecd, 502);
    const uint64_t hSession = static_cast<uint64_t>(static_cast<int64_t>(-2));
    const uint64_t h501 = static_cast<uint64_t>(static_cast<int64_t>(-501));
    const uint64_t h502 = static_cast<uint64_t>(static_cast<int64_t>(-502));
    uint8_t uuid501a[16]{}, uuid501b[16]{}, uuid502[16]{}, wrapped501[64]{}, wrapped501c6[64]{};
    {
        IOUserClient *aksdUsers = openAs(service, applekeystored, 0);
        uint64_t unregisteredWrap[2] = {h501, 7};
        IOExternalMethodArguments preWrap{unregisteredWrap, 2, &wrapOut, 1, wrapped501, sizeof(wrapped501), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &preWrap) == kAksError);

        // Register both user bags through the keybag management client.  A
        // registered bag starts locked, so the session handle must still be
        // rejected for crypto until the explicit unlock handshake completes.
        uint64_t staging = 0;
        IOExternalMethodArguments create501{nullptr, 0, &staging, 1};
        assert(aksdUsers->externalMethod(2, &create501) == kIOReturnSuccess && staging == 1);
        IOExternalMethodArguments lockStaging{&staging, 1, nullptr, 0};
        assert(aksdUsers->externalMethod(13, &lockStaging) == kIOReturnSuccess);
        uint64_t set501[2] = {staging, 501};
        IOExternalMethodArguments bind501{set501, 2, nullptr, 0};
        assert(aksdUsers->externalMethod(5, &bind501) == kIOReturnSuccess);
        uint64_t lockedIn[2] = {hSession, 7};
        IOExternalMethodArguments lockedWrap{lockedIn, 2, &wrapOut, 1, wrapped501, sizeof(wrapped501), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &lockedWrap) == kAksError);
        IOExternalMethodArguments unlock501{&h501, 1, nullptr, 0};
        assert(aksdUsers->externalMethod(12, &unlock501) == kIOReturnSuccess);

        assert(aksdUsers->externalMethod(2, &create501) == kIOReturnSuccess && staging == 1);
        uint64_t set502[2] = {staging, 502};
        IOExternalMethodArguments bind502{set502, 2, nullptr, 0};
        assert(aksdUsers->externalMethod(5, &bind502) == kIOReturnSuccess);

        IOExternalMethodArguments a{&hSession, 1, nullptr, 0, uuid501a, sizeof(uuid501a)};
        IOExternalMethodArguments b{&h501, 1, nullptr, 0, uuid501b, sizeof(uuid501b)};
        IOExternalMethodArguments c{&h502, 1, nullptr, 0, uuid502, sizeof(uuid502)};
        assert(secd501->externalMethod(23, &a) == kIOReturnSuccess);
        assert(secd501->externalMethod(23, &b) == kIOReturnSuccess);
        assert(secd502->externalMethod(23, &c) == kIOReturnSuccess);
        assert(std::memcmp(uuid501a, uuid501b, 16) == 0);
        assert(std::memcmp(uuid501a, uuid502, 16) != 0);
        assert(hex(uuid501a, 16) != kExpectedUuid);

        // Wrap via -2 (class 7 and class 6), unwrap via -501; reject cross-class and cross-UID unwrap.
        uint64_t wIn7[2] = {hSession, 7}, wIn6[2] = {hSession, 6}, uIn501[2] = {h501, 7}, uIn502[2] = {h502, 7};
        IOExternalMethodArguments w7{wIn7, 2, &wrapOut, 1, wrapped501, sizeof(wrapped501), nullptr, 0, plain40, 40};
        IOExternalMethodArguments w6{wIn6, 2, &wrapOut, 1, wrapped501c6, sizeof(wrapped501c6), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w7) == kIOReturnSuccess && w7.structureOutputSize == 48 && wrapOut == 7);
        assert(secd501->externalMethod(10, &w6) == kIOReturnSuccess && w6.structureOutputSize == 48 && wrapOut == 6);
        assert(std::memcmp(wrapped501, wrapped501c6, 48) != 0);
        assert(std::memcmp(wrapped501, blob, 48) != 0);

        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        IOExternalMethodArguments wrongClass{wIn6, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &wrongClass) == kAksError);
        IOExternalMethodArguments crossUid{uIn502, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd502->externalMethod(11, &crossUid) == kAksError);
        // UID 501 cannot access UID 502's handle; device state returns kIOReturnNotFound.
        IOExternalMethodArguments badOther{&h502, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(17, &badOther) == kIOReturnNotFound);
        assert(secd501->externalMethod(35, &badOther) == kIOReturnNotFound);

        // UID 501 device state reports signed negative bh = -501 and sls = 0.
        IOExternalMethodArguments ownState{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(35, &ownState) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, ownState.structureOutputSize, decoded));
        assert(decoded["sls"] == 0 && decoded["bh"] == -501);

        // aks_get_system(-3) and aks_get_system(501) return sign-extended -501 for UID 501 secd.
        uint64_t outH = 0, reqSelf = 501, reqOther = 502;
        IOExternalMethodArguments gs1{&devBag, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs1) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs2{&reqSelf, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs2) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs3{&reqOther, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs3) == kIOReturnNotFound);

        // Leave the stand-in clean for the subsequent first-boot lifecycle
        // tests.  Unloading removes the registrations created for this
        // session-isolation exercise.
        IOExternalMethodArguments unload501{&h501, 1};
        IOExternalMethodArguments unload502{&h502, 1};
        assert(aksdUsers->externalMethod(4, &unload501) == kIOReturnSuccess);
        assert(aksdUsers->externalMethod(4, &unload502) == kIOReturnSuccess);
    }

    // 5. applekeystored (root UID 0 + domain.select + config.set.user_uuid -> kCapState | kCapBags):
    //    first-boot create/save/set_system/unload lifecycle, lock/unlock gating, and no wrap/unwrap privilege.
    IOUserClient *aksd = openAs(service, applekeystored, 0);
    uint8_t userKbBlob[32]{};
    size_t userKbLen = 0;
    {
        // applekeystored cannot wrap or unwrap keys.
        uint64_t wIn[2] = {h501, 7};
        IOExternalMethodArguments w{wIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, 40};
        assert(aksd->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(aksd->externalMethod(11, &u) == kIOReturnNotPermitted);

        // Before registration, aks_get_system(501) and device_state(-501) return NotFound.
        uint64_t req501 = 501, outH = 0;
        IOExternalMethodArguments gs{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gs) == kIOReturnNotFound);
        IOExternalMethodArguments ds0{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd->externalMethod(35, &ds0) == kIOReturnNotFound);

        // Create -> save (before set_system, unbound) -> set_system(1, 501) -> unload(1).
        uint64_t createIn[6] = {1, 0, 0, 0, 0, 0}, stagedH = 0;
        IOExternalMethodArguments cr{createIn, 6, &stagedH, 1};
        assert(aksd->externalMethod(2, &cr) == kIOReturnSuccess && stagedH == 1);

        IOExternalMethodArguments sv{&stagedH, 1, nullptr, 0, userKbBlob, sizeof(userKbBlob)};
        assert(aksd->externalMethod(3, &sv) == kIOReturnSuccess && sv.structureOutputSize == kUserBlobBytes);
        userKbLen = sv.structureOutputSize;

        uint64_t setIn[4] = {stagedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd->externalMethod(5, &ss) == kIOReturnSuccess);

        IOExternalMethodArguments gsAfter{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // Unloading staging handle 1 clears staging without unregistering -501.
        IOExternalMethodArguments unl{&stagedH, 1};
        assert(aksd->externalMethod(4, &unl) == kIOReturnSuccess);
        assert(aksd->externalMethod(4, &unl) == kAksError);
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // kSelSetSystem (5) accepts kSystemKeychainHandle (-6, sign/zero-ext) as system target on active staging handle,
        // and rejects invalid handles / staging handles / inactive staging / non-kCapBags callers.
        {
            uint64_t skIn[2] = {1, static_cast<uint64_t>(static_cast<int64_t>(-6))};
            IOExternalMethodArguments ssInactive{skIn, 2};
            assert(aksd->externalMethod(5, &ssInactive) == kAksError);

            uint64_t skH = 0;
            IOExternalMethodArguments crSk{createIn, 6, &skH, 1};
            assert(aksd->externalMethod(2, &crSk) == kIOReturnSuccess && skH == 1);
            for (uint64_t skTarget : {static_cast<uint64_t>(static_cast<int64_t>(-6)),
                                      static_cast<uint64_t>(static_cast<uint32_t>(-6))}) {
                uint64_t okIn[2] = {skH, skTarget};
                IOExternalMethodArguments ssOk{okIn, 2};
                assert(aksd->externalMethod(5, &ssOk) == kIOReturnSuccess);
            }
            uint64_t badStage[2] = {static_cast<uint64_t>(static_cast<int64_t>(-6)), 0};
            IOExternalMethodArguments ssBadStage{badStage, 2};
            assert(aksd->externalMethod(5, &ssBadStage) == kAksError);
            for (uint64_t badTarget : {static_cast<uint64_t>(static_cast<int64_t>(-2)),
                                       static_cast<uint64_t>(static_cast<int64_t>(-4)),
                                       static_cast<uint64_t>(static_cast<int64_t>(-5)),
                                       static_cast<uint64_t>(static_cast<int64_t>(-7)),
                                       uint64_t(0x00000001fffffffaULL)}) {
                uint64_t badIn[2] = {skH, badTarget};
                IOExternalMethodArguments ssBad{badIn, 2};
                assert(aksd->externalMethod(5, &ssBad) == kAksError);
            }
            IOExternalMethodArguments secdDeny{skIn, 2};
            assert(secd->externalMethod(5, &secdDeny) == kIOReturnNotPermitted);
            IOExternalMethodArguments unlSk{&skH, 1};
            assert(aksd->externalMethod(4, &unlSk) == kIOReturnSuccess);
        }

        // Locking -501 gates secd501 wrap/unwrap; unlocking restores it.
        IOExternalMethodArguments lk{&h501, 1};
        assert(aksd->externalMethod(13, &lk) == kIOReturnSuccess);
        uint64_t lockSt = 0;
        IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kLockedState);
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments blocked{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &blocked) == kAksError);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd->externalMethod(12, &ulk) == kIOReturnSuccess);
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kUnlockedSinceBoot);
        assert(secd501->externalMethod(11, &blocked) == kIOReturnSuccess && std::memcmp(back, plain40, 40) == 0);

        // No kMaxUserBags=16 cap: register 25 distinct UIDs (501..525) cleanly.
        for (uint32_t uid = 502; uid <= 525; ++uid) {
            uint64_t h = 0;
            IOExternalMethodArguments c{createIn, 6, &h, 1};
            assert(aksd->externalMethod(2, &c) == kIOReturnSuccess && h == 1);
            uint64_t si[4] = {h, uid, 0, 0};
            IOExternalMethodArguments s{si, 4};
            assert(aksd->externalMethod(5, &s) == kIOReturnSuccess);
            IOExternalMethodArguments u1{&h, 1};
            assert(aksd->externalMethod(4, &u1) == kIOReturnSuccess);
            uint64_t req = uid, got = 0;
            IOExternalMethodArguments g{&req, 1, &got, 1};
            assert(aksd->externalMethod(14, &g) == kIOReturnSuccess && static_cast<int64_t>(got) == -static_cast<int64_t>(uid));
        }

        // Concurrent queries across threads under IOLock (verified by ASan/UBSan).
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&]() {
                for (int iter = 0; iter < 50; ++iter) {
                    uint64_t uIn[2] = {h501, 7};
                    uint8_t outBuf[64]{};
                    IOExternalMethodArguments uReq{uIn, 2, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0, wrapped501, 48};
                    assert(secd501->externalMethod(11, &uReq) == kIOReturnSuccess);
                    assert(std::memcmp(outBuf, plain40, 40) == 0);
                }
            });
        }
        for (auto &th : workers)
            th.join();
    }

    secd->release();
    secd501->release();
    secd502->release();
    aksd->release();
    // 7. Strict ASN.1 DER SEQUENCE validation (reject malformed/non-canonical/truncated/indefinite payloads)
    // and multi-byte 0x82 length encoding in DerWriter.
    {
        const uint8_t validSeq[] = {0x30, 0x06, 0x0c, 0x01, 'a', 0x02, 0x01, 0x2a};
        assert(validateDerSequence(validSeq, sizeof(validSeq)));
        const uint8_t emptySeq[] = {0x30, 0x00};
        assert(validateDerSequence(emptySeq, sizeof(emptySeq)));
        const uint8_t wrongTag[] = {0x31, 0x00};
        assert(!validateDerSequence(wrongTag, sizeof(wrongTag)));
        const uint8_t trailingByte[] = {0x30, 0x02, 0x02, 0x00, 0x00};
        assert(!validateDerSequence(trailingByte, sizeof(trailingByte)));
        const uint8_t truncated[] = {0x30, 0x05, 0x02, 0x01, 0x01};
        assert(!validateDerSequence(truncated, sizeof(truncated)));
        const uint8_t nonMinimalLen[] = {0x30, 0x81, 0x03, 0x02, 0x01, 0x01};
        assert(!validateDerSequence(nonMinimalLen, sizeof(nonMinimalLen)));
        const uint8_t leadingZeroLen[] = {0x30, 0x82, 0x00, 0x80, 0x02, 0x01, 0x01};
        assert(!validateDerSequence(leadingZeroLen, sizeof(leadingZeroLen)));
        const uint8_t indefiniteLen[] = {0x30, 0x80, 0x00, 0x00};
        assert(!validateDerSequence(indefiniteLen, sizeof(indefiniteLen)));
        const uint8_t nestedTruncated[] = {0x30, 0x04, 0x30, 0x05, 0x02, 0x01};
        assert(!validateDerSequence(nestedTruncated, sizeof(nestedTruncated)));
        // Excessive nesting beyond kDerMaxDepth must be rejected.
        std::vector<uint8_t> deep((kDerMaxDepth + 2) * 2);
        for (size_t i = 0; i < kDerMaxDepth + 2; ++i) {
            deep[i * 2] = 0x30;
            deep[i * 2 + 1] = static_cast<uint8_t>((kDerMaxDepth + 1 - i) * 2);
        }
        assert(!validateDerSequence(deep.data(), deep.size()));
        // 0x82 multi-byte length encoding round-trip (payload = 300 bytes).
        uint8_t big[304];
        DerWriter w{big, sizeof(big)};
        w.put(0x30);
        w.len(300);
        w.put(0x04);
        w.len(296);
        for (size_t i = 0; i < 296; ++i)
            w.put(0x5a);
        assert(w.ok && w.n == sizeof(big));
        assert(validateDerSequence(big, w.n));
    }

    destroyService(service);

    // 6. Simulated reboot: fresh AppleKeyStore instance; applekeystored loads saved user.kb blob (via descriptor),
    //    calls set_system + unlock, and secd501 unwraps the pre-reboot blob bit-for-bit.
    auto *rebooted = new AppleKeyStore;
    assert(rebooted->start(nullptr));
    IOUserClient *aksd2 = openAs(rebooted, applekeystored, 0);
    IOUserClient *secd501r = openAs(rebooted, userSecd, 501);
    {
        // Reject tampered user.kb blob and wrong-device user.kb blob.
        userKbBlob[userKbLen - 1] ^= 1;
        uint64_t badH = 0;
        IOExternalMethodArguments badLoad{nullptr, 0, &badH, 1, nullptr, 0, nullptr, 0, userKbBlob, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        userKbBlob[userKbLen - 1] ^= 1;

        gChosenChipId.data[0] ^= 1;
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        gChosenChipId.data[0] ^= 1;

        // Load valid user.kb via structureInputDescriptor -> set_system(1, 501) -> starts locked -> unlock(-501).
        IOMemoryDescriptor inDesc;
        std::memcpy(inDesc.bytes, userKbBlob, userKbLen);
        inDesc.length = userKbLen;
        uint64_t loadedH = 0;
        IOExternalMethodArguments loadArgs{nullptr, 0, &loadedH, 1, nullptr, 0, nullptr, 0, nullptr, 0, &inDesc, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &loadArgs) == kIOReturnSuccess && loadedH == 1);
        assert(inDesc.prepared == 1 && inDesc.completed == 1 && inDesc.wireCount == 0);

        uint64_t setIn[4] = {loadedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd2->externalMethod(5, &ss) == kIOReturnSuccess);

        // Save bound blob for 501 and verify it cannot be bound to 502.
        uint8_t boundBlob[32]{};
        IOExternalMethodArguments sv501{&h501, 1, nullptr, 0, boundBlob, sizeof(boundBlob)};
        assert(aksd2->externalMethod(3, &sv501) == kIOReturnSuccess && sv501.structureOutputSize == kUserBlobBytes);

        // After load + set_system, bag starts locked until unlock_bag is called.
        IOExternalMethodArguments dsLocked{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd2->externalMethod(35, &dsLocked) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, dsLocked.structureOutputSize, decoded));
        assert(decoded["sls"] == 1 && decoded["bh"] == -501);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd2->externalMethod(12, &ulk) == kIOReturnSuccess);
        IOExternalMethodArguments unl{&loadedH, 1};
        assert(aksd2->externalMethod(4, &unl) == kIOReturnSuccess);

        // Pre-reboot secd501 blob unwraps cleanly after reboot!
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501r->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        // A UID-501-bound blob cannot be bound to UID 502 via set_system.
        uint64_t h2 = 0;
        IOExternalMethodArguments l2{nullptr, 0, &h2, 1, nullptr, 0, nullptr, 0, boundBlob, kUserBlobBytes};
        assert(aksd2->externalMethod(6, &l2) == kIOReturnSuccess && h2 == 1);
        uint64_t crossSet[4] = {h2, 502, 0, 0};
        IOExternalMethodArguments cs{crossSet, 4};
        assert(aksd2->externalMethod(5, &cs) == kAksError);
    }

    secd501r->release();
    aksd2->release();
    destroyService(rebooted);

    // 7. stop() while a UserClient is active must not tear down fStore underneath it,
    //    must reject newUserClient() calls, and must tear down once the client closes.
    auto *guarded = new AppleKeyStore;
    assert(guarded->start(nullptr));
    IOUserClient *active = openAs(guarded, systemSecd, 0);
    guarded->stop(nullptr);
    IOUserClient *rejected = reinterpret_cast<IOUserClient *>(1);
    assert(guarded->newUserClient(&systemSecd, &systemSecd, 0, nullptr, &rejected) == kIOReturnNotReady && !rejected);
    {
        uint64_t bag = 0, outScalar = 0;
        IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
        assert(active->externalMethod(7, &lockArgs) == kIOReturnSuccess && outScalar == 4);
    }
    assert(active->clientClose() == kIOReturnSuccess && active->terminated);
    active->release();
    guarded->free();
    guarded->release();

    // 8. Concurrent externalMethod() vs stop() and clientClose() stress test (no IOLock/fStore UAF or TOCTOU).
    for (int iter = 0; iter < 50; ++iter) {
        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));
        IOUserClient *c = openAs(svc, systemSecd, 0);
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        for (int w = 0; w < 3; ++w) {
            workers.emplace_back([&] {
                while (!go.load(std::memory_order_acquire))
                    std::this_thread::yield();
                for (int k = 0; k < 200; ++k) {
                    uint64_t bag = 0, outScalar = 0;
                    IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
                    IOReturn rc = c->externalMethod(7, &lockArgs);
                    assert(rc == kIOReturnSuccess || rc == kIOReturnNotReady || rc == kAksError);
                }
            });
        }
        std::thread closer([&] {
            while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
            svc->stop(nullptr);
            assert(c->clientClose() == kIOReturnSuccess);
            // Post-close calls must return kIOReturnNotReady cleanly.
            uint64_t bag = 0, outScalar = 0;
            IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
            assert(c->externalMethod(7, &lockArgs) == kIOReturnNotReady);
        });
        go.store(true, std::memory_order_release);
        for (auto &t : workers)
            t.join();
        closer.join();
        c->release();
        svc->free();
        svc->release();
    }

    // 9. macOS Lock Screen soft screen-lock (sel 8, sel 32, sel 9).
    {
        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));
        IOUserClient *ca = openAs(svc, coreauthd, 0);
        uint64_t bag0 = 0, bagNeg6 = static_cast<uint64_t>(static_cast<int64_t>(-6));
        uint64_t bag501 = static_cast<uint64_t>(static_cast<int64_t>(-501));

        // Per-user bag handle returns kIOReturnNotFound on sel 8 / sel 32.
        IOExternalMethodArguments lock501{&bag501, 1, nullptr, 0};
        assert(ca->externalMethod(8u, &lock501) == kIOReturnNotFound);
        assert(ca->externalMethod(32u, &lock501) == kIOReturnNotFound);

        // Lock system handle -> empty-passcode sel 9 returns kIOReturnNotPermitted (0xe00002e2).
        IOExternalMethodArguments lock0{&bag0, 1, nullptr, 0};
        assert(ca->externalMethod(8u, &lock0) == kIOReturnSuccess);
        IOExternalMethodArguments unlockEmpty{};
        assert(ca->externalMethod(9u, &unlockEmpty) == kIOReturnNotPermitted);

        // Non-empty passcode clears soft lock latch -> subsequent empty sel 9 succeeds.
        const char pass[] = "pass1234";
        IOExternalMethodArguments unlockPass{nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, pass, 8};
        assert(ca->externalMethod(9u, &unlockPass) == kIOReturnSuccess);
        assert(ca->externalMethod(9u, &unlockEmpty) == kIOReturnSuccess);

        // sel 32 on -6 also latches soft screen-lock.
        IOExternalMethodArguments lockNow6{&bagNeg6, 1, nullptr, 0};
        assert(ca->externalMethod(32u, &lockNow6) == kIOReturnSuccess);
        assert(ca->externalMethod(9u, &unlockEmpty) == kIOReturnNotPermitted);
        uint64_t unlockScalars[3] = {0, 0x1000, 4};
        IOExternalMethodArguments unlockSc{unlockScalars, 3, nullptr, 0};
        assert(ca->externalMethod(9u, &unlockSc) == kIOReturnSuccess);
        assert(ca->externalMethod(9u, &unlockEmpty) == kIOReturnSuccess);

        // Disabling aks-screen-lock makes sel 8/32 return kAksUnsupported.
        gHostAks.softScreenLock = 0;
        assert(ca->externalMethod(8u, &lock0) == kAksUnsupported);
        gHostAks.softScreenLock = 1;

        ca->release();
        destroyService(svc);
    }

    // 10. AppleKeyStoreState (aks-keybag=1): real native_aks_keybag_load_slots(), Argon2id sel 15,
    //     sel 42 verify + backoff (0xe007c008), RFC 3394 'UXKW' wrap/unwrap + legacy compat, sel 84/74/76/78/85/142.
    {
        static uint8_t sDiskSlots[2][4096]{};
        std::memset(sDiskSlots, 0, sizeof(sDiskSlots));
        gHostAks.keybagEnabled = 1;
        gHostAks.passcodeReset = 0;
        gHostAks.nowSeconds = 5000;
        gHostAks.writeSlotFn = [](uint32_t idx, const uint8_t data[4096]) -> bool {
            if (idx > 1u) return false;
            std::memcpy(sDiskSlots[idx], data, 4096u);
            return true;
        };
        gHostAks.copyinFn = [](uint64_t uaddr, void *dst, size_t len) -> int {
            if (!uaddr || !dst) return 14;
            std::memcpy(dst, reinterpret_cast<const void *>(static_cast<uintptr_t>(uaddr)), len);
            return 0;
        };

        assert(native_aks_keybag_load_slots(sDiskSlots[0], sDiskSlots[1]) == 0);
        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));

        // When aks-keybag=1, loginwindow & laRemote gain narrow least-privilege caps.
        IOUserClient *lwClient = openAs(svc, loginwindow, 0);
        IOUserClient *laClient = openAs(svc, laRemote, 501);
        IOUserClient *secdKb = openAs(svc, systemSecd, 0);

        // loginwindow cannot wrap keys, laRemote cannot wrap keys or lock screen.
        uint64_t wTest[2] = {0, 6}, wOut = 0;
        uint8_t kIn[32]{1, 2, 3}, kOut[128]{};
        IOExternalMethodArguments denyW{wTest, 2, &wOut, 1, kOut, sizeof(kOut), nullptr, 0, kIn, sizeof(kIn)};
        assert(lwClient->externalMethod(10u, &denyW) == kIOReturnNotPermitted);
        assert(laClient->externalMethod(10u, &denyW) == kIOReturnNotPermitted);
        uint64_t b0 = 0;
        IOExternalMethodArguments denyLock{&b0, 1, nullptr, 0};
        assert(laClient->externalMethod(8u, &denyLock) == kIOReturnNotPermitted);

        // Set passcode via sel 15 (uses Argon2id v1.3 under the hood).
        const char *pw = "muyu-2026!";
        uint64_t chgIn[12]{};
        chgIn[0] = 0;
        chgIn[5] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pw));
        chgIn[6] = std::strlen(pw);
        uint64_t chgOut = 99;
        IOExternalMethodArguments chgArgs{chgIn, 12, &chgOut, 1};
        assert(secdKb->externalMethod(15u, &chgArgs) == kIOReturnSuccess && chgOut == 0);

        // Verify RFC 3394 'UXKW' wrapping + legacy kExpectedBlob unwrap compatibility!
        uint8_t kwBlob[128]{}, kwBack[64]{};
        uint64_t classA[2] = {0, 6};
        IOExternalMethodArguments wA{classA, 2, &wOut, 1, kwBlob, sizeof(kwBlob), nullptr, 0, plain40, 40};
        assert(secdKb->externalMethod(10u, &wA) == kIOReturnSuccess);
        assert(unixnu::aks_keybag::KeybagEngine::isKeybagBlob(kwBlob, wA.structureOutputSize));
        IOExternalMethodArguments uA{classA, 2, nullptr, 0, kwBack, sizeof(kwBack), nullptr, 0, kwBlob, wA.structureOutputSize};
        assert(secdKb->externalMethod(11u, &uA) == kIOReturnSuccess && uA.structureOutputSize == 40);
        assert(std::memcmp(kwBack, plain40, 40) == 0);

        // Legacy SHA-256 wrapped blob MUST still unwrap cleanly in keybag mode.
        IOExternalMethodArguments uLeg{wrapIn, 2, nullptr, 0, kwBack, sizeof(kwBack), nullptr, 0, blob, 48};
        assert(secdKb->externalMethod(11u, &uLeg) == kIOReturnSuccess && uLeg.structureOutputSize == 40);
        assert(std::memcmp(kwBack, plain40, 40) == 0);

        // Lock via loginwindow sel 8 -> class A unwrap returns kIOReturnNotPermitted (0xe00002e2).
        assert(lwClient->externalMethod(8u, &denyLock) == kIOReturnSuccess);
        assert(secdKb->externalMethod(11u, &uA) == kIOReturnNotPermitted);

        // kSystemKeychainHandle (-6) in keybag mode uses RFC 3394 'UXKW', matches handle 0 lockState,
        // and cannot bypass the passcode lock when locked.
        {
            uint64_t bNeg6 = static_cast<uint64_t>(static_cast<int64_t>(-6));
            uint64_t classA6[2] = {bNeg6, 6};
            uint64_t ls0 = 0, ls6 = 0;
            IOExternalMethodArguments lsArgs0{&b0, 1, &ls0, 1};
            IOExternalMethodArguments lsArgs6{&bNeg6, 1, &ls6, 1};
            assert(secdKb->externalMethod(7u, &lsArgs0) == kIOReturnSuccess);
            assert(secdKb->externalMethod(7u, &lsArgs6) == kIOReturnSuccess && ls6 == ls0);
            IOExternalMethodArguments uA6{classA6, 2, nullptr, 0, kwBack, sizeof(kwBack), nullptr, 0, kwBlob, wA.structureOutputSize};
            assert(secdKb->externalMethod(11u, &uA6) == kIOReturnNotPermitted);
        }

        // sel 42 verify password (correct & wrong + per-user -501 returns kIOReturnNotFound).
        uint8_t packedGood[32]{};
        unixnu::aks_crypto::storeLe32(packedGood, static_cast<uint32_t>(std::strlen(pw)));
        std::memcpy(packedGood + 4, pw, std::strlen(pw));
        uint64_t vIn[5] = {0, 0, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(packedGood)),
                           static_cast<uint64_t>(4 + std::strlen(pw)), 0};
        IOExternalMethodArguments vGood{vIn, 5, nullptr, 0};
        assert(laClient->externalMethod(42u, &vGood) == kIOReturnSuccess);

        uint64_t v501[5] = {static_cast<uint64_t>(static_cast<int64_t>(-501)), 0, vIn[2], vIn[3], 0};
        IOExternalMethodArguments vUser{v501, 5, nullptr, 0};
        assert(laClient->externalMethod(42u, &vUser) == kIOReturnNotFound);

        // Unlock via sel 9 with passcode restores class A unwrap (including -6 'UXKW' cross-alias).
        IOExternalMethodArguments uPass{nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, pw, static_cast<uint32_t>(std::strlen(pw))};
        assert(lwClient->externalMethod(9u, &uPass) == kIOReturnSuccess);
        assert(secdKb->externalMethod(11u, &uA) == kIOReturnSuccess && std::memcmp(kwBack, plain40, 40) == 0);
        {
            uint64_t bNeg6 = static_cast<uint64_t>(static_cast<int64_t>(-6));
            uint64_t classA6[2] = {bNeg6, 6};
            uint8_t kwBlob6[128]{};
            uint64_t ls0 = 0, ls6 = 0;
            IOExternalMethodArguments lsArgs0{&b0, 1, &ls0, 1};
            IOExternalMethodArguments lsArgs6{&bNeg6, 1, &ls6, 1};
            assert(secdKb->externalMethod(7u, &lsArgs0) == kIOReturnSuccess);
            assert(secdKb->externalMethod(7u, &lsArgs6) == kIOReturnSuccess && ls6 == ls0);
            IOExternalMethodArguments wA6{classA6, 2, &wOut, 1, kwBlob6, sizeof(kwBlob6), nullptr, 0, plain40, 40};
            assert(secdKb->externalMethod(10u, &wA6) == kIOReturnSuccess);
            assert(unixnu::aks_keybag::KeybagEngine::isKeybagBlob(kwBlob6, wA6.structureOutputSize));
            IOExternalMethodArguments u0From6{classA, 2, nullptr, 0, kwBack, sizeof(kwBack), nullptr, 0, kwBlob6, wA6.structureOutputSize};
            assert(secdKb->externalMethod(11u, &u0From6) == kIOReturnSuccess && u0From6.structureOutputSize == 40);
            assert(std::memcmp(kwBack, plain40, 40) == 0);
            IOExternalMethodArguments u6From0{classA6, 2, nullptr, 0, kwBack, sizeof(kwBack), nullptr, 0, kwBlob, wA.structureOutputSize};
            assert(secdKb->externalMethod(11u, &u6From0) == kIOReturnSuccess && u6From0.structureOutputSize == 40);
            assert(std::memcmp(kwBack, plain40, 40) == 0);
        }

        // sel 84 (aks_fv_owners_exist / grant ownership / sidp status) + sel 74/76/78/85/142.
        uint8_t fvDer[256]{};
        uint64_t fvExistIn[4] = {17, 0, 0, 0};
        IOExternalMethodArguments fvEx{fvExistIn, 4, nullptr, 0, fvDer, sizeof(fvDer)};
        assert(secdKb->externalMethod(84u, &fvEx) == kIOReturnNotFound);

        const uint8_t ownerDoc[8] = {0x30, 0x06, 0x04, 0x04, 'M', 'U', 'Y', 'U'};
        uint64_t fvGrantIn[4] = {16, 0, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ownerDoc)), sizeof(ownerDoc)};
        IOExternalMethodArguments fvGr{fvGrantIn, 4, nullptr, 0, fvDer, sizeof(fvDer)};
        assert(secdKb->externalMethod(84u, &fvGr) == kIOReturnSuccess);
        assert(secdKb->externalMethod(84u, &fvEx) == kIOReturnSuccess && fvDer[4] == 1u);

        uint64_t fvSzIn = 0, fvSzOut = 0;
        IOExternalMethodArguments fvSz{&fvSzIn, 1, &fvSzOut, 1};
        assert(secdKb->externalMethod(78u, &fvSz) == kIOReturnSuccess && fvSzOut == 68u);

        uint8_t intStateBuf[384]{};
        IOExternalMethodArguments intSt{&b0, 1, nullptr, 0, intStateBuf, sizeof(intStateBuf)};
        assert(secdKb->externalMethod(142u, &intSt) == kIOReturnSuccess);
        std::map<std::string, int64_t> intMap;
        std::map<std::string, std::string> intOcts;
        assert(decodeDerDict(intStateBuf, intSt.structureOutputSize, intMap, &intOcts));
        assert(intMap.size() == 17 && intOcts["uuuid"] == kExpectedUuid);

        // sel 3/6 4 KiB 'UXKB' slot export & validate.
        std::vector<uint8_t> exportedSlot(4096, 0);
        IOExternalMethodArguments expSlot{&b0, 1, nullptr, 0, exportedSlot.data(), static_cast<uint32_t>(exportedSlot.size())};
        assert(secdKb->externalMethod(3u, &expSlot) == kIOReturnSuccess && expSlot.structureOutputSize == 4096u);
        uint64_t loadedSlotH = 99;
        IOExternalMethodArguments valSlot{nullptr, 0, &loadedSlotH, 1, nullptr, 0, nullptr, 0,
                                          exportedSlot.data(), static_cast<uint32_t>(exportedSlot.size())};
        assert(secdKb->externalMethod(6u, &valSlot) == kIOReturnSuccess && loadedSlotH == 0);

        // Reset keybag cleanly via passcode-reset=1.
        gHostAks.passcodeReset = 1;
        assert(native_aks_keybag_load_slots(sDiskSlots[0], sDiskSlots[1]) == 0);
        gHostAks.passcodeReset = 0;
        gHostAks.keybagEnabled = 0;

        lwClient->release();
        laClient->release();
        secdKb->release();
        destroyService(svc);
    }

    // 11. Selector 43 (aks_ref_key_*) gated by aks-refkey=1.
    {
        gHostAks.refKeyEnabled = 1;
        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));
        IOUserClient *secdRk = openAs(svc, systemSecd, 0);
        uint64_t bag0 = 0;

        auto makeOcReq = [](int64_t keyClass, uint8_t *out, size_t cap) -> size_t {
            uint8_t opRaw[16], bcRaw[16], ktRaw[16], scratch[128];
            unixnu::aks_refkey::DerBuf opBuf{opRaw, sizeof(opRaw)};
            unixnu::aks_refkey::DerBuf bcBuf{bcRaw, sizeof(bcRaw)};
            unixnu::aks_refkey::DerBuf ktBuf{ktRaw, sizeof(ktRaw)};
            unixnu::aks_refkey::writeUtf8(opBuf, "oc");
            unixnu::aks_refkey::writeInt(bcBuf, keyClass);
            unixnu::aks_refkey::writeInt(ktBuf, unixnu::aks_refkey::kKeyTypeSym);
            const unixnu::aks_refkey::DictEntrySpec entries[3] = {
                {"o", {opBuf.data, opBuf.len}},
                {"bc", {bcBuf.data, bcBuf.len}},
                {"kt", {ktBuf.data, ktBuf.len}},
            };
            unixnu::aks_refkey::DerBuf reqBuf{out, cap};
            assert(unixnu::aks_refkey::writeSortedDict(reqBuf, entries, 3, scratch, sizeof(scratch)));
            return reqBuf.len;
        };

        // {"o": "oc", "bc": 12 (akpu), "kt": 0} -> MUST reject with kIOReturnNotFound!
        uint8_t akpuReq[128];
        const size_t akpuLen = makeOcReq(12, akpuReq, sizeof(akpuReq));
        uint8_t rkOut[512]{};
        IOExternalMethodArguments rkAkpu{&bag0, 1, nullptr, 0, rkOut, sizeof(rkOut), nullptr, 0,
                                         akpuReq, static_cast<uint32_t>(akpuLen)};
        assert(secdRk->externalMethod(43u, &rkAkpu) == kIOReturnNotFound);

        // Valid symmetric ref-key creation on class 8 (AfterFirstUnlock) succeeds!
        uint8_t okReq[128];
        const size_t okLen = makeOcReq(8, okReq, sizeof(okReq));
        IOExternalMethodArguments rkOk{&bag0, 1, nullptr, 0, rkOut, sizeof(rkOut), nullptr, 0,
                                       okReq, static_cast<uint32_t>(okLen)};
        assert(secdRk->externalMethod(43u, &rkOk) == kIOReturnSuccess && rkOk.structureOutputSize > 0);

        gHostAks.refKeyEnabled = 0;
        secdRk->release();
        destroyService(svc);
    }

    // 12. MinimalAppleSEP bridge integration (sep=3): sel 42 forwarding + live sfa/sb in sel 17/35/142.
    {
        static uint32_t sSepFailed = 3, sSepBackoff = 45;
        static int32_t sLastHandle = -1;
        static uint32_t sLastIsAcm = 0;
        gHostAks.sepMode = 3;
        gHostAks.sepVerifyFn = [](int32_t handle, uint32_t, uint32_t isAcm,
                                  const uint8_t *rawIn, size_t rawLen) -> int32_t {
            sLastHandle = handle;
            sLastIsAcm = isAcm;
            return (rawIn && rawLen == 6u && std::memcmp(rawIn, "ABCDEF", 6u) == 0)
                       ? kMinimalSepStatusSuccess
                       : kMinimalSepStatusBadSecret;
        };
        gHostAks.sepQueryStateFn = [](int32_t handle, MinimalSepKeybagState *outState) -> int32_t {
            if (handle != kMinimalSepKeybagSession) return kMinimalSepStatusNotFound;
            outState->handle = handle;
            outState->configured = 1;
            outState->unlocked = 0;
            outState->failedCount = sSepFailed;
            outState->backoffSec = sSepBackoff;
            return kMinimalSepStatusSuccess;
        };

        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));
        IOUserClient *ca = openAs(svc, coreauthd, 0);

        uint64_t sepVIn[5] = {static_cast<uint64_t>(static_cast<int64_t>(-3)), 0, 0, 0, 1};
        const char goodSec[] = "ABCDEF";
        IOExternalMethodArguments vOk{sepVIn, 5, nullptr, 0, nullptr, 0, nullptr, 0, goodSec, 6};
        assert(ca->externalMethod(42u, &vOk) == kIOReturnSuccess);
        assert(sLastHandle == -3 && sLastIsAcm == 1u);

        const char badSec[] = "WRONG!";
        IOExternalMethodArguments vBad{sepVIn, 5, nullptr, 0, nullptr, 0, nullptr, 0, badSec, 6};
        assert(ca->externalMethod(42u, &vBad) == kMinimalSepStatusBadSecret);

        // sel 17, 35, and 142 reflect live MinimalAppleSEP sfa=3, sb=45.
        uint64_t b0 = 0;
        uint8_t stBuf[384]{};
        for (uint32_t sel : {17u, 35u, 142u}) {
            IOExternalMethodArguments stArgs{&b0, 1, nullptr, 0, stBuf, sizeof(stBuf)};
            assert(ca->externalMethod(sel, &stArgs) == kIOReturnSuccess);
            std::map<std::string, int64_t> m;
            std::map<std::string, std::string> o;
            assert(decodeDerDict(stBuf, stArgs.structureOutputSize, m, &o));
            assert(m["sfa"] == 3 && m["sb"] == 45);
        }

        gHostAks.sepMode = 0;
        gHostAks.sepVerifyFn = nullptr;
        gHostAks.sepQueryStateFn = nullptr;
        ca->release();
        destroyService(svc);
    }

    // 13. Selector 9 (kSelUnlockDevice) also unlocks the account per-user keybag on success (erhai be95309b),
    //     preventing 0xe00002bc in secd/ctkd/Keychain after login.
    {
        static uint8_t sLoginSlots[2][4096]{};
        std::memset(sLoginSlots, 0, sizeof(sLoginSlots));
        gHostAks.keybagEnabled = 1;
        gHostAks.passcodeReset = 0;
        gHostAks.nowSeconds = 9000;
        gHostAks.writeSlotFn = [](uint32_t idx, const uint8_t data[4096]) -> bool {
            if (idx > 1u) return false;
            std::memcpy(sLoginSlots[idx], data, 4096u);
            return true;
        };
        gHostAks.copyinFn = [](uint64_t uaddr, void *dst, size_t len) -> int {
            if (!uaddr || !dst) return 14;
            std::memcpy(dst, reinterpret_cast<const void *>(static_cast<uintptr_t>(uaddr)), len);
            return 0;
        };

        assert(native_aks_keybag_load_slots(sLoginSlots[0], sLoginSlots[1]) == 0);
        auto *svc = new AppleKeyStore;
        assert(svc->start(nullptr));
        IOUserClient *aksdLogin = openAs(svc, applekeystored, 0);
        IOUserClient *lwRoot = openAs(svc, loginwindow, 0);
        IOUserClient *lw501 = openAs(svc, loginwindow, 501);
        IOUserClient *laNoScreen = openAs(svc, laRemote, 501);
        IOUserClient *secd501L = openAs(svc, userSecd, 501);
        IOUserClient *secd502L = openAs(svc, userSecd, 502);
        IOUserClient *secdSys = openAs(svc, systemSecd, 0);

        // Configure device passcode.
        const char *pw = "login-pass-501";
        const uint32_t pwLen = static_cast<uint32_t>(std::strlen(pw));
        const char *wrongPw = "wrong-pass";
        const uint32_t wrongLen = static_cast<uint32_t>(std::strlen(wrongPw));
        uint64_t chgIn[12]{}, chgOut = 0;
        chgIn[5] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pw));
        chgIn[6] = pwLen;
        IOExternalMethodArguments chgArgs{chgIn, 12, &chgOut, 1};
        assert(secdSys->externalMethod(15u, &chgArgs) == kIOReturnSuccess);

        // Register UID 501's bag and lock it (simulating applekeystored at login).
        uint64_t createIn[6] = {1, 0, 0, 0, 0, 0}, staged = 0;
        IOExternalMethodArguments cr{createIn, 6, &staged, 1};
        assert(aksdLogin->externalMethod(2u, &cr) == kIOReturnSuccess && staged == 1);
        uint64_t set501[2] = {staged, 501};
        IOExternalMethodArguments ss{set501, 2};
        assert(aksdLogin->externalMethod(5u, &ss) == kIOReturnSuccess);
        IOExternalMethodArguments unl{&staged, 1};
        assert(aksdLogin->externalMethod(4u, &unl) == kIOReturnSuccess);

        uint64_t bag0 = 0, bagNeg3 = static_cast<uint64_t>(static_cast<int64_t>(-3));
        uint64_t userWrap[2] = {h501, 7}, wOut = 0, lockSt = 0;
        uint8_t uBlob[64]{};
        auto lockBoth = [&]() {
            IOExternalMethodArguments lkDev{&bag0, 1};
            assert(lwRoot->externalMethod(8u, &lkDev) == kIOReturnSuccess);
            IOExternalMethodArguments lk501{&h501, 1};
            assert(aksdLogin->externalMethod(13u, &lk501) == kIOReturnSuccess);
            IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
            assert(aksdLogin->externalMethod(7u, &ls) == kIOReturnSuccess && lockSt == kLockedState);
            IOExternalMethodArguments wBlocked{userWrap, 2, &wOut, 1, uBlob, sizeof(uBlob), nullptr, 0, plain40, 40};
            assert(secd501L->externalMethod(10u, &wBlocked) == kAksError);
        };
        auto assert501Unlocked = [&]() {
            IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
            assert(aksdLogin->externalMethod(7u, &ls) == kIOReturnSuccess && lockSt == kUnlockedSinceBoot);
            IOExternalMethodArguments wOk{userWrap, 2, &wOut, 1, uBlob, sizeof(uBlob), nullptr, 0, plain40, 40};
            assert(secd501L->externalMethod(10u, &wOk) == kIOReturnSuccess && wOk.structureOutputSize == 48);
        };
        auto assert501Locked = [&]() {
            IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
            assert(aksdLogin->externalMethod(7u, &ls) == kIOReturnSuccess && lockSt == kLockedState);
            IOExternalMethodArguments wBlocked{userWrap, 2, &wOut, 1, uBlob, sizeof(uBlob), nullptr, 0, plain40, 40};
            assert(secd501L->externalMethod(10u, &wBlocked) == kAksError);
        };

        // 13a. Wrong password refuses device unlock and keeps -501 locked.
        lockBoth();
        IOExternalMethodArguments badUnlock{&h501, 1, nullptr, 0, nullptr, 0, nullptr, 0, wrongPw, wrongLen};
        assert(lwRoot->externalMethod(9u, &badUnlock) == unixnu::aks_keybag::kStatusWrongPasscode);
        assert501Locked();

        // 13b. Unauthorized caller (no kCapScreenLock), cross-UID caller (UID 502), and invalid handles do NOT unlock -501.
        IOExternalMethodArguments laUnlock{&h501, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
        assert(laNoScreen->externalMethod(9u, &laUnlock) == kIOReturnSuccess);
        assert501Locked();
        lockBoth();
        IOExternalMethodArguments crossUnlock{&h501, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
        assert(secd502L->externalMethod(9u, &crossUnlock) == kIOReturnSuccess);
        assert501Locked();
        for (uint64_t badH : {static_cast<uint64_t>(static_cast<int64_t>(-2)),
                              static_cast<uint64_t>(static_cast<int64_t>(-4)),
                              static_cast<uint64_t>(static_cast<int64_t>(-7)),
                              uint64_t(0x00000001fffffe0bULL)}) {
            lockBoth();
            IOExternalMethodArguments badHandleUnlock{&badH, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
            assert(lwRoot->externalMethod(9u, &badHandleUnlock) == kIOReturnSuccess);
            assert501Locked();
        }

        // 13c. Root loginwindow with explicit -501 handle (sign-extended and 32-bit zero-extended) unlocks -501.
        for (uint64_t hTarget : {h501, static_cast<uint64_t>(static_cast<uint32_t>(-501))}) {
            lockBoth();
            IOExternalMethodArguments okUnlock{&hTarget, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
            assert(lwRoot->externalMethod(9u, &okUnlock) == kIOReturnSuccess);
            assert501Unlocked();
        }

        // 13d. UID-501 loginwindow with session handle -3 or 0 scalars unlocks -501.
        lockBoth();
        IOExternalMethodArguments okSession{&bagNeg3, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
        assert(lw501->externalMethod(9u, &okSession) == kIOReturnSuccess);
        assert501Unlocked();
        lockBoth();
        IOExternalMethodArguments okNoScalar{nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
        assert(lw501->externalMethod(9u, &okNoScalar) == kIOReturnSuccess);
        assert501Unlocked();

        // Reset keybag and verify soft screen-lock mode (aks-keybag=0, aks-screen-lock=1).
        gHostAks.passcodeReset = 1;
        assert(native_aks_keybag_load_slots(sLoginSlots[0], sLoginSlots[1]) == 0);
        gHostAks.passcodeReset = 0;
        gHostAks.keybagEnabled = 0;
        gHostAks.softScreenLock = 1;

        lockBoth();
        IOExternalMethodArguments emptySoft{&h501, 1};
        assert(secdSys->externalMethod(9u, &emptySoft) == kIOReturnNotPermitted);
        assert501Locked();
        IOExternalMethodArguments passSoft{&h501, 1, nullptr, 0, nullptr, 0, nullptr, 0, pw, pwLen};
        assert(secdSys->externalMethod(9u, &passSoft) == kIOReturnSuccess);
        assert501Unlocked();

        aksdLogin->release();
        lwRoot->release();
        lw501->release();
        laNoScreen->release();
        secd501L->release();
        secd502L->release();
        secdSys->release();
        destroyService(svc);
    }

    return 0;
}
