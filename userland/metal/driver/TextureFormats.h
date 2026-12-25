// SPDX-License-Identifier: BSD-2-Clause-Patent
// Builds an explicit same-family VkImageFormatListCreateInfo format list for mutable textures.
// On Adreno 735 (a7xx_gen2, ubwc_all_formats_compatible == false), passing VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
// with a NULL format list hits Turnip's force_linear_tile = true fallback (tu_image.cc:683), killing both
// UBWC 4.0 and TILE6_3 tiling. Supplying an explicit compatible family keeps TILE6_3 + UBWC 4.0 active.
#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>

namespace format {

struct MutableFormatList {
    VkFormat formats[4] = {};
    uint32_t count = 0;
    bool isMutable = false;
};

// Returns the UBWC-compatible same-family formats matching Mesa's fd6_ubwc_compat_mode() on a7xx_gen2.
inline MutableFormatList mutableFormatList(VkFormat base, VkFormat twin, bool pixelFormatView, bool compressed) {
    MutableFormatList out;
    const bool hasTwin = twin != VK_FORMAT_UNDEFINED && twin != base;
    if (!pixelFormatView || compressed) {
        if (hasTwin) {
            out.formats[0] = base;
            out.formats[1] = twin;
            out.count = 2;
            out.isMutable = true;
        }
        return out;
    }

    out.isMutable = true;
    switch (base) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        out.formats[0] = VK_FORMAT_B8G8R8A8_UNORM;
        out.formats[1] = VK_FORMAT_B8G8R8A8_SRGB;
        out.count = 2;
        return out;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        out.formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
        out.formats[1] = VK_FORMAT_R8G8B8A8_SRGB;
        out.count = 2;
        return out;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8_SRGB:
        out.formats[0] = VK_FORMAT_R8G8_UNORM;
        out.formats[1] = VK_FORMAT_R8G8_SRGB;
        out.count = 2;
        return out;
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R8G8B8A8_SINT:
        out.formats[0] = VK_FORMAT_R8G8B8A8_UINT;
        out.formats[1] = VK_FORMAT_R8G8B8A8_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8_SINT:
        out.formats[0] = VK_FORMAT_R8G8_UINT;
        out.formats[1] = VK_FORMAT_R8G8_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16_SINT:
        out.formats[0] = VK_FORMAT_R16G16_UINT;
        out.formats[1] = VK_FORMAT_R16G16_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SINT:
        out.formats[0] = VK_FORMAT_R16G16B16A16_UINT;
        out.formats[1] = VK_FORMAT_R16G16B16A16_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
        out.formats[0] = VK_FORMAT_R32_UINT;
        out.formats[1] = VK_FORMAT_R32_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SINT:
        out.formats[0] = VK_FORMAT_R32G32_UINT;
        out.formats[1] = VK_FORMAT_R32G32_SINT;
        out.count = 2;
        return out;
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_R32G32B32A32_SINT:
        out.formats[0] = VK_FORMAT_R32G32B32A32_UINT;
        out.formats[1] = VK_FORMAT_R32G32B32A32_SINT;
        out.count = 2;
        return out;
    default:
        out.formats[0] = base;
        out.count = 1;
        if (hasTwin) out.formats[out.count++] = twin;
        return out;
    }
}

}  // namespace format
