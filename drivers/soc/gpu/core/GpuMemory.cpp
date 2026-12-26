/* SPDX-License-Identifier: MIT */
#include "GpuMemory.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <string.h>

/* The span lists come from the shared data range, where the buffers themselves are: the private one also holds RAM disk chunks and
 * can run out. */
#if !defined(ADRENO830_HOST_TEST) && !defined(MUYU_GPU_CORE_HOST_TEST)
#define NEW_SPANS(count) IONewDataShareable(GpuSpan,count)
#define DELETE_SPANS(spans,count) IODeleteDataShareable(spans,GpuSpan,count)
#else
#define NEW_SPANS(count) IONewData(GpuSpan,count)
#define DELETE_SPANS(spans,count) IODeleteData(spans,GpuSpan,count)
#endif

static bool sizeFits(size_t bytes,unsigned bits)
{
    return bytes && !(bytes%GpuPageSize) && bytes<=GpuMemoryMaxBytes && bits>=32 && bits<=48;
}

void GpuMemory::forgetSpans()
{
    if(spans_)DELETE_SPANS(spans_,span_capacity_);
    spans_=nullptr;span_count_=span_capacity_=0;
}

IOReturn GpuMemory::lookUp(IOMemoryDescriptor *descriptor,bool contiguous)
{
    const uint64_t limit=UINT64_C(1)<<bits_;
    const size_t max_spans=bytes_/GpuPageSize;
    const size_t cpu_page=GpuCpuPageBytes();
    size_t cap=max_spans;
    if(contiguous) {
        cap=1;
    } else if(cpu_page>GpuPageSize && !(cpu_page%GpuPageSize)) {
        /* On 16 KiB XNU, each host page is a physically contiguous 16 KiB span, so worst-case
         * span count is ceil(bytes_ / cpu_page) + 2 (head/tail sub-page offset), cutting kalloc
         * churn 4x per surface pin while still growing on demand if a sub-4K mock splits pages. */
        const size_t est=(bytes_+cpu_page-1)/cpu_page+2;
        if(est<cap)cap=est;
    }
    span_capacity_=cap;
    spans_=NEW_SPANS(span_capacity_);
    if(!spans_) {span_capacity_=0;return kIOReturnNoMemory;}
    for(size_t offset=0,bytes;offset<bytes_;offset+=bytes) {
        IOByteCount run=0;
        const uint64_t physical=descriptor->getPhysicalSegment(first_+offset,&run,kIOMemoryMapperNone);
        bytes=size_t(run<bytes_-offset?run:bytes_-offset)&~size_t(GpuPageSize-1);
        if(!physical || physical%GpuPageSize || !bytes || physical>limit-bytes) {forgetSpans();return kIOReturnUnsupported;}
        GpuSpan *last=span_count_?&spans_[span_count_-1]:nullptr;
        if(last && physical==last->physical+last->bytes)last->bytes+=bytes;
        else if(last && contiguous) {forgetSpans();return kIOReturnUnsupported;}
        else {
            if(span_count_==span_capacity_) {
                const size_t next_cap=span_capacity_*2<max_spans?span_capacity_*2:max_spans;
                GpuSpan *wider=NEW_SPANS(next_cap);
                if(!wider) {forgetSpans();return kIOReturnNoMemory;}
                memcpy(wider,spans_,span_count_*sizeof *spans_);
                DELETE_SPANS(spans_,span_capacity_);
                spans_=wider;span_capacity_=next_cap;
            }
            spans_[span_count_++]={offset,physical,bytes};
        }
    }
    return kIOReturnSuccess;
}

