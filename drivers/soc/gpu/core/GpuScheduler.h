/* SPDX-License-Identifier: MIT */
#ifndef GPU_SCHEDULER_H
#define GPU_SCHEDULER_H
#include "GpuTimeline.h"
#include "NativeAdrenoRing.h"
struct GpuConnection;
struct GpuSurface;

/* A submission, from the call until its fence passed and its references went. */
struct GpuJob {
    enum Rank : uint8_t {Rest=0,Before=1,Desktop=2};
    GpuJob *next=nullptr;                              /* on the list it is on */
    GpuConnection *owner=nullptr;
    GpuJob *earlier=nullptr,*later=nullptr;            /* its connection's unfinished jobs */
    uint64_t serial=0;                                 /* its place among its connection's jobs */
    GpuTimeline *queue=nullptr;
    uint64_t value=0;                                  /* the queue's value once it is done */
    uint32_t context=0,seq=0;                          /* the GPU state it runs in; the ring's number for it */
    int pid=0;
    GpuTimeline *held_by=nullptr;                      /* not in the line yet: on this timeline's list */
    GpuJob *next_marked=nullptr;                       /* jobs whose surfaces one thread marks */
    bool marking=false;                                /* that is not done: not on the ring yet */
    uint32_t cold=0;                                   /* of its surfaces, those whose pages are not the GPU's yet; under the scheduler's lock */
    bool skipped=false;                                /* it runs nothing and still signals */
    bool stood=false;                                  /* the GPU was in it when a recovery that blamed nobody began */
    Rank rank=Rest;                                    /* Desktop (render_server), Before (hurried prerequisite), or Rest */
    uint8_t lane=0;                                    /* ring lane (0=High, 1=Low) it was emitted onto */
    uint16_t ibs=0,surfaces=0,writes=0,signals=0;      /* writes: how many of its surfaces, the first ones, it writes */
    uint16_t waits=0;                                  /* one per surface, for the write it follows, and the caller's */

    /* Each surface remembers only its latest writer. Even a skipped writer must retire after its predecessor. */
    unsigned waitCount() const {return skipped?writes:waits;}
    GpuMoment *wait() {return reinterpret_cast<GpuMoment *>(this+1);}
    GpuMoment *signal() {return wait()+waits;}
    GpuSurface **surface() {return reinterpret_cast<GpuSurface **>(signal()+signals);}
    GpuIb *ib() {return reinterpret_cast<GpuIb *>(surface()+surfaces);}
    static size_t bytes(size_t ibs,size_t surfaces,size_t waits,size_t signals)
    {return sizeof(GpuJob)+(waits+signals)*sizeof(GpuMoment)+surfaces*sizeof(GpuSurface *)+ibs*sizeof(GpuIb);}
};
inline void GpuJobList::add(GpuJob *job) {job->next=nullptr;*last=job;last=&job->next;}
inline GpuJob *GpuJobList::pop() {GpuJob *job=first;if(job && !(first=job->next))last=&first;return job;}

/* Optional dual-ring hardware preemption callbacks supplied by the board bridge when preempt=1. */
struct GpuPreemptOps {
    void *context=nullptr;
    IOReturn (*turn)(void *context,bool high_busy,bool low_busy)=nullptr;
    bool (*complete)(void *context,bool high_busy,bool low_busy)=nullptr;
    unsigned (*current_lane)(void *context)=nullptr;
};

/* Which job of the line goes on the ring next, and what is done. Each ring runs jobs one after another with the caches flushed
 * between them, so a job whose turn waits for work already on the SAME ring may follow it there; cross-lane dependencies wait
 * for completion (or get promoted to High via hurry()). */
class GpuScheduler final {
public:
    enum : size_t {MaxIbs=(GpuMaxInput-sizeof(GpuSubmit))/sizeof(GpuIb)};
    /* A queue's next job waits in software while two of its jobs are on the ring: one runs, one is ready behind it, and a process that
     * submits many stands in front of everyone else's work with no more than that. */
    enum : unsigned {RingDepth=2,Lanes=2};
    enum Lane : uint8_t {High=0,Low=1};
    /* While WindowServer (Desktop) was active within 33.3 ms, Rest jobs are gated to 1 in-flight job. */
    static constexpr uint64_t DesktopNs=UINT64_C(33333333);

