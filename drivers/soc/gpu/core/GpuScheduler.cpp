/* SPDX-License-Identifier: MIT */
#include "GpuScheduler.h"
#include "AdrenoPM4.h"
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
#include "MuyuGpuFrameTrace.h"
#endif

static bool passed(uint32_t fence,uint32_t seq) {return int32_t(fence-seq)>=0;}

bool GpuScheduler::init(NativeAdrenoRing *high,NativeAdrenoRing *low,const GpuPreemptOps *preempt)
{
    for(unsigned i=0;i<Lanes;++i) {
        lanes_[i].ring=nullptr;
        (void)lanes_[i].running.take();
        lanes_[i].busy_since=0;
        lanes_[i].seen=0;
        lanes_[i].ticked=0;
        __atomic_store_n(&lanes_[i].probe_seq,0u,__ATOMIC_RELEASE);
    }
    lanes_[High].ring=high;
    lanes_[Low].ring=low;
    preempt_=preempt?*preempt:GpuPreemptOps{};
    dual_=(high!=nullptr && low!=nullptr);
    const uint32_t hi_seq=high?high->lastSubmitted():0u;
    const uint32_t lo_seq=low?low->lastSubmitted():0u;
    const uint32_t start_seq=int32_t(hi_seq-lo_seq)>=0?hi_seq:lo_seq;
    __atomic_store_n(&next_seq_,start_seq,__ATOMIC_RELEASE);
    __atomic_store_n(&seen_,0u,__ATOMIC_RELEASE);
    __atomic_store_n(&retired_count_,0ull,__ATOMIC_RELEASE);
    __atomic_store_n(&rest_on_ring_,0u,__ATOMIC_RELEASE);
    __atomic_store_n(&desktop_,0u,__ATOMIC_RELEASE);
    __atomic_store_n(&desktop_at_,0ull,__ATOMIC_RELEASE);
    placed_=0;
    return completion_.init();
}

void GpuScheduler::add(GpuJob *job)
{
    pending_.add(job);
    if(job->rank==GpuJob::Desktop)__atomic_fetch_add(&desktop_,1u,__ATOMIC_RELEASE);
    if(job->rank>=GpuJob::Before)hurry(job);
}

bool GpuScheduler::dependsOn(const GpuJob *later,const GpuJob *earlier) const
{
    if(!later || !earlier || later==earlier || later->skipped || earlier->skipped)return false;
    if(earlier->queue==later->queue && earlier->value<later->value)return true;
    for(unsigned i=0;i<later->waits;++i) {
        const GpuMoment &m=const_cast<GpuJob *>(later)->wait()[i];
        if(!m.timeline || m.timeline->reached()>=m.value)continue;
        if(earlier->queue==m.timeline && earlier->value<=m.value)return true;
        /* For explicit event signals, match the first pending job that reaches >= m.value. */
        for(unsigned s=0;s<earlier->signals;++s) {
            const GpuMoment &sig=const_cast<GpuJob *>(earlier)->signal()[s];
            if(sig.timeline!=m.timeline)continue;
            if(sig.value<=m.value)return true;
            /* If earlier signals > m.value, promote it only if no earlier job in pending_ already reaches >= m.value. */
            bool covered=false;
            for(const GpuJob *k=pending_.first;k && k!=earlier;k=k->next) {
                if(k->skipped)continue;
                for(unsigned ks=0;ks<k->signals;++ks) {
                    const GpuMoment &ksig=const_cast<GpuJob *>(k)->signal()[ks];
                    if(ksig.timeline==m.timeline && ksig.value>=m.value) {covered=true;break;}
                }
                if(covered)break;
            }
            if(!covered)return true;
        }
    }
    return false;
}

void GpuScheduler::hurry(GpuJob *target)
{
    if(!target || target->rank<GpuJob::Before)return;
    bool changed=true;
    while(changed) {
        changed=false;
        for(GpuJob *u=pending_.first;u;u=u->next) {
            if(u->rank<GpuJob::Before || u->skipped)continue;
            for(GpuJob *p=pending_.first;p;p=p->next) {
                if(p==u || p->rank>=GpuJob::Before || p->skipped)continue;
                if(dependsOn(u,p)) {
                    p->rank=GpuJob::Before;
                    changed=true;
                }
            }
        }
    }
}

bool GpuScheduler::desktopActive(uint64_t now) const
{
    if(__atomic_load_n(&desktop_,__ATOMIC_ACQUIRE)!=0u)return true;
    const uint64_t at=__atomic_load_n(&desktop_at_,__ATOMIC_RELAXED);
    return at!=0 && now>=at && a830AbsToNs(now-at)<DesktopNs;
}

