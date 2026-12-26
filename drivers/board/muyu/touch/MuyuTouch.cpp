// SPDX-License-Identifier: BSD-2-Clause-Patent
// MuyuTouch: native macOS 27.3 direct multi-touch driver for Xiaomi Pad 7 Pro (muyu, SM8635 cliffs, NT36532E).
//
// Hardware bring-up sequence follows muyu-verified NativeNovatekTouch (UniXNU-muyu-17-build):
//   GCC wrap0 vote + SE4 RCG with CMD_ROOT_EN (BIT 1) -> TLMM GPIO16..19 = 0x84 (qup0_se4) ->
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
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <PianoPerfInput.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <Sm8750SmmuLock.h>
#ifdef KERNEL
#include <MuyuConfig.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include "../../../soc/display/common/PianoIrq.h"
extern "C" IOReturn armcpu_spi_set_enabled(uint32_t intid, bool enabled);
extern "C" void thread_set_thread_name(thread_t thread, const char *name);
SYSCTL_DECL(_machdep);
#endif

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
#include "TouchHelpers.h"
#include "TouchNative.h"
#include "TouchScreenHid.h"

using namespace muyutouch;

namespace {

constexpr size_t kDmaBytes = 64 * 1024;
constexpr uint64_t kAppsSmmuBase = 0x15000000ULL;
constexpr uint64_t kAppsSmmuSize = 0x100000ULL;
constexpr uint16_t kQupSmmuSid = 0xa3;
constexpr uint32_t kSmmuLockTag = 0x54434830u;   // 'TCH0'
constexpr uint64_t kGpuPerfThrottleNs = 8000000ULL;
constexpr uint64_t kGpuLookupRetryNs = 1000000000ULL;
constexpr uint64_t kActiveHoldWindowMs = 1000ULL;
constexpr uint64_t kLiveStatsIntervalMs = 1000ULL;
constexpr uint32_t kSpiIrqMaxTimeouts = 3u;
constexpr uint32_t kMaxIdleDiv = 8u;
#ifdef KERNEL
constexpr uint32_t kSpiEngineIntid = pianoirq::intid(TM_SE_GIC_SPI);   // 357 + 32 = 389
#endif
constexpr unsigned kActivePollMs = 2u;
constexpr unsigned kIdlePollMs = 6u;
constexpr unsigned kIrqWaitMs = 500u;
constexpr unsigned kErrorPollMs = 10u;
constexpr unsigned kWakeRetryMs = 50u;
constexpr unsigned kPeriodicLogFrames = 3000u;
constexpr unsigned kClockFallbackDlPeeks = 600u;
constexpr unsigned kClockFallbackIdPeeks = 1200u;
constexpr const char *kDisplayPowerKey = "piano-display-power";
constexpr const char *kDisplayPowerMessagesKey = "piano-display-power-messages";

enum class CacheOp { Clean, CleanInvalidate, Invalidate };

struct GccVoteGuard {
    bool held = false;