    /* The caller's lock serializes everything but complete() and takeDone().
     * Single-ring mode (low == nullptr) stays 100% backward compatible. */
    bool init(NativeAdrenoRing *high,NativeAdrenoRing *low=nullptr,const GpuPreemptOps *preempt=nullptr);
    void add(GpuJob *job);
    /* Transitively promotes pending Rest jobs waited on by Desktop/Before jobs so WindowServer never waits behind Rest. */
    void hurry(GpuJob *job);
    bool pending() const {return __atomic_load_n(&pending_.first,__ATOMIC_RELAXED)!=nullptr;}
    bool dual() const {return dual_;}
    bool laneRunning(unsigned lane) const {return lane<Lanes && __atomic_load_n(&lanes_[lane].running.first,__ATOMIC_RELAXED)!=nullptr;}
    bool laneBusy(unsigned lane) const
    {
        return lane<Lanes && (laneRunning(lane) || __atomic_load_n(&lanes_[lane].probe_seq,__ATOMIC_ACQUIRE)!=0u);
    }
    bool needsTurn() const {return dual_ && preempt_.turn && (laneBusy(High) || laneBusy(Low));}
    uint32_t desktopCount() const {return __atomic_load_n(&desktop_,__ATOMIC_ACQUIRE);}
    /* Puts every job that can run on the ring(s); placed: whether there was one. The GPU is held awake. */
    IOReturn place(bool *placed);
    /* Called from deferred CP_SW completion handler under the device lock with the GPU awake. */
    bool preemptComplete();
    void halt(bool halted) {halted_=halted;}
    /* About once a second, the GPU held awake. A job that has had it to itself since the last tick is probed with a CP_NOP
     * on the other lane (in dual-ring mode), or if it is a skipped job of a closed client, halted for recovery once alone. */
    bool tick();
    /* Any context, the fence interrupt's included: publishes what the ring(s) finished; whether that was anything. */
    bool complete();
    bool running() const {return laneRunning(High) || (dual_ && laneRunning(Low));}
    uint32_t seenFence() const {return __atomic_load_n(&seen_,__ATOMIC_ACQUIRE);}
    uint64_t retiredCount() const {return __atomic_load_n(&retired_count_,__ATOMIC_ACQUIRE);}
    uint32_t lastSubmitted() const {return __atomic_load_n(&next_seq_,__ATOMIC_ACQUIRE);}
    GpuJob *takeDone();
    /* False when the timeline has moved on since. */
    bool ran(const GpuMoment &,GpuRun *);
    /* The GPU stopped for a recovery. The job it stood in is skipped when the hang can be a job's fault (or it stood there twice); the rest
     * go back to the front of the line. Other queues of the same connection can run again unless the connection is closed or revoked. */
    struct Replay {uint32_t others=0,siblings=0;};
    GpuJob *rewind(bool blame,Replay &replay);
    template<class F> void eachPending(F f) {for(GpuJob *job=pending_.first;job;job=job->next)f(job);}
    GpuSpin &completion() {return completion_;}

private:
    struct RingLane {
        NativeAdrenoRing *ring=nullptr;
        GpuJobList running;                            /* under completion_; in ring order */
        uint64_t busy_since=0;                         /* under completion_ */
        uint32_t seen=0;
        uint32_t ticked=0;                             /* head seq observed on previous tick(), under completion_ */
        uint32_t probe_seq=0;                          /* pending tick() CP_NOP liveness probe fence, 0 when none */
    };
    RingLane lanes_[Lanes]{};
    GpuPreemptOps preempt_{};
    bool dual_=false;
    GpuSpin completion_;
    GpuJobList pending_;                               /* the line */
    GpuJobList done_;                                  /* under completion_ */
    bool halted_=false;
    uint32_t seen_=0;                                  /* latest fence across lanes, for watchdog & trace */
    uint64_t retired_count_=0;                         /* monotonic count of finished jobs across all lanes */
    uint32_t next_seq_=0;                              /* monotonic fence counter shared across lanes */
    uint32_t rest_on_ring_=0;                          /* in-flight Rest jobs across lanes */
    uint32_t desktop_=0;                               /* Desktop jobs in pending_ + on ring(s) */
    uint64_t desktop_at_=0;                            /* mach_absolute_time when the last Desktop job finished */
    uint64_t placed_=0;                                /* monotonic placement counter for round-robin in_turn */
    /* Room for MaxIbs IBs (4 dwords each) plus 7-dword between-IB yield markers on Low ring. */
    uint32_t words_[MaxIbs*11]{};
    uint8_t laneFor(const GpuJob *job) const {return (dual_ && job->rank==GpuJob::Rest)?uint8_t(Low):uint8_t(High);}
    bool desktopActive(uint64_t now) const;
    bool dependsOn(const GpuJob *later,const GpuJob *earlier) const;
    bool runnable(GpuJob *job,uint8_t lane,uint64_t now);
    IOReturn emit(GpuJob *job,uint8_t lane);
    void finish(GpuJob *job,uint64_t busy_since);
};
#endif