IOReturn GpuMemory::allocate(size_t bytes,unsigned bits,bool contiguous)
{
    if(bytes_)return kIOReturnBusy;
    if(!sizeFits(bytes,bits) || !GpuCpuPagesFit())return kIOReturnBadArgument;
    /* Allocate whole host CPU pages (16 KiB on TGran16=1 XNU) so makeWriteCombined() never
     * mutates the pmap cache attribute of an unrelated neighbor sharing the same host page. */
    const size_t cpu_page=GpuCpuPageBytes();
    const size_t whole=GpuRoundCpuPage(bytes);
    if(!whole || whole>GpuMemoryMaxBytes)return kIOReturnBadArgument;
    IOOptionBits options=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryMapperNone);
    if(contiguous)options|=kIOMemoryPhysicallyContiguous;
    const uint64_t base_mask=(UINT64_C(1)<<bits)-1;
    if(!contiguous) {
        /* Non-contiguous kernel buffers (e.g. SMMU page-table chunks) use ordinary kmem_alloc
         * pages via inTaskWithOptions() so fragmented XNU never stalls in kmem_alloc_contig /
         * vm_page_find_contiguous. lookUp() strictly enforces every span PA < 2^bits. */
        IOBufferMemoryDescriptor *fast=IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task,options,whole,cpu_page);
        if(fast) {
            buffer_=fast;bytes_=bytes;alloc_bytes_=whole;bits_=bits;spans_unique_cpu_pages_=true;
            IOReturn status=buffer_->prepare();
            if(!status) {
                wired_=true;
                mapping_=buffer_->getBytesNoCopy();
                if(mapping_ && !(uintptr_t(mapping_)%cpu_page)) {
                    status=lookUp(buffer_,false);
                    if(!status) {
                        memset(mapping_,0,alloc_bytes_);
                        status=GpuCacheMaintain(mapping_,alloc_bytes_,GpuCacheClean);
                        if(!status)return kIOReturnSuccess;
                        release();
                        return status;
                    }
                }
            }
            release();
        }
    }
    if(contiguous && whole>=size_t(0x200000)) {
        buffer_=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,options,whole,
            base_mask&~uint64_t(0x1fffff));
    }
    if(!buffer_) {
        buffer_=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,options,whole,
            base_mask&~uint64_t(cpu_page-1));
    }
    if(!buffer_)return kIOReturnNoMemory;
    bytes_=bytes;alloc_bytes_=whole;bits_=bits;spans_unique_cpu_pages_=true;
    IOReturn status=buffer_->prepare();
    if(status) {release();return status;}
    wired_=true;
    mapping_=buffer_->getBytesNoCopy();
    if(!mapping_ || uintptr_t(mapping_)%cpu_page) {release();return kIOReturnUnsupported;}
    status=lookUp(buffer_,contiguous);
    if(!status) {
        memset(mapping_,0,alloc_bytes_);
        status=GpuCacheMaintain(mapping_,alloc_bytes_,GpuCacheClean);
    }
    if(status)release();
    return status;
}

IOReturn GpuMemory::makeWriteCombined()
{
    if(!buffer_ || !wired_ || write_combined_)return kIOReturnNotReady;
    IOReturn status=GpuCacheMaintain(mapping_,alloc_bytes_?alloc_bytes_:bytes_,GpuCacheCleanInvalidate);
    if(!status)status=GpuCacheSetWriteCombined(spans_,span_count_,true,spans_unique_cpu_pages_);
    if(!status)write_combined_=true;
    return status;
}

IOReturn GpuMemory::create(size_t bytes,unsigned bits,bool cached)
{
    if(bytes_)return kIOReturnBusy;
    if(!sizeFits(bytes,bits) || !GpuCpuPagesFit())return kIOReturnBadArgument;
    const size_t cpu_page=GpuCpuPageBytes();
    if(bytes%cpu_page)return kIOReturnBadArgument;
    const IOOptionBits options=IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryMapperNone)|kIOMemoryPageable|kIOMemoryPurgeable|
        (cached?0:kIOMapWriteCombineCache);
    shared_=IOBufferMemoryDescriptor::inTaskWithOptions(nullptr,options,bytes,cpu_page);
    if(!shared_)return kIOReturnNoMemory;
    bytes_=bytes;alloc_bytes_=bytes;bits_=bits;pageable_wc_=!cached;spans_unique_cpu_pages_=true;
    return kIOReturnSuccess;
}

IOReturn GpuMemory::importTask(void *task,uint64_t address,size_t bytes,unsigned bits)
{
    if(bytes_)return kIOReturnBusy;
    if(!task || !address || address%GpuPageSize || !sizeFits(bytes,bits) || address>UINT64_MAX-bytes)return kIOReturnBadArgument;
    /* Memory the owner may only read (a mapped file, constant data) cannot be wired for writing. */
    static constexpr IODirection directions[]={kIODirectionInOut,kIODirectionOut};
    IOReturn status=kIOReturnNoMemory;
    for(const IODirection direction:directions) {
        /* Persistent: the descriptor holds the memory object itself, so the owner may unmap or replace the range. */
        IOMemoryDescriptor *pages=IOMemoryDescriptor::withAddressRange(address,bytes,
            IOOptionBits(direction)|IOOptionBits(kIOMemoryMapperNone)|kIOMemoryPersistent,static_cast<task_t>(task));
        if(!pages)continue;
        status=import(pages,0,bytes,bits);
        pages->release();
        if(!status)status=wire();
        if(!status) {read_only_=read_only_ || direction==kIODirectionOut;return kIOReturnSuccess;}
        release();
    }
    return status;
}