    explicit GccVoteGuard(uint32_t tag)
    {
        for (uint32_t i = 0; i < 5000u; ++i) {
            uint32_t expected = 0u;
            if (__atomic_compare_exchange_n(&sm8750_gcc_vote_owner, &expected, tag, false,
                                              __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                held = true;
                return;
            }
            IODelay(10u);
        }
    }

    ~GccVoteGuard()
    {
        if (held) {
            __atomic_store_n(&sm8750_gcc_vote_owner, 0u, __ATOMIC_RELEASE);
            held = false;
        }
    }

    GccVoteGuard(const GccVoteGuard &) = delete;
    GccVoteGuard &operator=(const GccVoteGuard &) = delete;
};

struct Region {
    IOMemoryMap *keep = nullptr;
    uintptr_t va = 0;
};

bool mapRegion(uint64_t phys, uint64_t length, Region &region)
{
    region.keep = nullptr;
    region.va = 0;
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) {
        return false;
    }
    region.keep = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (region.keep) {
        region.va = static_cast<uintptr_t>(region.keep->getVirtualAddress());
    }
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

uint32_t rd32(uintptr_t base, uint32_t reg)
{
    return *reinterpret_cast<volatile uint32_t *>(base + reg);
}

void wr32(uintptr_t base, uint32_t reg, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRd(void *ctx, uint32_t reg)
{
    return rd32(reinterpret_cast<uintptr_t>(ctx), reg);
}

void ioWr(void *ctx, uint32_t reg, uint32_t value)
{
    wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);
}

void ioDelayUs(void *, unsigned us)
{
    if (us > 50u) {
        IODelay(us);
        return;
    }
    static uint64_t cachedFreq = 0;
    uint64_t freq = __atomic_load_n(&cachedFreq, __ATOMIC_RELAXED);
    if (!freq) {
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
        if (!freq) {
            freq = 19200000ULL;
        }
        __atomic_store_n(&cachedFreq, freq, __ATOMIC_RELAXED);
    }
    uint64_t start = 0;
    uint64_t now = 0;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = (freq * us) / 1000000ULL + 1ULL;
    do {
        __asm__ volatile("yield\n\tisb\n\tmrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < ticks);
}

void smmuWr32(uintptr_t base, uint32_t off, uint32_t value)
{
    // Qualcomm Gunyah EL2 traps apps-SMMU MMIO and rejects stores from wzr.
    register uint32_t v asm("w9") = value;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy" :: "r"(v), "r"(base + off) : "memory");
}

void cacheRange(void *p, size_t len, CacheOp op)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t at = reinterpret_cast<uintptr_t>(p) & ~(line - 1);
    const uintptr_t end = reinterpret_cast<uintptr_t>(p) + len;
    for (; at < end; at += line) {
        if (op == CacheOp::Clean) {
            __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        } else if (op == CacheOp::CleanInvalidate) {
            __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
        } else {
            __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void dmaClean(void *, void *p, size_t len)
{
    cacheRange(p, len, CacheOp::Clean);
}

void dmaCleanInval(void *, void *p, size_t len)
{
    cacheRange(p, len, CacheOp::CleanInvalidate);
}

void dmaInval(void *, void *p, size_t len)
{
    cacheRange(p, len, CacheOp::Invalidate);
}

struct CsBus {
    uintptr_t se;
    struct geni_spi *spi;
};

int csBusXfer(void *ctx, const uint8_t *out, uint8_t *in, size_t len)
{
    CsBus *bus = static_cast<CsBus *>(ctx);
    auto rd = [bus](uint32_t reg) {
        return rd32(bus->se, reg);
    };
    auto wr = [bus](uint32_t reg, uint32_t value) {
        wr32(bus->se, reg, value);
    };
    auto delay = [](unsigned us) {
        ioDelayUs(nullptr, us);
    };
    if (geniCsCommand(rd, wr, delay, kSpiCsAssert) != CsResult::Ok) {
        return -1;
    }
    const int rc = geni_spi_transfer(bus->spi, out, in, len, 1);
    const CsResult deRc = geniCsCommand(rd, wr, delay, kSpiCsDeassert);
    return (rc || deRc != CsResult::Ok) ? -1 : 0;
}

void busDelayMs(void *, unsigned ms)
{
    IOSleep(ms);
}

uint32_t bootArgU32(const char *name, uint32_t fallback)
{
    uint32_t value = fallback;
    return PE_parse_boot_argn(name, &value, sizeof(value)) ? value : fallback;
}

uint64_t nowNs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

uint64_t nowMs()
{
    return nowNs() / 1000000ULL;
}

bool isFakeDisplay(IOService *svc)
{
    OSObject *roleObj = svc ? svc->copyProperty("NativeGopDisplayRole") : nullptr;
    const OSString *role = OSDynamicCast(OSString, roleObj);
    const bool fake = role && role->isEqualTo("piano-dp-fake");
    OSSafeReleaseNULL(roleObj);
    return fake;
}

bool isMarkedDisplay(IOService *svc)
{
    OSObject *obj = svc ? svc->copyProperty(kDisplayPowerMessagesKey) : nullptr;
    const OSBoolean *b = OSDynamicCast(OSBoolean, obj);
    const bool marked = b && b->isTrue();
    OSSafeReleaseNULL(obj);
    return marked;
}

int readDisplayPower(IOService *svc)
{
    if (!svc) {
        return static_cast<int>(DisplayPowerState::Unknown);
    }
    OSObject *obj = svc->copyProperty(kDisplayPowerKey);
    int state = static_cast<int>(DisplayPowerState::Unknown);
    if (const OSBoolean *b = OSDynamicCast(OSBoolean, obj)) {
        state = b->isTrue() ? static_cast<int>(DisplayPowerState::On) : static_cast<int>(DisplayPowerState::Off);
    } else if (const OSNumber *n = OSDynamicCast(OSNumber, obj)) {
        state = n->unsigned32BitValue() ? static_cast<int>(DisplayPowerState::On)
                                        : static_cast<int>(DisplayPowerState::Off);
    }
    OSSafeReleaseNULL(obj);
    return state;
}

bool panelDisplayUuid(char *out, size_t size)
{
    bool found = false;
    OSDictionary *match = IOService::serviceMatching("NativeGopDisplay");
    if (!match) {
        return false;
    }
    if (OSIterator *it = IOService::getMatchingServices(match)) {
        while (OSObject *o = it->getNextObject()) {
            IOService *svc = OSDynamicCast(IOService, o);
            if (!svc || isFakeDisplay(svc)) {
                continue;
            }
            OSObject *uuidObj = svc->copyProperty("IOMFBUUID");
            const OSString *u = OSDynamicCast(OSString, uuidObj);
            if (u && screenUuidValid(u->getCStringNoCopy())) {
                strlcpy(out, u->getCStringNoCopy(), size);
                found = true;
            }
            OSSafeReleaseNULL(uuidObj);
            if (found) {
                break;
            }
        }
        it->release();
    }
    match->release();
    return found;
}

#ifdef KERNEL
bool hasActiveCoreSlot(const struct nvt_touch_core *c)
{
    if (!c) {
        return false;
    }
    for (int s = 0; s < NVT_SLOTS; ++s) {
        if (c->slots[s].active) {
            return true;
        }
    }
    return false;
}

volatile uint32_t gSpiIrqEnabled = 1u;     // default 1 with StormGuard + timeout fallback to poll
volatile uint32_t gDozeRearmEnabled = 0u;  // default 0 (opt-in for live A/B)
volatile uint32_t gIdleDiv = 1u;           // default 1 (valid 1..8)
volatile uint32_t gActiveDiv = 1u;         // default 1 (valid 1..4; coalesces steady-state MOVE only)
volatile uint32_t gDeadband = 0u;          // default 0 (valid 0..512 HID units)
volatile uint32_t gMinIntervalUs = MoveLatchCoalescer::kDefaultMinIntervalUs; // default 7000 us (< 8293 us 120.585 Hz; valid 0..20000)
volatile uint32_t gUseHwTs = 1u;           // default 1 (handleReportWithTime; 0=handleReport)
constexpr uint32_t kMaxDeadband = 512u;

// Exact sub-millisecond wait on a TLMM GPIO IRQ generation counter using assert_wait_deadline().
// Eliminates the (remUs + 999u) / 1000u ceil-to-ms right drift when flushing MoveLatchCoalescer.
bool waitIrqUntilDeadline(pianoirq::tlmm::Pin &pin, uint32_t seen, uint64_t deadlineAbs)
{
    if (!pin.ok || !pin.s) {
        return false;
    }
    volatile uint32_t *gen = &pin.s->gen[pin.slot];
    if (pianoirq::generation(gen) != seen) {
        return true;
    }
    const wait_result_t wr = assert_wait_deadline(
        reinterpret_cast<event_t>(const_cast<uint32_t *>(gen)), THREAD_UNINT, deadlineAbs);
    if (pianoirq::generation(gen) != seen) {
        if (wr == THREAD_WAITING) {
            clear_wait(current_thread(), THREAD_AWAKENED);
        }
        return true;
    }
    if (wr != THREAD_WAITING) {
        return wr == THREAD_AWAKENED || pianoirq::generation(gen) != seen;
    }
    const wait_result_t r = thread_block(THREAD_CONTINUE_NULL);
    return r == THREAD_AWAKENED || pianoirq::generation(gen) != seen;
}

// Exact sub-millisecond sleep using assert_wait_deadline() (no IOSleep ms rounding drift).
void sleepUntilDeadline(uint64_t deadlineAbs)
{
    if (mach_absolute_time() >= deadlineAbs) {
        return;
    }
    uint32_t waitEvt = 0u;
    const wait_result_t r = assert_wait_deadline(reinterpret_cast<event_t>(&waitEvt), THREAD_UNINT, deadlineAbs);
    if (r == THREAD_WAITING) {
        (void)thread_block(THREAD_CONTINUE_NULL);
    }
}
#endif

}  // namespace

// ---- Native macOS 27.3 HID Touch Screen child device ----

class MuyuTouchScreenHID : public IOHIDDevice {
    OSDeclareDefaultStructors(MuyuTouchScreenHID)
public:
    IOReturn newReportDescriptor(IOMemoryDescriptor **d) const override
    {
        *d = IOBufferMemoryDescriptor::withBytes(kScreenDescriptor.bytes,
                                                 kScreenDescriptor.length, kIODirectionNone);
        return *d ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override
    {
        return OSString::withCString("SPI");
    }
    OSString *newManufacturerString() const override
    {
        return OSString::withCString("Xiaomi");
    }
    OSString *newProductString() const override
    {
        return OSString::withCString("NT36532E Touch Screen");
    }
    OSString *newSerialNumberString() const override
    {
        return OSString::withCString("MuyuTouchScreen");
    }
    OSNumber *newVendorIDNumber() const override
    {
        return OSNumber::withNumber(kScreenVendorId, 32);
    }
    OSNumber *newProductIDNumber() const override
    {
        return OSNumber::withNumber(kScreenProductId, 32);
    }
    OSNumber *newLocationIDNumber() const override
    {
        return OSNumber::withNumber(kScreenLocationId, 32);
    }
    OSNumber *newPrimaryUsagePageNumber() const override
    {
        return OSNumber::withNumber(kPageDigitizer, 32);
    }
    OSNumber *newPrimaryUsageNumber() const override
    {
        return OSNumber::withNumber(kUsageTouchScreen, 32);
    }
};

OSDefineMetaClassAndStructors(MuyuTouchScreenHID, IOHIDDevice)

// ---- Controller + Pump IOService ----

class MuyuTouchHID : public IOService {
    OSDeclareDefaultStructors(MuyuTouchHID)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                  void *param3, void *param4) override;

private:
    struct PumpStats {
        unsigned frames = 0;
        unsigned peeks = 0;
        unsigned directReads = 0;
        unsigned badHdr = 0;
        unsigned errors = 0;
        unsigned auxDropped = 0;
        unsigned lidDropped = 0;
        unsigned loggedTouches = 0;
        unsigned lastLog = 0;
        unsigned lastType = 0;
        unsigned fallbackStep = 0;
        int lastMn = 0;
        int lastMx = 0;
        int peakDmin = 0;
        int peakDmax = 0;
        int lastX = -1;
        int lastY = -1;
        uint64_t nextPropMs = 0;
        uint64_t nextDiagMs = 0;
        char lastLive[224] = {};
    };

    static bool eventServicePublished(void *target, void *refCon, IOService *service, IONotifier *notifier);
    static bool displayServicePublished(void *target, void *refCon, IOService *service, IONotifier *notifier);
    static IOReturn displayInterestHandler(void *target, void *refCon, UInt32 type,
                                           IOService *provider, void *arg, vm_size_t argSize);
    static void workerEntry(void *self, wait_result_t);
#ifdef KERNEL
    static void spiEngineIrq(void *ctx);
    static int waitSpiIrq(void *ctx, size_t len, int first);
    static int spiIrqSysctl(struct sysctl_oid *oid, void *arg1, int, struct sysctl_req *req);
    static int dozeRearmSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int idleDivSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int activeDivSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int deadbandSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int minIntervalUsSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int useHwTsSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req);
    static int statsSysctl(struct sysctl_oid *oid, void *arg1, int, struct sysctl_req *req);
    void registerSysctls();
    void unregisterSysctls();
    bool armSpiEngineIrq();
    void disarmSpiEngineIrq();
    void formatStats(char *buf, size_t size) const;
#endif

    void adoptDisplay(IOService *service);
    void updateDisplayPower(int next);
    bool isDisplayOff() const;
    bool isLidClosed(uint64_t nowMs);
    void wakePowerWaiters();
    bool publishNative(const char *uuid);
    void unpublishNative();
    bool deliverRawReport(const uint8_t bytes[kScreenReportBytes], uint64_t scanAbs);
    void deliverNative(const NativeOut &o, uint64_t scanAbs = 0);
    void submitNativeOut(const NativeOut &o, uint64_t scanAbs, uint64_t frameUs, uint32_t minIntervalUs, bool bypass);
    void flushPendingMove(uint64_t nowUs, bool force);
    uint32_t pendingWaitTimeoutUs(uint64_t nowUs, uint32_t minIntervalUs, uint32_t maxWaitMs) const;
    void cancelActiveTouches(bool paceRelease = false);
    void notifyGpuInput();
    bool clockOn();
    bool clockOff();
    bool drainSpiDma();
    bool setPads();
    bool armDma();
    bool openBus();
    bool initChip();
    bool bringUp();
    bool reinitHardware();
    void publishLiveStats(PumpStats &st, uint64_t now);
    void handleBadHeader(const uint8_t *header, PumpStats &st);
    void handlePumpFault(RecoveryPolicy &recovery, uint64_t now, unsigned frames, const char *reason,
                         unsigned &lastCounter, uint64_t &lastFrameNs);
    bool parkWhileDisplayOff(RecoveryPolicy &recovery, unsigned &lastCounter, uint64_t &lastFrameNs);
    bool dispatchFrame(const uint8_t *frame, int16_t *matrix, unsigned type, unsigned dtUs,
                       uint64_t scanAbs, bool computeDiag, PumpStats &st, bool *outDeltaWake = nullptr);
    void pump();
    void worker();

    Region gccMapped{};
    Region tlmmMapped{};
    Region qupMapped{};
    Region smmuMapped{};
    uintptr_t se = 0;
    uintptr_t wrapper = 0;
    IOBufferMemoryDescriptor *dmaMemory = nullptr;
    bool dmaPrepared = false;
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
    IOLock *displayLock = nullptr;
    IOLock *powerLock = nullptr;
    MuyuTouchScreenHID *screen = nullptr;
    IONotifier *eventPublished = nullptr;
    IONotifier *displayPublished = nullptr;
    IONotifier *displayInterest = nullptr;
    IOService *displaySvc = nullptr;
    uint32_t displayMarked = 0;
    int displayPower = static_cast<int>(DisplayPowerState::Unknown);
    uint32_t policyBlank = 0, panelBlank = 0;
    bool parked = false; // powerLock
    bool clocksOff = false;
    uint64_t lastContactMs = 0;
    uint64_t lastReportAbs = 0;
    IOBufferMemoryDescriptor *nativeReport = nullptr;
    uint32_t needWakeCheck = 0;

    pianoperf::InputNotifier thermalPerf;
    IOService *gpuPerfSvc = nullptr;
    const OSSymbol *gpuPerfSym = nullptr;
    uint64_t gpuPerfLastNs = 0;
    uint64_t gpuPerfLookupNs = 0;
    IOService *kbSvc = nullptr;
    uint64_t kbLookupMs = 0;
    uint64_t kbPollMs = 0;
    bool kbLidCached = false;
    uint32_t lidClosedOverride = 0;   // set via callPlatformFunction("MuyuTouchLidClosed", ...)
    uint32_t lidOverrideValid = 0;
    LidFeedGate lidGate{};
    volatile uint32_t statAuxDropped = 0;
    volatile uint32_t statLidDropped = 0;
    volatile uint64_t statNoiseFrames = 0;
    volatile uint64_t statRebaselines = 0;
    volatile uint64_t statPalmSuppressed = 0;
    NativeRouter nativeRouter{};
    ActiveMoveDivider activeMoveDiv{};
    MoveLatchCoalescer moveLatch{};
    ReportPacer reportPacer{};
    ReportTimingStats reportStats{};
    uint32_t lastActiveMask = 0;
    uint32_t rotMode = 0;
    uint32_t quit = 0;
    uint32_t running = 0;
    volatile uint32_t nativeSent = 0;
    volatile uint32_t nativeErrors = 0;
    volatile uint64_t statDupSkipped = 0;
#ifdef KERNEL
    pianoirq::SpiLine spiIrqLine{};
    volatile uint32_t spiIrqWaiting = 0;
    volatile uint32_t spiIrqFallback = 0;
    volatile uint32_t spiConsecTimeouts = 0;
    volatile uint32_t spiIrqEvent = 0;
    uint64_t spiDeadline = 0;
    volatile uint64_t spiIrqs = 0;
    volatile uint64_t spiTimeouts = 0;
    volatile uint32_t spiFallbacks = 0;
    volatile uint32_t dozeMode = 0;
    volatile uint32_t dozeRearms = 0;
    volatile uint64_t idleSkips = 0;
    volatile uint32_t statFrames = 0;
    volatile uint32_t statPeeks = 0;
    volatile uint32_t statDirectReads = 0;
    volatile uint64_t statJitterFrames = 0;
    volatile int32_t statJitterMax = 0;
    volatile int32_t statSmoothedMax = 0;
    volatile uint64_t statMerges = 0;
    volatile uint64_t statHoldsBridged = 0;
    volatile uint32_t statBadHdr = 0;
    volatile uint32_t tlmmIrqLive = 0;
    struct sysctl_oid oidSpiIrq{};
    struct sysctl_oid oidDozeRearm{};
    struct sysctl_oid oidIdleDiv{};
    struct sysctl_oid oidActiveDiv{};
    struct sysctl_oid oidDeadband{};
    struct sysctl_oid oidMinIntervalUs{};
    struct sysctl_oid oidUseHwTs{};
    struct sysctl_oid oidStats{};
    bool sysctlsRegistered = false;
#endif
    char statusText[160] = "init";
    void noteStatus(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

OSDefineMetaClassAndStructors(MuyuTouchHID, IOService)

#ifdef KERNEL
// SE4 SPI DMA level-high IRQ completion waiter.
// Mechanism reference: UniXNU-sheng/package/TouchProbe.cpp:727-772 (commit b33607ab68f27a16f64ddf6562a2d2d1a8f6eb66).
// Clean-room implementation using armcpu_spi_set_enabled() and pianoirq::SpiLine StormGuard.
void MuyuTouchHID::spiEngineIrq(void *ctx)
{
    auto *self = static_cast<MuyuTouchHID *>(ctx);
    if (!self) {
        return;
    }
    __atomic_fetch_add(&self->spiIrqs, 1u, __ATOMIC_RELAXED);
    (void)armcpu_spi_set_enabled(kSpiEngineIntid, false);
    __asm__ volatile("dsb sy" ::: "memory");
    if (!__atomic_load_n(&self->spiIrqWaiting, __ATOMIC_ACQUIRE)) {
        if (self->spiIrqLine.stray()) {
            __atomic_fetch_add(&self->spiFallbacks, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&self->spiIrqFallback, 1u, __ATOMIC_RELEASE);
        }
    }
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&self->spiIrqEvent)));
}

int MuyuTouchHID::waitSpiIrq(void *ctx, size_t len, int first)
{
    auto *self = static_cast<MuyuTouchHID *>(ctx);
    if (!self || !__atomic_load_n(&gSpiIrqEnabled, __ATOMIC_ACQUIRE) ||
        !self->spiIrqLine.live() || __atomic_load_n(&self->spiIrqFallback, __ATOMIC_ACQUIRE)) {
        return -1;
    }
    const uint64_t start = mach_absolute_time();
    if (first) {
        const uint32_t hz = self->spi.cur_speed_hz ? self->spi.cur_speed_hz : TM_SPI_ID_HZ;
        const uint64_t wireNs = (static_cast<uint64_t>(len) * 8000000000ULL) / hz;
        uint64_t ticks = 0;
        nanoseconds_to_absolutetime(wireNs + 15000000ULL, &ticks);
        self->spiDeadline = start + ticks;
    }
    if (start >= self->spiDeadline) {
        return 1;
    }
    // Line stays masked between waits; arm the waiter before unmasking so any asserted level wakes us.
    __atomic_store_n(&self->spiIrqWaiting, 1u, __ATOMIC_RELEASE);
    wait_result_t result = assert_wait_deadline(
        reinterpret_cast<event_t>(const_cast<uint32_t *>(&self->spiIrqEvent)), THREAD_UNINT, self->spiDeadline);
    if (result == THREAD_WAITING) {
        (void)armcpu_spi_set_enabled(kSpiEngineIntid, true);
        __asm__ volatile("dsb sy" ::: "memory");
        result = thread_block(THREAD_CONTINUE_NULL);
    }
    (void)armcpu_spi_set_enabled(kSpiEngineIntid, false);
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_store_n(&self->spiIrqWaiting, 0u, __ATOMIC_RELEASE);
    if (result == THREAD_AWAKENED) {
        __atomic_store_n(&self->spiConsecTimeouts, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_fetch_add(&self->spiTimeouts, 1u, __ATOMIC_RELAXED);
    const uint32_t consec = __atomic_add_fetch(&self->spiConsecTimeouts, 1u, __ATOMIC_ACQ_REL);
    if (consec >= kSpiIrqMaxTimeouts) {
        __atomic_fetch_add(&self->spiFallbacks, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&self->spiIrqFallback, 1u, __ATOMIC_RELEASE);
        IOLog("MuyuTouch: SE4 SPI DMA IRQ timed out %u times, falling back to poll\n", consec);
        return -1;
    }
    return 1;
}

bool MuyuTouchHID::armSpiEngineIrq()
{
    if (!se || !spi.use_dma) {
        spi.dma.wait_irq = nullptr;
        spi.dma.wait_ctx = nullptr;
        return false;
    }
    // Clear any latched engine/DMA status before enabling the handler.
    wr32(se, SE_GENI_M_IRQ_CLEAR, 0xffffffffu);
    wr32(se, SE_GENI_S_IRQ_CLEAR, 0xffffffffu);
    wr32(se, SE_DMA_TX_IRQ_CLR, 0xffffffffu);
    wr32(se, SE_DMA_RX_IRQ_CLR, 0xffffffffu);
    __atomic_store_n(&spiIrqWaiting, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&spiConsecTimeouts, 0u, __ATOMIC_RELEASE);
    if (!spiIrqLine.up) {
        const IOReturn rc = spiIrqLine.attach(kSpiEngineIntid, false, spiEngineIrq, this);
        if (rc != kIOReturnSuccess) {
            spi.dma.wait_irq = nullptr;
            spi.dma.wait_ctx = nullptr;
            IOLog("MuyuTouch: SE4 SPI DMA IRQ INTID %u unavailable (rc=%#x), using polled DMA\n",
                  kSpiEngineIntid, static_cast<unsigned>(rc));
            return false;
        }
    }
    (void)armcpu_spi_set_enabled(kSpiEngineIntid, false);
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_store_n(&spiIrqFallback, 0u, __ATOMIC_RELEASE);
    spi.dma.wait_irq = waitSpiIrq;
    spi.dma.wait_ctx = this;
    IOLog("MuyuTouch: SE4 SPI DMA IRQ INTID %u attached (target_cpu=%u spread=%u en=%u)\n",
          kSpiEngineIntid, spiIrqLine.targetCpu, spiIrqLine.spreadApplied ? 1u : 0u,
          __atomic_load_n(&gSpiIrqEnabled, __ATOMIC_ACQUIRE));
    return true;
}

void MuyuTouchHID::disarmSpiEngineIrq()
{
    spi.dma.wait_irq = nullptr;
    spi.dma.wait_ctx = nullptr;
    if (spiIrqLine.up) {
        (void)armcpu_spi_set_enabled(kSpiEngineIntid, false);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    __atomic_store_n(&spiIrqWaiting, 0u, __ATOMIC_RELEASE);
}

void MuyuTouchHID::formatStats(char *buf, size_t size) const
{
    const bool spiOn = spiIrqLine.live() && __atomic_load_n(&gSpiIrqEnabled, __ATOMIC_ACQUIRE) &&
                       !__atomic_load_n(&spiIrqFallback, __ATOMIC_ACQUIRE);
    const bool tlmmOn = __atomic_load_n(&tlmmIrqLive, __ATOMIC_ACQUIRE) != 0u;
    const char *mode = (spiOn && tlmmOn) ? "spi-irq+tlmm" : spiOn ? "spi-irq" : tlmmOn ? "tlmm-irq" : "poll";
    const uint64_t totalCoalesced =
        __atomic_load_n(&activeMoveDiv.coalesced, __ATOMIC_RELAXED) +
        __atomic_load_n(&moveLatch.coalesced, __ATOMIC_RELAXED);
    snprintf(buf, size,
             "spi_irq_on=%u spi_irqs=%llu spi_timeouts=%llu spi_fallbacks=%u "
             "doze_mode=%u doze_rearms=%u idle_skips=%llu frames=%u peeks=%u direct_reads=%u page_writes=%u mode=%s "
             "jitter_frames=%llu jitter_max=%d smoothed_max=%d merges=%llu holds_bridged=%llu bad_hdr=%u "
             "active_div=%u active_coalesced=%llu native_sent=%u dup_skipped=%llu "
             "min_interval_us=%u min_inter_report_us=%llu bursts_under_6ms=%llu reports_per_sec=%u "
             "deadband=%u use_hw_ts=%u aux_dropped=%u lid_dropped=%u "
             "downs=%u ups=%u palms=%u cancels=%u pacer_q=%llu pacer_drop=%llu "
             "noise_frames=%llu rebaselines=%llu palm_supp=%llu",
             spiOn ? 1u : 0u,
             static_cast<unsigned long long>(__atomic_load_n(&spiIrqs, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&spiTimeouts, __ATOMIC_RELAXED)),
             __atomic_load_n(&spiFallbacks, __ATOMIC_RELAXED),
             __atomic_load_n(&dozeMode, __ATOMIC_RELAXED),
             __atomic_load_n(&dozeRearms, __ATOMIC_RELAXED),
             static_cast<unsigned long long>(__atomic_load_n(&idleSkips, __ATOMIC_RELAXED)),
             __atomic_load_n(&statFrames, __ATOMIC_RELAXED),
             __atomic_load_n(&statPeeks, __ATOMIC_RELAXED),
             __atomic_load_n(&statDirectReads, __ATOMIC_RELAXED),
             chip.page_writes,
             mode,
             static_cast<unsigned long long>(__atomic_load_n(&statJitterFrames, __ATOMIC_RELAXED)),
             __atomic_load_n(&statJitterMax, __ATOMIC_RELAXED),
             __atomic_load_n(&statSmoothedMax, __ATOMIC_RELAXED),
             static_cast<unsigned long long>(__atomic_load_n(&statMerges, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&statHoldsBridged, __ATOMIC_RELAXED)),
             __atomic_load_n(&statBadHdr, __ATOMIC_RELAXED),
             __atomic_load_n(&gActiveDiv, __ATOMIC_ACQUIRE),
             static_cast<unsigned long long>(totalCoalesced),
             __atomic_load_n(&nativeSent, __ATOMIC_RELAXED),
             static_cast<unsigned long long>(__atomic_load_n(&statDupSkipped, __ATOMIC_RELAXED)),
             __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE),
             static_cast<unsigned long long>(__atomic_load_n(&reportStats.minInterReportUs, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&reportStats.burstsUnder6ms, __ATOMIC_RELAXED)),
             __atomic_load_n(&reportStats.reportsPerSec, __ATOMIC_RELAXED),
             __atomic_load_n(&gDeadband, __ATOMIC_ACQUIRE),
             __atomic_load_n(&gUseHwTs, __ATOMIC_ACQUIRE),
             __atomic_load_n(&statAuxDropped, __ATOMIC_RELAXED),
             __atomic_load_n(&statLidDropped, __ATOMIC_RELAXED),
             nativeRouter.downs,
             nativeRouter.ups,
             nativeRouter.palms,
             nativeRouter.cancels,
             static_cast<unsigned long long>(__atomic_load_n(&reportPacer.queued, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&reportPacer.dropped, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&statNoiseFrames, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&statRebaselines, __ATOMIC_RELAXED)),
             static_cast<unsigned long long>(__atomic_load_n(&statPalmSuppressed, __ATOMIC_RELAXED)));
}

int MuyuTouchHID::spiIrqSysctl(struct sysctl_oid *oid, void *arg1, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gSpiIrqEnabled, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value != 0 && value != 1) {
        return EINVAL;
    }
    __atomic_store_n(&gSpiIrqEnabled, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    if (value == 1) {
        if (auto *self = static_cast<MuyuTouchHID *>(arg1)) {
            __atomic_store_n(&self->spiIrqFallback, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&self->spiConsecTimeouts, 0u, __ATOMIC_RELEASE);
        }
    }
    return 0;
}

int MuyuTouchHID::dozeRearmSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gDozeRearmEnabled, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value != 0 && value != 1) {
        return EINVAL;
    }
    __atomic_store_n(&gDozeRearmEnabled, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::idleDivSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gIdleDiv, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value < 1 || value > static_cast<int>(kMaxIdleDiv)) {
        return EINVAL;
    }
    __atomic_store_n(&gIdleDiv, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::activeDivSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gActiveDiv, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value < 1 || value > static_cast<int>(ActiveMoveDivider::kMaxDiv)) {
        return EINVAL;
    }
    __atomic_store_n(&gActiveDiv, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::deadbandSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gDeadband, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value < 0 || value > static_cast<int>(kMaxDeadband)) {
        return EINVAL;
    }
    __atomic_store_n(&gDeadband, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::minIntervalUsSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value < 0 || value > static_cast<int>(MoveLatchCoalescer::kMaxMinIntervalUs)) {
        return EINVAL;
    }
    __atomic_store_n(&gMinIntervalUs, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::useHwTsSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req)
{
    if (req->newptr && !kauth_cred_issuser(kauth_cred_get())) {
        return EPERM;
    }
    int value = static_cast<int>(__atomic_load_n(&gUseHwTs, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oid, &value, 0, req);
    if (err || !req->newptr) {
        return err;
    }
    if (value != 0 && value != 1) {
        return EINVAL;
    }
    __atomic_store_n(&gUseHwTs, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    return 0;
}

int MuyuTouchHID::statsSysctl(struct sysctl_oid *, void *arg1, int, struct sysctl_req *req)
{
    const auto *self = static_cast<const MuyuTouchHID *>(arg1);
    if (!self) {
        return ENODEV;
    }
    char buf[1024];
    self->formatStats(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

void MuyuTouchHID::registerSysctls()
{
    if (sysctlsRegistered) {
        return;
    }
    bzero(&oidSpiIrq, sizeof(oidSpiIrq));
    oidSpiIrq.oid_parent = &sysctl__machdep_children;
    oidSpiIrq.oid_number = OID_AUTO;
    oidSpiIrq.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidSpiIrq.oid_arg1 = this;
    oidSpiIrq.oid_name = "muyu_touch_spi_irq";
    oidSpiIrq.oid_handler = spiIrqSysctl;
    oidSpiIrq.oid_fmt = "I";
    oidSpiIrq.oid_descr = "MuyuTouch SE4 SPI DMA IRQ wait (0=poll, 1=IRQ with StormGuard fallback)";
    oidSpiIrq.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidSpiIrq);

    bzero(&oidDozeRearm, sizeof(oidDozeRearm));
    oidDozeRearm.oid_parent = &sysctl__machdep_children;
    oidDozeRearm.oid_number = OID_AUTO;
    oidDozeRearm.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidDozeRearm.oid_name = "muyu_touch_doze_rearm";
    oidDozeRearm.oid_handler = dozeRearmSysctl;
    oidDozeRearm.oid_fmt = "I";
    oidDozeRearm.oid_descr = "MuyuTouch NT36532E active-doze re-arm after 3s idle (0=off, 1=on)";
    oidDozeRearm.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidDozeRearm);

    bzero(&oidIdleDiv, sizeof(oidIdleDiv));
    oidIdleDiv.oid_parent = &sysctl__machdep_children;
    oidIdleDiv.oid_number = OID_AUTO;
    oidIdleDiv.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidIdleDiv.oid_name = "muyu_touch_idle_div";
    oidIdleDiv.oid_handler = idleDivSysctl;
    oidIdleDiv.oid_fmt = "I";
    oidIdleDiv.oid_descr = "MuyuTouch idle THP read-rate divider after 3s idle (1..8)";
    oidIdleDiv.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidIdleDiv);

    bzero(&oidActiveDiv, sizeof(oidActiveDiv));
    oidActiveDiv.oid_parent = &sysctl__machdep_children;
    oidActiveDiv.oid_number = OID_AUTO;
    oidActiveDiv.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidActiveDiv.oid_name = "muyu_touch_active_div";
    oidActiveDiv.oid_handler = activeDivSysctl;
    oidActiveDiv.oid_fmt = "I";
    oidActiveDiv.oid_descr = "MuyuTouch steady-state MOVE report divider (1..4; DOWN/UP always immediate)";
    oidActiveDiv.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidActiveDiv);

    bzero(&oidDeadband, sizeof(oidDeadband));
    oidDeadband.oid_parent = &sysctl__machdep_children;
    oidDeadband.oid_number = OID_AUTO;
    oidDeadband.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidDeadband.oid_name = "muyu_touch_deadband";
    oidDeadband.oid_handler = deadbandSysctl;
    oidDeadband.oid_fmt = "I";
    oidDeadband.oid_descr = "MuyuTouch stationary MOVE deadband in HID units (0..512; default 0)";
    oidDeadband.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidDeadband);

    bzero(&oidMinIntervalUs, sizeof(oidMinIntervalUs));
    oidMinIntervalUs.oid_parent = &sysctl__machdep_children;
    oidMinIntervalUs.oid_number = OID_AUTO;
    oidMinIntervalUs.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidMinIntervalUs.oid_name = "muyu_touch_min_interval_us";
    oidMinIntervalUs.oid_handler = minIntervalUsSysctl;
    oidMinIntervalUs.oid_fmt = "I";
    oidMinIntervalUs.oid_descr = "MuyuTouch latching MOVE min interval in us (0..20000; default 8333; 0=off)";
    oidMinIntervalUs.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidMinIntervalUs);

    bzero(&oidUseHwTs, sizeof(oidUseHwTs));
    oidUseHwTs.oid_parent = &sysctl__machdep_children;
    oidUseHwTs.oid_number = OID_AUTO;
    oidUseHwTs.oid_kind = static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidUseHwTs.oid_name = "muyu_touch_use_hw_ts";
    oidUseHwTs.oid_handler = useHwTsSysctl;
    oidUseHwTs.oid_fmt = "I";
    oidUseHwTs.oid_descr = "MuyuTouch HID report timestamp mode (1=handleReportWithTime, 0=handleReport)";
    oidUseHwTs.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidUseHwTs);