bool GpuScheduler::runnable(GpuJob *job,uint8_t lane,uint64_t now)
{
    const GpuTimeline &queue=*job->queue;
    if(__atomic_load_n(&job->marking,__ATOMIC_ACQUIRE) || (job->cold && !job->skipped) || job->value!=queue.promised+1)
        return false;
    /* Keep strict per-queue FIFO order if an earlier job of this queue is still in flight on the other lane. */
    if(dual_ && queue.promised>queue.reached() && queue.promised_lane!=lane)return false;
    const bool ws_active=desktopActive(now);
    const unsigned depth=(job->rank==GpuJob::Rest && ws_active)?1u:unsigned(RingDepth);
    if(__atomic_load_n(&queue.on_ring,__ATOMIC_RELAXED)>=depth)return false;
    if(job->rank==GpuJob::Rest && ws_active && __atomic_load_n(&rest_on_ring_,__ATOMIC_ACQUIRE)>=1u)return false;
    for(unsigned i=0;i<job->waitCount();++i) {
        const GpuMoment &moment=job->wait()[i];
        if(!moment.timeline)continue;
        if(moment.timeline->reached()>=moment.value)continue;
        if(moment.timeline->promised>=moment.value && (!dual_ || moment.timeline->promised_lane==lane))continue;
        return false;
    }
    return true;
}

IOReturn GpuScheduler::emit(GpuJob *job,uint8_t lane)
{
    NativeAdrenoRing *const ring=lanes_[lane].ring;
    if(!ring)return kIOReturnNotReady;
    size_t count=0;
    /* Emit all IBs of a submission contiguously without injecting CP_THREAD_CONTROL(BOTH) or
     * CP_CONTEXT_SWITCH_YIELD between Turnip tu_cs chunks. Turnip splits a single command buffer
     * across multiple GpuIb entries while holding BR-only/BV thread state and live GMEM/register
     * state inside RM6_IB1LIST_START..END: injecting CP_THREAD_CONTROL(BOTH) turns BV on mid-BR
     * chunk (causing BV/BR deadlocks and 0x880 null-base faults), and mid-job yielding under
     * SKIP_SAVE_RESTORE=1 discards register state across Ring 0 switches. Hardware L1 preemption
     * handles safe bin boundaries and NativeAdrenoRing::emitFramedFence() emits the single
     * submission-boundary CP_CONTEXT_SWITCH_YIELD after RM6_IB1LIST_END (0x100). */
    for(unsigned i=0;!job->skipped && i<job->ibs;++i) {
        const GpuIb &ib=job->ib()[i];
        AdrenoPM4Type7(GPU_PM4_CP_INDIRECT_BUFFER,3,&words_[count++]);
        words_[count++]=uint32_t(ib.iova);words_[count++]=uint32_t(ib.iova>>32);words_[count++]=ib.dwords;
    }
    if(!count) {AdrenoPM4Type7(GPU_PM4_CP_NOP,1,&words_[count++]);words_[count++]=0;}
    ring->useContext(job->context);
    IOReturn status=kIOReturnSuccess;
    if(dual_) {
        uint32_t next=__atomic_load_n(&next_seq_,__ATOMIC_RELAXED)+1u;
        if(!next)next=1u;
        status=ring->submitFramed(words_,count,next,&job->seq);
    } else {
        status=ring->submitFramed(words_,count,&job->seq);
    }
    if(status)return status;
    __atomic_store_n(&next_seq_,job->seq,__ATOMIC_RELEASE);
    job->lane=lane;
    job->queue->promised=job->value;
    job->queue->promised_lane=lane;
    for(unsigned i=0;i<job->signals;++i) {
        const GpuMoment &moment=job->signal()[i];
        if(moment.value>moment.timeline->promised) {
            moment.timeline->promised=moment.value;
            moment.timeline->promised_lane=lane;
        }
    }
    __atomic_fetch_add(&job->queue->on_ring,1,__ATOMIC_RELAXED);
    if(job->rank==GpuJob::Rest)__atomic_fetch_add(&rest_on_ring_,1u,__ATOMIC_RELEASE);
    job->queue->served=++placed_;
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
    MUYU_GPU_TRACE(kErhaiTraceGpuSubmit,job->seq,uint32_t(job->pid),job->context);
#endif
    {
        GpuHeld held(completion_);
        if(!lanes_[lane].running.first)lanes_[lane].busy_since=a830Now();
        lanes_[lane].running.add(job);
    }
    return kIOReturnSuccess;
}

