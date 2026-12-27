// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z53 ASan/UBSan host unit tests for Metal UMD correctness & self-regression fixes:
//   - C2:  useHeap: marks heap memory written in HazardTracker (restores intra-CB RAW/WAW barriers)
//   - C14: Retirement::run() waits for _pushed >= next before _timeline.wait(next) (zero 25 us spin on idle)
//   - C16: ComputeEncoder memoryBarrierWithScope:/Resources: includes UnitCommand (indirect dispatch read)
//   - B1:  SP_FS_PREFETCH CPU-cached Heap / shadow mirror + single-lock copyDescriptors + _directTexSampDirty
//   - B2:  RenderPassMerge rejects disjoint-corner onlyLoads (>1.25x area), Memoryless DontCare, RT barrier
//   - B3:  Private BOs stay GpuBoNoCpu (no Shared WC downgrade / 2 MiB memset), boCache drains on pressure
//   - B9:  2D-Array glyph atlas & mipmapped BGRA8/RG8 keep _hostTransfer + R8Unorm <-> R8Unorm_sRGB twin
//   - C22: build-macos.py Release flags + Pipeline.mm BGRA8 coded-texture async prewarm
#define TURNIP_METAL_HOST_TRANSFER_HOST_TEST 1
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../driver/Hazards.h"
#include "../driver/RenderPassMerge.h"
#include "../driver/Retirement.h"
#include "../driver/Texture.mm"

