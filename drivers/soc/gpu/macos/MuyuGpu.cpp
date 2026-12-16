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
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "DisplayHold.h"
#include "MuyuRpmhCmdDb.h"
#include "MuyuThermalGuard.h"

extern "C" {
volatile uint32_t muyu_gpu_thermal_cap_level = 0;
void proc_selfname(void *buf, int size);
void sheng_gpu_power_probe(void);
void muyu_gpu_llcc_probe_readonly(void) __attribute__((weak));
extern volatile uint32_t native_gpu_power_stage;
bool native_adreno_fences(uint32_t *submitted, uint32_t *retired);
bool native_adreno_display_fences(uint32_t *submitted, uint32_t *retired);
extern "C" uint64_t native_adreno_compositor_submits(void) __attribute__((weak));
uint64_t native_gop_display_swaps(void) __attribute__((weak));
void native_adreno_fence_timeout(uint32_t fence, uint32_t waitMs);
void native_gpu_note_input_event(void);
void native_gpu_note_fence_deadline(uint32_t fence, uint64_t deadlineAbs, uint32_t flags);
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

struct MuyuRpmhCmd {
    uint32_t addr;
    uint32_t data;
    uint32_t wait;
};
int piano_rpmh_write_batch(uint32_t state, const struct MuyuRpmhCmd *cmds, uint32_t count);
int piano_cpuidle_snapshot_ticks(uint64_t *now_out, uint64_t idle_out[8]) __attribute__((weak));
}