    bzero(&oidStats, sizeof(oidStats));
    oidStats.oid_parent = &sysctl__machdep_children;
    oidStats.oid_number = OID_AUTO;
    oidStats.oid_kind = static_cast<int>(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oidStats.oid_arg1 = this;
    oidStats.oid_name = "muyu_touch_stats";
    oidStats.oid_handler = statsSysctl;
    oidStats.oid_fmt = "A";
    oidStats.oid_descr = "MuyuTouch SPI DMA IRQ, doze, and idle-power statistics";
    oidStats.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oidStats);

    sysctlsRegistered = true;
}

void MuyuTouchHID::unregisterSysctls()
{
    if (!sysctlsRegistered) {
        return;
    }
    sysctl_unregister_oid(&oidStats);
    sysctl_unregister_oid(&oidUseHwTs);
    sysctl_unregister_oid(&oidMinIntervalUs);
    sysctl_unregister_oid(&oidDeadband);
    sysctl_unregister_oid(&oidActiveDiv);
    sysctl_unregister_oid(&oidIdleDiv);
    sysctl_unregister_oid(&oidDozeRearm);
    sysctl_unregister_oid(&oidSpiIrq);
    oidStats.oid_arg1 = nullptr;
    oidSpiIrq.oid_arg1 = nullptr;
    sysctlsRegistered = false;
}
#endif

void MuyuTouchHID::noteStatus(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(statusText, sizeof(statusText), fmt, ap);
    va_end(ap);
    setProperty("MuyuTouchStatus", statusText);
    IOLog("MuyuTouch: %s\n", statusText);
}

bool MuyuTouchHID::isDisplayOff() const
{
    return __atomic_load_n(&displayPower, __ATOMIC_ACQUIRE) == static_cast<int>(DisplayPowerState::Off) ||
           __atomic_load_n(&panelBlank, __ATOMIC_ACQUIRE) != 0u ||
           __atomic_load_n(&policyBlank, __ATOMIC_ACQUIRE) != 0u;
}

bool MuyuTouchHID::isLidClosed(uint64_t nowMs)
{
    if (__atomic_load_n(&lidOverrideValid, __ATOMIC_ACQUIRE) != 0u) {
        return __atomic_load_n(&lidClosedOverride, __ATOMIC_ACQUIRE) != 0u;
    }
#ifdef KERNEL
    if (kbPollMs != 0u && nowMs >= kbPollMs && (nowMs - kbPollMs) < 200u) {
        return kbLidCached;
    }
    kbPollMs = nowMs;
    if (!kbSvc) {
        if (kbLookupMs == 0u || nowMs < kbLookupMs || (nowMs - kbLookupMs) >= 2000u) {
            kbLookupMs = nowMs;
            OSDictionary *match = IOService::serviceMatching("MuyuKeyboard");
            if (match) {
                kbSvc = IOService::copyMatchingService(match);
                match->release();
            }
        }
    }
    if (!kbSvc) {
        kbLidCached = false;
        return false;
    }
    OSObject *prop = kbSvc->copyProperty("muyu-keyboard-hall");
    const OSString *str = OSDynamicCast(OSString, prop);
    kbLidCached = str && str->isEqualTo("closed");
    OSSafeReleaseNULL(prop);
    return kbLidCached;
#else
    (void)nowMs;
    return false;
#endif
}

void MuyuTouchHID::updateDisplayPower(int next)
{
    const uint32_t prevBlank =
        (next == static_cast<int>(DisplayPowerState::On)) ? __atomic_exchange_n(&policyBlank, 0u, __ATOMIC_ACQ_REL) : 0u;
    const int prev = __atomic_exchange_n(&displayPower, next, __ATOMIC_ACQ_REL);
    if (prev != next || prevBlank != 0u) {
        if (next == static_cast<int>(DisplayPowerState::On) &&
            (prev == static_cast<int>(DisplayPowerState::Off) || prevBlank != 0u)) {
            __atomic_store_n(&needWakeCheck, 1u, __ATOMIC_RELEASE);
        }
        wakePowerWaiters();
    }
}

IOReturn MuyuTouchHID::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                            void *param3, void *param4)
{
    if (functionName && functionName->isEqualTo("PianoTouchContact")) {
        if (!param1) return kIOReturnBadArgument;
        *static_cast<uint64_t *>(param1) = __atomic_load_n(&lastContactMs, __ATOMIC_ACQUIRE);
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("PianoTouchPanel")) {
        if (!__atomic_load_n(&running, __ATOMIC_ACQUIRE)) return kIOReturnSuccess;
        if (!powerLock) return kIOReturnNotReady;
        IOLockLock(powerLock);
        __atomic_store_n(&panelBlank, param1 ? 0u : 1u, __ATOMIC_RELEASE);
        IOLockWakeup(powerLock, &displayPower, false);
        uint64_t deadline;
        clock_interval_to_deadline(250, kMillisecondScale, &deadline);
        while (!param1 && !parked && __atomic_load_n(&running, __ATOMIC_ACQUIRE) &&
               __atomic_load_n(&panelBlank, __ATOMIC_ACQUIRE)) {
            if (IOLockSleepDeadline(powerLock, &displayPower, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
        }
        const bool ok = param1 || (parked && __atomic_load_n(&panelBlank, __ATOMIC_ACQUIRE));
        if (!ok) __atomic_store_n(&panelBlank, 0u, __ATOMIC_RELEASE);
        IOLockUnlock(powerLock);
        return ok ? kIOReturnSuccess : kIOReturnTimeout;
    }
    if (functionName && functionName->isEqualTo("MuyuTouchBlank")) {
        const uint32_t blank = param1 != nullptr ? 1u : 0u;
        const uint32_t prev = __atomic_exchange_n(&policyBlank, blank, __ATOMIC_ACQ_REL);
        if (prev != blank) {
            if (!blank) {
                __atomic_store_n(&needWakeCheck, 1u, __ATOMIC_RELEASE);
            }
            wakePowerWaiters();
            IOLog("MuyuTouch: policy blank %u\n", blank);
        }
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("MuyuTouchLidClosed")) {
        const uint32_t closed = param1 != nullptr ? 1u : 0u;
        __atomic_store_n(&lidClosedOverride, closed, __ATOMIC_RELEASE);
        __atomic_store_n(&lidOverrideValid, 1u, __ATOMIC_RELEASE);
        return kIOReturnSuccess;
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

void MuyuTouchHID::wakePowerWaiters()
{
    if (!powerLock) {
        return;
    }
    IOLockLock(powerLock);
    IOLockWakeup(powerLock, &displayPower, false);
    IOLockUnlock(powerLock);
}

bool MuyuTouchHID::eventServicePublished(void *target, void *, IOService *service, IONotifier *)
{
    auto *self = static_cast<MuyuTouchHID *>(target);
    for (IOService *provider = service->getProvider(); provider; provider = provider->getProvider()) {
        if (OSDynamicCast(MuyuTouchScreenHID, provider)) {
            auto flag = [service](const char *key) {
                OSObject *o = service->copyProperty(key);
                const int val = (o == kOSBooleanTrue) ? 1 : (o == kOSBooleanFalse) ? 0 : -1;
                OSSafeReleaseNULL(o);
                return val;
            };
            const char *driver = service->getMetaClass()->getClassName();
            const int dispInt = flag("DisplayIntegrated");
            const int builtIn = flag("Built-In");

            OSObject *digObj = service->copyProperty("Digitizer");
            const OSDictionary *dig = OSDynamicCast(OSDictionary, digObj);
            const OSObject *cd = dig ? dig->getObject("collectionDispatch") : nullptr;
            const int coll = (cd == kOSBooleanTrue) ? 1 : (cd == kOSBooleanFalse) ? 0 : -1;
            OSSafeReleaseNULL(digObj);

            OSObject *pgObj = service->copyProperty("PrimaryUsagePage");
            const OSNumber *pg = OSDynamicCast(OSNumber, pgObj);
            const uint32_t usagePage = pg ? pg->unsigned32BitValue() : 0u;
            OSSafeReleaseNULL(pgObj);

            OSObject *usObj = service->copyProperty("PrimaryUsage");
            const OSNumber *us = OSDynamicCast(OSNumber, usObj);
            const uint32_t usage = us ? us->unsigned32BitValue() : 0u;
            OSSafeReleaseNULL(usObj);

            OSObject *uuidObj = provider->copyProperty("displayUUID");
            OSString *uuid = OSDynamicCast(OSString, uuidObj);
            const char *loggedUuid = "none";
            if (uuid) {
                service->setProperty("displayUUID", uuid);
                loggedUuid = uuid->getCStringNoCopy();
            }
            char evBuf[160];
            snprintf(evBuf, sizeof(evBuf), "%s dispInt=%d builtIn=%d coll=%d usage=%#x/%#x uuid=%s",
                     driver, dispInt, builtIn, coll, usagePage, usage, loggedUuid);
            OSSafeReleaseNULL(uuidObj);

            self->setProperty("MuyuTouchEventService", evBuf);
            IOLog("MuyuTouch: event service %s\n", evBuf);
            break;
        }
    }
    return true;
}

bool MuyuTouchHID::displayServicePublished(void *target, void *, IOService *service, IONotifier *)
{
    static_cast<MuyuTouchHID *>(target)->adoptDisplay(service);
    return true;
}

IOReturn MuyuTouchHID::displayInterestHandler(void *target, void *, UInt32 type,
                                              IOService *provider, void *arg, vm_size_t)
{
    if (type != kIOMessageServicePropertyChange) {
        return kIOReturnUnsupported;
    }
    const char *name = static_cast<const char *>(arg);
    if (!name || strcmp(name, kDisplayPowerKey) != 0) {
        return kIOReturnSuccess;
    }
    auto *self = static_cast<MuyuTouchHID *>(target);
    self->updateDisplayPower(readDisplayPower(provider));
    return kIOReturnSuccess;
}

void MuyuTouchHID::adoptDisplay(IOService *service)
{
    if (!service || isFakeDisplay(service) || !displayLock) {
        return;
    }
    const bool marked = isMarkedDisplay(service);
    IOLockLock(displayLock);
    if (service == displaySvc || (displaySvc != nullptr && (displayMarked || !marked))) {
        IOLockUnlock(displayLock);
        return;
    }
    IOService *oldDisplay = displaySvc;
    IONotifier *oldInterest = displayInterest;
    service->retain();
    displaySvc = service;
    displayMarked = marked ? 1u : 0u;
    displayInterest = service->registerInterest(gIOGeneralInterest, displayInterestHandler, this, nullptr);
    IOLockUnlock(displayLock);

    if (oldInterest) {
        oldInterest->remove();
    }
    OSSafeReleaseNULL(oldDisplay);

    updateDisplayPower(readDisplayPower(service));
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
    if (uuid && uuid[0]) {
        s->setProperty("displayUUID", uuid);
    }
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
    nativeReset(nativeRouter);
    reportPacer.reset();
    IOLockLock(screenLock);
    screen = s;
    IOLockUnlock(screenLock);
    IOLog("MuyuTouch: native touch screen published (%u-byte descriptor, displayUUID=%s)\n",
          kScreenDescriptor.length, (uuid && uuid[0]) ? uuid : "none");
    return true;
}

void MuyuTouchHID::unpublishNative()
{
    if (!screenLock) {
        return;
    }
    IOLockLock(screenLock);
    MuyuTouchScreenHID *old = screen;
    screen = nullptr;
    IOLockUnlock(screenLock);
    if (old) {
        old->terminate(kIOServiceSynchronous);
        old->release();
    }
}

void MuyuTouchHID::notifyGpuInput()
{
    const uint64_t now = nowNs();
    if (gpuPerfLastNs && now - gpuPerfLastNs < kGpuPerfThrottleNs) {
        return;
    }
    gpuPerfLastNs = now;
    if (!gpuPerfSvc) {
        if (gpuPerfLookupNs && now - gpuPerfLookupNs < kGpuLookupRetryNs) {
            return;
        }
        gpuPerfLookupNs = now;
        OSDictionary *match = IOService::serviceMatching("MuyuGpu");
        if (match) {
            gpuPerfSvc = IOService::copyMatchingService(match);
            match->release();
        }
        if (!gpuPerfSvc) {
            return;
        }
    }
    if (gpuPerfSvc->isInactive()) {
        return;
    }
    if (!gpuPerfSym) {
        gpuPerfSym = OSSymbol::withCStringNoCopy("piano-perf-input");
    }
    if (gpuPerfSym) {
        gpuPerfSvc->callPlatformFunction(gpuPerfSym, false, reinterpret_cast<void *>(uintptr_t(1u)),
                                         nullptr, nullptr, nullptr);
    }
}

bool MuyuTouchHID::deliverRawReport(const uint8_t bytes[kScreenReportBytes], uint64_t scanAbs)
{
    // Only the pump submits these synchronous HID reports.
    auto *report = nativeReport;
    memcpy(report->getBytesNoCopy(), bytes, kScreenReportBytes);
    MuyuTouchScreenHID *target = nullptr;
    if (screenLock) {
        IOLockLock(screenLock);
        target = screen;
        if (target) {
            target->retain();
        }
        IOLockUnlock(screenLock);
    }
    const uint64_t now = mach_absolute_time();
    uint64_t ts = scanAbs ? scanAbs : now;
#ifdef KERNEL
    const bool useHwTs = shouldUseHwTimestamp(__atomic_load_n(&gUseHwTs, __ATOMIC_ACQUIRE));
#else
    const bool useHwTs = true;
#endif
    if (useHwTs) {
        if (ts <= lastReportAbs) {
            ts = lastReportAbs + 1u;
        }
        lastReportAbs = ts;
    }
    const IOReturn rc = target
        ? (useHwTs ? target->handleReportWithTime(ts, report) : target->handleReport(report))
        : kIOReturnOffline;
    if (target) {
        target->release();
    }
    if (rc == kIOReturnOffline) {
        return false;
    }
    __atomic_add_fetch(&nativeSent, 1u, __ATOMIC_RELAXED);
    uint64_t deliverNs = 0;
    absolutetime_to_nanoseconds(now, &deliverNs);
    const uint64_t deliverUs = deliverNs / 1000ULL;
    reportPacer.recordDelivered(bytes, deliverUs);
    reportStats.recordDelivery(deliverUs);
    if (rc == kIOReturnSuccess) {
        return true;
    }
    if (__atomic_add_fetch(&nativeErrors, 1u, __ATOMIC_RELAXED) <= 5) {
        IOLog("MuyuTouch: handleReport %#x\n", rc);
    }
    return false;
}

void MuyuTouchHID::deliverNative(const NativeOut &o, uint64_t scanAbs)
{
    bool delivered = false;
    for (unsigned i = 0; i < o.count; ++i) {
        if (deliverRawReport(o.report[i], scanAbs)) {
            delivered = true;
        }
    }
    if (delivered) {
        thermalPerf.notify(pianoperf::kTouch);
        notifyGpuInput();
    }
}

void MuyuTouchHID::submitNativeOut(const NativeOut &o, uint64_t scanAbs, uint64_t frameUs,
                                   uint32_t minIntervalUs, bool bypass)
{
    if (o.count == 0u) {
        return;
    }
    // Live A/B toggle: minIntervalUs == 0 disables both MoveLatchCoalescer and ReportPacer.
    if (minIntervalUs == 0u) {
        moveLatch.hasPending = false;
        reportPacer.clearPending();
        deliverNative(o, scanAbs);
        return;
    }
    // Unify MoveLatchCoalescer & ReportPacer on one post-SPI delivery clock domain (nowUs) so
    // pre-SPI scanAbs (~2.5 ms earlier) cannot shift elapsed time negative and falsely latch
    // steady 120 Hz MOVE frames; scanAbs is still preserved untouched for handleReportWithTime().
    (void)frameUs;
    const uint64_t nowUs = nowNs() / 1000ULL;
    if (!bypass && o.count == 1u) {
        if (reportPacer.hasPending()) {
            // Preserve strict FIFO ordering without dropping the MOVE or advancing lastDeliverUs.
            moveLatch.latchMove(o.report[0], scanAbs, nowUs);
            return;
        }
        if (moveLatch.submitMove(o.report[0], scanAbs, nowUs, minIntervalUs, false)) {
            if (deliverRawReport(o.report[0], scanAbs)) {
                thermalPerf.notify(pianoperf::kTouch);
                notifyGpuInput();
            }
        }
        return;
    }
    // Edge / multi-report transition (DOWN, UP, Palm cancel+release, mask change):
    // drop any stale latched MOVE so it can never be emitted after an edge, and enforce
    // >= minIntervalUs spacing across ALL reports (never sending report[0]+report[1] 40 us apart).
    moveLatch.hasPending = false;
    moveLatch.pendingScanAbs = 0;
    moveLatch.pendingScanUs = 0;
    moveLatch.havePendingScanUs = false;
    unsigned startIdx = 0u;
    if (!reportPacer.hasPending() && reportPacer.canDeliverNow(nowUs, minIntervalUs)) {
        const bool sent = deliverRawReport(o.report[0], scanAbs);
        if (sent) {
            thermalPerf.notify(pianoperf::kTouch);
            notifyGpuInput();
        }
        moveLatch.lastDeliverUs = nowUs;
        moveLatch.haveLastDeliver = true;
        startIdx = 1u;
    }
    for (unsigned i = startIdx; i < o.count; ++i) {
        reportPacer.enqueueReport(o.report[i], scanAbs, nowUs);
    }
}

void MuyuTouchHID::flushPendingMove(uint64_t nowUs, bool force)
{
#ifdef KERNEL
    const uint32_t minIntervalUs = __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE);
#else
    const uint32_t minIntervalUs = MoveLatchCoalescer::kDefaultMinIntervalUs;
#endif
    uint8_t report[kScreenReportBytes];
    uint64_t scanAbs = 0;
    if (reportPacer.hasPending()) {
        if (reportPacer.popDue(nowUs, minIntervalUs, force, report, scanAbs)) {
            if (deliverRawReport(report, scanAbs)) {
                thermalPerf.notify(pianoperf::kTouch);
                notifyGpuInput();
            }
            moveLatch.lastDeliverUs = nowUs;
            moveLatch.haveLastDeliver = true;
        }
        return;
    }
    if (moveLatch.flushDue(nowUs, minIntervalUs, force, report, scanAbs)) {
        if (deliverRawReport(report, scanAbs)) {
            thermalPerf.notify(pianoperf::kTouch);
            notifyGpuInput();
        }
    }
}

uint32_t MuyuTouchHID::pendingWaitTimeoutUs(uint64_t nowUs, uint32_t minIntervalUs, uint32_t maxWaitMs) const
{
    if (reportPacer.hasPending()) {
        return reportPacer.waitTimeoutUs(nowUs, minIntervalUs, maxWaitMs);
    }
    if (moveLatch.hasPending) {
        return moveLatch.waitTimeoutUs(nowUs, minIntervalUs, maxWaitMs);
    }
    return maxWaitMs > (0xffffffffu / 1000u) ? 0xffffffffu : (maxWaitMs * 1000u);
}

void MuyuTouchHID::cancelActiveTouches(bool paceRelease)
{
    activeMoveDiv.reset();
    moveLatch.reset();
    lastActiveMask = 0u;
    reportPacer.clearPending();
    uint8_t cancelRep[kScreenReportBytes] = {};
    uint8_t releaseRep[kScreenReportBytes] = {};
    const unsigned wireCount = reportPacer.buildCancelFromWire(cancelRep, releaseRep);
    if (!nativeIdle(nativeRouter)) {
        NativeOut no;
        nativeCancel(nativeRouter, no);
    }
    if (wireCount == 0u) {
        reportPacer.reset();
        return;
    }
#ifdef KERNEL
    const uint32_t minIntervalUs = __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE);
#else
    const uint32_t minIntervalUs = MoveLatchCoalescer::kDefaultMinIntervalUs;
#endif
    if (paceRelease && minIntervalUs > 0u) {
        const uint64_t nowUs = nowNs() / 1000ULL;
        if (reportPacer.canDeliverNow(nowUs, minIntervalUs)) {
            if (deliverRawReport(cancelRep, 0)) {
                thermalPerf.notify(pianoperf::kTouch);
                notifyGpuInput();
            }
            moveLatch.lastDeliverUs = nowUs;
            moveLatch.haveLastDeliver = true;
            if (wireCount > 1u) {
                reportPacer.enqueueReport(releaseRep, 0, nowUs);
            }
        } else {
            reportPacer.enqueueReport(cancelRep, 0, nowUs);
            if (wireCount > 1u) {
                reportPacer.enqueueReport(releaseRep, 0, nowUs);
            }
        }
        return;
    }
    const bool d0 = deliverRawReport(cancelRep, 0);
    const bool d1 = (wireCount > 1u) ? deliverRawReport(releaseRep, 0) : false;
    if (d0 || d1) {
        thermalPerf.notify(pianoperf::kTouch);
        notifyGpuInput();
    }
    reportPacer.reset();
}

bool MuyuTouchHID::clockOn()
{
    if (!gccMapped.va) {
        return false;
    }
    // Vote GPLL0 (feeds wrap0 core/AHB branches) and all wrap0 branches (CORE_2X, CORE, M_AHB, S_AHB, S4).
    {
        GccVoteGuard voteGuard(kSmmuLockTag);
        if (!voteGuard.held) {
            IOLog("MuyuTouch: GCC vote lock timeout; updating vote registers anyway\n");
        }
        wr32(gccMapped.va, TM_GCC_GPLL0_ENABLE, rd32(gccMapped.va, TM_GCC_GPLL0_ENABLE) | 1u);
        wr32(gccMapped.va, TM_GCC_VOTE_REG, rd32(gccMapped.va, TM_GCC_VOTE_REG) | TM_VOTE_WRAP0_ALL);
    }
    // Match clk-rcg2.c: force the RCG root on first so CFG_UPDATE has a running clock edge,
    // then unconditionally program TCXO / 1 (19.2 MHz) and keep ROOT_EN asserted (no AOP clock controller here).
    wr32(gccMapped.va, TM_S4_RCG_CMD, rd32(gccMapped.va, TM_S4_RCG_CMD) | TM_CMD_RCG_ROOT_EN);
    clocksOff = false;
    for (unsigned poll = 0; poll < 2000u && (rd32(gccMapped.va, TM_S4_RCG_CMD) & TM_CMD_RCG_ROOT_OFF); ++poll) {
        ioDelayUs(nullptr, 10u);
    }
    wr32(gccMapped.va, TM_S4_RCG_M, 0u);
    wr32(gccMapped.va, TM_S4_RCG_N, 0u);
    wr32(gccMapped.va, TM_S4_RCG_D, 0u);
    wr32(gccMapped.va, TM_S4_RCG_CFG, TM_RCG_CFG_TCXO_DIV1);
    wr32(gccMapped.va, TM_S4_RCG_CMD, rd32(gccMapped.va, TM_S4_RCG_CMD) | TM_CMD_RCG_ROOT_EN | TM_CMD_RCG_UPDATE);
    for (unsigned poll = 0; poll < 2000u; ++poll) {
        const uint32_t c = rd32(gccMapped.va, TM_S4_RCG_CMD);
        if (!(c & TM_CMD_RCG_UPDATE) && !(c & TM_CMD_RCG_ROOT_OFF)) {
            break;
        }
        ioDelayUs(nullptr, 10u);
    }
    auto ahbRunning = [](uint32_t cbcr) {
        return !(cbcr & TM_CBCR_CLK_OFF) || (cbcr & 2u);
    };
    bool ok = false;
    for (unsigned poll = 0; poll < 2000u && !ok; ++poll) {
        ok = ahbRunning(rd32(gccMapped.va, TM_GCC_HALT_M_AHB)) &&
             ahbRunning(rd32(gccMapped.va, TM_GCC_HALT_S_AHB)) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_CORE) & TM_CBCR_CLK_OFF) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_CORE_2X) & TM_CBCR_CLK_OFF) &&
             !(rd32(gccMapped.va, TM_GCC_HALT_S4) & TM_CBCR_CLK_OFF);
        if (!ok) {
            ioDelayUs(nullptr, 10u);
        }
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
    const bool rcOk = ok && !(cmd & TM_CMD_RCG_UPDATE) && !(cmd & TM_CMD_RCG_ROOT_OFF);
    if (rcOk) {
        clocksOff = false;
    }
    return rcOk;
}

