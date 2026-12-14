// SPDX-License-Identifier: BSD-2-Clause-Patent
// MuyuGpu: macOS 27.3 entry + AGXAccelerator (IOGraphicsFamily IOAccelerator) + NativeGopDisplay fence bridge
// for Xiaomi Pad 7 Pro (muyu, SM8635 cliffs, Adreno 735 / gen7_11_0).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "DisplayHold.h"
#include "MuyuThermalGuard.h"

extern "C" {
volatile uint32_t muyu_gpu_thermal_cap_level = 0;
void proc_selfname(void *buf, int size);
void sheng_gpu_power_probe(void);
extern volatile uint32_t native_gpu_power_stage;
bool native_adreno_fences(uint32_t *submitted, uint32_t *retired);
void native_adreno_fence_timeout(uint32_t fence, uint32_t waitMs);
void native_gpu_note_input_event(void);
void native_gpu_note_fence_deadline(uint32_t fence, uint64_t deadlineAbs);
volatile uint32_t *native_gpu_display_irq(void);
bool native_adreno_display_hold_snapshot(DisplayHoldSnapshot *out, bool watermarkOnly);
IOReturn native_adreno_display_hold_wait(uint64_t watermark, uint32_t timeoutMs, DisplayHoldWaitResult *out);
IOReturn native_adreno_new_user_client(IOService *provider, task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties, IOUserClient **handler, unsigned limit);
void native_adreno_note_property_read(const char *key);

// iPadOS / ForSheng-only symbols referenced by GpuPowerProbe.cpp and NativeAdrenoPublish.cpp.
char boot_progress_ext[8][48];
char boot_progress_ext_wide[2][112];
volatile int native_gpu_addon_stage, native_gpu_addon_status, native_gpu_addon2_stage, native_gpu_addon2_status;
volatile int native_gpu_addon_files, native_gpu_addon_written, native_gpu_addon_same, native_gpu_addon_failed, native_gpu_addon_error;
int boot_latency_enabled(void) { return 0; }
void boot_latency_start(void) {}
void boot_latency_record(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {}
unsigned int native_pmap_user_mappings(ppnum_t, void **, uint64_t *, char *) { return 0; }
void sheng_gpu_pool_probe(void) {}
int proc_iterate(unsigned, int (*)(void *, void *), void *, int (*)(void *, void *), void *) { return 0; }
const char *proc_name_address(void *) { return ""; }
volatile uint32_t native_hid_input_events[8] = {};

// iPadOS IOAcceleratorES hooks: unused on macOS 27.3 because AGXAccelerator below matches NativeAdrenoGpuPublished.
void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp");
void native_adreno_accelerator_static_init(void) {}
IOService *native_adreno_accelerator_allocate(void) { return nullptr; }
unsigned native_adreno_accelerator_instance_size(void) { return 0; }

// Real ArmCpu kernel symbols (defined in ArmCpu.cpp inside kernelcollection.bin — do NOT weak-stub).
extern volatile uint64_t armcpu_ipi_interrupts;
extern volatile uint64_t armcpu_ipi_sent;
extern volatile uint32_t armcpu_core_timer[8];
extern volatile uint32_t armcpu_core_sgi[8];
extern volatile uint32_t armcpu_smp_requested;
extern volatile uint32_t armcpu_smp_running;
extern volatile uint32_t armcpu_smp_conduit;
extern volatile uint32_t armcpu_smp_step[8];
extern volatile uint32_t armcpu_smp_fail[8];
extern volatile int32_t armcpu_smp_psci_rc[8];
extern unsigned int processor_avail_count;

// Optional iPadOS GOP scanout handoff hooks referenced by NativeAdrenoPublish.cpp (exact C ABI signatures).
IOReturn native_gop_handoff_call(uint32_t, task_t, const void *, size_t, void *, size_t) __attribute__((weak));
IOReturn native_gop_handoff_call(uint32_t, task_t, const void *, size_t, void *, size_t) { return kIOReturnUnsupported; }
IOMemoryDescriptor *native_gop_handoff_memory(void) __attribute__((weak));
IOMemoryDescriptor *native_gop_handoff_memory(void) { return nullptr; }
int boot_log_export_put(uint32_t, uint32_t, uint32_t, const void *, uint32_t) __attribute__((weak));
int boot_log_export_put(uint32_t, uint32_t, uint32_t, const void *, uint32_t) { return -1; }
}

namespace {

unsigned bootArg(const char *name, unsigned fallback)
{
    unsigned value = fallback;
    PE_parse_boot_argn(name, &value, sizeof value);
    return value;
}

// SM8635 (cliffs) Qualcomm EPSS cpufreq domains (verified from live-fdt.dts and qcom-cpufreq-hw-debug.ko):
//   domain 0 (CPU 0..2, Cortex-A520): 0x17d91000
//   domain 1 (CPU 3..6, Cortex-A720): 0x17d92000
//   domain 2 (CPU 7,    Cortex-X4):   0x17d93000
// Offsets: ENABLE=0x00, DOMAIN_STATE=0x20 (low 8 bits = live L_VAL), FREQ_LUT=0x100 (4B stride), PERF_STATE=0x320.
static constexpr uint64_t kEpssBase[3] = {0x17d91000ull, 0x17d92000ull, 0x17d93000ull};
static constexpr const char *kEpssName[3] = {"E-A520", "P-A720", "Prime-X4"};
static constexpr uint32_t kRegEnable = 0x000u;
static constexpr uint32_t kRegDomainState = 0x020u;
static constexpr uint32_t kRegFreqLut = 0x100u;
static constexpr uint32_t kRegPerfState = 0x320u;
static constexpr unsigned kMaxLut = 40u;

static IOMemoryMap *mapMmioWindow(uint64_t phys, uint32_t bytes)
{
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, bytes);
    if (!mem)
        return nullptr;
    IOMemoryMap *map = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    return map;
}

static void applyCpuEpssMapped(const char *tag, IOMemoryMap *const maps[3], unsigned targetPct, bool allowLower,
                               bool logUnchanged)
{
    auto lvalMhz = [](uint32_t lval) -> uint32_t { return (lval * 192u + 5u) / 10u; };
    for (unsigned d = 0; d < 3u; ++d) {
        if (!maps[d])
            continue;
        auto *regs = reinterpret_cast<volatile uint32_t *>(maps[d]->getVirtualAddress());
        const uint32_t enable = regs[kRegEnable / 4];
        const uint32_t domBefore = regs[kRegDomainState / 4];
        const uint32_t perfBefore = regs[kRegPerfState / 4];
        uint32_t lutLval[kMaxLut] = {};
        unsigned count = 0;
        for (unsigned i = 0; i < kMaxLut; ++i) {
            const uint32_t lval = regs[(kRegFreqLut / 4) + i] & 0xffu;
            if (!lval)
                break;
            if (count > 0 && lval == lutLval[count - 1])
                break;
            lutLval[count++] = lval;
        }
        const uint32_t liveMhzBefore = lvalMhz(domBefore & 0xffu);
        const uint32_t maxMhz = count ? lvalMhz(lutLval[count - 1]) : 0;
        if (targetPct && (enable & 1u) && count >= 2u) {
            const unsigned targetIdx = muyu_thermal::targetLutIndex(count, targetPct);
            const uint32_t curIdx = perfBefore & 0xffu;
            const uint32_t targetMhz = lvalMhz(lutLval[targetIdx]);
            const bool needRaise = curIdx >= count || curIdx < targetIdx || liveMhzBefore < targetMhz;
            const bool needLower = allowLower && curIdx > targetIdx;
            if (needRaise || needLower) {
                // If PERF_STATE already holds targetIdx while DOMAIN_STATE is stuck lower,
                // step down by 1 first so EPSS latches a fresh upward frequency transition.
                if (!needLower && curIdx == targetIdx && liveMhzBefore < targetMhz && targetIdx > 0u) {
                    regs[kRegPerfState / 4] = targetIdx - 1u;
                    __asm__ volatile("dsb sy" ::: "memory");
                    IODelay(100);
                }
                regs[kRegPerfState / 4] = targetIdx;
                __asm__ volatile("dsb sy" ::: "memory");
                IOSleep(2);
                const uint32_t domAfter = regs[kRegDomainState / 4];
                const uint32_t perfAfter = regs[kRegPerfState / 4];
                IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x lut=%u max=%uMHz idx %u->%u live %uMHz->%uMHz (req=%uMHz)\n",
                      tag, d, kEpssName[d], enable, count, maxMhz, curIdx, perfAfter & 0xffu,
                      liveMhzBefore, lvalMhz(domAfter & 0xffu), targetMhz);
            } else if (logUnchanged) {
                IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x lut=%u max=%uMHz idx=%u live=%uMHz (already at req %uMHz)\n",
                      tag, d, kEpssName[d], enable, count, maxMhz, curIdx, liveMhzBefore, targetMhz);
            }
        } else if (logUnchanged) {
            IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x lut=%u max=%uMHz idx=%u live=%uMHz (read-only)\n",
                  tag, d, kEpssName[d], enable, count, maxMhz, perfBefore & 0xffu, liveMhzBefore);
        }
    }
}

