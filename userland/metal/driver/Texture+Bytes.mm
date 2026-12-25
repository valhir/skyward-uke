// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CPU's access to texels.
#ifdef TURNIP_METAL_TEXTURE_BYTES_HOST_TEST
#include <stddef.h>
#include <stdint.h>
#else
#import "Buffer.h"
#import "Texture.h"

#include <algorithm>
#endif

namespace turnip_texture_bytes {

struct HostCopyStrides {
    uint32_t rowTexels;
    uint32_t imageRows;
    bool directSingleCall;
};

// Computes Vulkan memoryRowLength / memoryImageHeight for vkCopyMemoryToImage / vkCopyImageToMemory.
// When bytesPerRow is not block-aligned (multi-row copies) or bytesPerImage is not row-aligned
// (multi-slice 3D copies), directSingleCall is false so the caller issues exact per-row CPU host
// copies without falling back to a blocking GPU submit.
inline HostCopyStrides computeHostCopyStrides(size_t bytesPerRow, size_t bytesPerImage, size_t rowBytes, size_t rows,
                                              size_t depth, uint32_t blockWidth, uint32_t blockHeight,
                                              uint32_t blockBytes) {
    if (rows <= 1 && depth <= 1) return {0, 0, true};
    if (!blockBytes || bytesPerRow < rowBytes || (bytesPerRow % blockBytes) != 0) return {0, 0, false};
    const uint32_t rowTexels = uint32_t((bytesPerRow / blockBytes) * blockWidth);
    if (depth <= 1 || !bytesPerImage) return {rowTexels, 0, true};
    if (bytesPerImage < bytesPerRow * rows || (bytesPerImage % bytesPerRow) != 0) return {0, 0, false};
    const uint32_t imageRows = uint32_t((bytesPerImage / bytesPerRow) * blockHeight);
    return {rowTexels, imageRows, true};
}

}  // namespace turnip_texture_bytes

#ifndef TURNIP_METAL_TEXTURE_BYTES_HOST_TEST

@implementation AdrenoTexture (Bytes)