namespace {

unsigned bootArg(const char *name, unsigned fallback)
{
    unsigned value = fallback;
    PE_parse_boot_argn(name, &value, sizeof value);
    return value;
}

// SM8635 (cliffs) Qualcomm EPSS cpufreq domains (verified from live qcom,cpufreq-hw/reg & qcom-cpufreq-hw-debug.ko):
// Note: SM8635 qcom,cpufreq-hw/reg only exposes 0x17d91000/2000/3000 (do NOT access 0x17d90000; not mapped to HLOS).
//   domain 0 (CPU 0..2, Cortex-A520):    0x17d91000 (3 cores)
//   domain 1 (CPU 3..6, Cortex-A720):    0x17d92000 (4 cores)
//   domain 2 (CPU 7,    Cortex-X4):      0x17d93000 (1 core)
// Offsets: ENABLE=0x00, DOMAIN_STATE=0x20 (low 8 bits = live L_VAL), DCVS_CTRL=0xB0 (bit 0 = per_core_dcvs),
//          FREQ_LUT=0x100 (4B stride), PERF_STATE=0x320 (+ i*4 per core when per_core_dcvs).
static constexpr uint64_t kEpssBase[3] = {0x17d91000ull, 0x17d92000ull, 0x17d93000ull};
static constexpr const char *kEpssName[3] = {"E-A520", "P-A720", "Prime-X4"};
static constexpr unsigned kEpssCores[3] = {3u, 4u, 1u};
static constexpr uint32_t kRegEnable = 0x000u;
static constexpr uint32_t kRegDebugStatus = 0x01cu;
static constexpr uint32_t kRegDomainState = 0x020u;
static constexpr uint32_t kRegDcvsCtrl = 0x0b0u;
static constexpr uint32_t kRegDebugSrb = 0x0bcu;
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

static void dumpEpssFloorRegistersOnce(unsigned d, const volatile uint32_t *regs, uint32_t liveMhz,
                                       uint32_t targetMhz, bool postBoot)
{
    static bool dumped[2][3] = {};
    const unsigned bucket = postBoot ? 1u : 0u;
    if (d >= 3u || dumped[bucket][d] || !regs)
        return;
    dumped[bucket][d] = true;

    // SM8635 live.fdt qcom,link-list + EPSS reg verified safe register whitelist inside the 4 KiB EPSS domain page.
    static constexpr uint16_t kSafeOffs[] = {
        0x014u, 0x024u, 0x028u, 0x02cu, 0x030u, 0x034u, 0x038u, 0x03cu,
        0x040u, 0x044u, 0x048u, 0x04cu, 0x050u, 0x054u, 0x058u, 0x05cu,
        0x060u, 0x064u, 0x068u, 0x06cu, 0x070u, 0x074u, 0x078u,
        0x080u, 0x084u, 0x088u, 0x08cu, 0x090u, 0x0b8u,
        0x0d0u, 0x0d4u, 0x0d8u, 0x0dcu, 0x0e0u, 0x0e4u, 0x0e8u, 0x0ecu, 0x0f0u,
        0x300u, 0x304u, 0x308u, 0x30cu, 0x310u,
        0x34cu, 0x350u, 0x360u, 0x364u, 0x368u, 0x36cu, 0x370u,
        0x3b0u, 0x3b4u, 0x3b8u, 0x3bcu, 0x3c0u, 0x3c4u,
        0x3e0u, 0x3e4u, 0x404u, 0x408u, 0x40cu,
        0x420u, 0x430u, 0x450u, 0x470u,
    };

    char line[168] = {};
    size_t pos = 0;
    unsigned chunk = 0;
    const char *phase = postBoot ? "post30s" : "boot";
    for (uint16_t off : kSafeOffs) {
        const uint32_t v = regs[off / 4u];
        if (!v)
            continue;
        char entry[24];
        const int elen = snprintf(entry, sizeof entry, "%03x=%#x", unsigned(off), v);
        if (elen <= 0)
            continue;
        if (pos + (pos ? 1u : 0u) + size_t(elen) >= sizeof(line)) {
            IOLog("MuyuCpuFreq(floor-dump:%s): dom%u (%s) live=%uMHz > req=%uMHz [%u] %s\n",
                  phase, d, kEpssName[d], liveMhz, targetMhz, chunk++, line);
            pos = 0;
            line[0] = '\0';
        }
        const int wrote = snprintf(line + pos, sizeof(line) - pos, "%s%s", pos ? " " : "", entry);
        if (wrote > 0 && size_t(wrote) < sizeof(line) - pos)
            pos += size_t(wrote);
    }
    if (pos > 0) {
        IOLog("MuyuCpuFreq(floor-dump:%s): dom%u (%s) live=%uMHz > req=%uMHz [%u] %s\n",
              phase, d, kEpssName[d], liveMhz, targetMhz, chunk, line);
    } else if (chunk == 0) {
        IOLog("MuyuCpuFreq(floor-dump:%s): dom%u (%s) live=%uMHz > req=%uMHz [all zero]\n",
              phase, d, kEpssName[d], liveMhz, targetMhz);
    }
}

static void applyCpuEpssMapped(const char *tag, IOMemoryMap *const maps[3], const uint32_t targetPct[3],
                               bool allowLower, bool logUnchanged, bool quiet = false, bool postBoot = false)
{
    auto lvalMhz = [](uint32_t lval) -> uint32_t { return (lval * 192u + 5u) / 10u; };
    for (unsigned d = 0; d < 3u; ++d) {
        if (!maps[d])
            continue;
        const unsigned domPct = targetPct ? targetPct[d] : 0u;
        auto *regs = reinterpret_cast<volatile uint32_t *>(maps[d]->getVirtualAddress());
        const uint32_t enable = regs[kRegEnable / 4];
        const uint32_t dbgBefore = regs[kRegDebugStatus / 4];
        const uint32_t domBefore = regs[kRegDomainState / 4];
        const uint32_t dcvsCtrl = regs[kRegDcvsCtrl / 4];
        const uint32_t dbgSrb = regs[kRegDebugSrb / 4];
        const bool perCore = (dcvsCtrl & 1u) != 0u;
        uint32_t slotBefore[4] = {};
        for (unsigned i = 0; i < kEpssCores[d] && i < 4u; ++i)
            slotBefore[i] = regs[(kRegPerfState / 4) + i] & 0xffu;
        const uint32_t perfBefore = slotBefore[0];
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
        bool anyExtraVote = false;
        for (unsigned i = 1u; i < kEpssCores[d] && i < 4u; ++i) {
            if (slotBefore[i] > 0u && slotBefore[i] < count)
                anyExtraVote = true;
        }
        const unsigned slots = (perCore || anyExtraVote) ? kEpssCores[d] : 1u;
        const uint32_t liveMhzBefore = lvalMhz(domBefore & 0xffu);
        const uint32_t maxMhz = count ? lvalMhz(lutLval[count - 1]) : 0;
        if (domPct && (enable & 1u) && count >= 2u) {
            const unsigned targetIdx = muyu_thermal::targetLutIndex(count, domPct);
            const uint32_t curIdx = perfBefore;
            const uint32_t targetMhz = lvalMhz(lutLval[targetIdx]);
            bool needRaise = liveMhzBefore < targetMhz;
            bool needLower = false;
            for (unsigned i = 0; i < slots; ++i) {
                if (slotBefore[i] >= count || slotBefore[i] < targetIdx)
                    needRaise = true;
                if (allowLower && slotBefore[i] > targetIdx)
                    needLower = true;
            }
            if (needRaise || needLower) {
                // If slot 0 already holds targetIdx while DOMAIN_STATE is stuck lower,
                // step down all active slots by 1 first so EPSS latches a fresh upward transition.
                if (!needLower && curIdx == targetIdx && liveMhzBefore < targetMhz && targetIdx > 0u) {
                    for (unsigned i = 0; i < slots; ++i)
                        regs[(kRegPerfState / 4) + i] = targetIdx - 1u;
                    __asm__ volatile("dsb sy" ::: "memory");
                    IODelay(100);
                }
                for (unsigned i = 0; i < slots; ++i)
                    regs[(kRegPerfState / 4) + i] = targetIdx;
                __asm__ volatile("dsb sy" ::: "memory");
                if (!quiet) {
                    IOSleep(5);
                    const uint32_t domAfter = regs[kRegDomainState / 4];
                    const uint32_t dbgAfter = regs[kRegDebugStatus / 4];
                    uint32_t slotAfter[4] = {};
                    for (unsigned i = 0; i < kEpssCores[d] && i < 4u; ++i)
                        slotAfter[i] = regs[(kRegPerfState / 4) + i] & 0xffu;
                    const uint32_t liveAfter = lvalMhz(domAfter & 0xffu);
                    IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x dcvs=%#x slots=%u lut=%u max=%uMHz idx %u->%u live %uMHz->%uMHz (req=%uMHz s=%u/%u/%u/%u dbg=%#x->%#x srb=%#x)\n",
                          tag, d, kEpssName[d], enable, dcvsCtrl, slots, count, maxMhz, curIdx, slotAfter[0],
                          liveMhzBefore, liveAfter, targetMhz, slotAfter[0], slotAfter[1], slotAfter[2], slotAfter[3],
                          dbgBefore, dbgAfter, dbgSrb);
                    if (liveAfter > targetMhz)
                        dumpEpssFloorRegistersOnce(d, regs, liveAfter, targetMhz, postBoot);
                }
            } else if (logUnchanged && !quiet) {
                IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x dcvs=%#x slots=%u lut=%u max=%uMHz idx=%u live=%uMHz (already at req %uMHz s=%u/%u/%u/%u dbg=%#x srb=%#x)\n",
                      tag, d, kEpssName[d], enable, dcvsCtrl, slots, count, maxMhz, curIdx, liveMhzBefore, targetMhz,
                      slotBefore[0], slotBefore[1], slotBefore[2], slotBefore[3], dbgBefore, dbgSrb);
                if (liveMhzBefore > targetMhz)
                    dumpEpssFloorRegistersOnce(d, regs, liveMhzBefore, targetMhz, postBoot);
            }
        } else if (logUnchanged && !quiet) {
            IOLog("MuyuCpuFreq(%s): dom%u (%s) en=%#x dcvs=%#x slots=%u lut=%u max=%uMHz idx=%u live=%uMHz (read-only s=%u/%u/%u/%u dbg=%#x srb=%#x)\n",
                  tag, d, kEpssName[d], enable, dcvsCtrl, slots, count, maxMhz, perfBefore, liveMhzBefore,
                  slotBefore[0], slotBefore[1], slotBefore[2], slotBefore[3], dbgBefore, dbgSrb);
        }
    }
}

static void probeAndBoostCpuEpss(const char *tag)
{
    unsigned targetPct = bootArg("muyu-cpufreq", 0);
    if (targetPct > 95u)
        targetPct = 95u;
    unsigned primePct = bootArg("muyu-cpufreq-prime", targetPct);
    if (primePct > 95u)
        primePct = 95u;
    const auto targets = muyu_thermal::computeDomainCpuPcts(targetPct, primePct, 0u, true, targetPct);
    IOMemoryMap *maps[3] = {};
    for (unsigned d = 0; d < 3u; ++d)
        maps[d] = mapMmioWindow(kEpssBase[d], 0x1000u);
    applyCpuEpssMapped(tag, maps, targets.pct, true, true, false);
    for (unsigned d = 0; d < 3u; ++d) {
        if (maps[d])
            maps[d]->release();
    }
}

struct RpmhDynamicRails {
    bool valid = false;
    uint32_t cxAddr = 0;
    uint32_t mxAddr = 0;
    uint32_t cxHlvl[3] = {};
    uint32_t mxHlvl[3] = {};
    uint32_t cxVlvl[3] = {};
    uint32_t mxVlvl[3] = {};
};
RpmhDynamicRails gDynamicRails{};

