/* SPDX-License-Identifier: MIT */
#ifndef MUYU_GPU_GOVERNOR_H
#define MUYU_GPU_GOVERNOR_H
#include <stdint.h>

/* The lowest GPU clock that keeps up, in kHz. Two things ask for one:
 *   the work: a window of time in which the GPU was busy for a share of it needs the clock that makes the share BusyTarget;
 *   the display: a frame worked on from since to done needs the clock that makes it for the first refresh any clock makes. A load whose
 *     frames take 9 ms shows at 60 Hz with the GPU 60 % busy, so the first rule alone leaves it there.
 * A video's frames come at every other refresh and leave the GPU idle for longer than one: no clock shows more of them, so each may take a
 * whole refresh, whenever it began.
 * Neither depends on the clock it was measured at: raising the clock does not raise what is asked for. What was asked in the last Windows
 * windows holds. Times are ns. */
class MuyuGpuGovernor {
public:
    enum : uint32_t {
        BusyTarget=750,                                /* permille: above it fewer seconds of a 120 Hz load reach 115 fps */
        BusySlow=450,                                  /* of the slow frames': below half, where the same work fits in one refresh */
        BusyFull=900,                                  /* the window says nothing about how much more there is */
        FrameMargin=1100,
        Windows=6,                                     /* outlasts the pause that counts as idle: what a load asked for is there when it resumes */
        LateFrames=8,                                  /* in a row, for all the clock did */
        SlowFrames=8,                                  /* in a row, two refreshes apart or more */
        ResumeKhz=900000,                              /* L8 (900 MHz, unlocks SM8635 ACV perfmode=8 / 16.50 GB/s/ch) */
    };
    static constexpr uint64_t GiveUpNs=1000000000;

    /* A window closed. */
    void window(uint64_t now,uint32_t khz,uint32_t busy_permille,bool touch_active=false)
    {
        resuming_=false;
        const uint32_t frame=__atomic_exchange_n(&frame_,0u,__ATOMIC_ACQ_REL);
        if(__atomic_load_n(&late_,__ATOMIC_ACQUIRE)>=LateFrames) {
            deaf_until_=now+GiveUpNs;
            __atomic_store_n(&late_,0u,__ATOMIC_RELEASE);
            for(Ask &ask:asks_)ask.frame=0;
        }
        __atomic_store_n(&deaf_,now<deaf_until_,__ATOMIC_RELEASE);
        const bool slow=!touch_active && busy_permille<500 && __atomic_load_n(&slow_,__ATOMIC_ACQUIRE)>=SlowFrames;
        __atomic_store_n(&unhurried_,slow,__ATOMIC_RELEASE);
        const uint32_t target=slow?BusySlow:BusyTarget;
        asks_[next_++%Windows]={busy_permille>=BusyFull?khz*2:uint32_t(uint64_t(khz)*busy_permille/target),frame};
    }
    /* A frame the display wanted by due, or else a period later. From one thread, any. Returns true if an upscale was requested. */
    bool frame(uint32_t khz,uint32_t top_khz,uint64_t since,uint64_t done,uint64_t due,uint64_t period)
    {
        if(done<=since || !period || !top_khz)return false;
        const bool apart=since>=last_ && since-last_>=period*3/2;
        last_=since;
        const uint32_t slow=apart?__atomic_load_n(&slow_,__ATOMIC_ACQUIRE)+1:0;
        __atomic_store_n(&slow_,slow<SlowFrames?slow:uint32_t(SlowFrames),__ATOMIC_RELEASE);
        if(slow>=SlowFrames && __atomic_load_n(&unhurried_,__ATOMIC_ACQUIRE) && due<since+period)due=since+period;
        const uint64_t cycles=uint64_t(khz)*(done-since),soonest=since+cycles/top_khz+1;
        uint64_t by=__atomic_load_n(&deaf_,__ATOMIC_ACQUIRE)?due+period:due;
        if(by<soonest)by+=(soonest-by+period-1)/period*period;
        const uint32_t late=__atomic_load_n(&late_,__ATOMIC_ACQUIRE);
        /* Only count late frames when the GPU ran at top_khz and actually spent >= period (never CPU-late submits). */
        const bool cpuLate=(done-since)<period;
        const bool atCeiling=khz>=top_khz;
        __atomic_store_n(&late_,(done<=due || cpuLate || !atCeiling)?0:late+1,__ATOMIC_RELEASE);
        if(by<=since)return false;
        uint64_t ask=cycles/(by-since)*FrameMargin/1000;
        if(ask>top_khz)ask=top_khz;
        if(ask>__atomic_load_n(&frame_,__ATOMIC_ACQUIRE)) {
            __atomic_store_n(&frame_,uint32_t(ask),__ATOMIC_RELEASE);
            return ask>khz;
        }
        return false;
    }
    /* The GPU went idle: the next work starts at twice what the last asked for, until a window has measured it (Linux msm_devfreq_active).
     * An animation opens with its heaviest frame, so never below ResumeKhz. */
    void pause() {resuming_=true;}
    bool resuming() const {return resuming_;}
    bool deaf() const {return __atomic_load_n(&deaf_,__ATOMIC_ACQUIRE);}
    bool unhurried() const {return __atomic_load_n(&unhurried_,__ATOMIC_ACQUIRE);}
    uint32_t khz() const
    {
        uint32_t most=__atomic_load_n(&frame_,__ATOMIC_ACQUIRE);
        for(const Ask &ask:asks_)most=ask.work>most?ask.work:most,most=ask.frame>most?ask.frame:most;
        return !resuming_?most:most*2>ResumeKhz?most*2:ResumeKhz;
    }

private:
    struct Ask {uint32_t work,frame;} asks_[Windows]={};
    uint32_t next_=0;
    bool resuming_=false;
    uint32_t frame_=0;                                 /* the most a frame asked for since the last window */
    uint32_t late_=0;                                  /* frames in a row that a higher clock was to bring in time and that were late */
    uint64_t last_=0;                                  /* when the last frame began */
    uint32_t slow_=0;                                  /* frames in a row far apart, up to SlowFrames */
    bool unhurried_=false;                             /* they are, and the GPU idles for more than a refresh between them */
    bool deaf_=false;                                  /* it did not: they get a refresh more for now */
    uint64_t deaf_until_=0;
};

