/* SPDX-License-Identifier: MIT */
#ifndef MUYU_GPU_TURNIP_RINGS_H
#define MUYU_GPU_TURNIP_RINGS_H
#include <IOKit/IOTypes.h>
#include <stdint.h>
#include "../core/GpuSched.h"
#include "../core/GpuScheduler.h"
#include "../drivers/Adreno740/NativeAdrenoPreempt.h"
#include "../drivers/Adreno740/NativeAdrenoRing.h"

/* Dual-ring A7XX hardware preemption controller for Turnip on SM8635 Adreno 735.
 * Clean synthesis of two-ring priority scheduling (High=0 for Desktop/Before, Low=1 for Rest)
 * with SM8635-proven NativeAdrenoPreempt + NativeAdrenoRing + upstream fixes:
 *   - PR #634 (202a2c1): clear low_until_ = 0 on uncontested switches to Low so Low never
 *     blocks a newly arriving High/WindowServer frame for TurnNs (2 ms).
 *   - A7XX SQE idle-stuck quirk: if STOP is armed while RPTR == WPTR and RBBM_STATUS & ~1 == 0,
 *     re-arm STOP with a clean 0 -> cntl rising edge and emit ring_[current_]->nudgePreemptYield(hw_wptr).
 * Caller serializes all calls under GpuDevice::lock_ while the GPU is awake (via services.acquire). */

struct MuyuGpuTurnipRingsConfig {
    NativeAdrenoRing *ring[2] = {nullptr, nullptr};
    NativeAdrenoPreemptIo io{};
    NativeAdrenoPreemptRings pages{};
    uint64_t ttbr0 = 0;                                /* shared root_phys | (asid << 48) */
    uint32_t asid = 2u;
    uint64_t (*now_us)(void *) = nullptr;
    void *clock_cookie = nullptr;
    void (*schedule_poll)(void *cookie, uint64_t delay_ns) = nullptr;
    void *poll_cookie = nullptr;
};

struct MuyuGpuTurnipRingsStats {
    uint32_t switches = 0;
    uint32_t completed = 0;
    uint32_t high_preempts = 0;
    uint32_t uncontested_low = 0;
    uint32_t contested_low = 0;
    uint32_t nudges = 0;
    uint32_t timeouts = 0;
    uint32_t trigger_failures = 0;
};

class MuyuGpuTurnipRings final {
public:
    enum : unsigned { High = 0, Low = 1, Count = 2 };
    static constexpr uint64_t PatienceNs = UINT64_C(100000000); /* 100 ms anti-starvation patience for Low */
    static constexpr uint64_t TurnNs = UINT64_C(2000000);       /* 2 ms protected Low slice on contested turn */
    static constexpr uint32_t NudgeFirstUs = 1000u;             /* 1 ms before first A7XX idle-stuck nudge */
    static constexpr uint32_t NudgeStepUs = 2000u;              /* escalating nudge step */
    static constexpr uint32_t MaxNudges = 4u;
    static constexpr uint32_t SwitchTimeoutUs = 100000u;        /* 100 ms hard switch timeout -> recovery */

    MuyuGpuTurnipRings() = default;
    MuyuGpuTurnipRings(const MuyuGpuTurnipRings &) = delete;
    MuyuGpuTurnipRings &operator=(const MuyuGpuTurnipRings &) = delete;

    IOReturn init(const MuyuGpuTurnipRingsConfig &cfg)
    {
        if (active_)
            return kIOReturnBusy;
        if (!cfg.ring[High] || !cfg.ring[Low] || cfg.ring[High] == cfg.ring[Low] || !cfg.ttbr0)
            return kIOReturnBadArgument;
        if (!cfg.ring[High]->preemption() || !cfg.ring[Low]->preemption())
            return kIOReturnNotReady;
        for (unsigned i = 0; i < Count; ++i) {
            if (!cfg.pages.record[i] || !cfg.pages.smmu_info[i] ||
                !cfg.pages.record_cpu[i] || !cfg.pages.smmu_cpu[i])
                return kIOReturnBadArgument;
        }

        cfg_ = cfg;
        for (unsigned i = 0; i < Count; ++i) {
            if (!NativeAdrenoPreempt::writeSmmuInfo(cfg_.pages.smmu_cpu[i], cfg_.ttbr0, cfg_.asid, 0u))
                return kIOReturnBadArgument;
            if (cfg_.ring[i]->resetExecutedTable(cfg_.ttbr0) != kIOReturnSuccess)
                return kIOReturnIOError;
            if (cfg_.ring[i]->writePreemptRecord(cfg_.pages.record_cpu[i]) != kIOReturnSuccess)
                return kIOReturnBadArgument;
        }

        cfg_.ring[High]->setCurrent(true);
        cfg_.ring[Low]->setCurrent(false);

        const IOReturn st = preempt_.attach(&cfg_.io, cfg_.pages, High, cfg_.now_us, cfg_.clock_cookie);
        if (st != kIOReturnSuccess)
            return st;

        current_ = High;
        low_until_ = 0;
        low_waited_since_ = 0;
        nudges_ = 0;
        switch_contested_ = false;
        stats_ = {};
        active_ = true;
        return kIOReturnSuccess;
    }