static void probeAndBoostCpuEpss(const char *tag)
{
    unsigned targetPct = bootArg("muyu-cpufreq", 0);
    if (targetPct > 95u)
        targetPct = 95u;
    IOMemoryMap *maps[3] = {};
    for (unsigned d = 0; d < 3u; ++d)
        maps[d] = mapMmioWindow(kEpssBase[d], 0x1000u);
    applyCpuEpssMapped(tag, maps, targetPct, true, true);
    for (unsigned d = 0; d < 3u; ++d) {
        if (maps[d])
            maps[d]->release();
    }
}

static void logSmpSnapshot(const char *tag)
{
    IOLog("MuyuSmp(%s): avail=%u running=%u req=%u conduit=%u ipi_sent=%llu ipi_rx=%llu\n",
          tag, processor_avail_count, unsigned(armcpu_smp_running), unsigned(armcpu_smp_requested),
          unsigned(armcpu_smp_conduit), (unsigned long long)armcpu_ipi_sent,
          (unsigned long long)armcpu_ipi_interrupts);
    IOLog("MuyuSmp(%s) c0..3: 0(%u/%u/%d t%u i%u) 1(%u/%u/%d t%u i%u) 2(%u/%u/%d t%u i%u) 3(%u/%u/%d t%u i%u)\n",
          tag,
          unsigned(armcpu_smp_step[0]), unsigned(armcpu_smp_fail[0]), int(armcpu_smp_psci_rc[0]), unsigned(armcpu_core_timer[0]), unsigned(armcpu_core_sgi[0]),
          unsigned(armcpu_smp_step[1]), unsigned(armcpu_smp_fail[1]), int(armcpu_smp_psci_rc[1]), unsigned(armcpu_core_timer[1]), unsigned(armcpu_core_sgi[1]),
          unsigned(armcpu_smp_step[2]), unsigned(armcpu_smp_fail[2]), int(armcpu_smp_psci_rc[2]), unsigned(armcpu_core_timer[2]), unsigned(armcpu_core_sgi[2]),
          unsigned(armcpu_smp_step[3]), unsigned(armcpu_smp_fail[3]), int(armcpu_smp_psci_rc[3]), unsigned(armcpu_core_timer[3]), unsigned(armcpu_core_sgi[3]));
    IOLog("MuyuSmp(%s) c4..7: 4(%u/%u/%d t%u i%u) 5(%u/%u/%d t%u i%u) 6(%u/%u/%d t%u i%u) 7(%u/%u/%d t%u i%u)\n",
          tag,
          unsigned(armcpu_smp_step[4]), unsigned(armcpu_smp_fail[4]), int(armcpu_smp_psci_rc[4]), unsigned(armcpu_core_timer[4]), unsigned(armcpu_core_sgi[4]),
          unsigned(armcpu_smp_step[5]), unsigned(armcpu_smp_fail[5]), int(armcpu_smp_psci_rc[5]), unsigned(armcpu_core_timer[5]), unsigned(armcpu_core_sgi[5]),
          unsigned(armcpu_smp_step[6]), unsigned(armcpu_smp_fail[6]), int(armcpu_smp_psci_rc[6]), unsigned(armcpu_core_timer[6]), unsigned(armcpu_core_sgi[6]),
          unsigned(armcpu_smp_step[7]), unsigned(armcpu_smp_fail[7]), int(armcpu_smp_psci_rc[7]), unsigned(armcpu_core_timer[7]), unsigned(armcpu_core_sgi[7]));
}