/* HFI GX_BW_PERF_VOTE bandwidth-word quantization (pattern: erhai A830Dcvs::abQuantize, 4 DDR channels). */
enum : uint32_t {
    kMuyuGpuDdrChannels = 4u,
    kMuyuGpuHfiBwNoAb = 0xFFFF0000u,
    kMuyuGpuBusyNoAb = 0xFFFFFFFFu,
    kMuyuGpuHfiGetValue = 12u,
    kMuyuGpuHfiValueGmuAbVote = 122u,
};

inline uint32_t muyuGpuAbQuantize(uint32_t abKbps,uint32_t topKbps)
{
    if(!topKbps)return kMuyuGpuHfiBwNoAb;
    const uint64_t maximum=uint64_t(topKbps)*kMuyuGpuDdrChannels;
    uint64_t vote=uint64_t(abKbps)*65536ull/maximum;
    if(vote>0xFFFEull)vote=0xFFFEull;
    if(abKbps && !vote)vote=1ull;
    return (uint32_t(vote)<<16)|(1u<<8);
}

inline uint32_t muyuGpuHfiBwWord(unsigned bwIndex,bool abSupported,uint32_t busyPermille,
                                 const uint32_t *bwTable,unsigned bwCount)
{
    const uint32_t bus=uint32_t(bwIndex);
    if(!abSupported || !bwTable || bwCount<2u)return bus;
    if(busyPermille==kMuyuGpuBusyNoAb)return kMuyuGpuHfiBwNoAb|bus;
    if(busyPermille>1000u)busyPermille=1000u;
    const uint32_t ddr=bwIndex<bwCount?bwTable[bwIndex]:0u;
    const uint32_t top=bwTable[bwCount-1u];
    if(!top)return bus;
    const uint32_t abKbps=uint32_t(uint64_t(ddr)*kMuyuGpuDdrChannels*busyPermille/1000ull);
    return muyuGpuAbQuantize(abKbps,top)|bus;
}

/* Pure SM8635 Adreno 735 (11-OPP / 7-BW) frame-aware DCVS controller wrapping MuyuGpuGovernor.
 * Zero IOKit dependencies so ASan/UBSan host tests exercise the exact kernel governor + OPP/ceiling/slumber logic. */