static void probeSm8635RpmhBootVotesOnce(IOMemoryMap *const epssMaps[3], const uint32_t desiredPct[3])
{
    static bool done = false;
    if (done)
        return;
    done = true;

    muyu_rpmh::ArcAux cxArc{}, mxArc{}, mxcArc{}, mmcxArc{};

    // 1. Read-only snapshot of cmd-db (0x81C60000, 128 KiB) using aligned 32-bit device reads.
    constexpr uint64_t kCmdDbPhys = 0x81C60000ull;
    constexpr uint32_t kCmdDbBytes = 0x20000u;
    IOMemoryMap *dbMap = mapMmioWindow(kCmdDbPhys, kCmdDbBytes);
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbBytes));
    if (dbMap && db) {
        auto *dbWords = reinterpret_cast<volatile const uint32_t *>(dbMap->getVirtualAddress());
        for (uint32_t i = 0; i < kCmdDbBytes / 4u; ++i) {
            const uint32_t w = dbWords[i];
            memcpy(db + 4u * i, &w, 4u);
        }
        uint32_t magic = 0;
        memcpy(&magic, db + 4u, 4u);
        if (magic == muyu_rpmh::kCmdDbMagic) {
            muyu_rpmh::parseArcResource(db, kCmdDbBytes, "cx.lvl", cxArc);
            muyu_rpmh::parseArcResource(db, kCmdDbBytes, "mx.lvl", mxArc);
            muyu_rpmh::parseArcResource(db, kCmdDbBytes, "mxc.lvl", mxcArc);
            muyu_rpmh::parseArcResource(db, kCmdDbBytes, "mmcx.lvl", mmcxArc);
            IOLog("MuyuRpmh(cmd-db): cx.lvl=%#x mx.lvl=%#x mxc.lvl=%#x mmcx.lvl=%#x\n",
                  cxArc.addr, mxArc.addr, mxcArc.addr, mmcxArc.addr);

            struct ArcNamed { const char *name; const muyu_rpmh::ArcAux *arc; };
            const ArcNamed kArcList[4] = {
                {"cx.lvl", &cxArc},
                {"mx.lvl", &mxArc},
                {"mxc.lvl", &mxcArc},
                {"mmcx.lvl", &mmcxArc},
            };
            for (const auto &item : kArcList) {
                if (!item.arc->found)
                    continue;
                char vbuf[144] = {};
                size_t vpos = 0;
                for (unsigned j = 0; j < unsigned(item.arc->count); ++j) {
                    const int w = snprintf(vbuf + vpos, sizeof(vbuf) - vpos, "%s%u",
                                           j ? "," : "", unsigned(item.arc->levels[j]));
                    if (w > 0 && size_t(w) < sizeof(vbuf) - vpos)
                        vpos += size_t(w);
                }
                IOLog("MuyuRpmh(arc-aux): %s(%#x) n=%u: %s\n",
                      item.name, item.arc->addr, unsigned(item.arc->count), vbuf);
            }

            muyu_rpmh::BcmAux bcms[32] = {};
            const unsigned bcnt = muyu_rpmh::parseBcmRange(db, kCmdDbBytes, 0x50000u, 0x50070u, bcms, 32u);
            char bline[180] = {};
            size_t bpos = 0;
            for (unsigned i = 0; i < bcnt; ++i) {
                char entry[48];
                const int elen = snprintf(entry, sizeof(entry), "%s(%#x)=u%u/w%u/v%u",
                                          bcms[i].name, bcms[i].addr, bcms[i].unit,
                                          unsigned(bcms[i].width), unsigned(bcms[i].vcd));
                if (elen <= 0)
                    continue;
                if (bpos + (bpos ? 1u : 0u) + size_t(elen) >= sizeof(bline)) {
                    IOLog("MuyuRpmh(bcm-aux): %s\n", bline);
                    bpos = 0;
                    bline[0] = '\0';
                }
                const int w = snprintf(bline + bpos, sizeof(bline) - bpos, "%s%s", bpos ? " " : "", entry);
                if (w > 0 && size_t(w) < sizeof(bline) - bpos)
                    bpos += size_t(w);
            }
            if (bpos > 0)
                IOLog("MuyuRpmh(bcm-aux): %s\n", bline);
        } else {
            IOLog("MuyuRpmh(cmd-db): bad magic=%#x\n", magic);
        }
    } else {
        IOLog("MuyuRpmh(cmd-db): map=%p buf=%p failed\n", (void *)dbMap, (void *)db);
    }
    if (db)
        IOFreeData(db, kCmdDbBytes);
    if (dbMap)
        dbMap->release();

    // 2. Read-only scan of APPS RSC DRV-2 (0x17A20000, TCS 0..6) to inspect ABL boot proxy votes.
    IOMemoryMap *rscMap = mapMmioWindow(0x17A20000ull, 0x10000u);
    if (rscMap) {
        auto *rsc = reinterpret_cast<volatile const uint32_t *>(rscMap->getVirtualAddress());
        const uint32_t rscId = rsc[0x00u / 4u];
        const uint32_t solverCfg = rsc[0x04u / 4u];
        const uint32_t prntChld = rsc[0x0cu / 4u];
        const uint32_t ncpt = (rscId >> 27) & 0x1fu;
        const uint32_t maxCmds = (ncpt && ncpt <= 16u) ? ncpt : 16u;
        IOLog("MuyuRpmh(boot-tcs): drv2 id=%#x solver=%#x cfg=%#x ncpt=%u\n",
              rscId, solverCfg, prntChld, maxCmds);

        unsigned logged = 0;
        for (unsigned tcs = 0; tcs < 7u && logged < 24u; ++tcs) {
            const uint32_t base = 0xd00u + tcs * 672u;
            const uint32_t ctrl = rsc[(base + 0x24u) / 4u];
            const uint32_t stat = rsc[(base + 0x28u) / 4u];
            const uint32_t enMask = rsc[(base + 0x2cu) / 4u];
            if (!enMask && !(ctrl & 0xffffu))
                continue;
            char line[168] = {};
            size_t pos = 0;
            for (unsigned c = 0; c < maxCmds && logged < 24u; ++c) {
                if ((enMask & (1u << c)) == 0u)
                    continue;
                const uint32_t cBase = base + c * 24u;
                const uint32_t msgid = rsc[(cBase + 0x34u) / 4u];
                const uint32_t addr = rsc[(cBase + 0x38u) / 4u];
                const uint32_t data = rsc[(cBase + 0x3cu) / 4u];
                if (!addr && !data)
                    continue;
                char item[40];
                const int len = snprintf(item, sizeof item, "%u:%#x=%#x(m%#x)", c, addr, data, msgid & 0x1ffffu);
                if (len <= 0)
                    continue;
                if (pos + (pos ? 1u : 0u) + size_t(len) >= sizeof(line)) {
                    IOLog("MuyuRpmh(boot-tcs): tcs%u en=%#x ctrl=%#x st=%#x | %s\n", tcs, enMask, ctrl, stat, line);
                    pos = 0;
                    line[0] = '\0';
                }
                const int w = snprintf(line + pos, sizeof(line) - pos, "%s%s", pos ? " " : "", item);
                if (w > 0 && size_t(w) < sizeof(line) - pos)
                    pos += size_t(w);
                ++logged;
            }
            if (pos > 0) {
                IOLog("MuyuRpmh(boot-tcs): tcs%u en=%#x ctrl=%#x st=%#x | %s\n", tcs, enMask, ctrl, stat, line);
            } else {
                IOLog("MuyuRpmh(boot-tcs): tcs%u en=%#x ctrl=%#x st=%#x (empty)\n", tcs, enMask, ctrl, stat);
            }
        }
        rscMap->release();
    } else {
        IOLog("MuyuRpmh(boot-tcs): DRV-2 map failed\n");
    }

    // 3. Read-only L3 EPSS (0x17d90000) + dom1 EPSS_VOLT_LUT (0x200) snapshot.
    if (IOMemoryMap *l3Map = mapMmioWindow(0x17d90000ull, 0x1000u)) {
        auto *l3 = reinterpret_cast<volatile const uint32_t *>(l3Map->getVirtualAddress());
        const uint32_t en = l3[0x00u / 4u];
        const uint32_t dbg = l3[0x1cu / 4u];
        const uint32_t dom = l3[0x20u / 4u];
        const uint32_t s90 = l3[0x90u / 4u];
        const uint32_t lut0 = l3[0x100u / 4u];
        const uint32_t s320 = l3[0x320u / 4u];
        const uint32_t liveMhz = ((dom & 0xffu) * 192u + 5u) / 10u;
        IOLog("MuyuCpuFreq(l3-epss): en=%#x dom=%#x(%uMHz) dbg=%#x s90=%#x s320=%#x lut0=%#x\n",
              en, dom, liveMhz, dbg, s90, s320, lut0);
        l3Map->release();
    } else {
        IOLog("MuyuCpuFreq(l3-epss): map failed\n");
    }

    auto logDomVlut = [](const char *tag, IOMemoryMap *map, const unsigned *indices, unsigned count) {
        if (!map)
            return;
        auto *regs = reinterpret_cast<volatile const uint32_t *>(map->getVirtualAddress());
        char vline[180] = {};
        size_t vpos = 0;
        for (unsigned k = 0; k < count; ++k) {
            const unsigned idx = indices[k];
            const uint32_t vlut = regs[(0x200u / 4u) + idx];
            const uint32_t lval = regs[(kRegFreqLut / 4u) + idx] & 0xffu;
            const uint32_t mhz = (lval * 192u + 5u) / 10u;
            const int w = snprintf(vline + vpos, sizeof(vline) - vpos, "%s%u:%#x/%u",
                                   vpos ? " " : "", idx, vlut, mhz);
            if (w > 0 && size_t(w) < sizeof(vline) - vpos)
                vpos += size_t(w);
        }
        IOLog("MuyuCpuFreq(%s): %s\n", tag, vline);
    };
    if (epssMaps) {
        static constexpr unsigned kDom0Idx[] = {0u, 2u, 5u, 8u, 10u, 14u};
        static constexpr unsigned kDom1Idx[] = {0u, 1u, 5u, 10u, 11u, 12u, 13u, 14u, 19u};
        static constexpr unsigned kDom2Idx[] = {0u, 1u, 5u, 7u, 9u, 12u, 17u};
        logDomVlut("dom0-vlut", epssMaps[0], kDom0Idx, sizeof(kDom0Idx) / sizeof(kDom0Idx[0]));
        logDomVlut("dom1-vlut", epssMaps[1], kDom1Idx, sizeof(kDom1Idx) / sizeof(kDom1Idx[0]));
        logDomVlut("dom2-vlut", epssMaps[2], kDom2Idx, sizeof(kDom2Idx) / sizeof(kDom2Idx[0]));
    }

    // 4. Boot-arg gated RPMh boot-proxy release (muyu-rpmh-unproxy=1) + immediate dom1/dom2 floor probe.
    const unsigned unproxy = bootArg("muyu-rpmh-unproxy", 0);
    if (unproxy >= 1u) {
        const int mxHlvl = muyu_rpmh::findArcHlvl(mxArc, 256u, 320u);
        const int cxHlvl = muyu_rpmh::findArcHlvl(cxArc, 256u, 320u);
        if (!mxcArc.found || !mxArc.found || !cxArc.found || mxHlvl <= 0 || cxHlvl <= 0) {
            IOLog("MuyuRpmh(unproxy): skipped (incomplete cmd-db aux: mxc=%d mx=%d/%d cx=%d/%d)\n",
                  mxcArc.found ? 1 : 0, mxArc.found ? 1 : 0, mxHlvl, cxArc.found ? 1 : 0, cxHlvl);
            return;
        }
        const MuyuRpmhCmd cmds[3] = {
            {mxcArc.addr, 0u, 1u},
            {mxArc.addr, static_cast<uint32_t>(mxHlvl), 1u},
            {cxArc.addr, static_cast<uint32_t>(cxHlvl), 1u},
        };
        const int kr = piano_rpmh_write_batch(0u, cmds, 3u);
        IOLog("MuyuRpmh(unproxy): mxc(%#x)=0 mx(%#x)=hlvl%d(%u) cx(%#x)=hlvl%d(%u) kr=%d\n",
              mxcArc.addr, mxArc.addr, mxHlvl, unsigned(mxArc.levels[mxHlvl]),
              cxArc.addr, cxHlvl, unsigned(cxArc.levels[cxHlvl]), kr);
        gDynamicRails = {};
        if (unproxy >= 2u) {
            bool allOk = true;
            for (unsigned ti = 0; ti < 3u; ++ti) {
                const auto rc = muyu_thermal::rpmhCornersForBusTier(static_cast<muyu_thermal::BusTier>(ti));
                const int ch = muyu_rpmh::findArcHlvl(cxArc, rc.cxVlvl, rc.cxVlvl + 64u);
                const int mh = muyu_rpmh::findArcHlvl(mxArc, rc.mxVlvl, rc.mxVlvl + 64u);
                if (ch <= 0 || mh <= 0) {
                    allOk = false;
                    break;
                }
                gDynamicRails.cxHlvl[ti] = static_cast<uint32_t>(ch);
                gDynamicRails.mxHlvl[ti] = static_cast<uint32_t>(mh);
                gDynamicRails.cxVlvl[ti] = cxArc.levels[ch];
                gDynamicRails.mxVlvl[ti] = mxArc.levels[mh];
            }
            if (allOk) {
                gDynamicRails.cxAddr = cxArc.addr;
                gDynamicRails.mxAddr = mxArc.addr;
                gDynamicRails.valid = true;
                IOLog("MuyuRpmh(dyn-rails): idle=cx:%u/%u,mx:%u/%u mid=cx:%u/%u,mx:%u/%u high=cx:%u/%u,mx:%u/%u\n",
                      gDynamicRails.cxHlvl[0], gDynamicRails.cxVlvl[0], gDynamicRails.mxHlvl[0], gDynamicRails.mxVlvl[0],
                      gDynamicRails.cxHlvl[1], gDynamicRails.cxVlvl[1], gDynamicRails.mxHlvl[1], gDynamicRails.mxVlvl[1],
                      gDynamicRails.cxHlvl[2], gDynamicRails.cxVlvl[2], gDynamicRails.mxHlvl[2], gDynamicRails.mxVlvl[2]);
            }
        }
        if (kr == 0 && epssMaps && epssMaps[1] && epssMaps[2]) {
            IOSleep(10);
            auto *regs1 = reinterpret_cast<volatile uint32_t *>(epssMaps[1]->getVirtualAddress());
            auto *regs2 = reinterpret_cast<volatile uint32_t *>(epssMaps[2]->getVirtualAddress());
            regs1[kRegPerfState / 4u] = 5u;
            regs2[kRegPerfState / 4u] = 5u;
            __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(10);
            const uint32_t dom1 = regs1[kRegDomainState / 4u];
            const uint32_t dbg1 = regs1[kRegDebugStatus / 4u];
            const uint32_t dom2 = regs2[kRegDomainState / 4u];
            const uint32_t dbg2 = regs2[kRegDebugStatus / 4u];
            const uint32_t mhz1 = ((dom1 & 0xffu) * 192u + 5u) / 10u;
            const uint32_t mhz2 = ((dom2 & 0xffu) * 192u + 5u) / 10u;
            IOLog("MuyuRpmh(unproxy-floor): dom1(idx5) live=%uMHz dbg=%#x | dom2(idx5) live=%uMHz dbg=%#x\n",
                  mhz1, dbg1, mhz2, dbg2);
            applyCpuEpssMapped("post-unproxy", epssMaps, desiredPct, true, true, false, false);
        }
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

static IOLock *gCpuWakeLock = nullptr;
static uint32_t gCpuWakeEvt = 0;

static void wakeCpuGovernor()
{
    IOLock *lk = __atomic_load_n(&gCpuWakeLock, __ATOMIC_ACQUIRE);
    if (!lk)
        return;
    IOLockLock(lk);
    IOLockWakeup(lk, &gCpuWakeEvt, true);
    IOLockUnlock(lk);
}

static uint64_t uptimeMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

static void snapshotCoreActivity(uint32_t out[8])
{
    for (unsigned c = 0; c < 8u; ++c) {
        const uint32_t t = __atomic_load_n(&armcpu_core_timer[c], __ATOMIC_RELAXED);
        const uint32_t s = __atomic_load_n(&armcpu_core_sgi[c], __ATOMIC_RELAXED);
        out[c] = t + s;
    }
}

static bool readBatteryPowerMw(int64_t &sysLoadMw, int64_t &battPwrMw)
{
    sysLoadMw = 0;
    battPwrMw = 0;
    OSDictionary *match = IOService::serviceMatching("AppleSmartBattery");
    if (!match)
        return false;
    IOService *svc = IOService::copyMatchingService(match);
    match->release();
    if (!svc)
        return false;
    OSObject *telemObj = svc->copyProperty("PowerTelemetryData");
    svc->release();
    OSDictionary *dict = OSDynamicCast(OSDictionary, telemObj);
    bool ok = false;
    if (dict) {
        if (const OSNumber *nLoad = OSDynamicCast(OSNumber, dict->getObject("SystemLoad"))) {
            sysLoadMw = static_cast<int64_t>(nLoad->unsigned64BitValue());
            ok = true;
        }
        if (const OSNumber *nBatt = OSDynamicCast(OSNumber, dict->getObject("BatteryPower"))) {
            battPwrMw = static_cast<int64_t>(nBatt->unsigned64BitValue());
        }
    }
    OSSafeReleaseNULL(telemObj);
    return ok;
}

void progressLoggerThread(void *, wait_result_t)
{
    char prev[8][48] = {};
    char prevWide[2][112] = {};
    uint32_t prevStage = 0;

    unsigned basePct = bootArg("muyu-cpufreq", 0);
    if (basePct > 95u)
        basePct = 95u;
    unsigned midPct = bootArg("muyu-cpufreq-mid", 65);
    if (midPct > basePct)
        midPct = basePct;
    unsigned primePct = bootArg("muyu-cpufreq-prime", basePct);
    if (primePct > 95u)
        primePct = 95u;
    unsigned idlePct = bootArg("muyu-cpufreq-idle", 0);
    if (idlePct > basePct)
        idlePct = basePct;
    const bool thermalEnabled = bootArg("muyu-thermal-off", 0) == 0;
    const bool busDcvsEnabled = bootArg("muyu-bus-dcvs", 0) >= 1u;

    IOLock *wakeLock = IOLockAlloc();
    if (wakeLock)
        __atomic_store_n(&gCpuWakeLock, wakeLock, __ATOMIC_RELEASE);

    IOMemoryMap *epssMaps[3] = {};
    for (unsigned d = 0; d < 3u; ++d)
        epssMaps[d] = mapMmioWindow(kEpssBase[d], 0x1000u);
    IOMemoryMap *l3EpssMap = busDcvsEnabled ? mapMmioWindow(0x17d90000ull, 0x1000u) : nullptr;

    IOMemoryMap *tsensMap0 = thermalEnabled ? mapMmioWindow(muyu_thermal::kTsens0Base, muyu_thermal::kTsensMapBytes) : nullptr;
    IOMemoryMap *tsensMap1 = thermalEnabled ? mapMmioWindow(muyu_thermal::kTsens1Base, muyu_thermal::kTsensMapBytes) : nullptr;
    auto *tsens0 = tsensMap0 ? reinterpret_cast<volatile const uint32_t *>(tsensMap0->getVirtualAddress()) : nullptr;
    auto *tsens1 = tsensMap1 ? reinterpret_cast<volatile const uint32_t *>(tsensMap1->getVirtualAddress()) : nullptr;

    muyu_thermal::ThermalGuardState thermal{};
    muyu_thermal::SmoothThermalState smoothThermal{};
    muyu_thermal::CpuEpssTargets thermalDomainCaps{{basePct, basePct, basePct}};
    if (!thermalEnabled) {
        thermalDomainCaps = muyu_thermal::SmoothThermalState::capsForBand(0);
    }
    bool loggedFirstThermal = false;
    int32_t lastLoggedSocDeci = -2049;

    const uint64_t startMs = uptimeMs();
    uint64_t lastLoopMs = startMs;
    uint64_t lastThermalMs = 0;
    uint64_t lastPeriodicLogMs = 0;
    uint64_t touchActiveUntilMs = startMs + 35000ull;
    uint64_t sustainedDragUntilMs = 0;
    uint64_t wsBusyUntilMs = startMs + 35000ull;
    uint64_t touchWindowStartMs = 0;
    uint32_t touchBurstCount = 0;
    uint64_t activeMsAcc = 0, totalActMsAcc = 0;
    bool did6s = false, did30s = false;
    muyu_thermal::BusDcvsState busDcvs{};
    busDcvs.lastHighMs = startMs;
    busDcvs.lastMidMs = startMs;
    bool busDcvsArmed = false;
    uint32_t busTransitions = 0;

    auto applyBusTier = [l3EpssMap, &busTransitions](muyu_thermal::BusTier tier, bool forceLog) {
        const auto p = muyu_thermal::busParamsForTier(tier);
        MuyuRpmhCmd cmds[5] = {
            {0x50000u, p.mc0Data, 1u},
            {0x50008u, p.sh1Data, 0u},
            {0x50004u, p.sh0Data, 1u},
            {0u, 0u, 0u},
            {0u, 0u, 0u},
        };
        uint32_t cmdCount = 3u;
        const unsigned tierIdx = static_cast<unsigned>(tier);
        const bool withRails = gDynamicRails.valid && (tierIdx < 3u);
        if (withRails) {
            cmds[3] = {gDynamicRails.cxAddr, gDynamicRails.cxHlvl[tierIdx], 1u};
            cmds[4] = {gDynamicRails.mxAddr, gDynamicRails.mxHlvl[tierIdx], 1u};
            cmdCount = 5u;
        }
        const int kr = piano_rpmh_write_batch(0u, cmds, cmdCount);
        if (l3EpssMap != nullptr) {
            auto *l3Regs = reinterpret_cast<volatile uint32_t *>(l3EpssMap->getVirtualAddress());
            l3Regs[0x90u / 4u] = p.l3Idx;
            __asm__ volatile("dsb sy" ::: "memory");
        }
        ++busTransitions;
        if (forceLog || busTransitions <= 12u || kr != 0) {
            if (withRails) {
                IOLog("MuyuBusDcvs: tier=%s mc0=%#x sh0=%#x l3=idx%u cx=hlvl%u(%u) mx=hlvl%u(%u) kr=%d (n=%u)\n",
                      p.tag, p.mc0Data, p.sh0Data, p.l3Idx,
                      gDynamicRails.cxHlvl[tierIdx], gDynamicRails.cxVlvl[tierIdx],
                      gDynamicRails.mxHlvl[tierIdx], gDynamicRails.mxVlvl[tierIdx],
                      kr, busTransitions);
            } else {
                IOLog("MuyuBusDcvs: tier=%s mc0=%#x sh0=%#x l3=idx%u kr=%d (n=%u)\n",
                      p.tag, p.mc0Data, p.sh0Data, p.l3Idx, kr, busTransitions);
            }
        }
    };

    uint32_t prevTouch = __atomic_load_n(&native_hid_input_events[6], __ATOMIC_ACQUIRE);
    uint64_t prevWsSub = (&native_adreno_compositor_submits) ? native_adreno_compositor_submits() : 0ull;
    uint64_t prevDispSwaps = (&native_gop_display_swaps) ? native_gop_display_swaps() : 0ull;
    uint32_t prevCoreEv[8] = {};
    snapshotCoreActivity(prevCoreEv);
    uint64_t prevIdleNow = 0;
    uint64_t prevIdleTicks[8] = {};
    bool havePrevIdle = (&piano_cpuidle_snapshot_ticks != nullptr) &&
                        (piano_cpuidle_snapshot_ticks(&prevIdleNow, prevIdleTicks) != 0);
    muyu_thermal::SmartCpuGovInput bootGov{basePct, midPct, primePct, idlePct, true, false, true, {}};
    auto appliedTargets = muyu_thermal::computeSmartDomainCpuPcts(bootGov, thermalDomainCaps);

    if (thermalEnabled) {
        IOLog("MuyuThermal: guard armed (tsens0=%s tsens1=%s baseCpuPct=%u%% midPct=%u%% primePct=%u%% idlePct=%u%% busDcvs=%u srbGuard=1, smooth=85/89/93C warm=92C/86C hot=99C/92C emerg=105C/97C)\n",
              tsens0 ? "ok" : "nomap", tsens1 ? "ok" : "nomap", basePct, midPct, primePct, idlePct, busDcvsEnabled ? 1u : 0u);
    } else {
        IOLog("MuyuThermal: disabled via muyu-thermal-off=1\n");
    }

    for (uint64_t ticks = 0;; ++ticks) {
        const uint64_t nowMs = uptimeMs();
        const uint64_t elapsedMs = nowMs - startMs;
        const uint64_t dtMs = (nowMs > lastLoopMs) ? (nowMs - lastLoopMs) : 1ull;
        lastLoopMs = nowMs;

        uint32_t curCoreEv[8] = {};
        snapshotCoreActivity(curCoreEv);
        muyu_thermal::CoreActivityDelta actDelta{};
        actDelta.dtMs = dtMs;
        for (unsigned c = 0; c < 3u; ++c)
            actDelta.eEvents += uint32_t(curCoreEv[c] - prevCoreEv[c]);
        for (unsigned c = 3u; c < 7u; ++c)
            actDelta.pEvents += uint32_t(curCoreEv[c] - prevCoreEv[c]);
        actDelta.xEvents = uint32_t(curCoreEv[7] - prevCoreEv[7]);
        for (unsigned c = 0; c < 8u; ++c)
            prevCoreEv[c] = curCoreEv[c];
        if (&piano_cpuidle_snapshot_ticks != nullptr) {
            uint64_t curIdleNow = 0;
            uint64_t curIdleTicks[8] = {};
            if (piano_cpuidle_snapshot_ticks(&curIdleNow, curIdleTicks) != 0) {
                if (havePrevIdle && curIdleNow > prevIdleNow) {
                    const uint64_t dtTicks = curIdleNow - prevIdleNow;
                    auto clusterBusyPct = [&](unsigned lo, unsigned hi) -> uint8_t {
                        uint64_t busySum = 0;
                        const uint64_t count = uint64_t(hi - lo);
                        for (unsigned c = lo; c < hi; ++c) {
                            const uint64_t dIdle = (curIdleTicks[c] >= prevIdleTicks[c]) ? (curIdleTicks[c] - prevIdleTicks[c]) : 0ull;
                            const uint64_t clampedIdle = (dIdle > dtTicks) ? dtTicks : dIdle;
                            busySum += ((dtTicks - clampedIdle) * 100ull) / dtTicks;
                        }
                        return static_cast<uint8_t>(busySum / count);
                    };
                    actDelta.hasBusyPct = true;
                    actDelta.eBusyPct = clusterBusyPct(0u, 3u);
                    actDelta.pBusyPct = clusterBusyPct(3u, 7u);
                    actDelta.xBusyPct = clusterBusyPct(7u, 8u);
                }
                prevIdleNow = curIdleNow;
                for (unsigned c = 0; c < 8u; ++c)
                    prevIdleTicks[c] = curIdleTicks[c];
                havePrevIdle = true;
            }
        }

        const uint32_t curTouch = __atomic_load_n(&native_hid_input_events[6], __ATOMIC_ACQUIRE);
        if (curTouch != prevTouch) {
            const uint32_t touchDiff = uint32_t(curTouch - prevTouch);
            prevTouch = curTouch;
            if (touchWindowStartMs == 0 || nowMs - touchWindowStartMs > 300ull) {
                touchWindowStartMs = nowMs;
                touchBurstCount = touchDiff;
            } else {
                touchBurstCount += touchDiff;
            }
            if (nowMs + 600ull > touchActiveUntilMs)
                touchActiveUntilMs = nowMs + 600ull;
            if (touchBurstCount >= 3u && nowMs + 1200ull > sustainedDragUntilMs)
                sustainedDragUntilMs = nowMs + 1200ull;
        }
        if (&native_adreno_compositor_submits) {
            const uint64_t wsSub = native_adreno_compositor_submits();
            const uint64_t delta = wsSub - prevWsSub;
            prevWsSub = wsSub;
            // Wake CPU EPSS on active compositor rendering (>= 6 submits/s, 2000ms hold) to avoid half-clock bursts.
            if (delta >= 1ull && delta * 1000ull >= 6ull * dtMs) {
                if (nowMs + 2000ull > wsBusyUntilMs)
                    wsBusyUntilMs = nowMs + 2000ull;
            }
        }
        if (&native_gop_display_swaps) {
            const uint64_t dispSwaps = native_gop_display_swaps();
            const uint64_t swapDelta = dispSwaps - prevDispSwaps;
            prevDispSwaps = dispSwaps;
            if (swapDelta >= 1ull && swapDelta * 1000ull >= 4ull * dtMs) {
                if (nowMs + 2000ull > wsBusyUntilMs)
                    wsBusyUntilMs = nowMs + 2000ull;
            }
        }

        const bool bootWarmup = elapsedMs < 35000ull;
        const bool touchActive = bootWarmup || (nowMs < touchActiveUntilMs);
        const bool sustainedDrag = (nowMs < sustainedDragUntilMs);
        const bool compositorBusy = bootWarmup || (nowMs < wsBusyUntilMs);
        const bool isActive = touchActive || sustainedDrag || compositorBusy ||
                              (actDelta.hasBusyPct
                                   ? ((actDelta.pBusyPct >= 25u) || (actDelta.xBusyPct >= 25u))
                                   : ((uint64_t(actDelta.pEvents) * 1000ull >= 1000ull * dtMs) ||
                                      (uint64_t(actDelta.xEvents) * 1000ull >= 80ull * dtMs)));
        totalActMsAcc += dtMs;
        if (isActive)
            activeMsAcc += dtMs;

        const muyu_thermal::SmartCpuGovInput govIn{basePct, midPct, primePct, idlePct,
                                                   touchActive, sustainedDrag, compositorBusy, actDelta};
        auto desired = muyu_thermal::computeSmartDomainCpuPcts(govIn, thermalDomainCaps);
        bool didLogEpss = false;

        if (!did6s && elapsedMs >= 6000ull) {
            did6s = true;
            logSmpSnapshot("6s");
            applyCpuEpssMapped("post-smp", epssMaps, desired.pct, true, true, false, false);
            appliedTargets = desired;
            didLogEpss = true;
            if (&muyu_gpu_llcc_probe_readonly)
                muyu_gpu_llcc_probe_readonly();
            probeSm8635RpmhBootVotesOnce(epssMaps, desired.pct);
        } else if (!did30s && elapsedMs >= 30000ull) {
            did30s = true;
            logSmpSnapshot("30s");
            applyCpuEpssMapped("30s", epssMaps, desired.pct, true, true, false, true);
            appliedTargets = desired;
            didLogEpss = true;
        }

        if (busDcvsEnabled && did6s) {
            bool highDemand = false, midDemand = false;
            muyu_thermal::evalBusDemand(bootWarmup, touchActive, sustainedDrag, compositorBusy,
                                        actDelta, highDemand, midDemand);
            if (!busDcvsArmed) {
                busDcvsArmed = true;
                busDcvs.lastHighMs = nowMs;
                busDcvs.lastMidMs = nowMs;
                applyBusTier(muyu_thermal::BusTier::High, true);
            } else if (busDcvs.update(nowMs, highDemand, midDemand)) {
                applyBusTier(busDcvs.tier, false);
            }
        }

        if (thermalEnabled && (!loggedFirstThermal || nowMs - lastThermalMs >= 2000ull)) {
            lastThermalMs = nowMs;
            const uint32_t prevThermalStage = thermal.stage;
            const uint32_t prevSmoothBand = smoothThermal.band;
            const auto sample = muyu_thermal::sampleSm8635Tsens(
                tsens0 != nullptr, [tsens0](uint32_t off) { return tsens0[off / 4u]; },
                tsens1 != nullptr, [tsens1](uint32_t off) { return tsens1[off / 4u]; });
            const auto dec = thermal.update(sample, basePct);
            __atomic_store_n(&muyu_gpu_thermal_cap_level, dec.gpuCapLevel, __ATOMIC_RELEASE);
            thermalDomainCaps = smoothThermal.update(sample, dec);
            desired = muyu_thermal::computeSmartDomainCpuPcts(govIn, thermalDomainCaps);
            const unsigned actPct = totalActMsAcc ? unsigned((activeMsAcc * 100ull) / totalActMsAcc) : 0u;
            const bool bandChanged = (smoothThermal.band != prevSmoothBand);
            if (dec.changed || bandChanged) {
                char sSoc[16], sCpu[16], sGpu[16];
                formatDeciC(sample.socMaxDeci, sSoc, sizeof sSoc);
                formatDeciC(sample.cpuMaxDeci, sCpu, sizeof sCpu);
                formatDeciC(sample.gpuMaxDeci, sGpu, sizeof sGpu);
                int64_t sysLoadMw = 0, battPwrMw = 0;
                const bool hasPwr = readBatteryPowerMw(sysLoadMw, battPwrMw);
                const char *busTag = busDcvsEnabled ? muyu_thermal::busParamsForTier(busDcvs.tier).tag : "off";
                if (hasPwr) {
                    IOLog("MuyuThermal: stage %u->%u band=%u soc=%s (t%u.s%u) cpu=%s gpu=%s valid=%u pwr=%lldmW -> cpuCap=%u/%u/%u%% dom=%u/%u/%u%% bus=%s act=%u%% gpuCap=%u%s\n",
                          prevThermalStage, dec.stage, smoothThermal.band, sSoc,
                          unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor),
                          sCpu, sGpu, unsigned(sample.validCount), (long long)sysLoadMw,
                          thermalDomainCaps.pct[0], thermalDomainCaps.pct[1], thermalDomainCaps.pct[2],
                          desired.pct[0], desired.pct[1], desired.pct[2], busTag, actPct, dec.gpuCapLevel,
                          dec.unreadableFallback ? " [sensor-fallback]" : "");
                } else {
                    IOLog("MuyuThermal: stage %u->%u band=%u soc=%s (t%u.s%u) cpu=%s gpu=%s valid=%u -> cpuCap=%u/%u/%u%% dom=%u/%u/%u%% bus=%s act=%u%% gpuCap=%u%s\n",
                          prevThermalStage, dec.stage, smoothThermal.band, sSoc,
                          unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor),
                          sCpu, sGpu, unsigned(sample.validCount),
                          thermalDomainCaps.pct[0], thermalDomainCaps.pct[1], thermalDomainCaps.pct[2],
                          desired.pct[0], desired.pct[1], desired.pct[2], busTag, actPct, dec.gpuCapLevel,
                          dec.unreadableFallback ? " [sensor-fallback]" : "");
                }
                if (desired.pct[0] || desired.pct[1] || desired.pct[2]) {
                    applyCpuEpssMapped("thermal", epssMaps, desired.pct, true, false, false, elapsedMs >= 30000ull);
                    appliedTargets = desired;
                    didLogEpss = true;
                }
                activeMsAcc = 0;
                totalActMsAcc = 0;
                lastLoggedSocDeci = sample.socMaxDeci;
                loggedFirstThermal = true;
                lastPeriodicLogMs = nowMs;
            } else if (sample.validCount > 0u &&
                       (!loggedFirstThermal ||
                        (elapsedMs >= 30000ull && (nowMs - lastPeriodicLogMs >= 60000ull) &&
                         (dec.stage > 0u || smoothThermal.band > 0u ||
                          (sample.socMaxDeci - lastLoggedSocDeci >= 30) ||
                          (lastLoggedSocDeci - sample.socMaxDeci >= 30))))) {
                char sSoc[16], sPeak[16], sCpu[16], sGpu[16];
                formatDeciC(sample.socMaxDeci, sSoc, sizeof sSoc);
                formatDeciC(thermal.peakDeci, sPeak, sizeof sPeak);
                formatDeciC(sample.cpuMaxDeci, sCpu, sizeof sCpu);
                formatDeciC(sample.gpuMaxDeci, sGpu, sizeof sGpu);
                int64_t sysLoadMw = 0, battPwrMw = 0;
                const bool hasPwr = readBatteryPowerMw(sysLoadMw, battPwrMw);
                const char *busTag = busDcvsEnabled ? muyu_thermal::busParamsForTier(busDcvs.tier).tag : "off";
                if (hasPwr) {
                    IOLog("MuyuThermal: stage=%u band=%u soc=%s (t%u.s%u peak=%s) cpu=%s gpu=%s valid=%u pwr=%lldmW batt=%lldmW dom=%u/%u/%u%% bus=%s act=%u%% busy=%u/%u/%u%% gpuCap=%u\n",
                          dec.stage, smoothThermal.band, sSoc,
                          unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor), sPeak,
                          sCpu, sGpu, unsigned(sample.validCount),
                          (long long)sysLoadMw, (long long)battPwrMw,
                          desired.pct[0], desired.pct[1], desired.pct[2], busTag, actPct,
                          unsigned(actDelta.eBusyPct), unsigned(actDelta.pBusyPct), unsigned(actDelta.xBusyPct),
                          dec.gpuCapLevel);
                } else {
                    IOLog("MuyuThermal: stage=%u band=%u soc=%s (t%u.s%u peak=%s) cpu=%s gpu=%s valid=%u dom=%u/%u/%u%% bus=%s act=%u%% busy=%u/%u/%u%% gpuCap=%u\n",
                          dec.stage, smoothThermal.band, sSoc,
                          unsigned(sample.hottestCtrl), unsigned(sample.hottestSensor), sPeak,
                          sCpu, sGpu, unsigned(sample.validCount),
                          desired.pct[0], desired.pct[1], desired.pct[2], busTag, actPct,
                          unsigned(actDelta.eBusyPct), unsigned(actDelta.pBusyPct), unsigned(actDelta.xBusyPct),
                          dec.gpuCapLevel);
                }
                activeMsAcc = 0;
                totalActMsAcc = 0;
                lastLoggedSocDeci = sample.socMaxDeci;
                loggedFirstThermal = true;
                lastPeriodicLogMs = nowMs;
            }
        }

        if (!didLogEpss && basePct && desired != appliedTargets) {
            applyCpuEpssMapped("dcvs", epssMaps, desired.pct, true, false, true);
            appliedTargets = desired;
        }

        if (elapsedMs < 30000ull || (ticks % 5u) == 0u) {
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
        }

        if (!isActive && elapsedMs >= 35000ull && wakeLock) {
            IOLockLock(wakeLock);
            if (__atomic_load_n(&native_hid_input_events[6], __ATOMIC_ACQUIRE) == prevTouch) {
                uint64_t sleepAbs = 0;
                nanoseconds_to_absolutetime(1000000000ull, &sleepAbs);
                IOLockSleepDeadline(wakeLock, &gCpuWakeEvt, mach_absolute_time() + sleepAbs, THREAD_UNINT);
            }
            IOLockUnlock(wakeLock);
        } else {
            IOSleep(200);
        }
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
    if (!__atomic_load_n(&armcpu_smp_running, __ATOMIC_ACQUIRE)) {
        for (unsigned w = 0; w < 20u && !__atomic_load_n(&armcpu_smp_running, __ATOMIC_ACQUIRE); ++w)
            IOSleep(25);
        probeAndBoostCpuEpss("boot-smp");
    }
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
        return native_adreno_display_fences(static_cast<uint32_t *>(param1), static_cast<uint32_t *>(param2))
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
                                       static_cast<uint64_t>(reinterpret_cast<uintptr_t>(param2)),
                                       static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param3)));
        return kIOReturnSuccess;
    }
    if (functionName && functionName->isEqualTo("piano-perf-input")) {
        native_gpu_note_input_event();
        wakeCpuGovernor();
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