static void formatDeciC(int32_t deci, char *buf, size_t n)
{
    if (deci < -2000) {
        snprintf(buf, n, "n/a");
        return;
    }
    const bool neg = deci < 0;
    const int32_t mag = neg ? -deci : deci;
    snprintf(buf, n, "%s%d.%dC", neg ? "-" : "", int(mag / 10), int(mag % 10));
}

void progressLoggerThread(void *, wait_result_t)
{
    char prev[8][48] = {};
    char prevWide[2][112] = {};
    uint32_t prevStage = 0;

    unsigned basePct = bootArg("muyu-cpufreq", 0);
    if (basePct > 95u)
        basePct = 95u;
    const bool thermalEnabled = bootArg("muyu-thermal-off", 0) == 0;

    IOMemoryMap *epssMaps[3] = {};
    for (unsigned d = 0; d < 3u; ++d)
        epssMaps[d] = mapMmioWindow(kEpssBase[d], 0x1000u);

    IOMemoryMap *tsensMap0 = thermalEnabled ? mapMmioWindow(muyu_thermal::kTsens0Base, muyu_thermal::kTsensMapBytes) : nullptr;
    IOMemoryMap *tsensMap1 = thermalEnabled ? mapMmioWindow(muyu_thermal::kTsens1Base, muyu_thermal::kTsensMapBytes) : nullptr;
    auto *tsens0 = tsensMap0 ? reinterpret_cast<volatile const uint32_t *>(tsensMap0->getVirtualAddress()) : nullptr;
    auto *tsens1 = tsensMap1 ? reinterpret_cast<volatile const uint32_t *>(tsensMap1->getVirtualAddress()) : nullptr;

    muyu_thermal::ThermalGuardState thermal{};
    uint32_t activeCpuPct = basePct;
    bool loggedFirstThermal = false;
    int32_t lastLoggedSocDeci = -2049;

    if (thermalEnabled) {
        IOLog("MuyuThermal: guard armed (tsens0=%s tsens1=%s baseCpuPct=%u%%, warm=92C/86C hot=99C/92C emerg=105C/97C)\n",
              tsens0 ? "ok" : "nomap", tsens1 ? "ok" : "nomap", basePct);
    } else {
        IOLog("MuyuThermal: disabled via muyu-thermal-off=1\n");
    }

    for (uint64_t ticks = 0;; ++ticks) {
        if (ticks == 30) {
            logSmpSnapshot("6s");
            applyCpuEpssMapped("post-smp", epssMaps, activeCpuPct, true, true);
        } else if (ticks == 150) {
            logSmpSnapshot("30s");
            applyCpuEpssMapped("30s", epssMaps, activeCpuPct, true, true);
        }

        if (thermalEnabled && ((ticks < 150 && (ticks % 10u) == 0u) || ticks >= 150)) {
            const uint32_t prevThermalStage = thermal.stage;
            const auto sample = muyu_thermal::sampleSm8635Tsens(
                tsens0 != nullptr, [tsens0](uint32_t off) { return tsens0[off / 4u]; },
                tsens1 != nullptr, [tsens1](uint32_t off) { return tsens1[off / 4u]; });
            const auto dec = thermal.update(sample, basePct);
            __atomic_store_n(&muyu_gpu_thermal_cap_level, dec.gpuCapLevel, __ATOMIC_RELEASE);
            if (dec.changed) {
                activeCpuPct = dec.cpuPct;
                char sSoc[16], sCpu[16], sGpu[16];
                formatDeciC(sample.socMaxDeci, sSoc, sizeof sSoc);
                formatDeciC(sample.cpuMaxDeci, sCpu, sizeof sCpu);
                formatDeciC(sample.gpuMaxDeci, sGpu, sizeof sGpu);
                IOLog("MuyuThermal: stage %u->%u soc=%s (t%u.s%u) cpu=%s gpu=%s valid=%u -> cpuPct=%u%% gpuCap=%u%s\n",
                      prevThermalStage, dec.stage, sSoc, unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor),
                      sCpu, sGpu, unsigned(sample.validCount), dec.cpuPct, dec.gpuCapLevel,
                      dec.unreadableFallback ? " [sensor-fallback]" : "");
                if (activeCpuPct)
                    applyCpuEpssMapped("thermal", epssMaps, activeCpuPct, true, false);
                lastLoggedSocDeci = sample.socMaxDeci;
                loggedFirstThermal = true;
            } else if (sample.validCount > 0u &&
                       (!loggedFirstThermal ||
                        (ticks >= 150 && ((ticks - 150u) % 30u) == 0u &&
                         (dec.stage > 0u || (sample.socMaxDeci - lastLoggedSocDeci >= 30) ||
                          (lastLoggedSocDeci - sample.socMaxDeci >= 30))))) {
                char sSoc[16], sPeak[16], sCpu[16], sGpu[16];
                formatDeciC(sample.socMaxDeci, sSoc, sizeof sSoc);
                formatDeciC(thermal.peakDeci, sPeak, sizeof sPeak);
                formatDeciC(sample.cpuMaxDeci, sCpu, sizeof sCpu);
                formatDeciC(sample.gpuMaxDeci, sGpu, sizeof sGpu);
                IOLog("MuyuThermal: stage=%u soc=%s (t%u.s%u peak=%s) cpu=%s gpu=%s valid=%u cpuPct=%u%% gpuCap=%u\n",
                      dec.stage, sSoc, unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor), sPeak,
                      sCpu, sGpu, unsigned(sample.validCount), dec.cpuPct, dec.gpuCapLevel);
                lastLoggedSocDeci = sample.socMaxDeci;
                loggedFirstThermal = true;
            }
        }

        const uint32_t stage = native_gpu_power_stage;
        if (stage != prevStage) {
            IOLog("MuyuGpu: stage 0x%x -> 0x%x\n", prevStage, stage);
            prevStage = stage;
        }
        for (unsigned r = 0; r < 8; ++r) {
            char cur[48];
            memcpy(cur, boot_progress_ext[r], sizeof cur);
            cur[sizeof(cur) - 1] = '\0';
            if (cur[0] && strncmp(cur, prev[r], sizeof cur) != 0) {
                memcpy(prev[r], cur, sizeof cur);
                IOLog("MuyuGpu: [%u] %s\n", r, cur);
            }
        }
        for (unsigned r = 0; r < 2; ++r) {
            char cur[112];
            memcpy(cur, boot_progress_ext_wide[r], sizeof cur);
            cur[sizeof(cur) - 1] = '\0';
            if (cur[0] && strncmp(cur, prevWide[r], sizeof cur) != 0) {
                memcpy(prevWide[r], cur, sizeof cur);
                IOLog("MuyuGpu: [W%u] %s\n", r, cur);
            }
        }
        IOSleep(ticks < 150 ? 200 : 2000);
    }
}

} // namespace