- (void)copy:(char *)bytes
        bytesPerRow:(NSUInteger)bytesPerRow
      bytesPerImage:(NSUInteger)bytesPerImage
             region:(MTLRegion)region
              level:(NSUInteger)level
              slice:(NSUInteger)slice
          toTexture:(bool)toTexture {
    const format::Info &info = format::info(_shape.pixelFormat);
    if (!info.blockBytes || (_aspects & (_aspects - 1))) return logRefusal(@"CPU access to a texture without a defined layout");
    if (!region.size.width || !region.size.height || !region.size.depth) return;
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight;
    if (!bytesPerRow) bytesPerRow = rowBytes;
    if (_rows) {
        char *base = _rows + (region.origin.y / info.blockHeight) * _bytesPerRow + region.origin.x / info.blockWidth * info.blockBytes;
        if (bytesPerRow == rowBytes && _bytesPerRow == rowBytes) {
            memcpy(toTexture ? base : bytes, toTexture ? bytes : base, rowBytes * rows);
        } else {
            for (NSUInteger y = 0; y < rows; y++) {
                char *row = base + y * _bytesPerRow;
                char *line = bytes + y * bytesPerRow;
                memcpy(toTexture ? row : line, toTexture ? line : row, rowBytes);
            }
        }
        return;
    }
    const VkImageSubresourceLayers layers = [self layersOfLevel:level slice:slice count:1];
    const VkOffset3D offset = {int32_t(region.origin.x), int32_t(region.origin.y), int32_t(region.origin.z)};
    const VkExtent3D extent = {uint32_t(region.size.width), uint32_t(region.size.height), uint32_t(region.size.depth)};
    const VkDevice device = _device->_gpu->handle;
    if (_hostTransfer) {
        auto copyHost = [&](char *hostPtr, uint32_t rowTexels, uint32_t imageRows, VkOffset3D partOffset, VkExtent3D partExtent) {
            if (toTexture) {
                const VkMemoryToImageCopy part = {
                    .sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY,
                    .pHostPointer = hostPtr,
                    .memoryRowLength = rowTexels,
                    .memoryImageHeight = imageRows,
                    .imageSubresource = layers,
                    .imageOffset = partOffset,
                    .imageExtent = partExtent,
                };
                const VkCopyMemoryToImageInfo copy = {
                    .sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO,
                    .dstImage = _image,
                    .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                    .regionCount = 1,
                    .pRegions = &part,
                };
                vkCopyMemoryToImage(device, &copy);
            } else {
                const VkImageToMemoryCopy part = {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY,
                    .pHostPointer = hostPtr,
                    .memoryRowLength = rowTexels,
                    .memoryImageHeight = imageRows,
                    .imageSubresource = layers,
                    .imageOffset = partOffset,
                    .imageExtent = partExtent,
                };
                const VkCopyImageToMemoryInfo copy = {
                    .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO,
                    .srcImage = _image,
                    .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                    .regionCount = 1,
                    .pRegions = &part,
                };
                vkCopyImageToMemory(device, &copy);
            }
        };
        const auto strides = turnip_texture_bytes::computeHostCopyStrides(
            bytesPerRow, bytesPerImage, rowBytes, rows, region.size.depth, info.blockWidth, info.blockHeight, info.blockBytes);
        if (strides.directSingleCall) {
            copyHost(bytes, strides.rowTexels, strides.imageRows, offset, extent);
        } else {
            const NSUInteger sliceStride = bytesPerImage ?: bytesPerRow * rows;
            for (NSUInteger z = 0; z < region.size.depth; z++) {
                for (NSUInteger y = 0; y < rows; y++) {
                    const uint32_t rowHeight = uint32_t(std::min<NSUInteger>(info.blockHeight, region.size.height - y * info.blockHeight));
                    const VkOffset3D rowOffset = {offset.x, offset.y + int32_t(y * info.blockHeight), offset.z + int32_t(z)};
                    const VkExtent3D rowExtent = {extent.width, rowHeight, 1};
                    copyHost(bytes + z * sliceStride + y * bytesPerRow, 0, 0, rowOffset, rowExtent);
                }
            }
        }
        return;
    }
    // The GPU's own layout: it moves the texels.
    const NSUInteger imageBytes = rowBytes * rows;
    const NSUInteger totalBytes = imageBytes * region.size.depth;
    const MTLResourceOptions stagingOptions =
        toTexture ? (MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined) : MTLResourceStorageModeShared;
    AdrenoBuffer *staging = [[AdrenoBuffer alloc] initWithDevice:_device length:totalBytes options:stagingOptions];
    if (!staging) return;
    const bool contiguous = bytesPerRow == rowBytes && (region.size.depth == 1 || bytesPerImage == imageBytes);
    auto forEachRow = [&](auto &&move) {
        for (NSUInteger z = 0; z < region.size.depth; z++)
            for (NSUInteger y = 0; y < rows; y++)
                move(static_cast<char *>(staging.contents) + z * imageBytes + y * rowBytes, bytes + z * bytesPerImage + y * bytesPerRow);
    };
    if (toTexture) {
        if (contiguous) memcpy(staging.contents, bytes, totalBytes);
        else forEachRow([&](char *texel, const char *line) { memcpy(texel, line, rowBytes); });
    }
    const VkBufferImageCopy part = {.imageSubresource = layers, .imageOffset = offset, .imageExtent = extent};
    const VkImage image = _image;
    const bool ok = [_device run:[&](VkCommandBuffer commands) {
        if (toTexture) vkCmdCopyBufferToImage(commands, staging->_buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &part);
        else vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_GENERAL, staging->_buffer, 1, &part);
    } on:_memory];
    if (!toTexture && ok) {
        if (contiguous) memcpy(bytes, staging.contents, totalBytes);
        else forEachRow([&](const char *texel, char *line) { memcpy(line, texel, rowBytes); });
    }
}

@end
#endif  // !TURNIP_METAL_TEXTURE_BYTES_HOST_TEST