IOReturn GpuScheduler::place(bool *placed)
{
    *placed=false;
    if(halted_)return kIOReturnSuccess;
    IOReturn status=kIOReturnSuccess;
    const uint64_t now=a830Now();
    for(bool again=true;again;) {
        again=false;                                   /* a job placed can be what an earlier one waits for */
        const bool in_turn=desktopActive(now);
        for(int want=int(GpuJob::Desktop);want>=int(GpuJob::Rest);--want) {
            if(want==int(GpuJob::Rest) && in_turn) {
                /* While the desktop is active, Rest has 1 in-flight slot shared round-robin across queues. */
                GpuJob **best=nullptr;
                for(GpuJob **at=&pending_.first;*at;at=&(*at)->next) {
                    GpuJob *job=*at;
                    if(int(job->rank)!=want)continue;
                    if(!runnable(job,laneFor(job),now))continue;
                    if(!best || job->queue->served<(*best)->queue->served)best=at;
                }
                if(best) {
                    GpuJob *const job=*best,*const next=job->next;
                    if((status=emit(job,laneFor(job)))) {again=false;break;}
                    *best=next;
                    if(!next)pending_.last=best;
                    again=*placed=true;
                }
                continue;
            }
            for(GpuJob **at=&pending_.first;*at;) {
                GpuJob *job=*at;
                if(int(job->rank)!=want) {at=&job->next;continue;}
                const uint8_t lane=laneFor(job);
                if(!runnable(job,lane,now)) {at=&job->next;continue;}
                GpuJob *const next=job->next;
                if((status=emit(job,lane))) {again=false;break;}
                *at=next;
                if(!next)pending_.last=at;
                again=*placed=true;
            }
            if(status)break;
        }
    }
    complete();                                        /* a short one may have passed before it was on running_ */
    const bool ring_full=(status==kIOReturnBusy || status==kIOReturnNoResources);
    if((!status || ring_full) && dual_ && preempt_.turn) {
        const IOReturn pst=preempt_.turn(preempt_.context,laneBusy(High),laneBusy(Low));
        if(pst)status=pst;
    }
    return (status==kIOReturnBusy || status==kIOReturnNoResources)?kIOReturnSuccess:status;   /* a full ring: its next completion places more */
}

bool GpuScheduler::preemptComplete()
{
    if(!dual_ || !preempt_.complete)return false;
    return preempt_.complete(preempt_.context,laneBusy(High),laneBusy(Low));
}

bool GpuScheduler::tick()
{
    if(halted_)return true;
    const unsigned active=(dual_ && preempt_.current_lane)?(preempt_.current_lane(preempt_.context)&1u):0u;
    const unsigned count=dual_?Lanes:1u;
    {
        GpuHeld held(completion_);
        bool alone=true;
        for(unsigned l=0;l<count;++l) {
            RingLane &lane=lanes_[l];
            const GpuJob *const job=lane.running.first;
            alone&=(l==active)
                ?(job && job->seq==lane.ticked)
                :(!job && !__atomic_load_n(&lane.probe_seq,__ATOMIC_ACQUIRE));
            lane.ticked=job?job->seq:0u;
        }
        if(!alone)return true;
        halted_=lanes_[active].running.first->skipped;
    }
    if(halted_)return false;
    if(!dual_)return true;
    const unsigned probe_lane=active^1u;
    NativeAdrenoRing *const probe_ring=lanes_[probe_lane].ring;
    if(!probe_ring)return true;
    uint32_t nop[2]={},seq=0;
    AdrenoPM4Type7(GPU_PM4_CP_NOP,1,nop);
    uint32_t next=__atomic_load_n(&next_seq_,__ATOMIC_RELAXED)+1u;
    if(!next)next=1u;
    const IOReturn st=probe_ring->submitFramed(nop,2,next,&seq);
    if(st)return false;
    __atomic_store_n(&next_seq_,seq,__ATOMIC_RELEASE);
    {
        GpuHeld held(completion_);
        __atomic_store_n(&lanes_[probe_lane].probe_seq,seq,__ATOMIC_RELEASE);
    }
    complete();
    if(preempt_.turn) {
        const IOReturn pst=preempt_.turn(preempt_.context,laneBusy(High),laneBusy(Low));
        if(pst)return false;
    }
    return true;
}

/* Under completion_. */
void GpuScheduler::finish(GpuJob *job,uint64_t busy_since)
{
    GpuTimeline &queue=*job->queue;
    if(job->skipped && queue.faults.slots)queue.faults.slots->store(queue.faults.slot,job->value);
    const uint64_t now=a830Now();
    if(job->rank==GpuJob::Desktop) {
        __atomic_store_n(&desktop_at_,now,__ATOMIC_RELAXED);
        __atomic_fetch_sub(&desktop_,1u,__ATOMIC_RELEASE);
    }
    queue.run={job->seq,busy_since,now};
    queue.advance(job->value);
    for(unsigned i=0;i<job->signals;++i)job->signal()[i].timeline->advance(job->signal()[i].value);
    __atomic_fetch_sub(&queue.on_ring,1,__ATOMIC_RELAXED);
    if(job->rank==GpuJob::Rest)__atomic_fetch_sub(&rest_on_ring_,1u,__ATOMIC_RELEASE);
    __atomic_fetch_add(&retired_count_,1ull,__ATOMIC_RELEASE);
    done_.add(job);
}

