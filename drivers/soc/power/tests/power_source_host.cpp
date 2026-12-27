// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit test compiling MuyuPowerSource.cpp directly with minimal IOKit stubs
// to verify publishPowerSource() and markStale()/invalidatePowerSource() clear
// Amperage, InstantAmperage, TimeRemaining, AvgTimeToEmpty, and AvgTimeToFull.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

struct OSObject {
    mutable int refs = 1;
    virtual ~OSObject() = default;
    void retain() const { ++refs; }
    void release() const {
        if (--refs == 0) delete this;
    }
};

struct OSSymbol : OSObject {
    std::string s;
    explicit OSSymbol(const char *c) : s(c ? c : "") {}
    static const OSSymbol *withCString(const char *c) { return new OSSymbol(c); }
};

struct OSString : OSObject {
    std::string s;
    explicit OSString(const char *c) : s(c ? c : "") {}
    static OSString *withCString(const char *c) { return new OSString(c); }
};

struct OSBoolean : OSObject {
    bool v;
    explicit OSBoolean(bool b) : v(b) {}
};

static OSBoolean gTrue(true);
static OSBoolean gFalse(false);
#define kOSBooleanTrue (&gTrue)
#define kOSBooleanFalse (&gFalse)

struct OSNumber : OSObject {
    uint64_t v = 0;
    unsigned bits = 32;
    OSNumber(uint64_t val, unsigned b) : v(val), bits(b) {}
    static OSNumber *withNumber(uint64_t val, unsigned b) { return new OSNumber(val, b); }
};

struct OSDictionary : OSObject {
    std::map<std::string, OSObject *> entries;
    ~OSDictionary() override {
        for (auto &kv : entries) kv.second->release();
    }
    static OSDictionary *withCapacity(unsigned) { return new OSDictionary(); }
    void setObject(const char *k, OSObject *o) {
        if (!k || !o) return;
        o->retain();
        auto it = entries.find(k);
        if (it != entries.end()) it->second->release();
        entries[k] = o;
    }
};

struct OSArray : OSObject {
    std::vector<OSObject *> items;
    ~OSArray() override {
        for (auto *p : items) p->release();
    }
    static OSArray *withCapacity(unsigned) { return new OSArray(); }
    void setObject(OSObject *o) {
        if (!o) return;
        o->retain();
        items.push_back(o);
    }
};

#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = nullptr; } } while (0)
#define OSTypeAlloc(T) (new T())
#define OSDeclareDefaultStructors(T)
#define OSDefineMetaClassAndStructors(T, S)
#define IOLog(...) ((void)0)

struct IOService : OSObject {
    bool init() { return true; }
    bool attach(IOService *) { return true; }
    void registerService() {}
};

struct IOPMrootDomain {
    void receivePowerNotification(unsigned) {}
};

static inline IOPMrootDomain *getPMRootDomain() { return nullptr; }

using clock_sec_t = uint32_t;
using clock_usec_t = uint32_t;
static inline void clock_get_calendar_microtime(clock_sec_t *s, clock_usec_t *u) {
    *s = 1700000000u;
    *u = 0u;
}

static constexpr uint32_t kIOPSFamilyCodeDisconnected = 0;
static constexpr uint32_t kIOPSFamilyCodeUSBHost = 1;
static constexpr uint32_t kIOPSFamilyCodeUSBChargingPortDownstream = 2;
static constexpr uint32_t kIOPSFamilyCodeUSBChargingPortDedicated = 3;
static constexpr uint32_t kIOPSFamilyCodeUSBCPD = 4;
static constexpr uint32_t kIOPSFamilyCodeUSBCTypeC = 5;
static constexpr unsigned kIOPMPowerEmergency = 1;
static constexpr const char *kIOPMPSAdapterDetailsKey = "AdapterDetails";
static constexpr const char *kIOPMPSAdapterDetailsFamilyKey = "FamilyCode";
static constexpr const char *kIOPMPSAdapterDetailsVoltage = "Voltage";
static constexpr const char *kIOPMPSAdapterDetailsAmperageKey = "Amperage";
static constexpr const char *kIOPMPSAdapterDetailsWattsKey = "Watts";
static constexpr const char *kIOPMPSAdapterDetailsPMUConfigurationKey = "PMUConfiguration";
static constexpr const char *kIOPMPSAdapterDetailsIDKey = "AdapterID";
static constexpr const char *kIOPMPSAdapterDetailsDescriptionKey = "Description";