bool MuyuTouchHID::drainSpiDma()
{
    if (!se || clocksOff) {
        return true;
    }
    auto rd = [this](uint32_t reg) {
        return rd32(se, reg);
    };
    auto delay = [](unsigned us) {
        ioDelayUs(nullptr, us);
    };
    const bool idle = drainSpiDmaActive(rd, delay, SE_GENI_STATUS, GENI_STATUS_M_ACTIVE, 2000u);
    if (!idle) {
        IOLog("MuyuTouch: SPI DMA still active before clockOff (status=%08x); skipping clock gate\n",
              rd32(se, SE_GENI_STATUS));
    }
    return idle;
}

bool MuyuTouchHID::clockOff()
{
    if (!gccMapped.va) {
        return false;
    }
    if (clocksOff) {
        return true;
    }
    // Withdraw only wrap0 votes and clear SE4 RCG ROOT_EN under the shared GCC vote lock.
    // Never touch shared GPLL0 (TM_GCC_GPLL0_ENABLE).
    ClockOffResult res{};
    {
        GccVoteGuard voteGuard(kSmmuLockTag);
        auto rd = [this](uint32_t reg) {
            return rd32(gccMapped.va, reg);
        };
        auto wr = [this](uint32_t reg, uint32_t value) {
            wr32(gccMapped.va, reg, value);
        };
        res = disableWrap0Clock(rd, wr, voteGuard.held,
                                TM_GCC_VOTE_REG, TM_VOTE_WRAP0_ALL,
                                TM_S4_RCG_CMD, TM_CMD_RCG_ROOT_EN);
    }
    if (!res.ok) {
        IOLog("MuyuTouch: GCC vote lock timeout; clockOff skipped (fail-closed)\n");
        return false;
    }
    clocksOff = true;
    nvt_invalidate_page(&chip);
    const uint32_t vote = rd32(gccMapped.va, TM_GCC_VOTE_REG);
    const uint32_t cmd = rd32(gccMapped.va, TM_S4_RCG_CMD);
    char buf[144];
    snprintf(buf, sizeof(buf), "off vote=%08x->%08x rcg=%08x->%08x",
             res.voteBefore, vote, res.cmdBefore, cmd);
    setProperty("MuyuTouchClock", buf);
    IOLog("MuyuTouch: clockOff %s\n", buf);
    return true;
}

