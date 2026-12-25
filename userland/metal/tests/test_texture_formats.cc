// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <initializer_list>

#include "../driver/TextureFormats.h"

int main() {
    // Non-mutable, no twin -> no format list, not mutable.
    {
        auto l = format::mutableFormatList(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, false, false);
        assert(!l.isMutable && l.count == 0);
    }
    // Non-mutable with sRGB twin -> 2-element twin list.
    {
        auto l = format::mutableFormatList(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, false, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_B8G8R8A8_UNORM && l.formats[1] == VK_FORMAT_B8G8R8A8_SRGB);
    }
    // PixelFormatView on BGRA8Unorm -> explicit non-swapped-conflict {BGRA8_UNORM, BGRA8_SRGB}, NEVER count==0!
    {
        auto l = format::mutableFormatList(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, true, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_B8G8R8A8_UNORM && l.formats[1] == VK_FORMAT_B8G8R8A8_SRGB);
    }
    // PixelFormatView on BGRA8Unorm_sRGB -> same pair.
    {
        auto l = format::mutableFormatList(VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, true, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_B8G8R8A8_UNORM && l.formats[1] == VK_FORMAT_B8G8R8A8_SRGB);
    }
    // PixelFormatView on RGBA8Unorm -> {RGBA8_UNORM, RGBA8_SRGB}.
    {
        auto l = format::mutableFormatList(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, true, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_R8G8B8A8_UNORM && l.formats[1] == VK_FORMAT_R8G8B8A8_SRGB);
    }
    // PixelFormatView on RG8Unorm -> {RG8_UNORM, RG8_SRGB}.
    {
        auto l = format::mutableFormatList(VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SRGB, true, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_R8G8_UNORM && l.formats[1] == VK_FORMAT_R8G8_SRGB);
    }
    // PixelFormatView on integer families -> matching UINT/SINT pair.
    {
        auto l = format::mutableFormatList(VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UINT, true, false);
        assert(l.isMutable && l.count == 2);
        assert(l.formats[0] == VK_FORMAT_R8G8B8A8_UINT && l.formats[1] == VK_FORMAT_R8G8B8A8_SINT);

        auto l2 = format::mutableFormatList(VK_FORMAT_R32_SINT, VK_FORMAT_R32_SINT, true, false);
        assert(l2.isMutable && l2.count == 2);
        assert(l2.formats[0] == VK_FORMAT_R32_UINT && l2.formats[1] == VK_FORMAT_R32_SINT);

        auto l3 = format::mutableFormatList(VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_UINT, true, false);
        assert(l3.isMutable && l3.count == 2);
        assert(l3.formats[0] == VK_FORMAT_R16G16B16A16_UINT && l3.formats[1] == VK_FORMAT_R16G16B16A16_SINT);
    }
    // PixelFormatView on single float format -> explicit count==1 list (tu6_mutable_format_list_ubwc_compatible returns true).
    {
        for (VkFormat fmt : {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R8_UNORM}) {
            auto l = format::mutableFormatList(fmt, fmt, true, false);
            assert(l.isMutable && l.count == 1 && l.formats[0] == fmt);
        }
    }
    // Compressed IOSurface with pixelFormatView stays non-mutable unless twin exists.
    {
        auto l = format::mutableFormatList(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, true, true);
        assert(l.isMutable && l.count == 2);
        auto l2 = format::mutableFormatList(VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_FORMAT_A2R10G10B10_UNORM_PACK32, true, true);
        assert(!l2.isMutable && l2.count == 0);
    }

    std::printf("PASS: test_texture_formats\n");
    return 0;
}
