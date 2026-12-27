// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "device.h"

namespace adreno {

static bool makeDevice(Device *d) {
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_4};
    const VkInstanceCreateInfo instanceInfo = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    if (tu_CreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS)
        return false;

    uint32_t count = 1;
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(tu_GetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices"));
    if (enumerate(instance, &count, &d->physical) != VK_SUCCESS || !count)
        return false;

    // Without robustness: Metal has none, and it costs a bounds check for each access.
    VkPhysicalDeviceDescriptorBufferFeaturesEXT descriptorBuffer = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
    VkPhysicalDeviceVulkan14Features v14 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, .pNext = &descriptorBuffer};
    VkPhysicalDeviceVulkan13Features v13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &v14};
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v13};
    VkPhysicalDeviceVulkan11Features v11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &v12};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v11};
    vkGetPhysicalDeviceFeatures2(d->physical, &features);
    features.features.robustBufferAccess = v13.robustImageAccess = v14.pipelineRobustness = false;

    const char *extensions[] = {VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME};
    // No Vulkan queue: each Queue has its own.
    const VkDeviceCreateInfo deviceInfo = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
                                           .enabledExtensionCount = ARRAY_SIZE(extensions), .ppEnabledExtensionNames = extensions};
    return vkCreateDevice(d->physical, &deviceInfo, nullptr, &d->handle) == VK_SUCCESS;
}

static bool makeLayout(Device *d) {
    // Set 0 is the process-wide heap; shaders index it freely, so the count says nothing.
    const VkDescriptorSetLayoutBinding heap = {.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = 1,
                                               .stageFlags = VK_SHADER_STAGE_ALL};
    const VkDescriptorSetLayoutCreateInfo setInfo = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                     .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                     .bindingCount = 1, .pBindings = &heap};
    // Set 1 holds direct constant-index fragment texture/sampler descriptors for SP_FS_PREFETCH.
    const VkDescriptorSetLayoutBinding direct = {.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                 .descriptorCount = shader::directDescriptorCount,
                                                 .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    const VkDescriptorSetLayoutCreateInfo directInfo = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                        .bindingCount = 1, .pBindings = &direct};
    VkDescriptorSetLayout sets[2] = {};
    if (vkCreateDescriptorSetLayout(d->handle, &setInfo, nullptr, &sets[0]) != VK_SUCCESS)
        return false;
    if (vkCreateDescriptorSetLayout(d->handle, &directInfo, nullptr, &sets[1]) != VK_SUCCESS) {
        vkDestroyDescriptorSetLayout(d->handle, sets[0], nullptr);
        return false;
    }
    const VkPushConstantRange constants = {VK_SHADER_STAGE_ALL, 0, shader::mostPushConstantBytes};
    const VkPipelineLayoutCreateInfo info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = sets,
                                             .pushConstantRangeCount = 1, .pPushConstantRanges = &constants};
    const bool made = vkCreatePipelineLayout(d->handle, &info, nullptr, &d->layout) == VK_SUCCESS;
    vkDestroyDescriptorSetLayout(d->handle, sets[0], nullptr);
    vkDestroyDescriptorSetLayout(d->handle, sets[1], nullptr);
    return made;
}

State::~State() {
    if (handle) {
        drainBoCache(this);
        drainCommandPools(this);
        if (commands) vkDestroyCommandPool(handle, commands, nullptr);
    }
}

static State *make(io_service_t accelerator) {
    if (!kernel::connect(accelerator))
        return nullptr;
    auto *d = new State;
    if (!makeDevice(d) || !makeLayout(d))
        return nullptr;
    d->tu = tu_device_from_handle(d->handle);
    const GpuInfo &info = kernel::info();
    d->limits = {
        .workingSetBytes = info.budget_bytes,
        .maxBufferBytes = std::min(info.max_bo_bytes, uint64_t(1) << 32),   // shaders add 32-bit offsets
        .linearTextureAlignment = 64,                  // fdl6_layout_image, explicit_layout
        .cachedMemory = bool(info.flags & GpuInfoCached),
    };
    const VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    if (vkCreateCommandPool(d->handle, &pool, nullptr, &d->commands) != VK_SUCCESS || !makeHeap(d))
        return nullptr;
    if (info.budget_bytes >= BoCache<Allocation, VkDeviceMemory>::minBytes * 64) {
        d->boCache.setMaxBytes(
            std::min<uint64_t>(BoCache<Allocation, VkDeviceMemory>::defaultMaxBytes, info.budget_bytes / 64));
    }
    return d;
}

Device *open(io_service_t accelerator) {
    static State *const device = make(accelerator);
    return device;
}

static const mach_timebase_info_data_t &hostTimebase() {
    static const mach_timebase_info_data_t host = [] {
        mach_timebase_info_data_t info{};
        mach_timebase_info(&info);
        return info;
    }();
    return host;
}

uint64_t hostTime(const Device *, uint64_t timestamp) {
    const mach_timebase_info_data_t &host = hostTimebase();
    return kernel::page()->clock_zero + GpuTicksToNs(timestamp) * host.denom / host.numer;
}

uint64_t nanoseconds(uint64_t timestamp) { return timestamp == UINT64_MAX ? timestamp : GpuTicksToNs(timestamp); }

uint64_t gpuTime(const Device *, uint64_t hostTime) {
    const mach_timebase_info_data_t &host = hostTimebase();
    return (hostTime - kernel::page()->clock_zero) * host.numer / host.denom;
}

bool lost(const Device *) { return kernel::lost(); }

}  // namespace adreno
