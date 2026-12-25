// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "device.h"
#include "tu_cmd_buffer.h"

namespace adreno {

static void bindHeap(Device *d, VkCommandBuffer commands) {
    const VkDescriptorBufferBindingInfoEXT heap = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .address = heapAddress(d),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    vkCmdBindDescriptorBuffersEXT(commands, 1, &heap);
    const uint32_t buffer = 0;
    const VkDeviceSize offset = 0;
    for (VkPipelineBindPoint point : {VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE})
        vkCmdSetDescriptorBufferOffsetsEXT(commands, point, d->layout, 0, 1, &buffer, &offset);
}

VkCommandBuffer begin(Device *d, VkCommandBufferLevel level, const VkCommandBufferInheritanceInfo *inheritance) {
    State &s = state(d);
    const unsigned bucket = level == VK_COMMAND_BUFFER_LEVEL_SECONDARY ? 1u : 0u;
    VkCommandBuffer commands = s.commandPool.acquire(bucket, [&]() -> VkCommandBuffer {
        const VkCommandBufferAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s.commands,
                                                  .level = level, .commandBufferCount = 1};
        VkCommandBuffer fresh = VK_NULL_HANDLE;
        std::lock_guard lock(s.commandsMutex);
        return vkAllocateCommandBuffers(d->handle, &info, &fresh) == VK_SUCCESS ? fresh : VK_NULL_HANDLE;
    });
    if (!commands) return VK_NULL_HANDLE;
    VkCommandBufferUsageFlags usage = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (inheritance && vk_find_struct_const(inheritance->pNext, COMMAND_BUFFER_INHERITANCE_RENDERING_INFO))
        usage |= VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    const VkCommandBufferBeginInfo beginInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = usage, .pInheritanceInfo = inheritance};
    vkBeginCommandBuffer(commands, &beginInfo);        // Turnip keeps a failure until the end
    bindHeap(d, commands);
    return commands;
}

void recycle(Device *d, VkCommandBuffer commands) {
    if (!commands) return;
    State &s = state(d);
    const unsigned bucket = tu_cmd_buffer_from_handle(commands)->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY ? 1u : 0u;
    s.commandPool.recycle(
        bucket,
        commands,
        [&](VkCommandBuffer cmd) {
            std::lock_guard lock(s.commandsMutex);
            return vkResetCommandBuffer(cmd, 0) == VK_SUCCESS;
        },
        [&](VkCommandBuffer cmd) {
            std::lock_guard lock(s.commandsMutex);
            vkFreeCommandBuffers(d->handle, s.commands, 1, &cmd);
        });
}

void drainCommandPools(Device *d) {
    State &s = state(d);
    s.commandPool.drain([&](VkCommandBuffer cmd) {
        std::lock_guard lock(s.commandsMutex);
        vkFreeCommandBuffers(d->handle, s.commands, 1, &cmd);
    });
}

void bindDirectDescriptors(Device *d, VkCommandBuffer commands, uint64_t directAddress) {
    const VkDescriptorBufferBindingInfoEXT buffers[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
            .address = heapAddress(d),
            .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
        },
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
            .address = directAddress,
            .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
        },
    };
    vkCmdBindDescriptorBuffersEXT(commands, 2, buffers);
    const uint32_t indices[2] = {0, 1};
    const VkDeviceSize offsets[2] = {0, 0};
    vkCmdSetDescriptorBufferOffsetsEXT(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, 0, 2, indices, offsets);
}

void dispatch(VkCommandBuffer commands, const Dispatch &work) {
    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    tu_dispatch_info info = {.unaligned = work.threadsPerGrid[0] != 0, .indirect = work.indirect, .shared_size = work.threadgroupBytes};
    for (int i = 0; i < 3; i++) {
        info.blocks[i] = info.unaligned ? work.threadsPerGrid[i] : work.threadgroups[i];
        info.local_size[i] = work.threadsPerThreadgroup[i];
    }
    TU_CALLX(cmd->device, tu_dispatch)(cmd, &info);
}

}  // namespace adreno