struct IOPMPowerSource : IOService {
    std::map<std::string, OSObject *> props;
    int amperage = -1;
    int timeRemaining = -1;
    unsigned updates = 0;

    ~IOPMPowerSource() override {
        for (auto &kv : props) kv.second->release();
    }

    void setPSProperty(const OSSymbol *k, OSObject *v) {
        if (!k || !v) return;
        v->retain();
        auto it = props.find(k->s);
        if (it != props.end()) it->second->release();
        props[k->s] = v;
    }
    void setBatteryInstalled(bool) {}
    void setExternalConnected(bool) {}
    void setExternalChargeCapable(bool) {}
    void setIsCharging(bool) {}
    void setAtWarnLevel(bool) {}
    void setAtCriticalLevel(bool) {}
    void setCurrentCapacity(unsigned) {}
    void setMaxCapacity(unsigned) {}
    void setVoltage(unsigned) {}
    void setAmperage(int a) { amperage = a; }
    void setCycleCount(unsigned) {}
    void setTimeRemaining(int t) { timeRemaining = t; }
    void updateStatus() { ++updates; }

    uint64_t getNum(const char *k) const {
        auto it = props.find(k);
        assert(it != props.end());
        auto *n = static_cast<OSNumber *>(it->second);
        return n->v;
    }
    bool getBool(const char *k) const {
        auto it = props.find(k);
        assert(it != props.end());
        return static_cast<OSBoolean *>(it->second)->v;
    }
};

// Stub headers matched by MuyuPowerSource.cpp's #includes via -I overrides created in run-host-tests.sh.
#define MUYU_POWER_SOURCE_HOST_STUBS_INCLUDED 1
#include "MuyuPowerSource.cpp"

int main()
{
    IOService owner;
    muyupower::MuyuBatterySnapshot snap{};
    snap.valid = true;
    snap.power.valid = true;
    snap.power.installed = true;
    snap.power.percent = 67;
    snap.power.voltageMv = 4050;
    snap.power.amperageMa = -1450;
    snap.power.toEmpty = 210;
    snap.power.toFull = muyupower::kTimeUnknown;
    snap.power.cycles = 42;
    snap.power.online = false;
    snap.power.charging = false;
    snap.reserve.external = false;
    snap.reserve.remaining = 210;

    assert(muyupower::publishPowerSource(&owner, snap, {}));
    assert(gBattery != nullptr);
    assert(gBattery->getBool("TelemetryValid") == true);
    assert(gBattery->amperage == -1450);
    assert(static_cast<int64_t>(gBattery->getNum("InstantAmperage")) == -1450);
    assert(gBattery->timeRemaining == 210);
    assert(gBattery->getNum("AvgTimeToEmpty") == 210u);
    assert(gBattery->getNum("AvgTimeToFull") == muyupower::kTimeUnknown);

    // Charging snapshot populates AvgTimeToFull too.
    snap.power.amperageMa = 2300;
    snap.power.toEmpty = muyupower::kTimeUnknown;
    snap.power.toFull = 55;
    snap.power.charging = true;
    snap.reserve.remaining = 55;
    assert(muyupower::publishPowerSource(&owner, snap, {}));
    assert(gBattery->amperage == 2300);
    assert(static_cast<int64_t>(gBattery->getNum("InstantAmperage")) == 2300);
    assert(gBattery->timeRemaining == 55);
    assert(gBattery->getNum("AvgTimeToFull") == 55u);

    const unsigned updatesBefore = gBattery->updates;
    muyupower::invalidatePowerSource();
    assert(gBattery->updates == updatesBefore + 1u);
    assert(gBattery->getBool("TelemetryValid") == false);
    assert(gBattery->amperage == 0);
    assert(static_cast<int64_t>(gBattery->getNum("InstantAmperage")) == 0);
    assert(gBattery->timeRemaining == static_cast<int>(muyupower::kTimeUnknown));
    assert(gBattery->getNum("AvgTimeToEmpty") == muyupower::kTimeUnknown);
    assert(gBattery->getNum("AvgTimeToFull") == muyupower::kTimeUnknown);

    delete gBattery;
    gBattery = nullptr;
    std::puts("power_source_host: PASS");
    return 0;
}