// ---- MuyuGpu starter & NativeGopDisplay fence bridge ----

class MuyuGpu : public IOService {
    OSDeclareDefaultStructors(MuyuGpu)
public:
    bool start(IOService *provider) override;
    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                  void *param3, void *param4) override;
};

OSDefineMetaClassAndStructors(MuyuGpu, IOService)

bool MuyuGpu::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    const unsigned mode = bootArg("sheng-gpu-power", 0);
    probeAndBoostCpuEpss("boot");
    registerService();
    if (!mode) {
        IOLog("MuyuGpu: off (set sheng-gpu-power=9 to enable Adreno 735)\n");
        return true;
    }
    IOLog("MuyuGpu: starting Adreno 735 (SM8635 cliffs, gen7_11_0) bring-up mode=%u\n", mode);
    thread_t logThread = nullptr;
    if (kernel_thread_start(progressLoggerThread, nullptr, &logThread) == KERN_SUCCESS)
        thread_deallocate(logThread);
    sheng_gpu_power_probe();
    return true;
}

IOReturn MuyuGpu::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                       void *param3, void *param4)
{
    if (functionName && functionName->isEqualTo("native-adreno-fences")) {
        if (!param1 || !param2)
            return kIOReturnBadArgument;
        if (param3)
            static_cast<DisplayFenceSignal *>(param3)->sample(native_gpu_display_irq());
        return native_adreno_fences(static_cast<uint32_t *>(param1), static_cast<uint32_t *>(param2))
                   ? kIOReturnSuccess
                   : kIOReturnNotReady;
    }
    if (functionName && functionName->isEqualTo("piano-gpu-fence-timeout")) {
        native_adreno_fence_timeout(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param1)),
                                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param2)));
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("piano-gpu-fence-deadline")) {
        native_gpu_note_fence_deadline(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param1)),
                                       static_cast<uint64_t>(reinterpret_cast<uintptr_t>(param2)));
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("piano-perf-input")) {
        native_gpu_note_input_event();
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("native-adreno-display-hold")) {
        const uintptr_t op = reinterpret_cast<uintptr_t>(param1);
        if (op == 0) {
            auto *snap = static_cast<DisplayHoldSnapshot *>(param2);
            if (!snap)
                return kIOReturnBadArgument;
            return native_adreno_display_hold_snapshot(snap, param3 != nullptr) ? kIOReturnSuccess : kIOReturnNotReady;
        }
        if (op == 1) {
            auto *res = static_cast<DisplayHoldWaitResult *>(param4);
            if (!res)
                return kIOReturnBadArgument;
            return native_adreno_display_hold_wait(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(param2)),
                                                   static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param3)), res);
        }
        return kIOReturnBadArgument;
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