struct MuyuGpuTurnipDcvsConfig {
    uint8_t floorLevel=1;                              /* 1..11 (255 MHz) */
    uint8_t topLevel=11;                               /* 1..11 (1100 MHz) */
    uint32_t windowMs=16;                              /* XO-busy measurement window */
    uint32_t idleMs=64;                                /* without a submission and nothing in flight: pause & drop to floor */
    uint32_t slumberMs=4000;                           /* idle duration before slumber request (0 disables) */
    uint32_t touchBoostKhz=900000;                     /* L8 (900 MHz, 16.50 GB/s/ch, unlocks SM8635 ACV perfmode=8) */
    uint32_t touchHoldMs=300;                          /* input boost hold duration */
};

struct MuyuGpuTurnipDcvsDecision {
    uint8_t wantLevel=1;
    bool voteChanged=false;
    bool idle=false;
    bool wantSlumber=false;
    bool inputWake=false;
    bool windowClosed=false;
    uint32_t busyPermille=0;
    uint32_t governorKhz=0;
};

class MuyuGpuTurnipDcvs {
public:
    static constexpr unsigned kLevels=11u;
    static constexpr unsigned kBwLevels=7u;
    static constexpr unsigned kCeilingSlots=4u;
    static constexpr uint32_t kOppKhz[kLevels+1]={
        0u, 255000u, 353000u, 500000u, 633000u, 684000u, 736000u, 835000u, 900000u, 950000u, 1000000u, 1100000u
    };
    /* Matches ShengGmuVotesSource.h sheng_gpu_bandwidths[] (per-channel kB/s; 4 channels = 66.0 GB/s peak). */
    static constexpr uint32_t kBwKbps[kBwLevels]={
        0u, 2136718u, 6074218u, 6671875u, 12449218u, 14398437u, 16500000u
    };

    void init(const MuyuGpuTurnipDcvsConfig &cfg,uint8_t initialLevel,uint64_t nowNs)
    {
        config_=cfg;
        if(config_.floorLevel<1)config_.floorLevel=1;
        if(config_.topLevel>kLevels)config_.topLevel=kLevels;
        if(config_.floorLevel>config_.topLevel)config_.floorLevel=config_.topLevel;
        if(!config_.windowMs)config_.windowMs=16;
        curLevel_=initialLevel>=1 && initialLevel<=kLevels?initialLevel:config_.floorLevel;
        __atomic_store_n(&publishedLevel_,curLevel_,__ATOMIC_RELEASE);
        __atomic_store_n(&levelSinceNs_,nowNs,__ATOMIC_RELEASE);
        governor_=MuyuGpuGovernor{};
        for(unsigned i=0;i<kCeilingSlots;++i)__atomic_store_n(&ceilings_[i],0u,__ATOMIC_RELEASE);
        lastSubmitNs_=nowNs;
        idleSinceNs_=nowNs;
        lastWindowNs_=nowNs;
        touchUntilNs_=0;
        frameDoneNs_=0;
        khzNs_=0;
        windowSpanNs_=0;
        windowBusyNs_=0;
        lastBusyPermille_=0;
        haveWindowBusy_=false;
        windowCount_=0;
        refusedLevel_=0;
        refusedWindow_=0;
        refusedCount_=0;
        __atomic_store_n(&submits_,0u,__ATOMIC_RELEASE);
        seenSubmits_=0;
        windowStartSubmits_=0;
        __atomic_store_n(&inputs_,0u,__ATOMIC_RELEASE);
        seenInputs_=0;
        __atomic_store_n(&frameHits_,0u,__ATOMIC_RELEASE);
        __atomic_store_n(&idle_,false,__ATOMIC_RELEASE);
    }

    static uint32_t khzOf(uint8_t level) {return level>=1 && level<=kLevels?kOppKhz[level]:0u;}

    uint8_t levelAtLeast(uint32_t khz) const
    {
        for(uint8_t l=1;l<=kLevels;++l)if(kOppKhz[l]>=khz)return l;
        return uint8_t(kLevels);
    }

