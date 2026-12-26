/* SPDX-License-Identifier: MIT */
#include "GpuMemory.h"
#include <kern/cpu_data.h>
#include <mach/vm_param.h>
#include <vm/memory_types.h>
#include <vm/vm_map.h>
extern "C" vm_offset_t phystokv(uint64_t pa);
extern "C" boolean_t pmap_valid_address(uint64_t physical);
extern "C" void pmap_set_cache_attributes(ppnum_t pn,unsigned int cacheattr);
extern "C" unsigned int pmap_cache_attributes(ppnum_t pn);
#if defined(ADRENO830_HOST_TEST) || defined(MUYU_GPU_CORE_HOST_TEST)
extern "C" void gpuHostCacheLineOp(uintptr_t va,size_t bytes,GpuCacheOperation op);
#endif

size_t GpuCpuPageBytes() {return size_t(page_size);}

static inline ppnum_t gpuCpuPageNumber(uint64_t physical)
{
    return ppnum_t(physical/size_t(page_size));
}

bool GpuCpuPagesFit()
{
    const size_t cpu_page=GpuCpuPageBytes();
#if defined(ADRENO830_HOST_TEST) || defined(MUYU_GPU_CORE_HOST_TEST)
    return (cpu_page==4096u || cpu_page==16384u) && size_t(vm_map_page_size(kernel_map))==cpu_page;
#else
    uint64_t tcr=0;
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
    const unsigned tg0=unsigned((tcr>>14)&3u),tg1=unsigned((tcr>>30)&3u);
    const bool granule=cpu_page==4096u?(tg0==0u && tg1==2u):cpu_page==16384u?(tg0==2u && tg1==1u):false;
    return granule && vm_map_page_size(kernel_map)==int(cpu_page);
#endif
}