bool MuyuTouchHID::setPads()
{
    if (!tlmmMapped.va) {
        return false;
    }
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
    if (!dmaMemory) {
        dmaMemory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            2 * kDmaBytes, 0xfffffff000ULL);
        if (!dmaMemory) {
            IOLog("MuyuTouch: dma memory failed\n");
            return false;
        }
    }
    if (!dmaPrepared) {
        if (dmaMemory->prepare() != kIOReturnSuccess) {
            IOLog("MuyuTouch: dma prepare failed\n");
            return false;
        }
        dmaPrepared = true;
    }
    addr64_t segment = 0;
    dmaPhys = dmaMemory->getPhysicalSegment(0, &segment);
    dmaVirt = static_cast<uint8_t *>(dmaMemory->getBytesNoCopy());
    if (!dmaVirt || !dmaPhys || segment < 2 * kDmaBytes) {
        IOLog("MuyuTouch: dma memory unusable\n");
        return false;
    }
    memset(dmaVirt, 0, 2 * kDmaBytes);
    cacheRange(dmaVirt, 2 * kDmaBytes, CacheOp::CleanInvalidate);
    if (!smmuMapped.va && !mapRegion(kAppsSmmuBase, kAppsSmmuSize, smmuMapped)) {
        IOLog("MuyuTouch: apps-smmu map failed\n");
        return false;
    }
    const char *smmuErr = nullptr;
    SmmuPlan plan{};
    {
        Sm8750AppsSmmuGuard smmuGuard(kSmmuLockTag);
        if (!smmuGuard.held) {
            smmuErr = "apps-smmu lock timeout";
        } else {
            auto rd = [this](uint32_t off) {
                return rd32(smmuMapped.va, off);
            };
            auto wr = [this](uint32_t off, uint32_t val) {
                smmuWr32(smmuMapped.va, off, val);
            };
            uint64_t deadline = 0;
            clock_interval_to_deadline(200, kMillisecondScale, &deadline);
            auto expired = [deadline]() {
                return mach_absolute_time() >= deadline;
            };
            plan = planSmmuStream(kQupSmmuSid, kAppsSmmuSize, rd, dmaPhys, 2 * kDmaBytes);
            smmuErr = plan.error;
            if (!smmuErr) {
                smmuErr = applySmmuStream(plan, kQupSmmuSid, rd, wr, expired);
            }
        }
    }
    if (smmuErr) {
        noteStatus("smmu bypass failed: %s (slot=%u bank=%u/%u)", smmuErr, plan.slot, plan.bank, plan.banks);
        return false;
    }
    char smmuBuf[128];
    snprintf(smmuBuf, sizeof(smmuBuf), "ok slot=%u bank=%u/%u reuse=%u keep=%u dma=%#llx",
             plan.slot, plan.bank, plan.banks, plan.reuse ? 1u : 0u, plan.keep ? 1u : 0u,
             static_cast<unsigned long long>(dmaPhys));
    setProperty("MuyuTouchSmmu", smmuBuf);
    IOLog("MuyuTouch: smmu %s\n", smmuBuf);
    spi.use_dma = 1;
    spi.rx_canary = 0;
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
    if (!armDma()) {
        return false;
    }
    int rc = geni_spi_init(&spi);
    if (rc == 0) {
        rc = geni_spi_set_clock(&spi, TM_SPI_ID_HZ, TM_SPI_HZ, 0);
    }
    if (rc == 0) {
        rc = geni_spi_setup(&spi, 0, 0);
    }
    if (rc) {
        noteStatus("geni init/clock/setup rc=%d proto=%u fifo_dis=%u", rc, spi.info.protocol, spi.info.fifo_disabled);
        return false;
    }
    // Internal GENI loopback self-test: proves SE DMA + SMMU + packing + clocks before talking to the touch IC.
    static const uint8_t pat[16] = {
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00,
    };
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
#ifdef KERNEL
    (void)armSpiEngineIrq();
#endif
    return true;
}

bool MuyuTouchHID::initChip()
{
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
    const int baseline = nvt_set_custom_cmd(&chip, NVT_CMD_IDLE_BASELINE, 0x0000);
    const int doze = bootArgU32("muyu-touch-doze", 0) ? nvt_set_doze_delay(&chip, 120) : 0;
    const int scan = nvt_set_custom_cmd(&chip, NVT_CMD_SCAN_MODE, NVT_SCAN_MODE_ACTIVE_DOZE);
    IOLog("MuyuTouch: scan cmds c19=%d doze=%d c01=%d\n", baseline, doze, scan);
    if (geni_spi_set_clock(&spi, TM_SPI_HZ, TM_SPI_HZ, 0)) {
        noteStatus("19.2 MHz clock failed");
        return false;
    }
    noteStatus("running (%s c19=%d doze=%d c01=%d)", fwBuf, baseline, doze, scan);
    return true;
}