bool GpuScheduler::complete()
{
    GpuHeld held(completion_);
    bool any=false;
    const unsigned count=dual_?Lanes:1u;
    for(unsigned l=0;l<count;++l) {
        RingLane &lane=lanes_[l];
        if(!lane.ring)continue;
        const volatile uint32_t *memptrs=lane.ring->memptrs();
        if(!memptrs)continue;
#if defined(__aarch64__)
        __asm__ volatile("dsb ld" ::: "memory");
#endif
        const uint32_t fence=__atomic_load_n(const_cast<const uint32_t *>(&memptrs[GPU_MEMPTRS_FENCE_OFF/4]),__ATOMIC_ACQUIRE);
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
        if(fence!=lane.seen)MUYU_GPU_TRACE(kErhaiTraceGpuRetire,fence,lane.seen,l);
#endif
        lane.seen=fence;
        if(int32_t(fence-__atomic_load_n(&seen_,__ATOMIC_RELAXED))>0)
            __atomic_store_n(&seen_,fence,__ATOMIC_RELEASE);
        if(const uint32_t pseq=__atomic_load_n(&lane.probe_seq,__ATOMIC_ACQUIRE);pseq && passed(fence,pseq)) {
            __atomic_store_n(&lane.probe_seq,0u,__ATOMIC_RELEASE);
            any=true;
        }
        for(;lane.running.first && passed(fence,lane.running.first->seq);any=true)
            finish(lane.running.pop(),lane.busy_since);
    }
    return any;
}

bool GpuScheduler::ran(const GpuMoment &moment,GpuRun *run)
{
    GpuHeld held(completion_);
    if(moment.timeline->value!=moment.value)return false;
    *run=moment.timeline->run;
    return true;
}

GpuJob *GpuScheduler::takeDone()
{
    GpuHeld held(completion_);
    return done_.take();
}

GpuJob *GpuScheduler::rewind(bool blame,Replay &replay)
{
    complete();
    const unsigned active=(dual_ && preempt_.current_lane)?(preempt_.current_lane(preempt_.context)&1u):0u;
    GpuJob *skipped=nullptr,*rest=nullptr,*other=nullptr;
    {
        GpuHeld held(completion_);
        for(unsigned l=0;l<Lanes;++l) {
            lanes_[l].ticked=0;
            __atomic_store_n(&lanes_[l].probe_seq,0u,__ATOMIC_RELEASE);
        }
        rest=lanes_[active].running.take();
        const uint64_t active_since=lanes_[active].busy_since;
        other=dual_?lanes_[active^1u].running.take():nullptr;
        uint64_t blamed_since=active_since;
        if(!rest && other) {
            rest=other;other=nullptr;
            blamed_since=lanes_[active^1u].busy_since;
        }
        if(rest && (blame || rest->stood)) {
            skipped=rest;rest=rest->next;
            skipped->skipped=true;
            finish(skipped,blamed_since);
        } else if(rest)rest->stood=true;
        __atomic_store_n(&rest_on_ring_,0u,__ATOMIC_RELEASE);
    }
    /* Append other lane's unfinished jobs behind active lane's remaining jobs for replay. */
    if(other) {
        if(!rest)rest=other;
        else {
            GpuJob *tail=rest;
            while(tail->next)tail=tail->next;
            tail->next=other;
        }
    }
    replay={};
    if(skipped) {
        skipped->queue->promised=skipped->queue->reached();
        skipped->queue->promised_lane=0;
        __atomic_store_n(&skipped->queue->on_ring,0,__ATOMIC_RELAXED);
        for(unsigned i=0;i<skipped->signals;++i) {
            GpuTimeline &t=*skipped->signal()[i].timeline;
            t.promised=t.reached();
            t.promised_lane=0;
        }
    }
    GpuJob **last=&rest;
    for(GpuJob *job=rest;job;job=job->next) {
        if(!job->skipped) {
            if(!skipped || job->owner!=skipped->owner)++replay.others;
            else if(job->queue!=skipped->queue)++replay.siblings;
        }
        last=&job->next;
        job->queue->promised=job->queue->reached();
        job->queue->promised_lane=0;
        __atomic_store_n(&job->queue->on_ring,0,__ATOMIC_RELAXED);
        for(unsigned i=0;i<job->signals;++i) {
            GpuTimeline &t=*job->signal()[i].timeline;
            t.promised=t.reached();
            t.promised_lane=0;
        }
    }
    if(rest) {
        *last=pending_.first;
        if(!pending_.first)pending_.last=last;
        pending_.first=rest;
    }
    return skipped;
}