IOReturn GpuMemory::import(IOMemoryDescriptor *descriptor,size_t offset,size_t bytes,unsigned bits)
{
    if(bytes_)return kIOReturnBusy;
    if(!descriptor || offset%GpuPageSize || !sizeFits(bytes,bits) || offset>descriptor->getLength() ||
        bytes>descriptor->getLength()-offset)return kIOReturnBadArgument;
    descriptor->retain();
    shared_=descriptor;first_=offset;bytes_=bytes;alloc_bytes_=bytes;bits_=bits;
    return kIOReturnSuccess;
}

IOReturn GpuMemory::wire(GpuWireTiming *timing)
{
    if(!shared_ || wired_)return kIOReturnNotReady;
    const auto now=(timing && timing->now)?timing->now:nullptr;
    const uint64_t t0=now?now():0ull;
    /* Direction None is the descriptor's own. Memory another holder prepared for reading only refuses a prepare that may write. */
    IOReturn status=read_only_?kIOReturnNotWritable:shared_->prepare(kIODirectionNone);
    if(status && shared_->prepare(kIODirectionOut)==kIOReturnSuccess) {read_only_=true;status=kIOReturnSuccess;}
    const uint64_t t1=now?now():0ull;
    if(timing)timing->prepare_abs=t1-t0;
    if(status)return status;
    status=lookUp(shared_,false);
    const uint64_t t2=now?now():0ull;
    if(timing)timing->segments_abs=t2-t1;
    if(status) {shared_->complete(kIODirectionNone);return status;}
    if(pageable_wc_) {
        /* Guard against XNU leaving stale zero-fill cache lines or default pmap attributes
         * on newly wired write-combined pageable BOs (16 KiB host pages). GpuCacheReassertWriteCombined
         * runs O(N) for whole-CPU-page GpuBoNew allocations and clean-invalidates ONLY pages whose
         * pmap attribute was not already VM_WIMG_WCOMB, avoiding redundant full-buffer DC CIVAC sweeps. */
        uint32_t reset=0;
        (void)GpuCacheReassertWriteCombined(spans_,span_count_,&reset,spans_unique_cpu_pages_);
        if(reset) {
            wc_reasserted_=true;
            wc_cleaned_=true;
        }
    }
    wired_=true;
    return kIOReturnSuccess;
}

void GpuMemory::unwire(bool restore_cache)
{
    if(!wired_)return;
    wired_=false;
    if(restore_cache && wc_reasserted_ && spans_ && span_count_) {
        (void)GpuCacheRestoreDefault(spans_,span_count_,spans_unique_cpu_pages_);
        wc_reasserted_=false;
    } else if(!restore_cache) {
        wc_reasserted_=false;
    }
    forgetSpans();
    if(shared_)shared_->complete(kIODirectionNone);
    else buffer_->complete(kIODirectionNone);
}

GpuPurge GpuMemory::purge(GpuPurge state)
{
    IOOptionBits before=kIOMemoryPurgeableNonVolatile;
    shared_->setPurgeable(state==GpuPurge::Keep?kIOMemoryPurgeableNonVolatile:state==GpuPurge::Volatile?kIOMemoryPurgeableVolatile:
        kIOMemoryPurgeableEmpty,&before);
    return before==kIOMemoryPurgeableEmpty?GpuPurge::Empty:before==kIOMemoryPurgeableVolatile?GpuPurge::Volatile:GpuPurge::Keep;
}

void GpuMemory::settlePurge()
{
    IOOptionBits state=0;
    if(shared_->setPurgeable(kIOMemoryPurgeableKeepCurrent,&state)==kIOReturnSuccess && state==kIOMemoryPurgeableEmpty)
        shared_->setPurgeable(kIOMemoryPurgeableEmpty,&state);
}

void GpuMemory::release()
{
    if(write_combined_ && spans_ && span_count_)GpuCacheSetWriteCombined(spans_,span_count_,false,spans_unique_cpu_pages_);
    unwire();
    if(buffer_)buffer_->release();
    if(shared_)shared_->release();
    buffer_=nullptr;shared_=nullptr;mapping_=nullptr;
    bytes_=alloc_bytes_=first_=0;bits_=0;
    read_only_=write_combined_=pageable_wc_=wc_reasserted_=wc_cleaned_=spans_unique_cpu_pages_=false;
}