bool MuyuTouchHID::bringUp()
{
    if (!tx) {
        tx = static_cast<uint8_t *>(IOMalloc(NVT_TRANSFER_LEN + 8));
    }
    if (!rx) {
        rx = static_cast<uint8_t *>(IOMalloc(NVT_READ_MAX + 2));
    }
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

    if (!openBus()) {
        return false;
    }
    return initChip();
}

bool MuyuTouchHID::reinitHardware()
{
#ifdef KERNEL
    disarmSpiEngineIrq();
#endif
    nvt_invalidate_page(&chip);
    if (!clockOn() || !setPads() || !armDma()) {
        return false;
    }
    int rc = geni_spi_init(&spi);
    if (rc == 0) {
        rc = geni_spi_set_clock(&spi, TM_SPI_ID_HZ, TM_SPI_HZ, 0);
    }
    if (rc == 0) {
        rc = geni_spi_setup(&spi, 0, 0);
    }
    if (rc) {
        noteStatus("reinit geni rc=%d", rc);
        return false;
    }
#ifdef KERNEL
    (void)armSpiEngineIrq();
#endif
    if (!initChip()) {
        return false;
    }
    nvt_touch_reset(core);
    return true;
}

void MuyuTouchHID::publishLiveStats(PumpStats &st, uint64_t now)
{
    if (now < st.nextPropMs) {
        return;
    }
    st.nextPropMs = now + kLiveStatsIntervalMs;
    char live[224];
    snprintf(live, sizeof(live),
             "pk=%u dr=%u pw=%u bad=%u fr=%u ty=%u err=%u mn=%d mx=%d d=%d..%d downs=%u ups=%u palms=%u cancels=%u sent=%u hErr=%u xy=%d,%d",
             st.peeks, st.directReads, chip.page_writes, st.badHdr, st.frames, st.lastType, st.errors, st.lastMn, st.lastMx,
             st.peakDmin, st.peakDmax, nativeRouter.downs, nativeRouter.ups, nativeRouter.palms, nativeRouter.cancels,
             __atomic_load_n(&nativeSent, __ATOMIC_RELAXED),
             __atomic_load_n(&nativeErrors, __ATOMIC_RELAXED), st.lastX, st.lastY);
    if (strcmp(live, st.lastLive) != 0) {
        strlcpy(st.lastLive, live, sizeof(st.lastLive));
        setProperty("MuyuTouchLive", live);
    }
}

void MuyuTouchHID::handleBadHeader(const uint8_t *header, PumpStats &st)
{
    ++st.badHdr;
#ifdef KERNEL
    __atomic_store_n(&statBadHdr, st.badHdr, __ATOMIC_RELAXED);
#endif
    if (st.badHdr == 1 || (st.badHdr % 100u) == 0u) {
        char hb[80];
        snprintf(hb, sizeof(hb), "%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x",
                 header[0], header[1], header[2], header[3], header[4], header[5],
                 header[6], header[7], header[8], header[9], header[10], header[11]);
        setProperty("MuyuTouchBadHdr", hb);
        IOLog("MuyuTouch: bad hdr #%u %s\n", st.badHdr, hb);
    }
    const unsigned badAttempts = st.peeks + st.directReads;
    if (!st.frames && badAttempts >= kClockFallbackDlPeeks && st.fallbackStep == 0) {
        st.fallbackStep = 1;
        geni_spi_set_clock(&spi, TM_SPI_DL_HZ, TM_SPI_HZ, 0);
        IOLog("MuyuTouch: no valid frame at 19.2 MHz, stepping down to %u kHz\n", TM_SPI_DL_HZ / 1000u);
    } else if (!st.frames && badAttempts >= kClockFallbackIdPeeks && st.fallbackStep == 1) {
        st.fallbackStep = 2;
        geni_spi_set_clock(&spi, TM_SPI_ID_HZ, TM_SPI_HZ, 0);
        IOLog("MuyuTouch: no valid frame at 4.8 MHz, stepping down to %u kHz\n", TM_SPI_ID_HZ / 1000u);
    }
}

void MuyuTouchHID::handlePumpFault(RecoveryPolicy &recovery, uint64_t now, unsigned frames, const char *reason,
                                   unsigned &lastCounter, uint64_t &lastFrameNs)
{
    if (recovery.shouldCancelTouches()) {
        cancelActiveTouches(true);
    }
    if (recovery.shouldRecover(now, frames > 0)) {
        recovery.onRecoveryAttempt(now);
        cancelActiveTouches(false);
        IOLog("MuyuTouch: recovery #%u after %s\n", recovery.recoveryCount, reason);
        if (reinitHardware()) {
            lastCounter = 0xffffffffu;
            lastFrameNs = 0;
        }
    }
}

bool MuyuTouchHID::parkWhileDisplayOff(RecoveryPolicy &recovery, unsigned &lastCounter, uint64_t &lastFrameNs)
{
    cancelActiveTouches();
    nvt_touch_clear_slots(core);
    lastCounter = 0xffffffffu;
    lastFrameNs = 0;
    IOLog("MuyuTouch: panel off, parking touch pump\n");
#ifdef KERNEL
    disarmSpiEngineIrq();
#endif
    if (drainSpiDma()) {
        (void)clockOff();
    }
    if (powerLock) {
        IOLockLock(powerLock);
        parked = true;
        IOLockWakeup(powerLock, &displayPower, false);
        while (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE) && isDisplayOff()) {
            IOLockSleep(powerLock, &displayPower, THREAD_UNINT);
        }
        parked = false;
        IOLockUnlock(powerLock);
    } else {
        IOSleep(kWakeRetryMs);
    }
    if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        return false;
    }
    __atomic_store_n(&needWakeCheck, 0u, __ATOMIC_RELEASE);
    if (!clockOn()) {
        IOLog("MuyuTouch: panel on, clockOn failed; attempting reinit\n");
        bool ok = reinitHardware();
        if (!ok && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
            IOSleep(kWakeRetryMs);
            if (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
                ok = reinitHardware();
            }
        }
        if (ok) {
            recovery.onValidFrame();
        } else {
            IOLog("MuyuTouch: wake reinit failed; deferring to recovery\n");
            recovery.onPeekError();
        }
        return true;
    }
#ifdef KERNEL
    (void)armSpiEngineIrq();
#endif
    nvt_invalidate_page(&chip);
    uint8_t probe[NVT_THP_PEEK_LEN];
    if (!nvt_peek_frame_header(&chip, probe) && nvt_peek_valid(probe)) {
        recovery.onValidFrame();
        IOLog("MuyuTouch: panel on, touch IC alive\n");
        return true;
    }
    IOLog("MuyuTouch: panel on, reinitializing touch IC\n");
    bool ok = reinitHardware();
    if (!ok && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        IOSleep(kWakeRetryMs);
        if (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
            ok = reinitHardware();
        }
    }
    if (ok) {
        recovery.onValidFrame();
    } else {
        IOLog("MuyuTouch: wake reinit failed; deferring to recovery\n");
        recovery.onPeekError();
    }
    return true;
}

bool MuyuTouchHID::dispatchFrame(const uint8_t *frame, int16_t *matrix, unsigned type, unsigned dtUs,
                                 uint64_t scanAbs, bool computeDiag, PumpStats &st, bool *outDeltaWake)
{
    nvt_frame_matrix(frame, matrix);
    if (computeDiag) {
        int mn = matrix[0];
        int mx = matrix[0];
        int dmin = 0;
        int dmax = 0;
        for (unsigned q = 0; q < NVT_NODES; ++q) {
            if (matrix[q] < mn) {
                mn = matrix[q];
            }
            if (matrix[q] > mx) {
                mx = matrix[q];
            }
            if (core->have_reference) {
                const int d = static_cast<int>(matrix[q]) - static_cast<int>(core->reference[q]);
                if (d < dmin) {
                    dmin = d;
                }
                if (d > dmax) {
                    dmax = d;
                }
            }
        }
        st.lastMn = mn;
        st.lastMx = mx;
        if (dmin < st.peakDmin) {
            st.peakDmin = dmin;
        }
        if (dmax > st.peakDmax) {
            st.peakDmax = dmax;
        }
    }

    const unsigned long prevRebaselines = core->rebaselines;
    struct nvt_contact contacts[NVT_SLOTS];
    const int n = nvt_touch_process_dt(core, matrix, type, dtUs, contacts, NVT_SLOTS);
#ifdef KERNEL
    __atomic_store_n(&statJitterFrames, static_cast<uint64_t>(core->jitter_frames), __ATOMIC_RELAXED);
    __atomic_store_n(&statJitterMax, static_cast<int32_t>(core->jitter_max), __ATOMIC_RELAXED);
    __atomic_store_n(&statSmoothedMax, static_cast<int32_t>(core->smoothed_max), __ATOMIC_RELAXED);
    __atomic_store_n(&statMerges, static_cast<uint64_t>(core->merges), __ATOMIC_RELAXED);
    __atomic_store_n(&statHoldsBridged, static_cast<uint64_t>(core->holds_bridged), __ATOMIC_RELAXED);
    __atomic_store_n(&statNoiseFrames, static_cast<uint64_t>(core->noise_frames), __ATOMIC_RELAXED);
    __atomic_store_n(&statRebaselines, static_cast<uint64_t>(core->rebaselines), __ATOMIC_RELAXED);
    __atomic_store_n(&statPalmSuppressed, static_cast<uint64_t>(core->palm_suppressed), __ATOMIC_RELAXED);
#endif
    if (core->rebaselines != prevRebaselines) {
        cancelActiveTouches(true);
    }
    if (outDeltaWake) {
        *outDeltaWake = (core->have_reference && core->last_max_delta >= NVT_NOISE_THRESHOLD);
    }
    if (n < 0) {
        return false;
    }

    NativeContact nc[NVT_SLOTS];
    unsigned outCount = 0;
    int firstFinger = -1;
    for (int i = 0; i < n && outCount < NVT_SLOTS; ++i) {
        int32_t x = contacts[i].x;
        int32_t y = contacts[i].y;
        applyPanelRotation(x, y, rotMode, NVT_LONG_AXIS_MAX, NVT_SHORT_AXIS_MAX);
        const uint8_t id = static_cast<uint8_t>((contacts[i].tracking_id & 0x7f) + 1);
        const bool palm = contacts[i].area >= NVT_PALM_MIN_NODES;
        if (!palm && firstFinger < 0) {
            firstFinger = static_cast<int>(outCount);
        }
        nc[outCount++] = NativeContact{id, palm, x, y};
    }
    if (firstFinger >= 0) {
        __atomic_store_n(&lastContactMs, nowMs(), __ATOMIC_RELEASE);
        st.lastX = nc[firstFinger].x;
        st.lastY = nc[firstFinger].y;
    }
#ifdef KERNEL
    const uint32_t deadband = __atomic_load_n(&gDeadband, __ATOMIC_ACQUIRE);
    const uint32_t activeDiv = __atomic_load_n(&gActiveDiv, __ATOMIC_ACQUIRE);
    const uint32_t minIntervalUs = __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE);
#else
    const uint32_t deadband = 0u;
    const uint32_t activeDiv = 1u;
    const uint32_t minIntervalUs = MoveLatchCoalescer::kDefaultMinIntervalUs;
#endif
    uint64_t frameNs = 0;
    absolutetime_to_nanoseconds(scanAbs ? scanAbs : mach_absolute_time(), &frameNs);
    const uint64_t frameUs = frameNs / 1000ULL;
    NativeOut no;
    nativeUpdate(nativeRouter, nc, outCount, NVT_LONG_AXIS_MAX, NVT_SHORT_AXIS_MAX, no, deadband);
    __atomic_store_n(&statDupSkipped, static_cast<uint64_t>(nativeRouter.dupSkipped), __ATOMIC_RELAXED);
    if (no.count) {
        uint32_t activeMask = 0u;
        for (unsigned s = 0; s < kScreenSlots; ++s) {
            if (nativeRouter.slot[s].state == NativeSlotState::Touching) {
                activeMask |= (1u << s);
            }
        }
        const bool stateChange = (no.noteCount > 0u) || (activeMask != lastActiveMask);
        lastActiveMask = activeMask;
        if (activeMoveDiv.shouldDeliver(activeDiv, no.count, no.noteCount, activeMask)) {
            const bool bypass = stateChange || (activeMask == 0u) || (no.count > 1u);
            submitNativeOut(no, scanAbs, frameUs, minIntervalUs, bypass);
        } else {
            flushPendingMove(nowNs() / 1000ULL, false);
        }
    } else {
        flushPendingMove(nowNs() / 1000ULL, false);
    }
    if (firstFinger >= 0 && st.loggedTouches < 5) {
        ++st.loggedTouches;
        IOLog("MuyuTouch: touch #%u n=%u (%d,%d) reports=%u sent=%u\n", st.loggedTouches, outCount,
              nc[firstFinger].x, nc[firstFinger].y, nativeRouter.reports,
              __atomic_load_n(&nativeSent, __ATOMIC_RELAXED));
    }
    return firstFinger >= 0 || no.count > 0 || !nativeIdle(nativeRouter);
}

