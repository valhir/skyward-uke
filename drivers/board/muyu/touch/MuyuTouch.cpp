// SPDX-License-Identifier: BSD-2-Clause-Patent
// MuyuTouch: native macOS 27.3 direct multi-touch driver for Xiaomi Pad 7 Pro (muyu, SM8635 cliffs, NT36532E).
//
// Hardware bring-up sequence follows muyu-verified NativeNovatekTouch (UniXNU-muyu-17-build):
//   GCC wrap0 vote + SE4 RCG with CMD_ROOT_EN (BIT 1) -> TLMM GPIO16..19 = 0x184 (qup0_se4) ->
//   apps-SMMU SID 0xa3 bypass (guarded by Sm8750AppsSmmuGuard) + SE DMA ->
//   GENI SPI at 400 kHz with manual SPI_CS_ASSERT(8)/SPI_CS_DEASSERT(9) ->
//   nvt_identify -> host firmware download (with cascade-map retry) -> nvt_get_fw_info ->
//   scan commands (0x19, doze 120, 0x01) -> 19.2 MHz polled THP frame pump.
//
// macOS 27.3 HID output follows onepluspad-2pro-macos (ErhaiTouchScreenHID):
//   Standard HID 1.11 Digitizer / Touch Screen (0x0D / 0x04) with eight Finger logical collections,
//   matched by in-kernel IOHIDEventDriver (IOProbeScore=3000, DigitizerCollectionDispatch, DisplayIntegrated)
//   and bound to NativeGopDisplay's IOMFBUUID via displayUUID before WindowServer reads it.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <Sm8750SmmuLock.h>

extern "C" int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

extern "C" {
#include "GeniSpi.h"
#include "NvtProtocol.h"
#include "NvtTouchCore.h"
#include "TouchBoardMuyu.h"
extern const uint8_t native_touch_firmware[];
extern const uint32_t native_touch_firmware_size;
}

#include "SmmuStream.h"
#include "TouchNative.h"
#include "TouchScreenHid.h"

namespace {

using namespace pianotouch;

constexpr uint32_t kSpiCsAssert = 8u;
constexpr uint32_t kSpiCsDeassert = 9u;
constexpr size_t kDmaBytes = 64 * 1024;
constexpr uint64_t kAppsSmmuBase = 0x15000000ULL;
constexpr uint64_t kAppsSmmuSize = 0x100000ULL;
constexpr uint16_t kQupSmmuSid = 0xa3;

struct Region {
    IOMemoryMap *keep = nullptr;
    uintptr_t va = 0;
};

bool mapRegion(uint64_t phys, uint64_t length, Region &region)
{
    region.keep = nullptr;
    region.va = 0;
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (region.keep) region.va = static_cast<uintptr_t>(region.keep->getVirtualAddress());
    return region.va != 0;
}

void unmapRegion(Region &region)
{
    if (region.keep) {
        region.keep->release();
        region.keep = nullptr;
    }
    region.va = 0;
}

uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
void ioDelayUs(void *, unsigned us)
{
    if (us > 50u) {
        IODelay(us);
        return;
    }
    uint64_t freq = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = ((freq ? freq : 19200000ULL) * us) / 1000000ULL + 1ULL;
    do {
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < ticks);
}
void smmuWr32(uintptr_t base, uint32_t off, uint32_t value)
{
    // Qualcomm Gunyah EL2 traps apps-SMMU MMIO and rejects stores from wzr.
    register uint32_t v asm("w9") = value;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(v), "r"(base + off) : "memory");
}

