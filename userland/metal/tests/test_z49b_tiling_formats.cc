// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z49b + Z50 ASan/UBSan host unit tests for A735 TILE6_3 + UBWC 4.0 + CPU upload policies:
//   1. Texture.mm: VK_IMAGE_USAGE_HOST_TRANSFER_BIT stays ON for flat single-mip single-slice
//      MTLStorageModeShared ShaderRead-only textures (including BGRA8/RG8 so AppKit/CA/RenderBox
//      replaceRegion: avoids synchronous GPU submits), while staying OFF for RenderTarget,
//      ShaderWrite (compute-written), IOSurface/Buffer, Private, MSAA, and mipmapped/arrayed/3D
//      swapped/RG8 textures so Safari/WebGL2/Canvas2D/GPU textures retain TILE6_3 + UBWC 4.0.
//   2. TextureFormats.h + Formats.mm contract: non-PixelFormatView R8Unorm stays single-format
//      (keeping A735 8bpp UBWC) while PixelFormatView=1 retains the 5-format R8 family.
//   3. Texture+Bytes.mm: HostCopyStrides calculation handles aligned 2D/3D/compressed fast paths
//      and safely splits unaligned row/image strides without falling back to blocking GPU submits.
#define TURNIP_METAL_HOST_TRANSFER_HOST_TEST 1
#define TURNIP_METAL_TEXTURE_BYTES_HOST_TEST 1
#include "../driver/Texture.mm"
#include "../driver/Texture+Bytes.mm"
#include "../driver/TextureFormats.h"

#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace turnip_texture_policy;
    using namespace turnip_texture_bytes;
    constexpr VkFormatFeatureFlags2 kHostFeat = VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;

    // 1. All Turnip A735 TILE6_LINEAR-forced formats (swapped + RG8):
    //    - Flat single-mip single-slice Shared ShaderRead-only textures (AppKit/CA/RenderBox
    //      CPU replaceRegion: uploads) enable HOST_TRANSFER_BIT -> zero GPU submits, zero wait stalls.
    //    - Compute-written (ShaderWrite), RenderTarget/Unknown, Private, IOSurface/Buffer, MSAA,
    //      and mipmapped/arrayed/cube/3D textures keep HOST_TRANSFER_BIT OFF -> TILE6_3 + UBWC 4.0.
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

        // Flat 2D single-mip single-slice Shared ShaderRead-only -> HOST_TRANSFER ON (AppKit fast path).
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/true, /*hasExplicitLayout=*/false,
                                        /*copied=*/false, /*sharedCpuAccessible=*/true,
                                        /*mayRenderTarget=*/false, /*mayShaderWrite=*/false,
                                        /*mipLevels=*/1, /*arrayLayers=*/1, /*depth=*/1, /*samples=*/1,
                                        kHostFeat));

        // GPU-rendered / GPU-written / IOSurface / Private / MSAA -> HOST_TRANSFER OFF (TILE6_3 + UBWC 4.0).
        assert(!shouldEnableHostTransfer(fmt, true, true, false, true, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, true, true, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, false, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, true, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, true, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 1, 4, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 1, 1, 0));

        // Mipmapped, arrayed/cube, or 3D swapped/RG8 with allowGPUOptimizedContents=YES -> OFF (TILE6_3 + UBWC 4.0).
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 4, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 6, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 8, 1, kHostFeat));

        // Explicit allowGPUOptimizedContents=NO still permits CPU host-image-copy on ShaderWrite/mipmapped/arrayed/3D.
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/false, false, false, true, false, true, 1, 1, 1, 1, kHostFeat));
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/false, false, false, true, false, false, 4, 1, 1, 1, kHostFeat));
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/false, false, false, true, false, false, 1, 6, 1, 1, kHostFeat));
        assert(shouldEnableHostTransfer(fmt, /*allowGpuOptimized=*/false, false, false, true, false, false, 1, 1, 8, 1, kHostFeat));
    }

    // 2. Native WZYX non-RG8 formats keep TILE6_3 with HOST_TRANSFER_BIT -> allowed for
    //    shared non-RT non-ShaderWrite single-sample textures (including mipmapped/2DArray glyph atlases),
    //    while ShaderWrite with allowGPUOptimizedContents=YES omits HOST_TRANSFER_BIT to preserve UBWC 4.0.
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
        assert(shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 1, 1, kHostFeat));
        assert(shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 4, 2, 1, 1, kHostFeat));
        // Compute-written keeps UBWC 4.0 when allowGPUOptimizedContents=YES; respects explicit NO.
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, true, 1, 1, 1, 1, kHostFeat));
        assert(shouldEnableHostTransfer(fmt, false, false, false, true, false, true, 1, 1, 1, 1, kHostFeat));
        // Still disabled for explicit layout, copied, private/memoryless, RenderTarget, MSAA, or missing feature bit.
        assert(!shouldEnableHostTransfer(fmt, true, true, false, true, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, true, true, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, false, false, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, true, false, 1, 1, 1, 1, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 1, 4, kHostFeat));
        assert(!shouldEnableHostTransfer(fmt, true, false, false, true, false, false, 1, 1, 1, 1, 0));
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

    // 4. Texture+Bytes.mm HostCopyStrides calculation.
    {
        // Single-row copy always uses tightly-packed direct single call regardless of bytesPerRow.
        const auto singleRow = computeHostCopyStrides(13, 0, 12, 1, 1, 1, 1, 4);
        assert(singleRow.directSingleCall && singleRow.rowTexels == 0 && singleRow.imageRows == 0);

        // Standard BGRA8 2D aligned copy (256px stride).
        const auto bgra2d = computeHostCopyStrides(1024, 0, 800, 100, 1, 1, 1, 4);
        assert(bgra2d.directSingleCall && bgra2d.rowTexels == 256 && bgra2d.imageRows == 0);

        // Block-compressed BC7 2D aligned copy (4x4 blocks, 16 bytes/block, 64B stride -> 16 texels).
        const auto bc7 = computeHostCopyStrides(64, 0, 64, 8, 1, 4, 4, 16);
        assert(bc7.directSingleCall && bc7.rowTexels == 16 && bc7.imageRows == 0);

        // Unaligned bytesPerRow on multi-row copy -> splits to exact per-row CPU host copies.
        const auto unalignedRow = computeHostCopyStrides(10, 0, 8, 4, 1, 1, 1, 4);
        assert(!unalignedRow.directSingleCall);

        // Too-small bytesPerRow on multi-row copy -> splits safely.
        const auto smallRow = computeHostCopyStrides(4, 0, 8, 4, 1, 1, 1, 4);
        assert(!smallRow.directSingleCall);

        // 3D aligned copy (bytesPerRow=64, bytesPerImage=512, 8 rows -> 16 texels, 8 image rows).
        const auto vol3d = computeHostCopyStrides(64, 512, 64, 8, 4, 1, 1, 4);
        assert(vol3d.directSingleCall && vol3d.rowTexels == 16 && vol3d.imageRows == 8);

        // 3D unaligned bytesPerImage -> splits safely without integer truncation corruption.
        const auto vol3dUnaligned = computeHostCopyStrides(64, 520, 64, 8, 4, 1, 1, 4);
        assert(!vol3dUnaligned.directSingleCall);
    }

    std::printf("PASS: test_z49b_tiling_formats\n");
    return 0;
}
