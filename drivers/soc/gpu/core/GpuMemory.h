/* SPDX-License-Identifier: MIT */
#ifndef GPU_MEMORY_H
#define GPU_MEMORY_H
#include <IOKit/IOTypes.h>
#include <stddef.h>
#include <stdint.h>
class IOBufferMemoryDescriptor;
class IOMemoryDescriptor;

enum : size_t {GpuPageSize=4096};                      /* the SMMU's 4 KiB granule */
/* The most one object holds: a page below the 4 GiB line no object crosses (GpuSpace::reserve). */
enum : uint64_t {GpuMemoryMaxBytes=0xFFFFF000};

struct GpuSpan {uint64_t offset,physical,bytes;};      /* a physically contiguous run of an object */

enum GpuCacheOperation {GpuCacheClean,GpuCacheCleanInvalidate,GpuCacheInvalidate};
/* The host kernel's CPU page size (4096 on 4K XNU, 16384 on 16K XNU). */
size_t GpuCpuPageBytes();
inline size_t GpuRoundCpuPage(size_t bytes)
{
    const size_t page=GpuCpuPageBytes();
    return (bytes+page-1)&~(page-1);
}
/* Whole 4 KiB-aligned pages of a kernel mapping, to the point of coherency. */
IOReturn GpuCacheMaintain(void *mapping,size_t bytes,GpuCacheOperation);
/* Whole 4 KiB-aligned physical spans through the kernel physical aperture. */
IOReturn GpuCacheMaintainPhysical(const GpuSpan *,size_t count,GpuCacheOperation);
/* Every CPU mapping of the spans' host pages becomes write-combined, or cacheable again. */
IOReturn GpuCacheSetWriteCombined(const GpuSpan *,size_t count,bool write_combined,bool spans_unique_cpu_pages=false);
/* Reasserts VM_WIMG_WCOMB on any host page in spans whose pmap attribute drifted back to default,
 * clean-invalidating only those drifted pages to flush stale cacheable lines. */
IOReturn GpuCacheReassertWriteCombined(const GpuSpan *,size_t count,uint32_t *reset,bool spans_unique_cpu_pages=false);
/* Restores VM_WIMG_USE_DEFAULT on any host page in spans not already at VM_WIMG_DEFAULT. */
IOReturn GpuCacheRestoreDefault(const GpuSpan *,size_t count,bool spans_unique_cpu_pages=false);
/* True when every managed page in spans carries a non-cacheable pmap attribute (WC/NC/device). */
bool GpuPagesUncached(const GpuSpan *,size_t count);
/* The kernel runs on a supported ARM64 page granule (4 KiB or 16 KiB). */
bool GpuCpuPagesFit();

enum class GpuPurge {Keep,Volatile,Empty};

/* Optional timing breakdown populated by GpuMemory::wire() when non-null (zero overhead when omitted). */
struct GpuWireTiming {
    uint64_t (*now)(void)=nullptr;
    uint64_t prepare_abs=0;
    uint64_t segments_abs=0;
};

/* Pages the GPU reaches: the driver's own (kernel mapped), a client's (a named entry, pageable while the GPU does not need it), or
 * somebody else's (a task's range, an IOSurface's memory). The physical runs exist while the pages are wired. */
class GpuMemory final {
    IOBufferMemoryDescriptor *buffer_=nullptr;         /* the driver's own */
    IOMemoryDescriptor *shared_=nullptr;               /* a client's or somebody else's */
    void *mapping_=nullptr;
    GpuSpan *spans_=nullptr;
    size_t bytes_=0,alloc_bytes_=0,first_=0,span_count_=0,span_capacity_=0;
    unsigned bits_=0;
    bool wired_=false,read_only_=false,write_combined_=false;
    bool pageable_wc_=false,wc_reasserted_=false,wc_cleaned_=false,spans_unique_cpu_pages_=false;
    IOReturn lookUp(IOMemoryDescriptor *,bool contiguous);
    void forgetSpans();
public:
    GpuMemory()=default;
    GpuMemory(const GpuMemory &)=delete;
    GpuMemory &operator=(const GpuMemory &)=delete;
    /* Zeroed pages below 2^bits with a kernel mapping, cleaned to the point of coherency. */
    IOReturn allocate(size_t bytes,unsigned bits,bool contiguous);
    IOReturn makeWriteCombined();
    /* A client's memory, not wired yet: it takes no page before wire(). */
    IOReturn create(size_t bytes,unsigned bits,bool cached);
    /* The very pages a task has at an address now. */
    IOReturn importTask(void *task,uint64_t address,size_t bytes,unsigned bits);
    /* Pages [offset, offset + bytes) of a descriptor; takes a reference. */
    IOReturn import(IOMemoryDescriptor *,size_t offset,size_t bytes,unsigned bits);
    IOReturn wire(GpuWireTiming *timing=nullptr);
    void unwire(bool restore_cache=true);
    /* The state the pages were in. Volatile and Empty need them unwired. */
    GpuPurge purge(GpuPurge);
    /* Once unwired: pages the owner emptied while they were wired were kept until now. */
    void settlePurge();
    void release();
    bool wired() const {return wired_;}
    bool readOnly() const {return read_only_;}         /* the owner's pages could only be wired for reading */
    size_t bytes() const {return bytes_;}
    size_t spanCount() const {return span_count_;}
    const GpuSpan *spans() const {return spans_;}
    void *mapping() const {return mapping_;}
    IOMemoryDescriptor *descriptor() const {return shared_;}
};
#endif