    uint8_t effectiveCeiling() const
    {
        uint8_t cap=config_.topLevel;
        for(unsigned i=0;i<kCeilingSlots;++i) {
            const uint32_t c=__atomic_load_n(&ceilings_[i],__ATOMIC_ACQUIRE);
            if(c>=1u && c<cap)cap=uint8_t(c);
        }
        return cap<1u?1u:cap;
    }

    /* Lock-free hooks (callable from any thread). */
    void noteSubmit(uint64_t nowNs)
    {
        __atomic_store_n(&lastSubmitNs_,nowNs,__ATOMIC_RELEASE);
        __atomic_fetch_add(&submits_,1u,__ATOMIC_SEQ_CST);
    }

    void noteInput()
    {
        __atomic_fetch_add(&inputs_,1u,__ATOMIC_RELEASE);
    }

    void setCeilingSlot(unsigned slot,uint8_t maxLevel)
    {
        if(slot<kCeilingSlots)__atomic_store_n(&ceilings_[slot],maxLevel<=kLevels?maxLevel:kLevels,__ATOMIC_RELEASE);
    }

    uint32_t ceilingSlot(unsigned slot) const
    {
        return slot<kCeilingSlots?__atomic_load_n(&ceilings_[slot],__ATOMIC_ACQUIRE):0u;
    }

    /* Frame feedback from GpuFrame (muyu-gpu-frame): times in ns.
     * Returns true when an upscale was requested or the frame missed its deadline (caller wakes service thread). */
    bool noteFrame(uint64_t sinceNs,uint64_t doneNs,uint64_t dueNs,uint64_t periodNs)
    {
        if(sinceNs<frameDoneNs_)sinceNs=frameDoneNs_;
        if(doneNs>frameDoneNs_)frameDoneNs_=doneNs;
        if(sinceNs<__atomic_load_n(&levelSinceNs_,__ATOMIC_ACQUIRE))return false;
        const uint32_t ran=khzOf(__atomic_load_n(&publishedLevel_,__ATOMIC_ACQUIRE));
        const uint32_t top=khzOf(effectiveCeiling());
        if(!ran || !top)return false;
        const bool upscale=governor_.frame(ran,top,sinceNs,doneNs,dueNs,periodNs);
        const bool late=dueNs && doneNs>dueNs;
        if(upscale || late) {
            __atomic_fetch_add(&frameHits_,1u,__ATOMIC_RELAXED);
            return true;
        }
        return false;
    }

    uint64_t frameHits() const {return __atomic_load_n(&frameHits_,__ATOMIC_ACQUIRE);}
    uint64_t windowCount() const {return windowCount_;}
    uint32_t refusedCount() const {return refusedCount_;}
    bool isIdle() const {return __atomic_load_n(&idle_,__ATOMIC_ACQUIRE);}
    uint8_t level() const {return curLevel_;}
    const MuyuGpuGovernor &governor() const {return governor_;}
    uint64_t lastWindowNs() const {return lastWindowNs_;}
    uint64_t windowNs() const {return uint64_t(config_.windowMs)*1000000ull;}

    /* Remaining time until the active XO measurement window closes (lastWindowNs_ + winNs).
     * Prevents mid-window wakes from re-sleeping a full +16 ms and delaying window closure. */
    uint64_t nextWindowSleepNs(uint64_t nowNs) const
    {
        const uint64_t win=windowNs();
        if(!lastWindowNs_)return win;
        const uint64_t deadline=lastWindowNs_+win;
        if(deadline<=nowNs)return 500000ull; /* overdue: brief 0.5 ms floor to avoid busy-spin */
        const uint64_t rem=deadline-nowNs;
        return rem>win?win:rem;
    }

    void resetWindow(uint64_t nowNs)
    {
        windowSpanNs_=0;
        windowBusyNs_=0;
        khzNs_=0;
        windowStartSubmits_=seenSubmits_;
        lastWindowNs_=nowNs;
    }

    void commitVote(uint8_t level,uint64_t nowNs,bool ok)
    {
        if(level<1 || level>kLevels)return;
        if(!ok) {
            /* Suppress retrying the same refused OPP until the next measurement window closes. */
            refusedLevel_=level;
            refusedWindow_=windowCount_;
            ++refusedCount_;
            return;
        }
        refusedLevel_=0;
        if(level!=curLevel_) {
            curLevel_=level;
            __atomic_store_n(&publishedLevel_,level,__ATOMIC_RELEASE);
            __atomic_store_n(&levelSinceNs_,nowNs,__ATOMIC_RELEASE);
        }
    }