void cacheRange(void *p, size_t len, int op)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t at = reinterpret_cast<uintptr_t>(p) & ~(line - 1);
    const uintptr_t end = reinterpret_cast<uintptr_t>(p) + len;
    for (; at < end; at += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
void dmaClean(void *, void *p, size_t len) { cacheRange(p, len, 0); }
void dmaCleanInval(void *, void *p, size_t len) { cacheRange(p, len, 1); }
void dmaInval(void *, void *p, size_t len) { cacheRange(p, len, 2); }

int csCommand(uintptr_t se, uint32_t opcode)
{
    // Wait briefly if a prior M_CMD is still winding down.
    for (unsigned wait = 0; wait < 2000u && (rd32(se, SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE); ++wait)
        ioDelayUs(nullptr, 5u);
    if (rd32(se, SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE) return -2;
    wr32(se, SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
    wr32(se, SE_GENI_M_CMD0, opcode << GENI_M_OPCODE_SHIFT);
    for (unsigned poll = 0; poll < 2000u; ++poll) {
        const uint32_t status = rd32(se, SE_GENI_M_IRQ_STATUS);
        if (status & GENI_M_ERRORS) {
            wr32(se, SE_GENI_M_IRQ_CLEAR, status);
            return -3;
        }
        if ((status & GENI_M_CMD_DONE) && !(rd32(se, SE_GENI_STATUS) & GENI_STATUS_M_ACTIVE)) {
            wr32(se, SE_GENI_M_IRQ_CLEAR, status);
            return 0;
        }
        ioDelayUs(nullptr, 5u);
    }
    return -1;
}

struct CsBus {
    uintptr_t se;
    struct geni_spi *spi;
};

int csBusXfer(void *ctx, const uint8_t *out, uint8_t *in, size_t len)
{
    CsBus *bus = static_cast<CsBus *>(ctx);
    if (csCommand(bus->se, kSpiCsAssert)) return -1;
    const int rc = geni_spi_transfer(bus->spi, out, in, len, 1);
    const int deRc = csCommand(bus->se, kSpiCsDeassert);
    return (rc || deRc) ? -1 : 0;
}

void busDelayMs(void *, unsigned ms) { IOSleep(ms); }

uint32_t bootArgU32(const char *name, uint32_t fallback)
{
    uint32_t value = fallback;
    return PE_parse_boot_argn(name, &value, sizeof(value)) ? value : fallback;
}

bool panelDisplayUuid(char *out, size_t size)
{
    bool found = false;
    OSDictionary *match = IOService::serviceMatching("NativeGopDisplay");
    if (!match) return false;
    if (OSIterator *it = IOService::getMatchingServices(match)) {
        while (OSObject *o = it->getNextObject()) {
            IOService *svc = OSDynamicCast(IOService, o);
            if (!svc) continue;
            const OSString *role = OSDynamicCast(OSString, svc->getProperty("NativeGopDisplayRole"));
            if (role && role->isEqualTo("piano-dp-fake")) continue;
            const OSString *u = OSDynamicCast(OSString, svc->getProperty("IOMFBUUID"));
            if (u && screenUuidValid(u->getCStringNoCopy())) {
                strlcpy(out, u->getCStringNoCopy(), size);
                found = true;
                break;
            }
        }
        it->release();
    }
    match->release();
    return found;
}

}  // namespace

// ---- Native macOS 27.3 HID Touch Screen child device ----

class MuyuTouchScreenHID : public IOHIDDevice {
    OSDeclareDefaultStructors(MuyuTouchScreenHID)
public:
    IOReturn newReportDescriptor(IOMemoryDescriptor **d) const override
    {
        *d = IOBufferMemoryDescriptor::withBytes(pianotouch::kScreenDescriptor.bytes,
                                                 pianotouch::kScreenDescriptor.length, kIODirectionNone);
        return *d ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override { return OSString::withCString("SPI"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Xiaomi"); }
    OSString *newProductString() const override { return OSString::withCString("NT36532E Touch Screen"); }
    OSString *newSerialNumberString() const override { return OSString::withCString("MuyuTouchScreen"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(pianotouch::kScreenVendorId, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(pianotouch::kScreenProductId, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(pianotouch::kScreenLocationId, 32); }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(pianotouch::kPageDigitizer, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(pianotouch::kUsageTouchScreen, 32); }
};

OSDefineMetaClassAndStructors(MuyuTouchScreenHID, IOHIDDevice)

// ---- Controller + Pump IOService ----

class MuyuTouchHID : public IOService {
    OSDeclareDefaultStructors(MuyuTouchHID)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

private:
    static bool eventServicePublished(void *target, void *refCon, IOService *service, IONotifier *notifier);
    static void workerEntry(void *self, wait_result_t);
    bool publishNative(const char *uuid);
    void deliverNative(const pianotouch::NativeOut &o);
    void notifyGpuInput();
    bool clockOn();
    bool setPads();
    bool armDma();
    bool openBus();
    bool bringUp();
    void pump();
    void worker();

    Region gccMapped{}, tlmmMapped{}, qupMapped{}, smmuMapped{};
    uintptr_t se = 0, wrapper = 0;
    IOBufferMemoryDescriptor *dmaMemory = nullptr;
    uint8_t *dmaVirt = nullptr;
    uint64_t dmaPhys = 0;

    struct geni_spi spi{};
    struct nvt_bus bus{};
    struct nvt_chip chip{};
    struct nvt_touch_core *core = nullptr;
    CsBus csb{};
    uint8_t *tx = nullptr;
    uint8_t *rx = nullptr;

    IOLock *screenLock = nullptr;
    MuyuTouchScreenHID *screen = nullptr;
    IONotifier *eventPublished = nullptr;
    IOService *gpuPerfSvc = nullptr;
    const OSSymbol *gpuPerfSym = nullptr;
    uint64_t gpuPerfLastNs = 0, gpuPerfLookupNs = 0;
    pianotouch::NativeRouter nativeRouter{};
    uint32_t rotMode = 0;
    volatile uint32_t quit = 0, running = 0;
    volatile uint32_t nativeSent = 0, nativeErrors = 0;
    char statusText[160] = "init";
    void noteStatus(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

OSDefineMetaClassAndStructors(MuyuTouchHID, IOService)

void MuyuTouchHID::noteStatus(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(statusText, sizeof(statusText), fmt, ap);
    va_end(ap);
    setProperty("MuyuTouchStatus", statusText);
    IOLog("MuyuTouch: %s\n", statusText);
}

bool MuyuTouchHID::eventServicePublished(void *target, void *, IOService *service, IONotifier *)
{
    auto *self = static_cast<MuyuTouchHID *>(target);
    for (IOService *provider = service->getProvider(); provider; provider = provider->getProvider()) {
        if (OSDynamicCast(MuyuTouchScreenHID, provider)) {
            auto flag = [service](const char *key) {
                const OSObject *o = service->getProperty(key);
                return o == kOSBooleanTrue ? 1 : o == kOSBooleanFalse ? 0 : -1;
            };
            const char *driver = service->getMetaClass()->getClassName();
            const int dispInt = flag("DisplayIntegrated");
            const int builtIn = flag("Built-In");
            const OSDictionary *dig = OSDynamicCast(OSDictionary, service->getProperty("Digitizer"));
            const OSObject *cd = dig ? dig->getObject("collectionDispatch") : nullptr;
            const int coll = cd == kOSBooleanTrue ? 1 : cd == kOSBooleanFalse ? 0 : -1;
            const OSNumber *pg = OSDynamicCast(OSNumber, service->getProperty("PrimaryUsagePage"));
            const OSNumber *us = OSDynamicCast(OSNumber, service->getProperty("PrimaryUsage"));
            const char *loggedUuid = "none";
            if (OSString *uuid = OSDynamicCast(OSString, provider->getProperty("displayUUID"))) {
                service->setProperty("displayUUID", uuid);
                loggedUuid = uuid->getCStringNoCopy();
            }
            char evBuf[160];
            snprintf(evBuf, sizeof(evBuf), "%s dispInt=%d builtIn=%d coll=%d usage=%#x/%#x uuid=%s",
                     driver, dispInt, builtIn, coll, pg ? pg->unsigned32BitValue() : 0u,
                     us ? us->unsigned32BitValue() : 0u, loggedUuid);
            self->setProperty("MuyuTouchEventService", evBuf);
            IOLog("MuyuTouch: event service %s\n", evBuf);
            break;
        }
    }
    return true;
}

bool MuyuTouchHID::publishNative(const char *uuid)
{
    auto *s = new MuyuTouchScreenHID;
    if (!s || !s->init()) {
        OSSafeReleaseNULL(s);
        IOLog("MuyuTouch: native screen init failed\n");
        return false;
    }
    s->setProperty("Built-In", true);
    s->setProperty("DisplayIntegrated", true);
    s->setProperty("DigitizerCollectionDispatch", true);
    if (uuid && uuid[0]) s->setProperty("displayUUID", uuid);
    if (!s->attach(this)) {
        OSSafeReleaseNULL(s);
        IOLog("MuyuTouch: native screen attach failed\n");
        return false;
    }
    if (!s->start(this)) {
        s->detach(this);
        OSSafeReleaseNULL(s);
        IOLog("MuyuTouch: native screen start failed\n");
        return false;
    }
    s->registerService();
    pianotouch::nativeReset(nativeRouter);
    IOLockLock(screenLock);
    screen = s;
    IOLockUnlock(screenLock);
    IOLog("MuyuTouch: native touch screen published (%u-byte descriptor, displayUUID=%s)\n",
          pianotouch::kScreenDescriptor.length, (uuid && uuid[0]) ? uuid : "none");
    return true;
}

void MuyuTouchHID::notifyGpuInput()
{
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    if (gpuPerfLastNs && now - gpuPerfLastNs < 8000000ULL) return;
    gpuPerfLastNs = now;
    if (!gpuPerfSvc) {
        if (gpuPerfLookupNs && now - gpuPerfLookupNs < 1000000000ULL) return;
        gpuPerfLookupNs = now;
        OSDictionary *match = IOService::serviceMatching("MuyuGpu");
        if (match) {
            gpuPerfSvc = IOService::copyMatchingService(match);
            match->release();
        }
        if (!gpuPerfSvc) return;
    }
    if (gpuPerfSvc->isInactive()) return;
    if (!gpuPerfSym) gpuPerfSym = OSSymbol::withCStringNoCopy("piano-perf-input");
    if (gpuPerfSym)
        gpuPerfSvc->callPlatformFunction(gpuPerfSym, false, reinterpret_cast<void *>(uintptr_t(1u)),
                                         nullptr, nullptr, nullptr);
}

void MuyuTouchHID::deliverNative(const pianotouch::NativeOut &o)
{
    bool delivered = false;
    for (unsigned i = 0; i < o.count; ++i) {
        auto *report = IOBufferMemoryDescriptor::withBytes(o.report[i], pianotouch::kScreenReportBytes, kIODirectionNone);
        MuyuTouchScreenHID *target = nullptr;
        if (screenLock) {
            IOLockLock(screenLock);
            target = screen;
            if (target) target->retain();
            IOLockUnlock(screenLock);
        }
        const IOReturn rc = !report ? kIOReturnNoMemory : target ? target->handleReport(report) : kIOReturnOffline;
        if (target) target->release();
        OSSafeReleaseNULL(report);
        if (rc == kIOReturnOffline) continue;
        __atomic_add_fetch(&nativeSent, 1u, __ATOMIC_RELAXED);
        if (rc == kIOReturnSuccess) delivered = true;
        else if (__atomic_add_fetch(&nativeErrors, 1u, __ATOMIC_RELAXED) <= 5)
            IOLog("MuyuTouch: handleReport %#x\n", rc);
    }
    if (delivered) notifyGpuInput();
}

bool MuyuTouchHID::clockOn()
{
    if (!gccMapped.va) return false;
    // Vote GPLL0 (feeds wrap0 core/AHB branches) and all wrap0 branches (CORE_2X, CORE, M_AHB, S_AHB, S4).
    wr32(gccMapped.va, TM_GCC_GPLL0_ENABLE, rd32(gccMapped.va, TM_GCC_GPLL0_ENABLE) | 1u);
    wr32(gccMapped.va, TM_GCC_VOTE_REG, rd32(gccMapped.va, TM_GCC_VOTE_REG) | TM_VOTE_WRAP0_ALL);
    // Match clk-rcg2.c (TOUCH-PORT.md §8.4): force the RCG root on first so CFG_UPDATE has a running clock edge,
    // then unconditionally program TCXO / 1 (19.2 MHz) and keep ROOT_EN asserted (no AOP clock controller here).
    wr32(gccMapped.va, TM_S4_RCG_CMD, rd32(gccMapped.va, TM_S4_RCG_CMD) | TM_CMD_RCG_ROOT_EN);
    for (unsigned poll = 0; poll < 2000u && (rd32(gccMapped.va, TM_S4_RCG_CMD) & TM_CMD_RCG_ROOT_OFF); ++poll)
        ioDelayUs(nullptr, 10u);
    wr32(gccMapped.va, TM_S4_RCG_M, 0u);
    wr32(gccMapped.va, TM_S4_RCG_N, 0u);
    wr32(gccMapped.va, TM_S4_RCG_D, 0u);
    wr32(gccMapped.va, TM_S4_RCG_CFG, TM_RCG_CFG_TCXO_DIV1);
    wr32(gccMapped.va, TM_S4_RCG_CMD, rd32(gccMapped.va, TM_S4_RCG_CMD) | TM_CMD_RCG_ROOT_EN | TM_CMD_RCG_UPDATE);
    for (unsigned poll = 0; poll < 2000u; ++poll) {
        const uint32_t c = rd32(gccMapped.va, TM_S4_RCG_CMD);
        if (!(c & TM_CMD_RCG_UPDATE) && !(c & TM_CMD_RCG_ROOT_OFF)) break;
        ioDelayUs(nullptr, 10u);
    }
    auto ahbRunning = [](uint32_t cbcr) { return !(cbcr & TM_CBCR_CLK_OFF) || (cbcr & 2u); };
    bool ok = false;
    for (unsigned poll = 0; poll < 2000u && !ok; ++poll) {
        ok = ahbRunning(rd32(gccMapped.va, TM_GCC_HALT_M_AHB)) &&
             ahbRunning(rd32(gccMapped.va, TM_GCC_HALT_S_AHB)) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_CORE) & TM_CBCR_CLK_OFF) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_CORE_2X) & TM_CBCR_CLK_OFF) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_S4) & TM_CBCR_CLK_OFF);
        if (!ok) ioDelayUs(nullptr, 10u);
    }
    const uint32_t gpll = rd32(gccMapped.va, TM_GCC_GPLL0_ENABLE);
    const uint32_t vote = rd32(gccMapped.va, TM_GCC_VOTE_REG);
    const uint32_t hCore = rd32(gccMapped.va, TM_GCC_HALT_CORE);
    const uint32_t hCore2x = rd32(gccMapped.va, TM_GCC_HALT_CORE_2X);
    const uint32_t halt = rd32(gccMapped.va, TM_GCC_HALT_S4);
    const uint32_t cmd = rd32(gccMapped.va, TM_S4_RCG_CMD);
    const uint32_t cfg = rd32(gccMapped.va, TM_S4_RCG_CFG);
    char buf[144];
    snprintf(buf, sizeof(buf), "ok=%u gpll=%08x vote=%08x core=%08x/%08x s4=%08x rcg=%08x/%08x",
             ok ? 1u : 0u, gpll, vote, hCore, hCore2x, halt, cmd, cfg);
    setProperty("MuyuTouchClock", buf);
    IOLog("MuyuTouch: clockOn %s\n", buf);
    return ok && !(cmd & TM_CMD_RCG_UPDATE) && !(cmd & TM_CMD_RCG_ROOT_OFF);
}

bool MuyuTouchHID::setPads()
{
    if (!tlmmMapped.va) return false;
    const unsigned pads[4] = {TM_GPIO_MISO, TM_GPIO_MOSI, TM_GPIO_CLK, TM_GPIO_CS};
    uint32_t rb[4] = {};
    for (unsigned i = 0; i < 4; ++i) {
        wr32(tlmmMapped.va, tm_tlmm_ctl_reg(pads[i]), TM_PIN_SPI_CTL);
        rb[i] = rd32(tlmmMapped.va, tm_tlmm_ctl_reg(pads[i]));
    }
    char pinBuf[64];
    snprintf(pinBuf, sizeof(pinBuf), "%08x %08x %08x %08x", rb[0], rb[1], rb[2], rb[3]);
    setProperty("MuyuTouchPins", pinBuf);
    IOLog("MuyuTouch: pins %s\n", pinBuf);
    return true;
}

bool MuyuTouchHID::armDma()
{
    dmaMemory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        2 * kDmaBytes, 0xfffffff000ULL);
    if (!dmaMemory || dmaMemory->prepare() != kIOReturnSuccess) {
        IOLog("MuyuTouch: dma memory failed\n");
        return false;
    }
    addr64_t segment = 0;
    dmaPhys = dmaMemory->getPhysicalSegment(0, &segment);
    dmaVirt = static_cast<uint8_t *>(dmaMemory->getBytesNoCopy());
    if (!dmaVirt || !dmaPhys || segment < 2 * kDmaBytes) {
        IOLog("MuyuTouch: dma memory unusable\n");
        return false;
    }
    memset(dmaVirt, 0, 2 * kDmaBytes);
    cacheRange(dmaVirt, 2 * kDmaBytes, 1);
    if (!mapRegion(kAppsSmmuBase, kAppsSmmuSize, smmuMapped)) {
        IOLog("MuyuTouch: apps-smmu map failed\n");
        return false;
    }
    const char *smmuErr = nullptr;
    pianowifi::SmmuPlan plan{};
    {
        Sm8750AppsSmmuGuard smmuGuard(0x54434830u);
        if (!smmuGuard.held) {
            smmuErr = "apps-smmu lock timeout";
        } else {
            auto rd = [this](uint32_t off) { return rd32(smmuMapped.va, off); };
            auto wr = [this](uint32_t off, uint32_t val) { smmuWr32(smmuMapped.va, off, val); };
            uint64_t deadline = 0;
            clock_interval_to_deadline(200, kMillisecondScale, &deadline);
            auto expired = [deadline]() { return mach_absolute_time() >= deadline; };
            plan = pianowifi::planSmmuStream(kQupSmmuSid, kAppsSmmuSize, rd, dmaPhys, 2 * kDmaBytes);
            smmuErr = plan.error;
            if (!smmuErr) smmuErr = pianowifi::applySmmuStream(plan, kQupSmmuSid, rd, wr, expired);
        }
    }
    if (smmuErr) {
        noteStatus("smmu bypass failed: %s (slot=%u bank=%u/%u)", smmuErr, plan.slot, plan.bank, plan.banks);
        return false;
    }
    char smmuBuf[128];
    snprintf(smmuBuf, sizeof(smmuBuf), "ok slot=%u bank=%u/%u reuse=%u keep=%u dma=%#llx",
             plan.slot, plan.bank, plan.banks, plan.reuse ? 1u : 0u, plan.keep ? 1u : 0u,
             (unsigned long long)dmaPhys);
    setProperty("MuyuTouchSmmu", smmuBuf);
    IOLog("MuyuTouch: smmu %s\n", smmuBuf);
    spi.use_dma = 1;
    spi.dma.ctx = nullptr;
    spi.dma.clean = dmaClean;
    spi.dma.clean_inval = dmaCleanInval;
    spi.dma.inval = dmaInval;
    spi.dma.tx_virt = dmaVirt;
    spi.dma.rx_virt = dmaVirt + kDmaBytes;
    spi.dma.tx_phys = dmaPhys;
    spi.dma.rx_phys = dmaPhys + kDmaBytes;
    spi.dma.size = kDmaBytes;
    return true;
}

bool MuyuTouchHID::openBus()
{
    if (!clockOn()) {
        IOLog("MuyuTouch: SE4 clock did not come up\n");
        return false;
    }
    if (!setPads()) {
        IOLog("MuyuTouch: TLMM pads unavailable\n");
        return false;
    }
    spi.se.ctx = reinterpret_cast<void *>(se);
    spi.se.rd = ioRd;
    spi.se.wr = ioWr;
    spi.se.delay_us = ioDelayUs;
    spi.wrapper.ctx = reinterpret_cast<void *>(wrapper);
    spi.wrapper.rd = ioRd;
    spi.poll_limit = 500000;
    spi.poll_only = 2;
    spi.allow_fifo_disabled = 1;
    spi.use_dma = 0;
    if (!armDma()) return false;
    int rc = geni_spi_init(&spi);
    if (rc == 0) rc = geni_spi_set_clock(&spi, TM_SPI_ID_HZ, TM_SPI_HZ, 0);
    if (rc == 0) rc = geni_spi_setup(&spi, 0, 0);
    if (rc) {
        noteStatus("geni init/clock/setup rc=%d proto=%u fifo_dis=%u", rc, spi.info.protocol, spi.info.fifo_disabled);
        return false;
    }
    // Internal GENI loopback self-test: proves SE DMA + SMMU + packing + clocks before talking to the touch IC.
    {
        static const uint8_t pat[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                        0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00};
        uint8_t got[16] = {};
        geni_spi_setup(&spi, GENI_SPI_LOOP, 0);
        const int lrc = geni_spi_transfer(&spi, pat, got, sizeof(pat), 0);
        geni_spi_setup(&spi, 0, 0);
        const bool match = (lrc == 0) && (memcmp(pat, got, sizeof(pat)) == 0);
        char lbBuf[96];
        snprintf(lbBuf, sizeof(lbBuf), "rc=%d match=%u txin=%u rxin=%u got=%02x%02x%02x%02x",
                 lrc, match ? 1u : 0u, spi.last_tx_in, spi.last_rx_in, got[0], got[1], got[2], got[3]);
        setProperty("MuyuTouchLoopback", lbBuf);
        IOLog("MuyuTouch: loopback %s\n", lbBuf);
        if (!match) {
            noteStatus("geni loopback failed: %s", lbBuf);
            return false;
        }
    }
    return true;
}

bool MuyuTouchHID::bringUp()
{
    tx = static_cast<uint8_t *>(IOMalloc(NVT_TRANSFER_LEN + 8));
    rx = static_cast<uint8_t *>(IOMalloc(NVT_READ_MAX + 2));
    if (!tx || !rx) {
        noteStatus("bus buffers failed");
        return false;
    }
    memset(&chip, 0, sizeof chip);
    memset(&bus, 0, sizeof bus);
    csb.se = se;
    csb.spi = &spi;
    bus.ctx = &csb;
    bus.xfer = csBusXfer;
    bus.delay_ms = busDelayMs;
    chip.bus = &bus;
    chip.scratch = tx;
    chip.rxbuf = rx;

    if (!openBus()) return false;
    const uint32_t lcdId = tlmmMapped.va ? (rd32(tlmmMapped.va, tm_tlmm_io_reg(TM_GPIO_LCD_ID)) & 1u) : 2u;
    const int idRc = nvt_identify(&chip);
    char idBuf[112];
    snprintf(idBuf, sizeof(idBuf), "rc=%d %02x%02x%02x%02x%02x%02x casc=%d lcd_id=%u", idRc, chip.id[0], chip.id[1],
             chip.id[2], chip.id[3], chip.id[4], chip.id[5], chip.cascade, lcdId);
    setProperty("MuyuTouchChipId", idBuf);
    IOLog("MuyuTouch: id %s\n", idBuf);
    if (idRc) {
        noteStatus("nvt_identify failed: %s", idBuf);
        return false;
    }

    if (!native_touch_firmware_size) {
        noteStatus("no embedded firmware");
        return false;
    }
    struct nvt_fw fw;
    memset(&fw, 0, sizeof fw);
    const int parseRc = nvt_fw_parse(&fw, native_touch_firmware, native_touch_firmware_size);
    if (parseRc || fw.count < 2) {
        noteStatus("firmware parse rc=%d parts=%u", parseRc, fw.count);
        return false;
    }
    // Step SPI up to 4.8 MHz for the 245 KB host download (~107 ms per 64 KiB chunk, vs 1.29 s @ 400 kHz).
    const uint32_t dlHz = bootArgU32("muyu-touch-dl-hz", TM_SPI_DL_HZ);
    if (geni_spi_set_clock(&spi, dlHz, TM_SPI_HZ, 0)) {
        noteStatus("download clock %u Hz failed", dlHz);
        return false;
    }
    chip.reset_retries = 60;
    int dl = nvt_download_firmware(&chip, &fw);
    IOLog("MuyuTouch: download(%u kHz) rc=%d stage=%u dl_rc=%d try=%u polls=%u wait=%02x rs=%02x%02x\n",
          dlHz / 1000u, dl, chip.dl_stage, chip.dl_rc, chip.dl_attempt, chip.dl_polls,
          chip.dl_wait_value, chip.dl_reset_state[0], chip.dl_reset_state[1]);
    if (dl) {
        nvt_use_map(&chip, 1, !chip.cascade);
        dl = nvt_download_firmware(&chip, &fw);
        IOLog("MuyuTouch: download retry rc=%d stage=%u dl_rc=%d polls=%u crc=%02x sramBad=%u/%u\n",
              dl, chip.dl_stage, chip.dl_rc, chip.dl_polls, chip.crc_flags, chip.sram_bad[0], chip.sram_bad[1]);
        if (dl) {
            noteStatus("download failed rc=%d stage=%u dl_rc=%d wait=%02x rs=%02x%02x crc=%02x sram=%u/%u",
                       dl, chip.dl_stage, chip.dl_rc, chip.dl_wait_value,
                       chip.dl_reset_state[0], chip.dl_reset_state[1], chip.crc_flags,
                       chip.sram_bad[0], chip.sram_bad[1]);
            return false;
        }
    }
    struct nvt_fw_info info;
    const int infoRc = nvt_get_fw_info(&chip, &info);
    char fwBuf[128];
    snprintf(fwBuf, sizeof(fwBuf), "rc=%d v=%02x type=%02x nodes=%ux%u panel=%ux%u pid=%04x",
             infoRc, info.fw_ver, info.fw_type, info.x_num, info.y_num, info.abs_x_max, info.abs_y_max, info.pid);
    setProperty("MuyuTouchFw", fwBuf);
    IOLog("MuyuTouch: fw %s\n", fwBuf);
    if (infoRc == NVT_ERR_BUS) {
        noteStatus("firmware info bus error");
        return false;
    }
    // Stock muyu nt36532_touch.ko starts THP scanning immediately after Boot_Update_Firmware and never pokes
    // sheng's hardcoded DLM address 0x113718 (which sits inside o81 DLM data). Send only the safe host-mailbox
    // commands (0x19 idle baseline, 0x01 active/doze mode); raw 0x113718 poke is opt-in via muyu-touch-doze=1.
    const int baseline = nvt_set_custom_cmd(&chip, 0x19, 0x0000);
    const int doze = bootArgU32("muyu-touch-doze", 0) ? nvt_set_doze_delay(&chip, 120) : 0;
    const int scan = nvt_set_custom_cmd(&chip, 0x01, 0x0002);
    IOLog("MuyuTouch: scan cmds c19=%d doze=%d c01=%d\n", baseline, doze, scan);
    if (geni_spi_set_clock(&spi, TM_SPI_HZ, TM_SPI_HZ, 0)) {
        noteStatus("19.2 MHz clock failed");
        return false;
    }
    noteStatus("running (%s c19=%d doze=%d c01=%d)", fwBuf, baseline, doze, scan);
    return true;
}

void MuyuTouchHID::pump()
{
    uint8_t *frame = static_cast<uint8_t *>(IOMalloc(NVT_THP_FRAME_LEN + 1));
    int16_t *matrix = static_cast<int16_t *>(IOMalloc(NVT_NODES * sizeof(int16_t)));
    if (!frame || !matrix) {
        if (frame) IOFree(frame, NVT_THP_FRAME_LEN + 1);
        if (matrix) IOFree(matrix, NVT_NODES * sizeof(int16_t));
        IOLog("MuyuTouch: frame buffers failed\n");
        return;
    }
    struct nvt_contact contacts[NVT_SLOTS];
    unsigned lastCounter = 0xffffffffu, frames = 0, peeks = 0, badHdr = 0, errors = 0, loggedTouches = 0, lastLog = 0;
    unsigned lastType = 0, fallbackStep = 0;
    int lastMn = 0, lastMx = 0, peakDmin = 0, peakDmax = 0, lastX = -1, lastY = -1;
    uint64_t nextPropMs = 0;
    auto nowMs = []() {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / 1000000ULL;
    };
    IOLog("MuyuTouch: pumping at %u kHz (rot=%u)\n", TM_SPI_HZ / 1000, rotMode);
    while (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        uint8_t header[NVT_THP_PEEK_LEN];
        ++peeks;
        const uint64_t now = nowMs();
        if (now >= nextPropMs) {
            nextPropMs = now + 1000;
            char live[192];
            snprintf(live, sizeof(live),
                     "pk=%u bad=%u fr=%u ty=%u err=%u mn=%d mx=%d d=%d..%d downs=%u ups=%u sent=%u hErr=%u xy=%d,%d",
                     peeks, badHdr, frames, lastType, errors, lastMn, lastMx, peakDmin, peakDmax,
                     nativeRouter.downs, nativeRouter.ups,
                     __atomic_load_n(&nativeSent, __ATOMIC_RELAXED),
                     __atomic_load_n(&nativeErrors, __ATOMIC_RELAXED), lastX, lastY);
            setProperty("MuyuTouchLive", live);
        }
        if (nvt_peek_frame_header(&chip, header)) {
            if (++errors == 1) noteStatus("peek failed");
            IOSleep(10);
            continue;
        }
        if (!nvt_peek_valid(header)) {
            ++badHdr;
            if (badHdr == 1) {
                char hb[80];
                snprintf(hb, sizeof(hb), "%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x",
                         header[0], header[1], header[2], header[3], header[4], header[5],
                         header[6], header[7], header[8], header[9], header[10], header[11]);
                setProperty("MuyuTouchBadHdr", hb);
                IOLog("MuyuTouch: bad hdr %s\n", hb);
            }
            if (!frames && peeks >= 600 && fallbackStep == 0) {
                fallbackStep = 1;
                geni_spi_set_clock(&spi, TM_SPI_DL_HZ, TM_SPI_HZ, 0);
                IOLog("MuyuTouch: no valid frame at 19.2 MHz, stepping down to %u kHz\n", TM_SPI_DL_HZ / 1000u);
            } else if (!frames && peeks >= 1200 && fallbackStep == 1) {
                fallbackStep = 2;
                geni_spi_set_clock(&spi, TM_SPI_ID_HZ, TM_SPI_HZ, 0);
                IOLog("MuyuTouch: no valid frame at 4.8 MHz, stepping down to %u kHz\n", TM_SPI_ID_HZ / 1000u);
            }
            IOSleep(2);
            continue;
        }
        const unsigned counter = nvt_peek_counter(header);
        if (counter == lastCounter) {
            IOSleep(2);
            continue;
        }
        lastCounter = counter;
        const unsigned type = nvt_peek_type(header);
        lastType = type;
        if (type != 2 && type != 3 && type != 4) continue;
        if (nvt_read_frame(&chip, frame) || !nvt_frame_header_valid(frame)) {
            ++errors;
            continue;
        }
        ++frames;
        nvt_frame_matrix(frame, matrix);
        {
            int mn = matrix[0], mx = matrix[0], dmin = 0, dmax = 0;
            for (unsigned q = 0; q < NVT_NODES; ++q) {
                if (matrix[q] < mn) mn = matrix[q];
                if (matrix[q] > mx) mx = matrix[q];
                if (core->have_reference) {
                    const int d = static_cast<int>(matrix[q]) - static_cast<int>(core->reference[q]);
                    if (d < dmin) dmin = d;
                    if (d > dmax) dmax = d;
                }
            }
            lastMn = mn;
            lastMx = mx;
            if (dmin < peakDmin) peakDmin = dmin;
            if (dmax > peakDmax) peakDmax = dmax;
        }
        if (frames == 1) {
            IOLog("MuyuTouch: first valid THP frame c=%u t=%u mn=%d mx=%d\n", counter, type, lastMn, lastMx);
        }
        const int n = nvt_touch_process(core, matrix, type, contacts, NVT_SLOTS);
        if (n >= 0) {
            pianotouch::NativeContact nc[NVT_SLOTS];
            unsigned outCount = 0;
            for (int i = 0; i < n && outCount < NVT_SLOTS; ++i) {
                int32_t x = contacts[i].x;
                int32_t y = contacts[i].y;
                if (rotMode == 0) {
                    y = (NVT_SHORT_AXIS_MAX - 1) - y;
                } else if (rotMode == 2) {
                    x = (NVT_LONG_AXIS_MAX - 1) - x;
                    y = (NVT_SHORT_AXIS_MAX - 1) - y;
                } else if (rotMode == 3) {
                    x = (NVT_LONG_AXIS_MAX - 1) - x;
                }
                const uint8_t id = static_cast<uint8_t>((contacts[i].tracking_id & 0x7f) + 1);
                const bool palm = contacts[i].area >= NVT_PALM_MIN_NODES;
                nc[outCount++] = pianotouch::NativeContact{id, palm, x, y};
            }
            if (outCount > 0) { lastX = nc[0].x; lastY = nc[0].y; }
            pianotouch::NativeOut no;
            pianotouch::nativeUpdate(nativeRouter, nc, outCount, NVT_LONG_AXIS_MAX, NVT_SHORT_AXIS_MAX, no);
            if (no.count) deliverNative(no);
            if (outCount > 0 && loggedTouches < 5) {
                ++loggedTouches;
                IOLog("MuyuTouch: touch #%u n=%u (%d,%d) reports=%u sent=%u\n", loggedTouches, outCount, nc[0].x,
                      nc[0].y, nativeRouter.reports, __atomic_load_n(&nativeSent, __ATOMIC_RELAXED));
            }
        }
        if (frames - lastLog >= 3000) {
            lastLog = frames;
            IOLog("MuyuTouch: frames=%u downs=%u ups=%u sent=%u err=%u\n", frames, nativeRouter.downs, nativeRouter.ups,
                  __atomic_load_n(&nativeSent, __ATOMIC_RELAXED), errors);
        }
    }
    IOFree(frame, NVT_THP_FRAME_LEN + 1);
    IOFree(matrix, NVT_NODES * sizeof(int16_t));
}

void MuyuTouchHID::worker()
{
    char uuid[40] = {};
    for (unsigned wait = 0; wait < 120 && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE); ++wait) {
        if (panelDisplayUuid(uuid, sizeof(uuid))) break;
        IOSleep(250);
    }
    if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) return;
    publishNative(uuid);

    if (bootArgU32("muyu-touch", 1) == 0) {
        IOLog("MuyuTouch: disabled by muyu-touch=0\n");
        return;
    }
    const unsigned delaySec = bootArgU32("muyu-touch-delay", 1);
    for (unsigned i = 0; i < delaySec * 10 && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE); ++i) IOSleep(100);
    if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) return;

    if (!mapRegion(TM_GCC_BASE, 0x200000, gccMapped) || !mapRegion(TM_TLMM_BASE, 0x200000, tlmmMapped) ||
        !mapRegion(TM_QUP_WINDOW_BASE, TM_QUP_WINDOW_SIZE, qupMapped)) {
        noteStatus("register window mapping failed");
        return;
    }
    se = qupMapped.va + TM_QUP_SE_OFFSET;
    wrapper = qupMapped.va + TM_QUP_WRAP_OFFSET;
    core = static_cast<struct nvt_touch_core *>(IOMalloc(sizeof *core));
    if (!core) {
        noteStatus("touch core alloc failed");
        return;
    }
    nvt_touch_reset(core);

    if (!bringUp()) {
        IOLog("MuyuTouch: hardware bring-up failed (%s)\n", statusText);
        return;
    }
    pump();
}

