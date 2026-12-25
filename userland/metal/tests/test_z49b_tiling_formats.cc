// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z49b ASan/UBSan host unit tests for A735 TILE6_3 + 8bpp UBWC format policies:
//   1. Texture.mm: VK_IMAGE_USAGE_HOST_TRANSFER_BIT omitted on swapped/RG8 formats when
//      allowGPUOptimizedContents=YES so Turnip A735 keeps TILE6_3 + UBWC 4.0.
//   2. TextureFormats.h + Formats.mm contract: non-PixelFormatView R8Unorm stays single-format
//      (keeping A735 8bpp UBWC) while PixelFormatView=1 retains the 5-format R8 family.
#define TURNIP_METAL_HOST_TRANSFER_HOST_TEST 1
#include "../driver/Texture.mm"
#include "../driver/TextureFormats.h"

#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace turnip_texture_policy;
    constexpr VkFormatFeatureFlags2 kHostFeat = VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;

    // 1. All Turnip A735 TILE6_LINEAR-forced formats must NOT enable HOST_TRANSFER_BIT
    //    when allowGPUOptimizedContents=YES (default), retaining TILE6_3 + UBWC 4.0.
    for (VkFormat fmt : {
             VK_FORMAT_B8G8R8A8_UNORM,
             VK_FORMAT_B8G8R8A8_SRGB,
             VK_FORMAT_A2R10G10B10_UNORM_PACK32,
             VK_FORMAT_R5G6B5_UNORM_PACK16,
             VK_FORMAT_A1R5G5B5_UNORM_PACK16,
             VK_FORMAT_R5G5B5A1_UNORM_PACK16,
             VK_FORMAT_R4G4B4A4_UNORM_PACK16,
             VK_FORMAT_R8G8_UNORM,
             VK_FORMAT_R8G8_SRGB,
             VK_FORMAT_R8G8_SNORM,
             VK_FORMAT_R8G8_UINT,
             VK_FORMAT_R8G8_SINT,
         }) {
        assert(hostTransferForcesLinearOnA735(fmt));
        assert(!shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/true, false, false, true, false, 1, kHostFeat));
        // Explicit allowGPUOptimizedContents=NO still permits CPU host-image-copy.
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/false, false, false, true, false, 1, kHostFeat));
    }

    // 2. Native WZYX non-RG8 formats keep TILE6_3 with HOST_TRANSFER_BIT -> allowed for
    //    shared non-RT single-sample textures without explicit layout or copy backing.
    for (VkFormat fmt : {
             VK_FORMAT_R8G8B8A8_UNORM,
             VK_FORMAT_R8G8B8A8_SRGB,
             VK_FORMAT_R8_UNORM,
             VK_FORMAT_R16G16B16A16_SFLOAT,
             VK_FORMAT_A2B10G10R10_UNORM_PACK32,
             VK_FORMAT_R32_SFLOAT,
             VK_FORMAT_BC7_UNORM_BLOCK,
         }) {
        assert(!hostTransferForcesLinearOnA735(fmt));
        assert(shouldEnableHostTransfer(fmt, true, false, false, true, false, 1, kHostFeat));
        // Still disabled for explicit layout, copied, private/memoryless, RenderTarget, MSAA, or missing feature bit.
        assert(!shouldEnableHostTransfer(fmt, true, true, false, true, false, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, true, true, false, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, false, false, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, true, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, 4, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, 1, 0));
    }

    // 3. R8Unorm / R8Unorm_sRGB single-format (no twin) when PixelFormatView=0 preserves A735 8bpp UBWC,
    //    while PixelFormatView=1 still exposes the full 5-format R8 family.
    {
        const auto r8NoView = format::mutableFormatList(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UNORM, false, false);
        assert(!r8NoView.isMutable && r8NoView.count == 0);

        const auto r8SrgbNoView = format::mutableFormatList(VK_FORMAT_R8_SRGB, VK_FORMAT_R8_SRGB, false, false);
        assert(!r8SrgbNoView.isMutable && r8SrgbNoView.count == 0);

        const auto r8View = format::mutableFormatList(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UNORM, true, false);
        assert(r8View.isMutable && r8View.count == 5);
        assert(r8View.contains(VK_FORMAT_R8_UNORM) && r8View.contains(VK_FORMAT_R8_SRGB) &&
               r8View.contains(VK_FORMAT_R8_SNORM) && r8View.contains(VK_FORMAT_R8_UINT) &&
               r8View.contains(VK_FORMAT_R8_SINT));
    }

    std::printf("PASS: test_z49b_tiling_formats\n");
    return 0;
}