    MuyuGpuTurnipDcvsDecision step(uint64_t nowNs,uint64_t dtNs,uint64_t busyNs,bool inFlight)
    {
        MuyuGpuTurnipDcvsDecision out{};
        const uint32_t curInputs=__atomic_load_n(&inputs_,__ATOMIC_ACQUIRE);
        if(curInputs!=seenInputs_) {
            seenInputs_=curInputs;
            touchUntilNs_=nowNs+uint64_t(config_.touchHoldMs)*1000000ull;
            out.inputWake=true;
        }

        const uint32_t curSubmits=__atomic_load_n(&submits_,__ATOMIC_ACQUIRE);
        const bool newSubmit=(curSubmits!=seenSubmits_);
        seenSubmits_=curSubmits;
        if(newSubmit && __atomic_load_n(&idle_,__ATOMIC_ACQUIRE)) {
            /* New work after an idle pause: discard idle time so the first window measures only active work,
             * while governor_.khz() delivers max(2*last, ResumeKhz) until the first active window closes. */
            windowSpanNs_=0;
            windowBusyNs_=0;
            khzNs_=0;
            lastBusyPermille_=0;
            haveWindowBusy_=false;
            windowStartSubmits_=curSubmits;
            lastWindowNs_=nowNs;
            __atomic_store_n(&idle_,false,__ATOMIC_RELEASE);
        }

        if(dtNs) {
            if(busyNs>dtNs)busyNs=dtNs;
            windowSpanNs_+=dtNs;
            windowBusyNs_+=busyNs;
            khzNs_+=uint64_t(khzOf(curLevel_))*dtNs;
        }

        const uint64_t winNs=uint64_t(config_.windowMs)*1000000ull;
        if(windowSpanNs_>=winNs) {
            const uint32_t permille=uint32_t(windowBusyNs_*1000ull/windowSpanNs_);
            const uint32_t avgKhz=uint32_t(khzNs_/windowSpanNs_);
            out.windowClosed=true;
            out.busyPermille=permille;
            ++windowCount_;
            windowSpanNs_=0;
            windowBusyNs_=0;
            khzNs_=0;
            lastWindowNs_=nowNs;

            const uint64_t submitted=__atomic_load_n(&lastSubmitNs_,__ATOMIC_ACQUIRE);
            const uint64_t idleThresholdNs=uint64_t(config_.idleMs)*1000000ull;
            const uint32_t windowSubmits=curSubmits-windowStartSubmits_;
            windowStartSubmits_=curSubmits;
            if(!__atomic_load_n(&idle_,__ATOMIC_ACQUIRE)) {
                if(!inFlight && !newSubmit && nowNs>submitted && nowNs-submitted>=idleThresholdNs) {
                    governor_.pause();
                    idleSinceNs_=nowNs;
                    lastBusyPermille_=0;
                    haveWindowBusy_=false;
                    __atomic_store_n(&idle_,true,__ATOMIC_SEQ_CST);
                } else {
                    lastBusyPermille_=permille;
                    haveWindowBusy_=true;
                    // Compensate for CPU waitUntilCompleted turnaround gaps inside rapid synchronous
                    // compute/blit loops while keeping thermal/power ceilings and idle drop intact.
                    const bool syncBurst=(windowSubmits>=4u && permille>=500u) ||
                                         (windowSubmits>=2u && permille>=700u);
                    const uint32_t effPermille=(syncBurst && permille<MuyuGpuGovernor::BusyFull)
                        ? uint32_t(MuyuGpuGovernor::BusyFull) : permille;
                    governor_.window(nowNs,avgKhz?avgKhz:khzOf(curLevel_),effPermille,nowNs<touchUntilNs_);
                }
            }
        }

        const bool nowIdle=__atomic_load_n(&idle_,__ATOMIC_ACQUIRE);
        if(!out.windowClosed) {
            /* Never pass AB=0 on a non-window active boost/wake (noteInput/noteSubmit/noteFrame);
             * preserve the last active window busy permille or mark kMuyuGpuBusyNoAb (IB-only). */
            out.busyPermille=nowIdle?0u:((haveWindowBusy_ && lastBusyPermille_>0u)?lastBusyPermille_:uint32_t(kMuyuGpuBusyNoAb));
        }
        out.idle=nowIdle;
        out.governorKhz=governor_.khz();

        const uint8_t ceilLvl=effectiveCeiling();
        const uint8_t floorLvl=config_.floorLevel<=ceilLvl?config_.floorLevel:ceilLvl;
        uint8_t want=nowIdle?floorLvl:levelAtLeast(out.governorKhz);
        if(want<floorLvl)want=floorLvl;
        if(nowNs<touchUntilNs_) {
            const uint8_t touchLvl=levelAtLeast(config_.touchBoostKhz);
            if(touchLvl>want)want=touchLvl;
        }
        if(want>ceilLvl)want=ceilLvl;
        if(want<1u)want=1u;

        out.wantLevel=want;
        const bool suppressed=(want==refusedLevel_ && windowCount_==refusedWindow_);
        out.voteChanged=(want!=curLevel_) && !suppressed;
        if(config_.slumberMs && nowIdle && !inFlight && nowNs>=touchUntilNs_ &&
           nowNs>=idleSinceNs_ && (nowNs-idleSinceNs_)>=uint64_t(config_.slumberMs)*1000000ull) {
            out.wantSlumber=true;
        }
        return out;
    }

private:
    MuyuGpuTurnipDcvsConfig config_{};
    MuyuGpuGovernor governor_{};
    uint8_t curLevel_=1;
    uint8_t publishedLevel_=1;
    uint32_t ceilings_[kCeilingSlots]={};
    uint64_t levelSinceNs_=0;
    uint64_t lastSubmitNs_=0;
    uint64_t idleSinceNs_=0;
    uint64_t lastWindowNs_=0;
    uint64_t touchUntilNs_=0;
    uint64_t frameDoneNs_=0;
    uint64_t khzNs_=0;
    uint64_t windowSpanNs_=0;
    uint64_t windowBusyNs_=0;
    uint32_t lastBusyPermille_=0;
    bool haveWindowBusy_=false;
    uint64_t windowCount_=0;
    uint8_t refusedLevel_=0;
    uint64_t refusedWindow_=0;
    uint32_t refusedCount_=0;
    uint32_t submits_=0,seenSubmits_=0,windowStartSubmits_=0;
    uint32_t inputs_=0,seenInputs_=0;
    uint64_t frameHits_=0;
    bool idle_=false;
};

