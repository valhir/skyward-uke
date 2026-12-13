/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoMemory.h"
#include <kern/cpu_data.h>
#include <vm/vm_map.h>
#include <mach/vm_param.h>
#include <kern/clock.h>
#include <vm/memory_types.h>
extern "C" vm_offset_t phystokv(uint64_t pa);
extern "C" boolean_t pmap_valid_address(uint64_t physical);
extern "C" void pmap_set_cache_attributes(ppnum_t pn,unsigned int cacheattr);
extern "C" unsigned int pmap_cache_attributes(ppnum_t pn);
/* Time and bytes of every CPU cache maintenance pass (the board page shows them per submission), and the pages user BOs made
 * write-combined: [0] ticks, [1] bytes, [2] longest pass in ticks, [3] passes, [4] write-combined pages now. */
extern "C" {volatile uint64_t native_adreno_cache_stats[5];}
/* Time spent checking and re-asserting write-combined page attributes (NativeAdrenoReassertWriteCombined), for the board page. */
extern "C" {volatile uint64_t native_adreno_reassert_ticks;}
extern "C" {volatile uint64_t native_adreno_maint_phase[8][2];}
void NativeAdrenoNotePhase(unsigned phase,size_t bytes)
{
    __atomic_fetch_add(&native_adreno_maint_phase[phase&7][0],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&native_adreno_maint_phase[phase&7][1],(bytes+1023)>>10,__ATOMIC_RELAXED);
}
size_t NativeAdrenoCpuPageBytes() {return page_size;}
/* The pmap's page number of a physical address: units of the kernel page (pa >> PAGE_SHIFT, 14 on macOS), not of 4 KiB. */
static inline ppnum_t cpuPage(uint64_t physical) {return (ppnum_t)(physical/page_size);}
bool NativeAdrenoPagesUncached(const NativeAdrenoPhysicalSpan *spans,size_t count)
{
    if(!spans || !count)return false;
    for(size_t i=0;i<count;++i)
        for(uint64_t offset=0;offset<spans[i].bytes;offset+=4096) {
            const uint64_t page=spans[i].physical+offset;
            /* Unmanaged pages (device memory such as the firmware framebuffer) are never cached; adopted low DRAM IS managed by pmap. */
            if(!pmap_valid_address(page))continue;
            /* Write-combined, device, posted and real-time attributes all carry VM_MEM_NOT_CACHEABLE; write-through does not. */
            if(!(pmap_cache_attributes(cpuPage(page))&VM_MEM_NOT_CACHEABLE))return false;
        }
    return true;
}
static void noteMaintenance(uint64_t began,size_t bytes)
{
    const uint64_t ticks=mach_absolute_time()-began;
    __atomic_fetch_add(&native_adreno_cache_stats[0],ticks,__ATOMIC_RELAXED);
    __atomic_fetch_add(&native_adreno_cache_stats[1],bytes,__ATOMIC_RELAXED);
    __atomic_fetch_add(&native_adreno_cache_stats[3],1,__ATOMIC_RELAXED);
    uint64_t longest=__atomic_load_n(&native_adreno_cache_stats[2],__ATOMIC_RELAXED);
    while(ticks>longest && !__atomic_compare_exchange_n(&native_adreno_cache_stats[2],&longest,ticks,true,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
}

IOReturn NativeAdrenoQueryCpu4K(NativeAdrenoCpuState *out)
{
    if(!out)return kIOReturnBadArgument;
    *out={};
    disable_preemption();
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(out->tcr));
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(out->ttbr0));
    __asm__ volatile("mrs %0, ttbr1_el1" : "=r"(out->ttbr1));
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(out->sctlr));
    out->kernel_page_bytes=page_size;
    out->kernel_map_page_bytes=vm_map_page_size(kernel_map);
    enable_preemption();
    /* The kernel's granule: 4 KiB (TG0 0, TG1 2) on iPadOS, 16 KiB (TG0 2, TG1 1) on macOS. The driver's own memory is 4 KiB-addressed
     * for the GPU either way; what depends on the CPU page goes through NativeAdrenoCpuPageBytes. */
    const unsigned tg0=(unsigned)((out->tcr>>14)&3),tg1=(unsigned)((out->tcr>>30)&3);
    const bool granule=out->kernel_page_bytes==4096?(tg0==0 && tg1==2):out->kernel_page_bytes==16384?(tg0==2 && tg1==1):false;
    bool native=out->kernel_page_bytes==page_size && out->kernel_map_page_bytes==page_size && granule &&
        (out->sctlr&1) && (out->ttbr1&UINT64_C(0x0000fffffffff000));
    return native?kIOReturnSuccess:kIOReturnUnsupported;
}
static IOReturn maintainOwnedPages(void *mapping,size_t bytes,NativeAdrenoCacheOperation op)
{
    /* Whole owned pages avoid IVAC corruption of a neighbour's dirty line.
     * No Apple coherent-I/O shortcut is used for these noncoherent DMA paths.
     * Pin this CPU while reading its CTR and issuing a run of cache operations: runs of up to 64 pages, each closed by a DSB on the
     * core that issued it, so preemption stays off for a bounded time (xnu-12377 panics past 6.25 ms; the 1.5 GiB pool took 41 ms). */
    if(!mapping || !bytes || (((uintptr_t)mapping|bytes)&4095) ||
        bytes>UINTPTR_MAX-(uintptr_t)mapping || op>NativeAdrenoInvalidate || op<NativeAdrenoClean)
        return kIOReturnBadArgument;
    uintptr_t address=(uintptr_t)mapping;
    const uintptr_t end=address+bytes;
    while(address<end) {
        disable_preemption();
        uint64_t ctr;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
        size_t line=(size_t)4<<((ctr>>16)&15);
        if(line>4096) {enable_preemption();return kIOReturnUnsupported;}
        const uintptr_t stop=end-address>64*4096?address+64*4096:end;
        __asm__ volatile("dsb sy":::"memory");
        for(;address<stop;address+=line) {
            if(op==NativeAdrenoClean)__asm__ volatile("dc cvac, %0"::"r"(address):"memory");
            else if(op==NativeAdrenoCleanInvalidate)__asm__ volatile("dc civac, %0"::"r"(address):"memory");
            else __asm__ volatile("dc ivac, %0"::"r"(address):"memory");
        }
        __asm__ volatile("dsb sy":::"memory");
        enable_preemption();
    }
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoMaintainOwnedPages(void *mapping,size_t bytes,NativeAdrenoCacheOperation op)
{
    const uint64_t began=mach_absolute_time();
    const IOReturn status=maintainOwnedPages(mapping,bytes,op);
    if(!status)noteMaintenance(began,bytes);
    return status;
}
IOReturn NativeAdrenoMaintainPhysicalPages(uint64_t physical,size_t bytes,NativeAdrenoCacheOperation op)
{
    if(!physical || !bytes || ((physical|bytes)&4095) || physical>UINT64_MAX-bytes || op>NativeAdrenoInvalidate || op<NativeAdrenoClean)
        return kIOReturnBadArgument;
    const uint64_t began=mach_absolute_time();
    /* One barrier pair per run of up to 64 pages instead of per page (an imported 3048x2032 surface is 5952 pages): preemption stays off
     * for a bounded run, and the closing DSB on the issuing core completes every operation of that run. */
    for(size_t offset=0;offset<bytes;) {
        disable_preemption();
        uint64_t ctr;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
        const size_t line=(size_t)4<<((ctr>>16)&15);
        if(line>4096) {enable_preemption();return kIOReturnUnsupported;}
        __asm__ volatile("dsb sy":::"memory");
        for(unsigned run=0;run<64 && offset<bytes;++run,offset+=4096) {
            /* XNU tracks every managed page, including adopted low DRAM outside [gPhysBase, gPhysBase+gPhysSize), via pmap_valid_address
             * and maps it in the physical aperture (phystokv). Unmanaged pages (firmware framebuffer, MMIO, excluded holes) have no
             * aperture alias and are uncached. */
            const uint64_t page=physical+offset;
            if(!pmap_valid_address(page))continue;
            const vm_offset_t alias=phystokv(page);
            if(!alias) {__asm__ volatile("dsb sy":::"memory");enable_preemption();return kIOReturnUnsupported;}
            for(uintptr_t address=alias,end=alias+4096;address<end;address+=line) {
                if(op==NativeAdrenoClean)__asm__ volatile("dc cvac, %0"::"r"(address):"memory");
                else if(op==NativeAdrenoCleanInvalidate)__asm__ volatile("dc civac, %0"::"r"(address):"memory");
                else __asm__ volatile("dc ivac, %0"::"r"(address):"memory");
            }
        }
        __asm__ volatile("dsb sy":::"memory");
        enable_preemption();
    }
    noteMaintenance(began,bytes);
    return kIOReturnSuccess;
}
/* A user BO's pages become Normal non-cacheable (write-combined) for every CPU mapping the pmap tracks: the kernel's own mapping and each
 * client view. The views did not get the cache mode their mapping asked for (int-070: Turnip's write-combine view left IB words in a CPU
 * cache line), but they do take the page's own attribute. That is the Linux msm model for its WC BOs: CPU writes reach DRAM, the GPU's
 * non-cacheable reads see them and CPU reads see GPU writes without per-submission maintenance. The physical aperture keeps its cacheable
 * block mapping on this kernel (no __ARM_PTE_PHYSMAP__); nothing writes through it, and the caller cleans and invalidates the pages first.
 * Before the pages go back to the VM they get the default attribute again. */
/* Check every 4 KiB page of every span before changing any cache attribute: accepts both the main DRAM window and adopted
 * outside low-RAM pages while rejecting reserved/excluded holes and unmanaged device memory. */
static bool managedCacheSpans(const NativeAdrenoPhysicalSpan *spans,size_t count,uint64_t *pages_out)
{
    if(!spans || !count)return false;
    uint64_t pages=0;
    for(size_t i=0;i<count;++i) {
        const NativeAdrenoPhysicalSpan &span=spans[i];
        if(!span.bytes || ((span.physical|span.bytes)&4095) || span.physical>UINT64_MAX-span.bytes)return false;
        for(uint64_t offset=0;offset<span.bytes;offset+=4096)
            if(!pmap_valid_address(span.physical+offset))return false;
        pages+=span.bytes/4096;
    }
    if(pages_out)*pages_out=pages;
    return true;
}
IOReturn NativeAdrenoSetPagesCacheMode(const NativeAdrenoPhysicalSpan *spans,size_t count,bool write_combined)
{
    uint64_t pages=0;
    if(!managedCacheSpans(spans,count,&pages))return kIOReturnBadArgument;
    /* Every kernel page the spans touch, once: on a 16 KiB kernel four 4 KiB pieces of a span share one attribute. The caller owns the whole
     * page (NativeAdrenoMemory allocates whole kernel pages). */
    ppnum_t last=0;
    bool any=false;
    for(size_t i=0;i<count;++i)
        for(uint64_t page=spans[i].physical&~(uint64_t)(page_size-1);page<spans[i].physical+spans[i].bytes;page+=page_size) {
            const ppnum_t pn=cpuPage(page);
            if(any && pn==last)continue;
            any=true;last=pn;
            pmap_set_cache_attributes(pn,write_combined?VM_WIMG_WCOMB:VM_WIMG_USE_DEFAULT);
        }
    if(write_combined)__atomic_fetch_add(&native_adreno_cache_stats[4],pages,__ATOMIC_RELAXED);
    else __atomic_fetch_sub(&native_adreno_cache_stats[4],pages,__ATOMIC_RELAXED);
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoReassertWriteCombined(const NativeAdrenoPhysicalSpan *spans,size_t count,uint32_t *reset)
{
    if(!reset || !managedCacheSpans(spans,count,nullptr))return kIOReturnBadArgument;
    const uint64_t began=mach_absolute_time();
    ppnum_t last=0;
    bool any=false;
    for(size_t i=0;i<count;++i) {
        const NativeAdrenoPhysicalSpan &span=spans[i];
        for(uint64_t page=span.physical&~(uint64_t)(page_size-1);page<span.physical+span.bytes;page+=page_size) {
            const ppnum_t pn=cpuPage(page);
            if(any && pn==last)continue;
            any=true;last=pn;
            /* From the default attribute the pmap also cleans and invalidates the page (pmap_sync_wimg), so lines a cacheable view
             * dirtied reach DRAM before the GPU reads it. */
            if((pmap_cache_attributes(pn)&VM_WIMG_MASK)!=VM_WIMG_WCOMB) {pmap_set_cache_attributes(pn,VM_WIMG_WCOMB);++*reset;}
        }
    }
    __atomic_fetch_add(&native_adreno_reassert_ticks,mach_absolute_time()-began,__ATOMIC_RELAXED);
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoRestoreDefaultCacheMode(const NativeAdrenoPhysicalSpan *spans,size_t count)
{
    if(!managedCacheSpans(spans,count,nullptr))return kIOReturnBadArgument;
    ppnum_t last=0;
    bool any=false;
    for(size_t i=0;i<count;++i)
        for(uint64_t page=spans[i].physical&~(uint64_t)(page_size-1);page<spans[i].physical+spans[i].bytes;page+=page_size) {
            const ppnum_t pn=cpuPage(page);
            if(any && pn==last)continue;
            any=true;last=pn;
            if((pmap_cache_attributes(pn)&VM_WIMG_MASK)!=VM_WIMG_USE_DEFAULT)
                pmap_set_cache_attributes(pn,VM_WIMG_USE_DEFAULT);
        }
    return kIOReturnSuccess;
}