void MuyuTouchHID::pump()
{
    uint8_t *frame = static_cast<uint8_t *>(IOMalloc(NVT_THP_FRAME_LEN + 1));
    int16_t *matrix = static_cast<int16_t *>(IOMalloc(NVT_NODES * sizeof(int16_t)));
    if (!frame || !matrix) {
        if (frame) {
            IOFree(frame, NVT_THP_FRAME_LEN + 1);
        }
        if (matrix) {
            IOFree(matrix, NVT_NODES * sizeof(int16_t));
        }
        IOLog("MuyuTouch: frame buffers failed\n");
        return;
    }
    PumpStats st;
    RecoveryPolicy recovery;
    DozeRearmState dozeState;
    unsigned lastCounter = 0xffffffffu;
    uint64_t lastFrameNs = 0;
    uint64_t lastTouchMs = 0;
    dozeState.reset(nowMs());
#ifdef KERNEL
    const bool irqWanted = bootArgU32("muyu-touch-irq", 1) != 0;
    unsigned irqWaitMs = kIrqWaitMs;
    {
        MuyuConfig::Options cfgOpts;
        cfgOpts.adtPath = "/arm-io/touch";
        const uint32_t rawWait = MuyuConfig::get("muyu-touch-irq-wait-ms", uint32_t(kIrqWaitMs), cfgOpts);
        irqWaitMs = (rawWait < 10u) ? 10u : ((rawWait > 1000u) ? 1000u : rawWait);
    }
    pianoirq::tlmm::Pin irqPin{};
    if (irqWanted) {
        wr32(tlmmMapped.va, tm_tlmm_ctl_reg(TM_GPIO_IRQ), TM_PIN_IRQ_CTL);
        char why[128] = {};
        if (irqPin.open("MuyuTouch", TM_GPIO_IRQ, tlmmMapped.va + tm_tlmm_ctl_reg(TM_GPIO_IRQ),
                        pianoirq::tlmm::Trigger::rising, why, sizeof(why))) {
            IOLog("MuyuTouch: irq gpio%u (SPI %u) armed\n", TM_GPIO_IRQ, TM_TLMM_GIC_SPI);
        } else {
            IOLog("MuyuTouch: irq unavailable (%s), using adaptive poll\n", why[0] ? why : "unknown");
        }
    }
    __atomic_store_n(&tlmmIrqLive, irqPin.live() ? 1u : 0u, __ATOMIC_RELEASE);
    pianoirq::MissGuard missGuard = pianoirq::missGuard(3);
    pianoirq::WakeStats wakeStats = pianoirq::wakeStats(pianoirq::wakeLogMs());
    uint64_t retryIrqMs = 0;
    bool checkedAfterTimeout = false;
#endif
    IOLog("MuyuTouch: pumping at %u kHz (rot=%u)\n", TM_SPI_HZ / 1000, rotMode);
    while (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        if (isDisplayOff()) {
#ifdef KERNEL
            if (irqPin.ok) {
                irqPin.mask();
                irqPin.clear();
            }
            checkedAfterTimeout = false;
            __atomic_store_n(&dozeMode, 0u, __ATOMIC_RELEASE);
#endif
            if (!parkWhileDisplayOff(recovery, lastCounter, lastFrameNs)) {
                break;
            }
            dozeState.reset(nowMs());
            continue;
        }
        if (__atomic_exchange_n(&needWakeCheck, 0u, __ATOMIC_ACQ_REL)) {
            uint8_t probe[NVT_THP_PEEK_LEN];
            if (nvt_peek_frame_header(&chip, probe) || !nvt_peek_valid(probe)) {
                cancelActiveTouches();
                if (reinitHardware()) {
                    recovery.onValidFrame();
                    lastCounter = 0xffffffffu;
                    lastFrameNs = 0;
                    dozeState.reset(nowMs());
#ifdef KERNEL
                    __atomic_store_n(&dozeMode, 0u, __ATOMIC_RELEASE);
#endif
                }
                continue;
            }
        }

        uint64_t now = nowMs();
        publishLiveStats(st, now);
#ifdef KERNEL
        if (irqWanted) {
            pianoirq::WakeStats::Window wakeWin{};
            if (wakeStats.due(now, &wakeWin)) {
                IOLog("MuyuTouch: idle: %u wakeups in %u s, irq %u, misses %u, peeks %u, dr %u, pw %u, mode=%s\n",
                      wakeWin.wakeups, wakeWin.seconds, wakeWin.irqs, missGuard.total,
                      st.peeks, st.directReads, chip.page_writes,
                      (irqPin.live() && !missGuard.dead) ? "irq" : "poll");
            }
            if (missGuard.dead && now >= retryIrqMs) {
                missGuard.dead = false;
                missGuard.delivered();
            }
        }
        const bool directIrqMode = IrqPumpPolicy::useDirectIrqRead(irqPin.live(), missGuard.dead);
#else
        const bool directIrqMode = false;
#endif
        const bool preActive = !nativeIdle(nativeRouter) ||
                               (lastTouchMs != 0 && now - lastTouchMs < kActiveHoldWindowMs);
#ifdef KERNEL
        const uint32_t idleDiv = __atomic_load_n(&gIdleDiv, __ATOMIC_ACQUIRE);
        const bool dozeRearmOn = __atomic_load_n(&gDozeRearmEnabled, __ATOMIC_ACQUIRE) != 0u;
#else
        const uint32_t idleDiv = 1u;
        const bool dozeRearmOn = false;
#endif
        unsigned frameCounter = 0;
        unsigned frameType = 0;
        uint64_t scanAbs = 0;

        if (directIrqMode) {
#ifdef KERNEL
            // IRQ-first path: wait for GPIO 54 IRQ BEFORE issuing any SPI DMA transfer, then
            // read the THP frame directly in ONE transfer (zero redundant nvt_peek_frame_header()
            // pre-reads and zero redundant page writes when already on event_buf's page).
            if (IrqPumpPolicy::shouldWaitBeforeRead(irqPin.live(), missGuard.dead, lastCounter)) {
                const uint32_t minUs = __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE);
                const unsigned waitMs = IrqPumpPolicy::clampWaitMs(IrqPumpPolicy::irqWaitTimeoutMs(preActive, irqWaitMs));
                const uint64_t preAbs = mach_absolute_time();
                uint64_t preNs = 0;
                absolutetime_to_nanoseconds(preAbs, &preNs);
                const uint64_t preUs = preNs / 1000ULL;
                flushPendingMove(preUs, false);
                const uint32_t maxWaitUs = waitMs > (0xffffffffu / 1000u) ? 0xffffffffu : (waitMs * 1000u);
                uint32_t capUs = maxWaitUs;
                bool waitForLatchDeadline = false;
                if (reportPacer.hasPending() || moveLatch.hasPending) {
                    capUs = pendingWaitTimeoutUs(preUs, minUs, waitMs);
                    if (capUs == 0u) {
                        // Already flushed above; avoid arming/clearing irqPin so unread GPIO 54 edges are never lost.
                        if (reportPacer.hasPending() || moveLatch.hasPending) {
                            IOSleep(1u);
                        }
                        continue;
                    }
                    waitForLatchDeadline = (capUs < maxWaitUs);
                }
                const uint32_t seen = irqPin.gen();
                bool wokeByIrq = true;
                bool waitedForLatch = false;
                if (!irqPin.latched()) {
                    irqPin.arm();
                    if (!irqPin.latched()) {
                        if (waitForLatchDeadline) {
                            waitedForLatch = true;
                            uint64_t deltaAbs = 0;
                            nanoseconds_to_absolutetime(static_cast<uint64_t>(capUs) * 1000ULL, &deltaAbs);
                            wokeByIrq = waitIrqUntilDeadline(irqPin, seen, preAbs + deltaAbs);
                        } else {
                            wokeByIrq = irqPin.wait(seen, waitMs);
                        }
                    }
                    scanAbs = mach_absolute_time();
                    irqPin.mask();
                } else {
                    scanAbs = mach_absolute_time();
                }
                if (wokeByIrq) {
                    irqPin.clear();
                }
                if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
                    break;
                }
                if (isDisplayOff()) {
                    continue;
                }
                flushPendingMove(nowNs() / 1000ULL, false);
                if (wokeByIrq) {
                    missGuard.delivered();
                    checkedAfterTimeout = false;
                    wakeStats.count(pianoirq::Woke::irq);
                } else if (IrqPumpPolicy::shouldSkipReadOnLatchWake(wokeByIrq, waitedForLatch)) {
                    // Woke strictly on moveLatch deadline expiry (no GPIO 54 IRQ): skip redundant 5 KiB SPI DMA.
                    continue;
                } else {
                    checkedAfterTimeout = !preActive;
                    wakeStats.count(pianoirq::Woke::timeout);
                    // Proceed to the single nvt_read_frame() below (at most once per irqWaitMs,
                    // default 2/s while idle) so MissGuard can still detect a broken GPIO 54 IRQ.
                }
                now = nowMs();
            }
            if (!scanAbs) {
                scanAbs = mach_absolute_time();
            }
            ++st.directReads;
            __atomic_store_n(&statDirectReads, st.directReads, __ATOMIC_RELAXED);
            if (nvt_read_frame(&chip, frame)) {
                nvt_invalidate_page(&chip);
                if (++st.errors == 1) {
                    noteStatus("frame read failed");
                }
                recovery.onPeekError();
                handlePumpFault(recovery, now, st.frames, "frame read errors", lastCounter, lastFrameNs);
                IOSleep(kErrorPollMs);
                continue;
            }
            if (!nvt_frame_header_valid(frame)) {
                nvt_invalidate_page(&chip);
                handleBadHeader(frame + NVT_THP_HEADER_LEN, st);
                recovery.onBadHeader();
                handlePumpFault(recovery, now, st.frames, "bad headers", lastCounter, lastFrameNs);
                IOSleep(kActivePollMs);
                continue;
            }
            frameCounter = nvt_frame_counter(frame);
            frameType = nvt_frame_type(frame);
            if (frameCounter == lastCounter) {
                checkedAfterTimeout = false;
                continue;
            }
            if (!nvt_frame_type_valid(frameType)) {
                lastCounter = frameCounter;
                st.lastType = frameType;
                continue;
            }
            if (nvt_data_type_is_aux(nvt_frame_data_type(frame))) {
                lastCounter = frameCounter;
                st.lastType = frameType;
                ++st.auxDropped;
#ifdef KERNEL
                __atomic_store_n(&statAuxDropped, st.auxDropped, __ATOMIC_RELAXED);
#endif
                continue;
            }
#endif
        } else {
            uint8_t header[NVT_THP_PEEK_LEN];
            ++st.peeks;
#ifdef KERNEL
            __atomic_store_n(&statPeeks, st.peeks, __ATOMIC_RELAXED);
#endif
            if (nvt_peek_frame_header(&chip, header)) {
                nvt_invalidate_page(&chip);
                if (++st.errors == 1) {
                    noteStatus("peek failed");
                }
                recovery.onPeekError();
                handlePumpFault(recovery, now, st.frames, "peek errors", lastCounter, lastFrameNs);
                IOSleep(kErrorPollMs);
                continue;
            }
            if (!nvt_peek_valid(header)) {
                nvt_invalidate_page(&chip);
                handleBadHeader(header, st);
                recovery.onBadHeader();
                handlePumpFault(recovery, now, st.frames, "bad headers", lastCounter, lastFrameNs);
                IOSleep(kActivePollMs);
                continue;
            }
            const unsigned counter = nvt_peek_counter(header);
            if (counter == lastCounter) {
                const uint64_t curAbs = mach_absolute_time();
                uint64_t curNs = 0;
                absolutetime_to_nanoseconds(curAbs, &curNs);
                const uint64_t pollUs = curNs / 1000ULL;
                flushPendingMove(pollUs, false);
                const unsigned sleepMs = IrqPumpPolicy::clampWaitMs(preActive ? kActivePollMs : kIdlePollMs);
#ifdef KERNEL
                if (reportPacer.hasPending() || moveLatch.hasPending) {
                    const uint32_t minUs = __atomic_load_n(&gMinIntervalUs, __ATOMIC_ACQUIRE);
                    const uint32_t capUs = pendingWaitTimeoutUs(pollUs, minUs, sleepMs);
                    const uint32_t maxSleepUs = sleepMs > (0xffffffffu / 1000u) ? 0xffffffffu : (sleepMs * 1000u);
                    if (capUs == 0u) {
                        if (reportPacer.hasPending() || moveLatch.hasPending) {
                            IOSleep(1u);
                        }
                        continue;
                    }
                    if (capUs < maxSleepUs) {
                        uint64_t deltaAbs = 0;
                        nanoseconds_to_absolutetime(static_cast<uint64_t>(capUs) * 1000ULL, &deltaAbs);
                        sleepUntilDeadline(curAbs + deltaAbs);
                        continue;
                    }
                }
#endif
                IOSleep(sleepMs);
                continue;
            }
            const unsigned peekType = nvt_peek_type(header);
            if (!nvt_frame_type_valid(peekType)) {
                lastCounter = counter;
                st.lastType = peekType;
                continue;
            }
            if (nvt_data_type_is_aux(nvt_peek_data_type(header))) {
                lastCounter = counter;
                st.lastType = peekType;
                ++st.auxDropped;
#ifdef KERNEL
                __atomic_store_n(&statAuxDropped, st.auxDropped, __ATOMIC_RELAXED);
#endif
                continue;
            }
            if (dozeState.shouldSkipFrame(now, preActive, idleDiv)) {
                lastCounter = counter;
                st.lastType = peekType;
#ifdef KERNEL
                __atomic_fetch_add(&idleSkips, 1u, __ATOMIC_RELAXED);
#endif
                continue;
            }
            scanAbs = mach_absolute_time();
            if (nvt_read_frame(&chip, frame) || !nvt_frame_header_valid(frame)) {
                nvt_invalidate_page(&chip);
                ++st.errors;
                recovery.onPeekError();
                handlePumpFault(recovery, now, st.frames, "frame read errors", lastCounter, lastFrameNs);
                IOSleep(kActivePollMs);
                continue;
            }
            frameCounter = nvt_frame_counter(frame);
            frameType = nvt_frame_type(frame);
            if (frameCounter != counter || !nvt_frame_type_valid(frameType)) {
                ++st.errors;
                recovery.onBadHeader();
                handlePumpFault(recovery, now, st.frames, "frame mismatch", lastCounter, lastFrameNs);
                IOSleep(kActivePollMs);
                continue;
            }
            if (nvt_data_type_is_aux(nvt_frame_data_type(frame))) {
                lastCounter = frameCounter;
                st.lastType = frameType;
                ++st.auxDropped;
#ifdef KERNEL
                __atomic_store_n(&statAuxDropped, st.auxDropped, __ATOMIC_RELAXED);
#endif
                continue;
            }
        }
        lastCounter = frameCounter;
        st.lastType = frameType;
        recovery.onValidFrame();

        // Suppress touch processing while Hall lid is closed (referencing UniXNU-sheng TouchLid.h).
        const LidFeedAction lidAct = lidGate.step(isLidClosed(now));
        if (lidAct == LidFeedAction::Lift) {
            cancelActiveTouches(true);
            ++st.lidDropped;
#ifdef KERNEL
            __atomic_store_n(&statLidDropped, st.lidDropped, __ATOMIC_RELAXED);
#endif
            continue;
        }
        if (lidAct == LidFeedAction::Skip) {
            ++st.lidDropped;
#ifdef KERNEL
            __atomic_store_n(&statLidDropped, st.lidDropped, __ATOMIC_RELAXED);
#endif
            continue;
        }
        if (lidAct == LidFeedAction::Rebuild) {
            nvt_touch_reset(core);
        }

        if (!scanAbs) {
            scanAbs = mach_absolute_time();
        }
        uint64_t frameNs = 0;
        absolutetime_to_nanoseconds(scanAbs, &frameNs);
        unsigned dtUs = 0;
        if (lastFrameNs != 0 && frameNs > lastFrameNs) {
            const uint64_t diffUs = (frameNs - lastFrameNs) / 1000ULL;
            dtUs = diffUs > 1000000ULL ? 1000000u : static_cast<unsigned>(diffUs);
        }
        lastFrameNs = frameNs;

        ++st.frames;