/* Maps machdep.muyu_gpu_max_mhz (0 = uncapped, >0 = max MHz ceiling) to SM8635 Adreno 735 OPP level 0..11.
 * Returns the highest level whose frequency is <= mhz (clamped to L1 = 255 MHz for 1..254 MHz). */
inline unsigned muyuGpuMaxMhzToLevel(uint32_t mhz)
{
    if(!mhz)return 0u;
    const uint32_t khz=mhz>4000u?4000000u:(mhz*1000u);
    unsigned best=1u;
    for(unsigned l=1u;l<=MuyuGpuTurnipDcvs::kLevels;++l) {
        if(MuyuGpuTurnipDcvs::kOppKhz[l]<=khz)best=l;
    }
    return best;
}

/* Sensible Low Power Mode GPU ceiling on SM8635 Adreno 735 (L3 = 500 MHz, 6.67 GB/s/ch, vs L7 = 835 MHz).
 * Combines with optional boot-arg sheng-gpu-power-cap by taking the stricter non-zero cap on slot 1. */
static constexpr unsigned kMuyuGpuLpmDefaultCapLevel=3u;

inline unsigned muyuGpuLpmPowerModeCap(bool lpmActive,unsigned lpmCapLevel,unsigned bootPowerCapLevel)
{
    unsigned cap=(bootPowerCapLevel<=MuyuGpuTurnipDcvs::kLevels)?bootPowerCapLevel:MuyuGpuTurnipDcvs::kLevels;
    if(lpmActive) {
        const unsigned lpm=(lpmCapLevel>=1u && lpmCapLevel<=MuyuGpuTurnipDcvs::kLevels)
            ? lpmCapLevel : kMuyuGpuLpmDefaultCapLevel;
        if(!cap || lpm<cap)cap=lpm;
    }
    return cap;
}

#endif
