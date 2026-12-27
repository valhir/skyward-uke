// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z47 ASan/UBSan host unit tests for UMD app-UBWC 4.0 layout bounds (Device.mm / Texture.mm / SurfacePixels.h)
// and Plugin.mm non-persistent cfprefsd policy invariants.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "SurfacePixels.h"

namespace {

struct UbwcAllocPlan {
    bool ok = false;
    uint64_t flagsRow = 0;
    uint64_t flagsBytes = 0;
    uint64_t row = 0;
    uint64_t tilesBytes = 0;
    uint64_t allocSize = 0;
};

// Mirrors Device.mm copyIOSurfaceSharedTextureProperties: UBWC 4.0 allocation validation.
UbwcAllocPlan planAppUbwc(uint64_t width, uint64_t height, uint32_t sampleCount, uint32_t blockBytes, bool renderTargetOnly) {
    UbwcAllocPlan out{};
    if (!renderTargetOnly || sampleCount != 1 || blockBytes != 4) return out;
    if (width < 64 || width > 8192 || height < 16 || height > 8192) return out;
    const uint64_t flagsRow = surfaceAlign(surfaceAlign(width, 16) / 16, 64);
    const uint64_t flagsBytes = surfaceAlign(flagsRow * surfaceAlign(surfaceAlign(height, 4) / 4, 16), 4096);
    const uint64_t row = surfaceAlign(width * 4, 256);
    const uint64_t tilesBytes = surfaceAlign(row * surfaceAlign(height, 16), 4096);
    const uint64_t allocSize = flagsBytes + tilesBytes;
    if (row > 0xffff || flagsRow > 0xffff || flagsBytes == 0 || tilesBytes == 0) return out;
    const SurfacePixels check = surfacePixels({
        .offset = 0,
        .width = width,
        .height = height,
        .bytesPerRow = row,
        .bytesPerElement = 4,
        .elementPixels = 1,
        .compressionType = SurfaceCompressionAgx,
        .planes = 1,
        .surfaceBytes = allocSize,
    });
    if (check.flagsBytesPerRow != flagsRow || check.flagsBytes != flagsBytes ||
        check.bytesPerRow != row || check.offset != flagsBytes)
        return out;
    out.ok = true;
    out.flagsRow = flagsRow;
    out.flagsBytes = flagsBytes;
    out.row = row;
    out.tilesBytes = tilesBytes;
    out.allocSize = allocSize;
    return out;
}

// Mirrors Texture.mm initWithSurface: compressed IOSurface validation.
bool validateCompressedSurface(uint64_t width, uint64_t height, const SurfacePixels &pixels, uint64_t allocSize) {
    if (pixels.flagsBytesPerRow == 0) return false;
    if (pixels.flagsBytes == 0 || pixels.offset < pixels.flagsBytes) return false;
    const uint64_t ubwcMetaOffset = pixels.offset - pixels.flagsBytes;
    const uint64_t ubwcTilesBytes = surfaceAlign(pixels.bytesPerRow * surfaceAlign(height, 16), 4096);
    return width >= 64 && height > 0 && width <= 8192 && height <= 8192 &&
           pixels.bytesPerRow <= 0xffff && pixels.flagsBytesPerRow <= 0xffff &&
           (pixels.bytesPerRow % 256) == 0 && (pixels.flagsBytesPerRow % 64) == 0 &&
           (ubwcMetaOffset % 4096) == 0 && (pixels.offset % 4096) == 0 &&
           pixels.offset <= allocSize && ubwcTilesBytes <= allocSize - pixels.offset;
}

void testUbwcLayoutParityAndBounds() {
    // 1. Full panel 3200x2136 (WindowServer & fullscreen app scanout) exact DPU 10.0.1 parity.
    {
        const auto p = planAppUbwc(3200, 2136, 1, 4, true);
        assert(p.ok);
        assert(p.flagsRow == 256 && p.flagsBytes == 0x22000);
        assert(p.row == 12800 && p.tilesBytes == 0x1a2c000);
        assert(p.allocSize == 0x1a4e000);
        const SurfacePixels sp = surfacePixels({0, 3200, 2136, p.row, 4, 1, SurfaceCompressionAgx, 1, p.allocSize});
        assert(validateCompressedSurface(3200, 2136, sp, p.allocSize));
    }

    // 2. Safari WebKit.GPU retina viewport 2648x1776 (odd non-64-aligned width).
    {
        const auto p = planAppUbwc(2648, 1776, 1, 4, true);
        assert(p.ok);
        assert(p.flagsRow == 192 && p.flagsBytes == 0x15000);
        assert(p.row == 10752 && (p.row % 256) == 0);
        assert(p.tilesBytes == 19095552 && (p.tilesBytes % 4096) == 0);
        const SurfacePixels sp = surfacePixels({0, 2648, 1776, p.row, 4, 1, SurfaceCompressionAgx, 1, p.allocSize});
        assert(sp.offset == p.flagsBytes && sp.bytesPerRow == p.row && sp.flagsBytesPerRow == p.flagsRow);
        assert(validateCompressedSurface(2648, 1776, sp, p.allocSize));
    }

    // 3. Odd dimensions above macrotile floor (e.g. 65x17, 1365x769) produce valid aligned UBWC4 layouts.
    for (const auto [w, h] : std::initializer_list<std::pair<uint64_t, uint64_t>>{{64, 16}, {65, 17}, {1365, 769}, {8192, 8192}}) {
        const auto p = planAppUbwc(w, h, 1, 4, true);
        assert(p.ok);
        assert((p.row % 256) == 0 && p.row <= 0xffff);
        assert((p.flagsRow % 64) == 0 && p.flagsRow <= 0xffff);
        assert((p.flagsBytes % 4096) == 0 && (p.tilesBytes % 4096) == 0);
        const SurfacePixels sp = surfacePixels({0, w, h, p.row, 4, 1, SurfaceCompressionAgx, 1, p.allocSize});
        assert(validateCompressedSurface(w, h, sp, p.allocSize));
    }

    // 4. Degenerate / out-of-bounds / MSAA / non-RenderTarget-only MUST fall back to linear (ok == false).
    assert(!planAppUbwc(63, 64, 1, 4, true).ok);       // width < 64
    assert(!planAppUbwc(64, 0, 1, 4, true).ok);        // height == 0
    assert(!planAppUbwc(64, 15, 1, 4, true).ok);       // height < 16
    assert(!planAppUbwc(8193, 64, 1, 4, true).ok);     // width > 8192
    assert(!planAppUbwc(64, 8193, 1, 4, true).ok);     // height > 8192
    assert(!planAppUbwc(1024, 1024, 4, 4, true).ok);   // MSAA sampleCount != 1
    assert(!planAppUbwc(1024, 1024, 1, 8, true).ok);   // RGBA16F (8 Bpp)
    assert(!planAppUbwc(1024, 1024, 1, 4, false).ok);  // not framebufferOnly

    // 5. Texture.mm compressed surface guard catches zero-height degenerate SurfacePixels and under-allocated surfaces.
    const SurfacePixels zeroH = surfacePixels({0, 64, 0, 256, 4, 1, SurfaceCompressionAgx, 1, 4096});
    assert(!validateCompressedSurface(64, 0, zeroH, 4096));
    const SurfacePixels trunc = surfacePixels({0, 3200, 2136, 12800, 4, 1, SurfaceCompressionAgx, 1, 0x100000});
    assert(trunc.flagsBytesPerRow == 0);
    assert(!validateCompressedSurface(3200, 2136, trunc, 0x100000));
}

void testPluginSourceNoPersistentPoison() {
    std::ifstream f("userland/metal/driver/Plugin.mm");
    assert(f.good());
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string src = ss.str();
    // Default path must use volatile NSArgumentDomain, NEVER persist kCFBooleanFalse to cfprefsd.
    assert(src.find("kCFBooleanFalse") == std::string::npos);
    assert(src.find("NSArgumentDomain") != std::string::npos);
    assert(src.find("setVolatileDomain:") != std::string::npos);
    // Opt-in TURNIP_METAL_APP_UBWC=1 path must clear legacy persisted keys and synchronize.
    assert(src.find("CFPreferencesAppSynchronize") != std::string::npos);
    assert(src.find("kCFPreferencesCurrentHost") != std::string::npos);
}

}  // namespace

int main() {
    testUbwcLayoutParityAndBounds();
    testPluginSourceNoPersistentPoison();
    std::printf("PASS: test_metal_app_ubwc_layout (UBWC4 bounds, SurfacePixels parity, Plugin non-persistent policy)\n");
    return 0;
}