void MuyuTouchHID::workerEntry(void *self, wait_result_t)
{
    auto *driver = static_cast<MuyuTouchHID *>(self);
    if (driver) {
        driver->worker();
        __atomic_store_n(&driver->running, 0u, __ATOMIC_RELEASE);
    }
    thread_terminate(current_thread());
}

bool MuyuTouchHID::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    rotMode = bootArgU32("muyu-touch-rot", 0);
    setProperty("Built-In", true);
    screenLock = IOLockAlloc();
    if (!screenLock) {
        IOService::stop(provider);
        return false;
    }
    if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
        eventPublished = IOService::addMatchingNotification(gIOFirstPublishNotification, matching,
                                                            eventServicePublished, this, nullptr);
        matching->release();
    }
    __atomic_store_n(&quit, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    thread_t thread = nullptr;
    if (kernel_thread_start(workerEntry, this, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
        if (eventPublished) {
            eventPublished->remove();
            eventPublished = nullptr;
        }
        IOLockFree(screenLock);
        screenLock = nullptr;
        IOService::stop(provider);
        return false;
    }
    thread_deallocate(thread);
    registerService();
    IOLog("MuyuTouch: service started (rot=%u)\n", rotMode);
    return true;
}

void MuyuTouchHID::stop(IOService *provider)
{
    __atomic_store_n(&quit, 1u, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 300 && __atomic_load_n(&running, __ATOMIC_ACQUIRE); ++i) IOSleep(10);
    if (eventPublished) {
        eventPublished->remove();
        eventPublished = nullptr;
    }
    if (screenLock) {
        IOLockLock(screenLock);
        MuyuTouchScreenHID *old = screen;
        screen = nullptr;
        IOLockUnlock(screenLock);
        if (old) {
            old->terminate(kIOServiceSynchronous);
            old->release();
        }
    }
    IOService::stop(provider);
}

void MuyuTouchHID::free()
{
    if (core) {
        IOFree(core, sizeof *core);
        core = nullptr;
    }
    if (tx) {
        IOFree(tx, NVT_TRANSFER_LEN + 8);
        tx = nullptr;
    }
    if (rx) {
        IOFree(rx, NVT_READ_MAX + 2);
        rx = nullptr;
    }
    if (dmaMemory) {
        if (dmaVirt) dmaMemory->complete();
        dmaMemory->release();
        dmaMemory = nullptr;
        dmaVirt = nullptr;
    }
    unmapRegion(smmuMapped);
    unmapRegion(qupMapped);
    unmapRegion(tlmmMapped);
    unmapRegion(gccMapped);
    OSSafeReleaseNULL(gpuPerfSvc);
    OSSafeReleaseNULL(gpuPerfSym);
    if (screenLock) {
        IOLockFree(screenLock);
        screenLock = nullptr;
    }
    IOService::free();
}