    IOReturn turn(bool high_busy, bool low_busy)
    {
        if (!active_)
            return kIOReturnSuccess;
        const uint64_t now = nowNs();

        if (preempt_.inFlight()) {
            if (preempt_.complete()) {
                arrived(now, high_busy, low_busy);
            } else {
                if (preempt_.timedOut(SwitchTimeoutUs)) {
                    uint32_t progress[6] = {};
                    (void)cfg_.ring[High]->progressState(progress);
                    preempt_.noteTimeout(progress);
                    ++stats_.timeouts;
                    return kIOReturnTimeout;
                }
                /* A7XX SQE quirk: STOP written right as the loaded ring parks at RPTR == WPTR
                 * with RBBM_STATUS == 1 can miss the STOP edge; re-arm STOP with a clean rising
                 * edge and emit nudgePreemptYield on the currently loaded ring. */
                if (nudges_ < MaxNudges) {
                    const uint32_t threshold = nudges_ == 0u ? NudgeFirstUs : (NudgeStepUs * nudges_);
                    uint32_t hw_wptr = 0;
                    if (preempt_.timedOut(threshold) && preempt_.idleStuck(&hw_wptr)) {
                        static constexpr uint32_t kRearmCntl[4] = {0x341u, 0x101u, 0x001u, 0x341u};
                        const uint32_t attempt = nudges_++;
                        (void)preempt_.rearm(kRearmCntl[attempt & 3u]);
                        if (cfg_.ring[current_]->nudgePreemptYield(hw_wptr) == kIOReturnSuccess)
                            ++stats_.nudges;
                    }
                }
                if (cfg_.schedule_poll)
                    cfg_.schedule_poll(cfg_.poll_cookie, uint64_t(NudgeFirstUs) * 1000ull);
                return kIOReturnSuccess;
            }
        }

        if (!low_busy) {
            low_waited_since_ = 0;
            low_until_ = 0;
        }

        if (current_ == High) {
            if (!low_busy)
                return kIOReturnSuccess;
            if (!high_busy)
                return triggerSwitch(Low, false);
            if (low_waited_since_ == 0)
                low_waited_since_ = now;
            if (now >= low_waited_since_ && (now - low_waited_since_) >= PatienceNs)
                return triggerSwitch(Low, true);
            if (cfg_.schedule_poll) {
                const uint64_t rem = (now >= low_waited_since_ && (now - low_waited_since_) < PatienceNs)
                    ? (PatienceNs - (now - low_waited_since_))
                    : TurnNs;
                cfg_.schedule_poll(cfg_.poll_cookie, rem > 20000000ull ? 20000000ull : rem);
            }
            return kIOReturnSuccess;
        }

        /* current_ == Low */
        low_waited_since_ = 0;
        if (!high_busy)
            return kIOReturnSuccess;
        if (low_busy && low_until_ != 0 && now < low_until_) {
            if (cfg_.schedule_poll)
                cfg_.schedule_poll(cfg_.poll_cookie, low_until_ - now);
            return kIOReturnSuccess;
        }
        ++stats_.high_preempts;
        return triggerSwitch(High, false);
    }

    bool complete(bool high_busy, bool low_busy)
    {
        if (!active_ || !preempt_.inFlight())
            return false;
        if (!preempt_.complete())
            return false;
        arrived(nowNs(), high_busy, low_busy);
        return true;
    }