// ---- macOS Metal IOAccelerator (IOGraphicsFamily) ----

class AGXAccelerator : public IOAccelerator {
    OSDeclareDefaultStructors(AGXAccelerator)
public:
    bool start(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
    OSObject *copyProperty(const OSSymbol *key) const override;
    OSObject *copyProperty(const OSString *key) const override;
    OSObject *copyProperty(const char *key) const override;
};

OSDefineMetaClassAndStructors(AGXAccelerator, IOAccelerator)

bool AGXAccelerator::start(IOService *provider)
{
    if (!IOAccelerator::start(provider))
        return false;
    unsigned metalTrack = bootArg("muyu-gpu-metal", bootArg("sheng-gpu-metal", 1));
    const char *pluginName = (metalTrack == 2) ? "NativeAdrenoMetalV2" : "NativeAdrenoMetal";
    if (metalTrack == 2)
        setProperty("MetalPluginName", pluginName);
    setProperty("model", "Adreno 735");
    setProperty("NativeSandboxGrantProcess", "WindowServer");
    setProperty("NativeSandboxGrantAll", kOSBooleanTrue);
    registerService();
    IOLog("MuyuGpu: AGXAccelerator started on %s (MetalPluginName %s, track=%u)\n",
          provider->getName(), pluginName, metalTrack);
    return true;
}

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                       IOUserClient **handler)
{
    const unsigned limit = bootArg("muyu-gpu-metal-opens", 0);
    const IOReturn status = native_adreno_new_user_client(this, owningTask, securityID, type, properties, handler, limit);
    static unsigned logged;
    if (logged < 160) {
        logged++;
        char name[20] = {};
        proc_selfname(name, sizeof name);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        IOLog("MuyuGpu: %s opens AGXAccelerator type=%#x -> %#x (at %llu ms)\n", name, unsigned(type), status,
              (unsigned long long)(ns / 1000000ull));
    }
    return status;
}

static void notePropertyRead(const char *key)
{
    native_adreno_note_property_read(key);
    static unsigned logged;
    if (key && !strcmp(key, "MetalPluginName") && logged < 96) {
        logged++;
        char name[20] = {};
        proc_selfname(name, sizeof name);
        IOLog("MuyuGpu: %s reads MetalPluginName\n", name);
    }
}

OSObject *AGXAccelerator::copyProperty(const OSSymbol *key) const
{
    notePropertyRead(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const OSString *key) const
{
    notePropertyRead(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const char *key) const
{
    notePropertyRead(key);
    return IORegistryEntry::copyProperty(key);
}