#ifdef KERNEL
        __atomic_store_n(&statFrames, st.frames, __ATOMIC_RELAXED);
#endif
        const bool computeDiag = (st.frames == 1u) || (now >= st.nextDiagMs);
        if (computeDiag) {
            st.nextDiagMs = now + kLiveStatsIntervalMs;
        }
        bool deltaWake = false;
        const bool hadTouch = dispatchFrame(frame, matrix, frameType, dtUs, scanAbs, computeDiag, st, &deltaWake);
        if (hadTouch) {
            lastTouchMs = now;
        }
        if (hadTouch || deltaWake) {
            dozeState.onActivity(now);
        }
        const DozeAction dozeAct = dozeState.step(now, dozeRearmOn, hadTouch || deltaWake || preActive);
        if (dozeAct == DozeAction::EnterDoze) {
            int drc = nvt_set_custom_cmd_fast(&chip, NVT_CMD_SCAN_MODE, NVT_SCAN_MODE_ACTIVE_DOZE);
            if (drc == 0) {
                drc = nvt_set_custom_cmd_fast(&chip, NVT_CMD_HIGH_RESPONSE, 0x0000);
            }
            dozeState.onEnterResult(now, drc == 0);
#ifdef KERNEL
            if (drc == 0) {
                __atomic_store_n(&dozeMode, 1u, __ATOMIC_RELEASE);
                __atomic_fetch_add(&dozeRearms, 1u, __ATOMIC_RELAXED);
            }
#endif
            IOLog("MuyuTouch: active doze re-arm rc=%d\n", drc);
        } else if (dozeAct == DozeAction::ExitDoze) {
            const int rc1 = nvt_set_custom_cmd_fast(&chip, NVT_CMD_SCAN_MODE, NVT_SCAN_MODE_ACTIVE);
            const int rc2 = nvt_set_custom_cmd_fast(&chip, NVT_CMD_HIGH_RESPONSE, 0x0001);
            dozeState.onExitComplete();
#ifdef KERNEL
            __atomic_store_n(&dozeMode, 0u, __ATOMIC_RELEASE);
#endif
            if (rc1 || rc2) {
                IOLog("MuyuTouch: active doze exit rc=%d/%d\n", rc1, rc2);
            }
        }
#ifdef KERNEL
        if (checkedAfterTimeout) {
            checkedAfterTimeout = false;
            if (hadTouch || hasActiveCoreSlot(core)) {
                const bool becameDead = missGuard.miss();
                if (becameDead) {
                    retryIrqMs = now + 1000u;
                    IOLog("MuyuTouch: irq missed %u touches, falling back to adaptive poll\n", missGuard.limit);
                }
            }
        }
#endif
        if (st.frames == 1) {
            IOLog("MuyuTouch: first valid THP frame c=%u t=%u mn=%d mx=%d\n",
                  frameCounter, frameType, st.lastMn, st.lastMx);
        }
        if (st.frames - st.lastLog >= kPeriodicLogFrames) {
            st.lastLog = st.frames;
            IOLog("MuyuTouch: frames=%u downs=%u ups=%u sent=%u err=%u\n", st.frames, nativeRouter.downs,
                  nativeRouter.ups, __atomic_load_n(&nativeSent, __ATOMIC_RELAXED), st.errors);
        }
    }
#ifdef KERNEL
    if (irqPin.ok) {
        irqPin.mask();
        irqPin.clear();
    }
    __atomic_store_n(&tlmmIrqLive, 0u, __ATOMIC_RELEASE);
    disarmSpiEngineIrq();
#endif
    cancelActiveTouches();
    if (!clocksOff && drainSpiDma()) {
        (void)clockOff();
    }
    IOFree(frame, NVT_THP_FRAME_LEN + 1);
    IOFree(matrix, NVT_NODES * sizeof(int16_t));
}

void MuyuTouchHID::worker()
{
#ifdef KERNEL
    thread_set_thread_name(current_thread(), "muyu-touch");
#endif
    if (bootArgU32("muyu-touch", 1) == 0) {
        IOLog("MuyuTouch: disabled by muyu-touch=0\n");
        return;
    }
#ifdef KERNEL
    __atomic_store_n(&gSpiIrqEnabled, bootArgU32("muyu-touch-spi-irq", 1) ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gDozeRearmEnabled, bootArgU32("muyu-touch-doze-rearm", 0) ? 1u : 0u, __ATOMIC_RELEASE);
    {
        uint32_t div = bootArgU32("muyu-touch-idle-div", 1);
        if (div < 1u) {
            div = 1u;
        } else if (div > kMaxIdleDiv) {
            div = kMaxIdleDiv;
        }
        __atomic_store_n(&gIdleDiv, div, __ATOMIC_RELEASE);
    }
    {
        uint32_t div = bootArgU32("muyu-touch-active-div", 1);
        if (div < 1u) {
            div = 1u;
        } else if (div > ActiveMoveDivider::kMaxDiv) {
            div = ActiveMoveDivider::kMaxDiv;
        }
        __atomic_store_n(&gActiveDiv, div, __ATOMIC_RELEASE);
    }
    {
        uint32_t db = bootArgU32("muyu-touch-deadband", 0);
        if (db > kMaxDeadband) {
            db = kMaxDeadband;
        }
        __atomic_store_n(&gDeadband, db, __ATOMIC_RELEASE);
    }
    {
        uint32_t minUs = bootArgU32("muyu-touch-min-interval-us", MoveLatchCoalescer::kDefaultMinIntervalUs);
        if (minUs > MoveLatchCoalescer::kMaxMinIntervalUs) {
            minUs = MoveLatchCoalescer::kMaxMinIntervalUs;
        }
        __atomic_store_n(&gMinIntervalUs, minUs, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&gUseHwTs, bootArgU32("muyu-touch-use-hw-ts", 1) ? 1u : 0u, __ATOMIC_RELEASE);
#endif

    char uuid[40] = {};
    for (unsigned wait = 0; wait < 120 && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE); ++wait) {
        if (panelDisplayUuid(uuid, sizeof(uuid))) {
            break;
        }
        IOSleep(250);
    }
    if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (!publishNative(uuid)) {
        return;
    }

    const unsigned delaySec = bootArgU32("muyu-touch-delay", 1);
    for (unsigned i = 0; i < delaySec * 10 && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE); ++i) {
        IOSleep(100);
    }
    if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
        unpublishNative();
        return;
    }

    if (!mapRegion(TM_GCC_BASE, TM_GCC_WINDOW_SIZE, gccMapped) ||
        !mapRegion(TM_TLMM_BASE, TM_TLMM_WINDOW_SIZE, tlmmMapped) ||
        !mapRegion(TM_QUP_WINDOW_BASE, TM_QUP_WINDOW_SIZE, qupMapped)) {
        noteStatus("register window mapping failed");
        unpublishNative();
        return;
    }
    se = qupMapped.va + TM_QUP_SE_OFFSET;
    wrapper = qupMapped.va + TM_QUP_WRAP_OFFSET;
    core = static_cast<struct nvt_touch_core *>(IOMalloc(sizeof *core));
    if (!core) {
        noteStatus("touch core alloc failed");
        unpublishNative();
        return;
    }
    nvt_touch_reset(core);

    static constexpr unsigned kMaxBringUpAttempts = 5u;
    bool broughtUp = false;
    unsigned backoffMs = 500u;
    for (unsigned attempt = 1; attempt <= kMaxBringUpAttempts; ++attempt) {
        if (bringUp()) {
            broughtUp = true;
            break;
        }
        IOLog("MuyuTouch: bring-up attempt %u/%u failed (%s)\n", attempt, kMaxBringUpAttempts, statusText);
        if (attempt == kMaxBringUpAttempts) {
            break;
        }
        for (unsigned elapsed = 0; elapsed < backoffMs && !__atomic_load_n(&quit, __ATOMIC_ACQUIRE); elapsed += 100u) {
            IOSleep(100);
        }
        if (__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
            break;
        }
        backoffMs *= 2u;
    }
    if (!broughtUp) {
        IOLog("MuyuTouch: hardware bring-up failed after %u attempts (%s)\n", kMaxBringUpAttempts, statusText);
        unpublishNative();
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
        driver->release();
    }
    thread_terminate(current_thread());
}

bool MuyuTouchHID::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }
    nativeReport = IOBufferMemoryDescriptor::withCapacity(kScreenReportBytes, kIODirectionNone);
    if (!nativeReport) { IOService::stop(provider); return false; }
    nativeReport->setLength(kScreenReportBytes);
    thermalPerf.prepare();
    rotMode = bootArgU32("muyu-touch-rot", 0);
    setProperty("Built-In", true);
    screenLock = IOLockAlloc();
    displayLock = IOLockAlloc();
    powerLock = IOLockAlloc();
    if (!screenLock || !displayLock || !powerLock) {
        if (screenLock) {
            IOLockFree(screenLock);
            screenLock = nullptr;
        }
        if (displayLock) {
            IOLockFree(displayLock);
            displayLock = nullptr;
        }
        if (powerLock) {
            IOLockFree(powerLock);
            powerLock = nullptr;
        }
        IOService::stop(provider);
        return false;
    }
    if (OSDictionary *matching = IOService::serviceMatching("IOHIDEventService")) {
        eventPublished = IOService::addMatchingNotification(gIOFirstPublishNotification, matching,
                                                            eventServicePublished, this, nullptr);
        matching->release();
    }
    if (OSDictionary *dispMatch = IOService::serviceMatching("NativeGopDisplay")) {
        displayPublished = IOService::addMatchingNotification(gIOPublishNotification, dispMatch,
                                                              displayServicePublished, this, nullptr);
        dispMatch->release();
    }
    __atomic_store_n(&quit, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    this->retain();
    thread_t thread = nullptr;
    if (kernel_thread_start(workerEntry, this, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
        this->release();
        if (displayPublished) {
            displayPublished->remove();
            displayPublished = nullptr;
        }
        if (displayInterest) {
            displayInterest->remove();
            displayInterest = nullptr;
        }
        OSSafeReleaseNULL(displaySvc);
        if (eventPublished) {
            eventPublished->remove();
            eventPublished = nullptr;
        }
        IOLockFree(powerLock);
        powerLock = nullptr;
        IOLockFree(displayLock);
        displayLock = nullptr;
        IOLockFree(screenLock);
        screenLock = nullptr;
        IOService::stop(provider);
        return false;
    }
    thread_deallocate(thread);
#ifdef KERNEL
    registerSysctls();
#endif
    registerService();
    IOLog("MuyuTouch: service started (rot=%u)\n", rotMode);
    return true;
}

void MuyuTouchHID::stop(IOService *provider)
{
    __atomic_store_n(&quit, 1u, __ATOMIC_RELEASE);
    wakePowerWaiters();
    for (unsigned i = 0; i < 600 && __atomic_load_n(&running, __ATOMIC_ACQUIRE); ++i) {
        IOSleep(10);
    }
#ifdef KERNEL
    unregisterSysctls();
    disarmSpiEngineIrq();
#endif
    if (displayPublished) {
        displayPublished->remove();
        displayPublished = nullptr;
    }
    if (displayLock) {
        IOLockLock(displayLock);
        IONotifier *oldInterest = displayInterest;
        IOService *oldDisplay = displaySvc;
        displayInterest = nullptr;
        displaySvc = nullptr;
        IOLockUnlock(displayLock);
        if (oldInterest) {
            oldInterest->remove();
        }
        OSSafeReleaseNULL(oldDisplay);
    }
    if (eventPublished) {
        eventPublished->remove();
        eventPublished = nullptr;
    }
    unpublishNative();
    IOService::stop(provider);
}

void MuyuTouchHID::free()
{
    thermalPerf.finish();
    OSSafeReleaseNULL(nativeReport);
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
        if (dmaPrepared) {
            dmaMemory->complete();
            dmaPrepared = false;
        }
        dmaMemory->release();
        dmaMemory = nullptr;
        dmaVirt = nullptr;
    }
    unmapRegion(smmuMapped);
    unmapRegion(qupMapped);
    unmapRegion(tlmmMapped);
    unmapRegion(gccMapped);
    OSSafeReleaseNULL(kbSvc);
    OSSafeReleaseNULL(gpuPerfSvc);
    OSSafeReleaseNULL(gpuPerfSym);
    if (powerLock) {
        IOLockFree(powerLock);
        powerLock = nullptr;
    }
    if (displayLock) {
        IOLockFree(displayLock);
        displayLock = nullptr;
    }
    if (screenLock) {
        IOLockFree(screenLock);
        screenLock = nullptr;
    }
    IOService::free();
}
