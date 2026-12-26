// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "device.h"
#include "tu_buffer.h"
#include "tu_cmd_buffer.h"

namespace adreno {

static void bindHeap(Device *d, VkCommandBuffer commands, bool secondary) {
    const VkDescriptorBufferBindingInfoEXT heap = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .address = heapAddress(d),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    vkCmdBindDescriptorBuffersEXT(commands, 1, &heap);
    const uint32_t buffer = 0;
    const VkDeviceSize offset = 0;
    vkCmdSetDescriptorBufferOffsetsEXT(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, 0, 1, &buffer, &offset);
    if (!secondary)
        vkCmdSetDescriptorBufferOffsetsEXT(commands, VK_PIPELINE_BIND_POINT_COMPUTE, d->layout, 0, 1, &buffer, &offset);
}

VkCommandBuffer begin(Device *d, VkCommandBufferLevel level, const VkCommandBufferInheritanceInfo *inheritance) {
    State &s = state(d);
    const bool secondary = level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    const unsigned bucket = secondary ? 1u : 0u;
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
    bindHeap(d, commands, secondary);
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

// ---- commands on memory by its address

// A buffer that lies wherever it is wanted, for as long as a call takes.
struct BufferAt : tu_buffer {
    BufferAt() : tu_buffer{} { vk.base.type = VK_OBJECT_TYPE_BUFFER; }
    BufferAt(uint64_t address, uint64_t bytes) : BufferAt() {
        vk.device_address = address;
        vk.size = bytes;
    }
    operator VkBuffer() { return tu_buffer_to_handle(this); }
};

void bindVertexBuffers(VkCommandBuffer commands, uint32_t first, std::span<const Memory> memory, const VkDeviceSize *strides) {
    // Avoid default-initializing MAX_VBS tu_buffer structs (4.6 KiB stack zero loop).
    alignas(BufferAt) std::byte raw[MAX_VBS * sizeof(BufferAt)];
    auto *buffers = reinterpret_cast<BufferAt *>(raw);
    VkBuffer handles[MAX_VBS];
    const VkDeviceSize offsets[MAX_VBS] = {};
    for (size_t i = 0; i < memory.size(); i++) {
        if (memory[i].address) handles[i] = *new (&buffers[i]) BufferAt(memory[i].address, std::min<uint64_t>(memory[i].bytes, UINT32_MAX));
        else handles[i] = VK_NULL_HANDLE;
    }
    vkCmdBindVertexBuffers2(commands, first, uint32_t(memory.size()), handles, offsets, nullptr, strides);
}
void bindIndices(VkCommandBuffer commands, const Memory &indices, VkIndexType type) {
    vkCmdBindIndexBuffer(commands, BufferAt(indices.address, indices.bytes), 0, type);
}
void drawIndirect(VkCommandBuffer commands, uint64_t arguments) {
    vkCmdDrawIndirect(commands, BufferAt(arguments, sizeof(VkDrawIndirectCommand)), 0, 1, 0);
}
void drawIndexedIndirect(VkCommandBuffer commands, uint64_t arguments) {
    vkCmdDrawIndexedIndirect(commands, BufferAt(arguments, sizeof(VkDrawIndexedIndirectCommand)), 0, 1, 0);
}
void copy(VkCommandBuffer commands, uint64_t from, uint64_t to, uint64_t bytes) {
    const VkBufferCopy region = {0, 0, bytes};
    vkCmdCopyBuffer(commands, BufferAt(from, bytes), BufferAt(to, bytes), 1, &region);
}
void copy(VkCommandBuffer commands, uint64_t from, VkImage to, const VkBufferImageCopy &region) {
    vkCmdCopyBufferToImage(commands, BufferAt(from, UINT64_MAX), to, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
}
void copy(VkCommandBuffer commands, VkImage from, uint64_t to, const VkBufferImageCopy &region) {
    vkCmdCopyImageToBuffer(commands, from, VK_IMAGE_LAYOUT_GENERAL, BufferAt(to, UINT64_MAX), 1, &region);
}
void fill(VkCommandBuffer commands, const Memory &memory, uint32_t word) {
    vkCmdFillBuffer(commands, BufferAt(memory.address, memory.bytes), 0, memory.bytes, word);
}
void copyResult(VkCommandBuffer commands, VkQueryPool pool, uint32_t query, uint64_t to) {
    vkCmdCopyQueryPoolResults(commands, pool, query, 1, BufferAt(to, sizeof(uint64_t)), 0, sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
}

// As tu_CmdWriteTimestamp2 does it on A7XX (CP_ALWAYS_ON_COUNTER = 0x0980; CP_BARRIER is A8XX-only).
// A735 CP reg_to_mem behavior 待对照 muyu 实时 FDT/厂商模块核实.
void writeTimestamp(VkCommandBuffer commands, uint64_t to, bool afterWork) {
    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    tu_cs *cs = cmd->state.pass ? &cmd->draw_cs : &cmd->cs;
    if (afterWork) tu_cs_emit_wfi(cs);
    cs->reg_to_mem(to, CP_ALWAYS_ON_COUNTER(A7XX));
}
void waitForTimestamps(VkCommandBuffer commands) { tu_cs_emit_pkt7(&tu_cmd_buffer_from_handle(commands)->cs, CP_WAIT_MEM_WRITES, 0); }

}  // namespace adreno