    IOReturn restart(uint32_t completed)
    {
        if (!active_)
            return kIOReturnSuccess;
        const IOReturn st = cfg_.ring[Low]->restartSecondary(completed);
        if (st != kIOReturnSuccess)
            return st;
        for (unsigned i = 0; i < Count; ++i) {
            (void)NativeAdrenoPreempt::writeSmmuInfo(cfg_.pages.smmu_cpu[i], cfg_.ttbr0, cfg_.asid, 0u);
            (void)cfg_.ring[i]->resetExecutedTable(cfg_.ttbr0);
            (void)cfg_.ring[i]->writePreemptRecord(cfg_.pages.record_cpu[i]);
        }
        cfg_.ring[High]->setCurrent(true);
        cfg_.ring[Low]->setCurrent(false);
        preempt_.restart(High);
        current_ = High;
        low_until_ = 0;
        low_waited_since_ = 0;
        nudges_ = 0;
        switch_contested_ = false;
        return kIOReturnSuccess;
    }

    GpuPreemptOps ops()
    {
        return {this, turnThunk, completeThunk, currentLaneThunk};
    }

    bool active() const { return active_; }
    bool inFlight() const { return active_ && preempt_.inFlight(); }
    unsigned current() const { return current_; }
    uint64_t lowUntilNs() const { return low_until_; }
    uint64_t lowWaitedSinceNs() const { return low_waited_since_; }
    MuyuGpuTurnipRingsStats stats() const { return stats_; }
    NativeAdrenoPreemptStats hwStats() const { return preempt_.stats(); }

private:
    MuyuGpuTurnipRingsConfig cfg_{};
    NativeAdrenoPreempt preempt_;
    MuyuGpuTurnipRingsStats stats_{};
    unsigned current_ = High;
    uint64_t low_until_ = 0;
    uint64_t low_waited_since_ = 0;
    uint32_t nudges_ = 0;
    bool switch_contested_ = false;
    bool active_ = false;

    uint64_t nowNs() const
    {
        return cfg_.now_us ? (cfg_.now_us(cfg_.clock_cookie) * 1000ull) : a830AbsToNs(a830Now());
    }

    IOReturn triggerSwitch(unsigned target, bool contested)
    {
        NativeAdrenoRing *const incoming = cfg_.ring[target];
        (void)incoming->writePreemptWptr(cfg_.pages.record_cpu[target]);
        (void)NativeAdrenoPreempt::writeSmmuInfo(cfg_.pages.smmu_cpu[target], cfg_.ttbr0, cfg_.asid, 0u);
        if (!preempt_.trigger(target, true)) {
            preempt_.noteSkipped();
            ++stats_.trigger_failures;
            return kIOReturnIOError;
        }
        incoming->clearRestoreWptr();
        cfg_.ring[High]->setCurrent(false);
        cfg_.ring[Low]->setCurrent(false);
        nudges_ = 0;
        switch_contested_ = (target == Low) && contested;
        ++stats_.switches;
        return kIOReturnSuccess;
    }

    void arrived(uint64_t now, bool high_busy, bool low_busy)
    {
        current_ = preempt_.loaded();
        cfg_.ring[High]->setCurrent(current_ == High);
        cfg_.ring[Low]->setCurrent(current_ == Low);
        nudges_ = 0;
        ++stats_.completed;
        NativeAdrenoRing *const loaded = cfg_.ring[current_];
        const bool restored = loaded->restorePending();
        if (loaded->restoreWptr() == kIOReturnSuccess && restored)
            preempt_.noteRestoredWptr();
        (void)preempt_.releaseKeepalive();

        if (current_ == Low) {
            low_waited_since_ = 0;
            /* PR #634 (202a2c1): clear low_until_ = 0 on uncontested switches so Low never
             * holds a 2 ms lock-out against newly arriving High/Desktop work. */
            if (switch_contested_ && high_busy && low_busy) {
                low_until_ = now + TurnNs;
                ++stats_.contested_low;
            } else {
                low_until_ = 0;
                ++stats_.uncontested_low;
            }
        } else {
            low_until_ = 0;
        }
        switch_contested_ = false;
    }

    static IOReturn turnThunk(void *c, bool high_busy, bool low_busy)
    {
        return static_cast<MuyuGpuTurnipRings *>(c)->turn(high_busy, low_busy);
    }
    static bool completeThunk(void *c, bool high_busy, bool low_busy)
    {
        return static_cast<MuyuGpuTurnipRings *>(c)->complete(high_busy, low_busy);
    }
    static unsigned currentLaneThunk(void *c)
    {
        return static_cast<MuyuGpuTurnipRings *>(c)->current();
    }
};

#endif