namespace {

std::string readFile(const std::string &path) {
    std::ifstream in(path);
    assert(in.good());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void testB2RenderPassMerge() {
    using namespace renderpass;
    int texColor = 1, texMemless = 2;
    const auto noRead = [](const void *) { return false; };
    const auto noHazard = [] { return false; };

    auto makePartial = [&](Rect r) {
        MergePassInfo p;
        p.width = 3200;
        p.height = 2136;
        p.layers = 1;
        p.samples = 1;
        p.colors = 1;
        p.onlyLoads = true;
        p.drawn = r;
        p.color[0] = {.texture = &texColor, .load = LoadOp::Load, .store = StoreOp::Store};
        return p;
    };

    // Disjoint corners on 3200x2136 (menu bar clock + Dock) MUST be rejected to preserve Mesa 0008 tile-skip!
    {
        auto p1 = makePartial({0, 0, 100, 100});
        auto p2 = makePartial({3100, 2036, 100, 100});
        assert(!canMergePasses(p1, p2, noRead, noHazard));
    }

    // Exact 1.25x boundary: a1 = 100x100 (10k), a2 = 100x100 (10k), a1+a2 = 20k, 1.25*(a1+a2) = 25k.
    // Union = 250x100 = 25k -> allowed (u * 4 == (a1+a2) * 5).
    {
        auto p1 = makePartial({0, 0, 100, 100});
        auto p2 = makePartial({150, 0, 100, 100});
        assert(canMergePasses(p1, p2, noRead, noHazard));
    }
    // Just over 1.25x: union = 251x100 = 25.1k > 25k -> rejected!
    {
        auto p1 = makePartial({0, 0, 100, 100});
        auto p2 = makePartial({151, 0, 100, 100});
        assert(!canMergePasses(p1, p2, noRead, noHazard));
    }

    // Adjacent/overlapping dirty rects (union <= a1+a2) -> allowed!
    {
        auto p1 = makePartial({100, 100, 200, 200});
        auto p2 = makePartial({250, 100, 200, 200});
        assert(canMergePasses(p1, p2, noRead, noHazard));
    }

    // Full-screen Clear pass (onlyLoads == false) + partial Load pass -> still allowed!
    {
        auto p1 = makePartial({0, 0, 100, 100});
        p1.onlyLoads = false;
        p1.color[0].load = LoadOp::Clear;
        auto p2 = makePartial({3100, 2036, 100, 100});
        assert(canMergePasses(p1, p2, noRead, noHazard));
    }

    // Memoryless + LoadOp::DontCare MUST be rejected (prevents skipping leaveOutUnused zero-clear).
    {
        auto p1 = makePartial({0, 0, 200, 200});
        auto p2 = makePartial({0, 0, 200, 200});
        p1.colors = p2.colors = 2;
        p1.color[1] = {.texture = &texMemless, .load = LoadOp::DontCare, .store = StoreOp::DontCare, .memoryless = true};
        p2.color[1] = {.texture = &texMemless, .load = LoadOp::DontCare, .store = StoreOp::DontCare, .memoryless = true};
        assert(!canMergePasses(p1, p2, noRead, noHazard));

        // Non-memoryless DontCare -> DontCare still allowed.
        p1.color[1].memoryless = p2.color[1].memoryless = false;
        assert(canMergePasses(p1, p2, noRead, noHazard));
    }

    // MTLBarrierScopeRenderTargets on P1 or P2 MUST reject merge (prevents dragging adjacent GMEM pass to SYSMEM).
    {
        auto p1 = makePartial({0, 0, 200, 200});
        auto p2 = makePartial({0, 0, 200, 200});
        p1.hasRenderTargetBarrier = true;
        assert(!canMergePasses(p1, p2, noRead, noHazard));

        p1.hasRenderTargetBarrier = false;
        p2.hasRenderTargetBarrier = true;
        assert(!canMergePasses(p1, p2, noRead, noHazard));
    }
}

void testC2AndC16Hazards() {
    struct FakeMem {
        bool _tracked = true;
        std::atomic<uint64_t> _place{0};
    };

    // C2: useHeap: marks heap memory written in ComputeEncoder / RenderEncoder -> intra-CB RAW & WAW barriers emitted.
    {
        HazardTracker<FakeMem> h;
        FakeMem heapMem;
        h.beginEncoder();
        h.access(&heapMem, bit(UnitCompute), bit(UnitCompute));  // useHeap: with written:true
        assert(h.take().empty());

        // Subsequent render encoder reads the same heap -> MUST emit UnitCompute -> UnitFragment barrier!
        h.beginEncoder();
        h.access(&heapMem, bit(UnitFragment), 0);
        Barrier b = h.take();
        assert((b.waits[UnitCompute] & bit(UnitFragment)) != 0);

        // Subsequent render useHeap: writes the same heap -> subsequent compute read MUST emit barrier!
        h.beginEncoder();
        h.access(&heapMem, bit(UnitFragment), bit(UnitFragment));
        (void)h.take();

        h.beginEncoder();
        h.access(&heapMem, bit(UnitCompute), 0);
        Barrier b2 = h.take();
        assert((b2.waits[UnitFragment] & bit(UnitCompute)) != 0);
    }

    // C16: ComputeEncoder memoryBarrierWithScope:(Buffers) / memoryBarrierWithResources: waits for UnitCommand too.
    {
        HazardTracker<FakeMem> h;
        h.beginEncoder();
        h.beginScope();
        h.wait(bit(UnitCompute), bit(UnitCommand) | bit(UnitCompute));
        Barrier b = h.take();
        assert((b.waits[UnitCompute] & bit(UnitCommand)) != 0);
        assert((b.waits[UnitCompute] & bit(UnitCompute)) != 0);
    }
}

struct TrackingTimeline {
    struct Shared {
        std::mutex m;
        std::condition_variable cv;
        uint64_t completed = 0;
        bool lost = false;
        std::vector<uint64_t> waited;
    };
    Shared *shared;

    uint64_t completed() const {
        std::lock_guard lock(shared->m);
        return shared->completed;
    }
    bool lost() const {
        std::lock_guard lock(shared->m);
        return shared->lost;
    }
    void wait(uint64_t value) const {
        std::unique_lock lock(shared->m);
        shared->waited.push_back(value);
        shared->cv.wait(lock, [&] { return shared->completed >= value || shared->lost; });
    }
};

struct CountingWork {
    uint64_t value = 0;
    std::atomic<int> *doneCount = nullptr;
    void finish(const TrackingTimeline &) {
        if (doneCount) doneCount->fetch_add(1);
    }
};

void testC14RetirementNoIdleSpin() {
    TrackingTimeline::Shared shared;
    TrackingTimeline timeline{&shared};
    Retirement<TrackingTimeline, CountingWork> retirement(timeline);
    std::atomic<int> doneCount{0};

    std::thread worker([&] { retirement.run(); });

    // Before ANY push: run() MUST sleep on _changed and NEVER call _timeline.wait(1)!
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    {
        std::lock_guard lock(shared.m);
        assert(shared.waited.empty());
    }

    // Push CB 1 and complete it.
    retirement.push({CountingWork{.value = 1, .doneCount = &doneCount}});
    {
        std::lock_guard lock(shared.m);
        shared.completed = 1;
        shared.cv.notify_all();
    }
    while (doneCount.load() < 1) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    // After CB 1 retires, run() MUST NOT call _timeline.wait(2) before CB 2 is pushed!
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    {
        std::lock_guard lock(shared.m);
        assert(shared.waited.size() == 1 && shared.waited[0] == 1);
    }

    // Push CB 2 and complete it.
    retirement.push({CountingWork{.value = 2, .doneCount = &doneCount}});
    {
        std::lock_guard lock(shared.m);
        shared.completed = 2;
        shared.cv.notify_all();
    }
    while (doneCount.load() < 2) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    // Stop cleanly without ever waiting for unsubmitted CB 3 (and without submitNothing() — erhai e85e2deb).
    retirement.stop();
    worker.join();
    {
        std::lock_guard lock(shared.m);
        assert(shared.waited.size() == 2 && shared.waited[0] == 1 && shared.waited[1] == 2);
    }

    // Idle queue stops cleanly with zero timeline waits and zero synthetic submissions.
    {
        TrackingTimeline::Shared idleShared;
        TrackingTimeline idleTimeline{&idleShared};
        Retirement<TrackingTimeline, CountingWork> idleRetirement(idleTimeline);
        std::thread idleWorker([&] { idleRetirement.run(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        idleRetirement.stop();
        idleWorker.join();
        std::lock_guard lock(idleShared.m);
        assert(idleShared.waited.empty() && idleShared.completed == 0);
    }
}

void testB9HostTransfer() {
    constexpr VkFormatFeatureFlags2 kHost = VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;
    // 2D-Array glyph atlas (BGRA8, RG8, R8) and mipmapped UI texture (BGRA8, RG8) keep _hostTransfer ON!
    for (VkFormat fmt : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8_UNORM}) {
        assert(turnip_texture_policy::shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 16, 1, 1, kHost));
        assert(turnip_texture_policy::shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 8, 1, 1, 1, kHost));
        // RenderTarget & Private stay OFF.
        assert(!turnip_texture_policy::shouldEnableHostTransfer(fmt, true, false, false, true, true, false, 1, 16, 1, 1, kHost));
        assert(!turnip_texture_policy::shouldEnableHostTransfer(fmt, true, false, false, false, false, false, 1, 16, 1, 1, kHost));
    }
}

void testSourceInvariants() {
    // B1: device.cc initializes d->limits BEFORE makeHeap(d); heap.cc uses cached/shadow + copyDescriptors; RenderEncoder uses _directTexSampDirty.
    const std::string deviceCc = readFile("userland/metal/backend/device.cc");
    assert(deviceCc.find("d->limits =") < deviceCc.find("makeHeap(d)"));
    assert(deviceCc.find("static const mach_timebase_info_data_t host") != std::string::npos);

    const std::string heapCc = readFile("userland/metal/backend/heap.cc");
    assert(heapCc.find("d->limits.cachedMemory") != std::string::npos);
    assert(heapCc.find("copyDescriptors(") != std::string::npos);

    const std::string drawsMm = readFile("userland/metal/driver/Draws.mm");
    assert(drawsMm.find("_directTexSampDirty") != std::string::npos);
    assert(drawsMm.find("adreno::copyDescriptors(") != std::string::npos);
    assert(drawsMm.find("hasRenderTargetBarrier = true") != std::string::npos);

    const std::string renderEnc = readFile("userland/metal/driver/RenderEncoder.mm");
    assert(renderEnc.find("MTLResourceUsageRead | MTLResourceUsageWrite") != std::string::npos);

    const std::string computeEnc = readFile("userland/metal/driver/ComputeEncoder.mm");
    assert(computeEnc.find("written:true") != std::string::npos);
    assert(computeEnc.find("bit(UnitCommand)") != std::string::npos);

    const std::string dispatchesMm = readFile("userland/metal/driver/Dispatches.mm");
    assert(dispatchesMm.find("pipelineForThreadgroup:") != std::string::npos);

    // B3-UMD: memory.cc never downgrades Storage::Private to Storage::Shared; Device.mm drains boCache on pressure.
    const std::string memoryCc = readFile("userland/metal/backend/memory.cc");
    assert(memoryCc.find("storage == Storage::Private ? Storage::Shared") == std::string::npos);
    const std::string deviceMm = readFile("userland/metal/driver/Device.mm");
    assert(deviceMm.find("adreno::drainBoCache(") != std::string::npos);

    // B9: Formats.mm twin() restores R8Unorm <-> R8Unorm_sRGB.
    const std::string formatsMm = readFile("userland/metal/driver/Formats.mm");
    assert(formatsMm.find("case MTLPixelFormatR8Unorm:") != std::string::npos);
    assert(formatsMm.find("case MTLPixelFormatR8Unorm_sRGB:") != std::string::npos);

    // C22 & Prewarm: Release flags in build-macos.py & BGRA8 prewarm in Pipeline.mm.
    const std::string buildPy = readFile("userland/metal/build-macos.py");
    assert(buildPy.find("'CMAKE_BUILD_TYPE': 'Release'") != std::string::npos);
    assert(buildPy.find("'-DNS_BLOCK_ASSERTIONS=1'") != std::string::npos);
    assert(buildPy.find("'-fno-rtti'") != std::string::npos);

    const std::string pipelineMm = readFile("userland/metal/driver/Pipeline.mm");
    assert(pipelineMm.find("MTLPixelFormatBGRA8Unorm") != std::string::npos);
    assert(pipelineMm.find("pipelineForThreadgroup:") != std::string::npos);

    // Capabilities: maxLineWidth=127.5 & supportsShaderBarycentricCoordinates=YES.
    const std::string capsMm = readFile("userland/metal/driver/Capabilities.mm");
    assert(capsMm.find(".maxLineWidth = 127.5") != std::string::npos);
    assert(capsMm.find("supportsShaderBarycentricCoordinates { return YES; }") != std::string::npos);
}

void testZ59Fixes() {
    // PR #810: writable IOSurface drawable with Unknown usage reports Read | RenderTarget | Write.
    assert(turnip_texture_policy::reportsWritableDrawableUsage(true, false, false, false, true, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(false, false, false, false, true, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, true, false, false, true, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, false, true, false, true, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, false, false, true, true, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, false, false, false, false, true, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, false, false, false, true, false, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(!turnip_texture_policy::reportsWritableDrawableUsage(true, false, false, false, true, true, VK_IMAGE_USAGE_SAMPLED_BIT));

    // e85e2deb: submitNothing() removed from Retirement.h and Submissions.mm.
    const std::string retH = readFile("userland/metal/driver/Retirement.h");
    assert(retH.find("submitNothing") == std::string::npos);
    const std::string subMm = readFile("userland/metal/driver/Submissions.mm");
    assert(subMm.find("submitNothing") == std::string::npos);
    // Preserve MUYU multi-segment doneValue UAF fix in Submissions.mm.
    assert(subMm.find("const uint64_t doneValue = value ? value : (one.first && state.submitted >= one.first ? state.submitted : 0);") != std::string::npos);

    // PR #810 source check in Texture.mm + preserve stackViews.
    const std::string texMm = readFile("userland/metal/driver/Texture.mm");
    assert(texMm.find("reportsWritableDrawableUsage(") != std::string::npos);
    assert(texMm.find("VkImageView stackViews[16];") != std::string::npos);

    // PR #794 & #784 source checks in compiler/builtins.cpp.
    const std::string builtinsCpp = readFile("userland/metal/compiler/builtins.cpp");
    assert(builtinsCpp.find("case 0: return SCOPE_INVOCATION;") != std::string::npos);
    assert(builtinsCpp.find("case 3: return SCOPE_DEVICE;") != std::string::npos);
    assert(builtinsCpp.find("memory_scope = !modes ? SCOPE_NONE : memoryScope(scope)") != std::string::npos);
    assert(builtinsCpp.find("memory_scope = memoryScope(c.immediate(2))") != std::string::npos);
    assert(builtinsCpp.find("nir_copysign(b, like(b, x, 1), x)") != std::string::npos);

    // P1-3: Mesa 0030 patch + MIT license + series entry; 0024/0025/0028/0029 preserved.
    const std::string series = readFile("userland/metal/mesa/series");
    assert(series.find("0024-ir3-round-default-rne.patch") != std::string::npos);
    assert(series.find("0025-tu-a735-gmem-tile-budget.patch") != std::string::npos);
    assert(series.find("0028-tu-lazy-patchpoints-ctx.patch") != std::string::npos);
    assert(series.find("0029-tu-lazy-patchpoints-dyn-rendering.patch") != std::string::npos);
    assert(series.find("0030-ir3-mark-loop-fmad-divergent.patch") != std::string::npos);
    const std::string lic30 = readFile("userland/metal/mesa/0030-ir3-mark-loop-fmad-divergent.patch.license");
    assert(lic30.find("SPDX-License-Identifier: MIT") != std::string::npos);

    // PR #809: NativeAdrenoRing::attached() acquire load + outer flush guardrail preserved.
    const std::string ringH = readFile("drivers/soc/gpu/drivers/Adreno740/NativeAdrenoRing.h");
    assert(ringH.find("bool attached() const {return __atomic_load_n(&attached_,__ATOMIC_ACQUIRE);}") != std::string::npos);
    const std::string ringCpp = readFile("drivers/soc/gpu/drivers/Adreno740/NativeAdrenoRing.cpp");
    assert(ringCpp.find("if(n)n=packet(words,n,RingFenceOpcode,&flush,1);") != std::string::npos);
    assert(ringCpp.find("if(n)n=packet(words,n,RingFenceOpcode,&invalidate7,1);") != std::string::npos);
    assert(ringCpp.find("if(n)n=packet(words,n,RingWaitForIdle,nullptr,0);") != std::string::npos);
}

}  // namespace

int main() {
    testB2RenderPassMerge();
    testC2AndC16Hazards();
    testC14RetirementNoIdleSpin();
    testB9HostTransfer();
    testSourceInvariants();
    testZ59Fixes();
    std::printf("PASS: test_metal_umd_fixes (B1, B2, B3-UMD, B9, C2, C14, C16, C22, Prewarm, Z59)\n");
    return 0;
}