static inline void gpuCacheMaintainSpanRange(uintptr_t start,size_t bytes,GpuCacheOperation op)
{
#if defined(ADRENO830_HOST_TEST) || defined(MUYU_GPU_CORE_HOST_TEST)
    gpuHostCacheLineOp(start,bytes,op);
#else
    uint64_t ctr=0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line=size_t(4)<<((ctr>>16)&15);
    const uintptr_t stop=start+bytes;
    __asm__ volatile("dsb sy" ::: "memory");
    for(uintptr_t at=start;at<stop;at+=line) {
        if(op==GpuCacheClean)__asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        else if(op==GpuCacheCleanInvalidate)__asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

IOReturn GpuCacheMaintain(void *mapping,size_t bytes,GpuCacheOperation op)
{
    const uintptr_t end=uintptr_t(mapping)+bytes;
    if(!mapping || !bytes || (uintptr_t(mapping)|bytes)%GpuPageSize || bytes>UINTPTR_MAX-uintptr_t(mapping))
        return kIOReturnBadArgument;
    /* 64 x 4 KiB pages at a time with the CPU pinned: the closing barrier completes the operations of the core that issued them,
     * and preemption stays off for a bounded time. */
    for(uintptr_t at=uintptr_t(mapping);at<end;) {
        disable_preemption();
        const uintptr_t stop=end-at>64*GpuPageSize?at+64*GpuPageSize:end;
        gpuCacheMaintainSpanRange(at,size_t(stop-at),op);
        at=stop;
        enable_preemption();
    }
    return kIOReturnSuccess;
}

IOReturn GpuCacheMaintainPhysical(const GpuSpan *spans,size_t count,GpuCacheOperation op)
{
    if(!spans || !count)return kIOReturnBadArgument;
    const size_t cpu_page=GpuCpuPageBytes();
    const bool cpu_multi=(cpu_page==16384u);
    const uint64_t cpu_mask=uint64_t(cpu_page-1);
    for(size_t i=0;i<count;++i) {
        const GpuSpan &s=spans[i];
        if(!s.physical || !s.bytes || ((s.physical|s.bytes)%GpuPageSize) || s.physical>UINT64_MAX-s.bytes)
            return kIOReturnBadArgument;
        for(uint64_t at=0;at<s.bytes;) {
            disable_preemption();
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
            uint64_t ctr=0;
            __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
            const size_t line=size_t(4)<<((ctr>>16)&15);
            __asm__ volatile("dsb sy" ::: "memory");
#endif
            const uint64_t batch_limit=s.bytes-at>64u*GpuPageSize?at+64u*GpuPageSize:s.bytes;
            while(at<batch_limit) {
                const uint64_t page=s.physical+at;
                const size_t step=(cpu_multi && (page&cpu_mask)==0 && batch_limit-at>=cpu_page)?cpu_page:GpuPageSize;
                at+=step;
                if(!pmap_valid_address(page))continue;
                const vm_offset_t alias=phystokv(page);
                if(!alias) {
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
                    __asm__ volatile("dsb sy" ::: "memory");
#endif
                    enable_preemption();
                    return kIOReturnUnsupported;
                }
#if defined(ADRENO830_HOST_TEST) || defined(MUYU_GPU_CORE_HOST_TEST)
                gpuHostCacheLineOp(uintptr_t(alias),step,op);
#else
                for(uintptr_t va=alias,stop=alias+step;va<stop;va+=line) {
                    if(op==GpuCacheClean)__asm__ volatile("dc cvac, %0" :: "r"(va) : "memory");
                    else if(op==GpuCacheCleanInvalidate)__asm__ volatile("dc civac, %0" :: "r"(va) : "memory");
                    else __asm__ volatile("dc ivac, %0" :: "r"(va) : "memory");
                }
#endif
            }
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
            __asm__ volatile("dsb sy" ::: "memory");
#endif
            enable_preemption();
        }
    }
    return kIOReturnSuccess;
}

static bool gpuSpansValidManaged(const GpuSpan *spans,size_t count)
{
    if(!spans || !count)return false;
    const size_t cpu_page=GpuCpuPageBytes();
    const size_t step=(cpu_page==4096u || cpu_page==16384u)?cpu_page:GpuPageSize;
    const uint64_t mask=uint64_t(step-1);
    for(size_t i=0;i<count;++i) {
        const uint64_t start=spans[i].physical,bytes=spans[i].bytes;
        if(!bytes || ((start|bytes)%GpuPageSize) || start>UINT64_MAX-bytes)
            return false;
        const uint64_t end=start+bytes;
        for(uint64_t page=start&~mask;;page+=step) {
            const uint64_t check_pa=page<start?start:page;
            if(!pmap_valid_address(check_pa))return false;
            if(end-page<=step)break;
        }
    }
    return true;
}

template<class Fn>
static void forEachUniqueCpuPage(const GpuSpan *spans,size_t count,bool spans_unique_cpu_pages,Fn &&fn)
{
    const size_t cpu_page=GpuCpuPageBytes();
    const uint64_t mask=uint64_t(cpu_page-1);
    if(spans_unique_cpu_pages) {
        /* Fast O(N) path for GpuBoNew / kernel descriptors that own whole non-overlapping CPU pages. */
        ppnum_t last=0;
        bool any=false;
        for(size_t i=0;i<count;++i) {
            const uint64_t end=spans[i].physical+spans[i].bytes;
            for(uint64_t page=spans[i].physical&~mask;;page+=cpu_page) {
                const ppnum_t pn=gpuCpuPageNumber(page);
                if(!any || pn!=last) {
                    any=true;last=pn;
                    fn(pn);
                }
                if(end-page<=cpu_page)break;
            }
        }
        return;
    }
    auto seenBefore=[&](size_t span_idx,ppnum_t pn)->bool {
        const uint64_t pa=uint64_t(pn)*cpu_page;
        for(size_t j=0;j<span_idx;++j) {
            const uint64_t s_start=spans[j].physical&~mask;
            const uint64_t s_end=spans[j].physical+spans[j].bytes;
            if(pa>=s_start && pa<s_end)return true;
        }
        return false;
    };
    ppnum_t last=0;
    bool any=false,out_of_order=false;
    for(size_t i=0;i<count;++i) {
        const uint64_t end=spans[i].physical+spans[i].bytes;
        for(uint64_t page=spans[i].physical&~mask;;page+=cpu_page) {
            const ppnum_t pn=gpuCpuPageNumber(page);
            if(any) {
                if(pn==last) {if(end-page<=cpu_page)break;continue;}
                if(pn<last)out_of_order=true;
                if(out_of_order && seenBefore(i,pn)) {if(end-page<=cpu_page)break;continue;}
            }
            any=true;last=pn;
            fn(pn);
            if(end-page<=cpu_page)break;
        }
    }
}

IOReturn GpuCacheSetWriteCombined(const GpuSpan *spans,size_t count,bool write_combined,bool spans_unique_cpu_pages)
{
    const size_t cpu_page=GpuCpuPageBytes();
    if(cpu_page!=4096u && cpu_page!=16384u)return kIOReturnUnsupported;
    if(!gpuSpansValidManaged(spans,count))return kIOReturnBadArgument;
    const unsigned int attr=write_combined?VM_WIMG_WCOMB:VM_WIMG_USE_DEFAULT;
    forEachUniqueCpuPage(spans,count,spans_unique_cpu_pages,[&](ppnum_t pn) {pmap_set_cache_attributes(pn,attr);});
    return kIOReturnSuccess;
}

IOReturn GpuCacheReassertWriteCombined(const GpuSpan *spans,size_t count,uint32_t *reset,bool spans_unique_cpu_pages)
{
    if(!reset)return kIOReturnBadArgument;
    const size_t cpu_page=GpuCpuPageBytes();
    if(cpu_page!=4096u && cpu_page!=16384u)return kIOReturnUnsupported;
    if(!gpuSpansValidManaged(spans,count))return kIOReturnBadArgument;
    /* Batch drifted WC page clean-invalidates in 64-page chunks with a single
     * disable_preemption() and trailing dsb sy per chunk instead of per-page barriers. */
    constexpr size_t kBatchPages=64u;
    uintptr_t batch[kBatchPages];
    size_t batch_n=0u;
    auto flushBatch=[&]() {
        if(!batch_n)return;
        disable_preemption();
#if defined(ADRENO830_HOST_TEST) || defined(MUYU_GPU_CORE_HOST_TEST)
        for(size_t k=0;k<batch_n;++k)gpuHostCacheLineOp(batch[k],cpu_page,GpuCacheCleanInvalidate);
#else
        uint64_t ctr=0;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const size_t line=size_t(4)<<((ctr>>16)&15);
        __asm__ volatile("dsb sy" ::: "memory");
        for(size_t k=0;k<batch_n;++k) {
            const uintptr_t stop=batch[k]+cpu_page;
            for(uintptr_t va=batch[k];va<stop;va+=line)
                __asm__ volatile("dc civac, %0" :: "r"(va) : "memory");
        }
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        enable_preemption();
        batch_n=0u;
    };
    forEachUniqueCpuPage(spans,count,spans_unique_cpu_pages,[&](ppnum_t pn) {
        if((pmap_cache_attributes(pn)&VM_WIMG_MASK)!=VM_WIMG_WCOMB) {
            pmap_set_cache_attributes(pn,VM_WIMG_WCOMB);
            const uint64_t pa=uint64_t(pn)*uint64_t(cpu_page);
            if(pmap_valid_address(pa)) {
                const vm_offset_t alias=phystokv(pa);
                if(alias) {
                    batch[batch_n++]=uintptr_t(alias);
                    if(batch_n==kBatchPages)flushBatch();
                }
            }
            ++*reset;
        }
    });
    flushBatch();
    return kIOReturnSuccess;
}

IOReturn GpuCacheRestoreDefault(const GpuSpan *spans,size_t count,bool spans_unique_cpu_pages)
{
    const size_t cpu_page=GpuCpuPageBytes();
    if(cpu_page!=4096u && cpu_page!=16384u)return kIOReturnUnsupported;
    if(!gpuSpansValidManaged(spans,count))return kIOReturnBadArgument;
    forEachUniqueCpuPage(spans,count,spans_unique_cpu_pages,[&](ppnum_t pn) {
        if((pmap_cache_attributes(pn)&VM_WIMG_MASK)!=VM_WIMG_DEFAULT)
            pmap_set_cache_attributes(pn,VM_WIMG_USE_DEFAULT);
    });
    return kIOReturnSuccess;
}

bool GpuPagesUncached(const GpuSpan *spans,size_t count)
{
    if(!spans || !count)return false;
    const size_t cpu_page=GpuCpuPageBytes();
    const size_t step=(cpu_page==4096u || cpu_page==16384u)?cpu_page:GpuPageSize;
    const uint64_t mask=uint64_t(step-1);
    ppnum_t last=0;
    bool any=false;
    for(size_t i=0;i<count;++i) {
        const uint64_t start=spans[i].physical,bytes=spans[i].bytes;
        if(!bytes || ((start|bytes)%GpuPageSize) || start>UINT64_MAX-bytes)return false;
        const uint64_t end=start+bytes;
        for(uint64_t page=start&~mask;;page+=step) {
            const ppnum_t pn=gpuCpuPageNumber(page);
            if(!any || pn!=last) {
                any=true;last=pn;
                const uint64_t check_pa=page<start?start:page;
                if(pmap_valid_address(check_pa) && !(pmap_cache_attributes(pn)&VM_MEM_NOT_CACHEABLE))return false;
            }
            if(end-page<=step)break;
        }
    }
    return true;
}
