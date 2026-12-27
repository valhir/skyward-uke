// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "RenderPass.h"
#include "RenderPassMerge.h"
#import "Buffer.h"
#import "Events.h"

#include <algorithm>
#include <cmath>

namespace {

bool resolves(MTLStoreAction action) {
    return action == MTLStoreActionMultisampleResolve || action == MTLStoreActionStoreAndMultisampleResolve;
}
bool stores(MTLStoreAction action) {
    return action == MTLStoreActionStore || action == MTLStoreActionStoreAndMultisampleResolve || action == MTLStoreActionCustomSampleDepthStore;
}

VkClearValue clearColor(MTLClearColor color, MTLPixelFormat pixelFormat) {
    const double channels[4] = {color.red, color.green, color.blue, color.alpha};
    VkClearValue clear = {};
    for (int i = 0; i < 4; i++) {
        switch (format::info(pixelFormat).values) {
        case format::Values::Float: clear.color.float32[i] = float(channels[i]); break;
        case format::Values::Unsigned: clear.color.uint32[i] = uint32_t(std::clamp(channels[i], 0.0, double(UINT32_MAX))); break;
        case format::Values::Signed:
            clear.color.int32[i] = int32_t(std::clamp(channels[i], double(INT32_MIN), double(INT32_MAX)));
            break;
        }
    }
    if (pixelFormat == MTLPixelFormatBGR10_XR)          // the code of the colour, see shader::ColorCode
        for (int i = 0; i < 3; i++) clear.color.float32[i] = clear.color.float32[i] * 510 / 1023 + 384.0f / 1023;
    return clear;
}

Attachment attachment(MTLRenderPassAttachmentDescriptor *__unsafe_unretained descriptor) {
    AdrenoTexture *__unsafe_unretained texture = (AdrenoTexture *)descriptor.texture;
    const MTLStoreAction store = descriptor.storeAction;
    AdrenoTexture *__unsafe_unretained resolve = resolves(store) ? (AdrenoTexture *)descriptor.resolveTexture : nil;
    const bool volume = texture && texture->_shape.type == MTLTextureType3D;
    const bool resolveVolume = resolve && resolve->_shape.type == MTLTextureType3D;
    return {
        .texture = texture,
        .resolveTexture = resolve,
        .level = descriptor.level,
        .slice = volume ? descriptor.depthPlane : descriptor.slice,
        .resolveLevel = resolve ? descriptor.resolveLevel : 0,
        .resolveSlice = resolve ? (resolveVolume ? descriptor.resolveDepthPlane : descriptor.resolveSlice) : 0,
        .load = descriptor.loadAction,
        .store = store,
    };
}

VkFormat formatOf(const Attachment &attachment) { return attachment.texture ? attachment.texture->_format : VK_FORMAT_UNDEFINED; }

VkRenderingAttachmentInfo renderingInfo(const Attachment &attachment, uint32_t layers) {
    VkRenderingAttachmentInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = attachment.load == MTLLoadActionLoad    ? VK_ATTACHMENT_LOAD_OP_LOAD
                  : attachment.load == MTLLoadActionClear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                          : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = stores(attachment.store) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = attachment.clear,
    };
    if (!attachment.texture) return info;
    info.imageView = [attachment.texture attachmentViewOfLevel:attachment.level slice:attachment.slice layers:layers];
    if (resolves(attachment.store) && attachment.resolveTexture) {
        info.resolveMode = attachment.resolveMode;
        info.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        info.resolveImageView = [attachment.resolveTexture attachmentViewOfLevel:attachment.resolveLevel
                                                                           slice:attachment.resolveSlice
                                                                          layers:layers];
    }
    return info;
}

AdrenoTexture *shadowDepthFor(AdrenoDevice *device, AdrenoTexture *source, NSUInteger level, uint32_t layers,
                              VkSampleCountFlagBits samples, bool memoryless) {
    const MTLSize size = source->_shape.sizeOfLevel(level);
    MTLTextureDescriptor *desc = [MTLTextureDescriptor new];
    desc.textureType = layers > 1 ? (samples > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray)
                                  : (samples > 1 ? MTLTextureType2DMultisample : MTLTextureType2D);
    desc.pixelFormat = MTLPixelFormatDepth32Float;
    desc.width = size.width;
    desc.height = size.height;
    desc.arrayLength = layers;
    desc.sampleCount = samples;
    desc.usage = MTLTextureUsageRenderTarget;
    desc.storageMode = memoryless ? MTLStorageModeMemoryless : MTLStorageModePrivate;
    return [[AdrenoTexture alloc] initWithDevice:device descriptor:desc];
}

void blitDepth(VkCommandBuffer commands, AdrenoTexture *src, NSUInteger srcLevel, NSUInteger srcSlice, AdrenoTexture *dst,
               NSUInteger dstLevel, NSUInteger dstSlice, uint32_t layers, const VkRect2D &area) {
    const int32_t right = area.offset.x + int32_t(area.extent.width), bottom = area.offset.y + int32_t(area.extent.height);
    const VkImageBlit region = {
        .srcSubresource = [src layersOfLevel:srcLevel slice:srcSlice count:layers],
        .srcOffsets = {{area.offset.x, area.offset.y, 0}, {right, bottom, 1}},
        .dstSubresource = [dst layersOfLevel:dstLevel slice:dstSlice count:layers],
        .dstOffsets = {{area.offset.x, area.offset.y, 0}, {right, bottom, 1}},
    };
    vkCmdBlitImage(commands, src->_image, VK_IMAGE_LAYOUT_GENERAL, dst->_image, VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST);
}

}  // namespace

VkRect2D join(const VkRect2D &a, const VkRect2D &b) {
    if (!a.extent.width || !a.extent.height) return b;
    if (!b.extent.width || !b.extent.height) return a;
    const int32_t left = std::min(a.offset.x, b.offset.x), top = std::min(a.offset.y, b.offset.y);
    const int32_t right = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
    const int32_t bottom = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
    return {{left, top}, {uint32_t(right - left), uint32_t(bottom - top)}};
}

bool RenderPass::make(MTLRenderPassDescriptor *descriptor, NSString **problem, Upkeep *upkeep) {
    *this = {};                                        // Z57: clear reused RenderPass before describing
    if ((*problem = describe(descriptor, upkeep))) {
        *this = {};                                    // something small that an encoder can still record for
        _width = _height = 1;
    }
    return !*problem;
}

NSString *RenderPass::describe(MTLRenderPassDescriptor *descriptor, Upkeep *upkeep) {
    if (!descriptor) return @"a nil render pass descriptor";
    MTLRenderPassColorAttachmentDescriptorArray *__unsafe_unretained colors = descriptor.colorAttachments;
    for (uint32_t i = 0; i < 8; i++) {
        MTLRenderPassColorAttachmentDescriptor *__unsafe_unretained color = colors[i];
        AdrenoTexture *__unsafe_unretained texture = color ? (AdrenoTexture *)color.texture : nil;
        if (!texture) continue;
        const MTLPixelFormat pixelFormat = texture->_shape.pixelFormat;
        if (!(texture->_features & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) || texture->_aspects != VK_IMAGE_ASPECT_COLOR_BIT ||
            texture->_format != format::info(pixelFormat).format)
            return [NSString stringWithFormat:@"pixel format %lu as a colour attachment", pixelFormat];
        _color[i] = attachment(color);
        if (upkeep) {
            upkeep->retain(_color[i].texture);
            if (_color[i].resolveTexture) upkeep->retain(_color[i].resolveTexture);
        }
        _color[i].clear = (_color[i].load == MTLLoadActionClear) ? clearColor(color.clearColor, pixelFormat) : VkClearValue{};
        const bool averages = format::info(pixelFormat).values == format::Values::Float;
        _color[i].resolveMode = averages ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        _colors = i + 1;
    }
    MTLRenderPassDepthAttachmentDescriptor *__unsafe_unretained depth = descriptor.depthAttachment;
    if (depth && depth.texture) {
        _depth = attachment(depth);
        if (upkeep) {
            upkeep->retain(_depth.texture);
            if (_depth.resolveTexture) upkeep->retain(_depth.resolveTexture);
        }
        _depth.clear.depthStencil.depth = (_depth.load == MTLLoadActionClear) ? float(depth.clearDepth) : 0.0f;
        const bool firstSample = resolves(_depth.store) && depth.depthResolveFilter == MTLMultisampleDepthResolveFilterSample0;
        _depth.resolveMode = firstSample ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
    }
    MTLRenderPassStencilAttachmentDescriptor *__unsafe_unretained stencil = descriptor.stencilAttachment;
    if (stencil && stencil.texture) {
        _stencil = attachment(stencil);
        if (upkeep) {
            upkeep->retain(_stencil.texture);
            if (_stencil.resolveTexture) upkeep->retain(_stencil.resolveTexture);
        }
        _stencil.clear.depthStencil.stencil = (_stencil.load == MTLLoadActionClear) ? stencil.clearStencil : 0u;
        _stencil.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    }

    NSUInteger width = NSUIntegerMax, height = NSUIntegerMax, samples = 0;
    forEachAttachment([&](const Attachment &one) {
        if (!one.texture) return;
        const MTLSize size = one.texture->_shape.sizeOfLevel(one.level);
        width = std::min(width, size.width);
        height = std::min(height, size.height);
        samples = one.texture->_shape.samples;
    });
    if (descriptor.rasterizationRateMap) return @"a rasterization rate map";
    if (descriptor.visibilityResultType == MTLVisibilityResultTypeAccumulate) return @"visibility results that accumulate";

    const bool attached = width != NSUIntegerMax;
    if (!attached && (!descriptor.renderTargetWidth || !descriptor.renderTargetHeight)) return @"neither attachments nor a size";
    const NSUInteger rtWidth = descriptor.renderTargetWidth;
    const NSUInteger rtHeight = descriptor.renderTargetHeight;
    _width = uint32_t(rtWidth ? std::min(width, rtWidth) : width);
    _height = uint32_t(rtHeight ? std::min(height, rtHeight) : height);
    _layers = uint32_t(std::max<NSUInteger>(descriptor.renderTargetArrayLength, 1));
    _samples = VkSampleCountFlagBits(std::max<NSUInteger>(attached ? samples : descriptor.defaultRasterSampleCount, 1));
    _visibility = (AdrenoBuffer *)descriptor.visibilityResultBuffer;
    if (upkeep && _visibility) upkeep->retain(_visibility);
    return nil;
}

VkCommandBuffer RenderPass::beginPart(adreno::Device *gpu) const {
    VkFormat formats[8];
    for (uint32_t i = 0; i < _colors; i++) formats[i] = formatOf(_color[i]);
    const VkCommandBufferInheritanceRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = _colors,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = promotesDepth16() ? VK_FORMAT_D32_SFLOAT : formatOf(_depth),
        .stencilAttachmentFormat = formatOf(_stencil),
        .rasterizationSamples = _samples,
    };
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &rendering};
    return adreno::begin(gpu, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance);
}

void RenderPass::setStoreAction(MTLStoreAction action, unsigned color) {
    if (color < 8) _color[color].store = action;
}

void RenderPass::storeAs(const RenderPass &last) {
    const auto take = [](Attachment &one, const Attachment &from) {
        one.store = from.store;
        one.resolveTexture = from.resolveTexture;
        one.resolveLevel = from.resolveLevel;
        one.resolveSlice = from.resolveSlice;
        one.resolveMode = from.resolveMode;
    };
    for (uint32_t i = 0; i < _colors; i++) take(_color[i], last._color[i]);
    take(_depth, last._depth);
    take(_stencil, last._stencil);
}

static_assert(int(MTLLoadActionDontCare) == int(renderpass::LoadOp::DontCare) &&
              int(MTLLoadActionLoad) == int(renderpass::LoadOp::Load) &&
              int(MTLLoadActionClear) == int(renderpass::LoadOp::Clear));
static_assert(int(MTLStoreActionDontCare) == int(renderpass::StoreOp::DontCare) &&
              int(MTLStoreActionStore) == int(renderpass::StoreOp::Store) &&
              int(MTLStoreActionMultisampleResolve) == int(renderpass::StoreOp::MultisampleResolve) &&
              int(MTLStoreActionStoreAndMultisampleResolve) == int(renderpass::StoreOp::StoreAndMultisampleResolve) &&
              int(MTLStoreActionUnknown) == int(renderpass::StoreOp::Unknown) &&
              int(MTLStoreActionCustomSampleDepthStore) == int(renderpass::StoreOp::CustomSampleDepthStore));

static renderpass::MergeAttachment mergeAttachmentOf(const Attachment &a) {
    return {
        .texture = (__bridge const void *)a.texture,
        .resolveTexture = (__bridge const void *)a.resolveTexture,
        .level = a.level,
        .slice = a.slice,
        .resolveLevel = a.resolveLevel,
        .resolveSlice = a.resolveSlice,
        .load = renderpass::LoadOp(a.load),
        .store = renderpass::StoreOp(a.store),
        .copied = a.texture && a.texture->_copied,
        .memoryless = a.texture && a.texture.storageMode == MTLStorageModeMemoryless,
    };
}

bool RenderPass::canMergeWith(const RenderPass &next, std::span<const std::unique_ptr<PassPart>> ownParts,
                              std::span<const std::unique_ptr<PassPart>> nextParts, bool cbHasIndirectWrites) const {
    auto buildInfo = [&](const RenderPass &rp, std::span<const std::unique_ptr<PassPart>> parts) {
        renderpass::MergePassInfo info;
        info.width = rp._width;
        info.height = rp._height;
        info.layers = rp._layers;
        info.samples = uint32_t(rp._samples);
        info.colors = rp._colors;
        info.promotesDepth16 = rp.promotesDepth16();
        info.hasResolveProblem = rp.problemWithResolves() != nil;
        info.visibilityBuffer = (__bridge const void *)rp._visibility;
        info.hasIndirectWrites = cbHasIndirectWrites;
        info.onlyLoads = rp.onlyLoads();
        VkRect2D drawn = {};
        for (const auto &part : parts) {
            if (!part->queries.empty()) info.hasQueries = true;
            if (!part->updates.empty() || !part->after.empty()) info.hasFenceUpdates = true;
            if (!part->waits.empty() || !part->before.empty()) info.hasFenceWaits = true;
            if (!part->copies.empty()) info.hasCopies = true;
            if (part->hasIndirectWrites) info.hasIndirectWrites = true;
            if (part->hasRenderTargetBarrier) info.hasRenderTargetBarrier = true;
            drawn = join(drawn, part->drawn);
        }
        info.drawn = {drawn.offset.x, drawn.offset.y, drawn.extent.width, drawn.extent.height};
        uint8_t usedColors = 0;
        for (const auto &part : parts) usedColors |= part->usedColors;
        for (uint32_t i = 0; i < rp._colors && i < 8; i++) {
            const Attachment &att = rp._color[i];
            if (att.texture && att.texture.storageMode == MTLStorageModeMemoryless &&
                !(usedColors >> i & 1) && !resolves(att.store) && !(att.load == MTLLoadActionClear && stores(att.store))) {
                info.color[i] = {};
            } else {
                info.color[i] = mergeAttachmentOf(att);
            }
        }
        info.depth = mergeAttachmentOf(rp._depth);
        info.stencil = mergeAttachmentOf(rp._stencil);
        return info;
    };
    const renderpass::MergePassInfo p1 = buildInfo(*this, ownParts);
    const renderpass::MergePassInfo p2 = buildInfo(next, nextParts);
    // Reject merge on any RAW, WAW, or WAR resource hazard between P1 and P2 (pure read-read is safe).
    auto hasCrossPassHazard = [&] {
        for (const auto &part1 : ownParts) {
            for (const auto &entry1 : part1->accesses.entries()) {
                for (const auto &part2 : nextParts) {
                    const Access *acc2 = part2->accesses.lookup(entry1.memory);
                    if (acc2 && (entry1.state.writes || acc2->writes)) return true;
                }
            }
        }
        return false;
    };
    return renderpass::canMergePasses(
        p1, p2,
        [&](const void *rawTex) {
            AdrenoTexture *tex = (__bridge AdrenoTexture *)rawTex;
            if (!tex || !tex->_memory) return false;
            for (const auto &part : nextParts)
                if (part->accesses.contains(tex->_memory)) return true;
            return false;
        },
        hasCrossPassHazard);
}

void RenderPass::mergeWith(const RenderPass &next) {
    auto mergeOne = [](Attachment &a1, const Attachment &a2) {
        if (!a1.texture) return;
        a1.store = a2.store;
        if (resolves(a2.store)) {
            a1.resolveTexture = a2.resolveTexture;
            a1.resolveLevel = a2.resolveLevel;
            a1.resolveSlice = a2.resolveSlice;
            a1.resolveMode = a2.resolveMode;
        }
    };
    for (uint32_t i = 0; i < _colors && i < 8; i++) mergeOne(_color[i], next._color[i]);
    mergeOne(_depth, next._depth);
    mergeOne(_stencil, next._stencil);
}

bool RenderPass::onlyLoads() const {
    bool only = true;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && ((one.load == MTLLoadActionClear && stores(one.store)) || resolves(one.store))) only = false;
    });
    return only;
}

bool RenderPass::promotesDepth16() const {
    return _depth.texture && _depth.texture->_format == VK_FORMAT_D16_UNORM && _stencil.texture;
}

// Turnip resolves depth by its first sample, and Adreno ignores RB_STENCIL_BUFFER_INFO when DEPTH_FORMAT is DEPTH6_16.
NSString *RenderPass::problemWithResolves() const {
    if (_depth.texture && resolves(_depth.store) && _depth.resolveTexture && !_depth.resolveMode)
        return @"a depth resolve filter other than the first sample";
    if (promotesDepth16() && _samples > 1 && !_depth.texture.isMemoryless &&
        (_depth.load == MTLLoadActionLoad || stores(_depth.store)))
        return @"loading or storing a multisampled Depth16Unorm texture with a separate stencil texture";
    return nil;
}

// Drops the colour attachments that no draw touches and the pass leaves as they were, or as nobody may read them: it would still find
// tile memory or memory for them. Core Animation gives each of its passes a memoryless one that few use.
void RenderPass::leaveOutUnused(uint8_t usedColors) {
    for (uint32_t i = 0; i < _colors; i++) {
        Attachment &one = _color[i];
        if (!one.texture) continue;
        const bool cleared = one.load == MTLLoadActionClear;
        if (!(usedColors >> i & 1) && !resolves(one.store) && !(cleared && stores(one.store))) one = {};
        else if (one.texture.storageMode == MTLStorageModeMemoryless && !cleared) {
            one.load = MTLLoadActionClear;             // to zero, as Metal's memoryless textures begin
            one.clear = clearColor({}, one.texture->_shape.pixelFormat);
        }
    }
}

// The GPU moves blocks between memory and its tile memory fast, and anything else by drawing it.
VkRect2D RenderPass::inWholeBlocks(VkRect2D area, const adreno::Device *gpu) const {
    const VkRenderingAreaInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_AREA_INFO};
    VkExtent2D block;
    vkGetRenderingAreaGranularity(gpu->handle, &info, &block);
    const uint32_t x = uint32_t(area.offset.x) / block.width * block.width, y = uint32_t(area.offset.y) / block.height * block.height;
    const uint32_t right = uint32_t(area.offset.x) + area.extent.width, bottom = uint32_t(area.offset.y) + area.extent.height;
    return {{int32_t(x), int32_t(y)},
            {std::min(_width, (right + block.width - 1) / block.width * block.width) - x,
             std::min(_height, (bottom + block.height - 1) / block.height * block.height) - y}};
}

void RenderPass::record(Recording &recording, std::span<PassPart *const> parts) {
    if (recording.failure()) return;
    if (NSString *problem = problemWithResolves()) return recording.fail([@"render pass: " stringByAppendingString:problem]);
    Hazards &hazards = recording.hazards;
    VkCommandBuffer commands = recording.commands();

    bool matters = false;
    VkRect2D drawn = {};
    uint8_t usedColors = 0;
    hazards.beginEncoder();
    for (PassPart *part : parts) {
        matters |= part->commandsMatter();
        drawn = join(drawn, part->drawn);
        usedColors |= part->usedColors;
        part->copies.refresh(recording);
    }
    leaveOutUnused(usedColors);
    Copies targets;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && one.texture->_copied) targets.add(one.texture, stores(one.store));
        if (one.resolveTexture && one.resolveTexture->_copied) targets.add(one.resolveTexture, resolves(one.store));
    });
    targets.refresh(recording);

    const bool partial = onlyLoads();
    const bool promoteDepth16 = promotesDepth16();
    const bool loadShadow = promoteDepth16 && _depth.load == MTLLoadActionLoad && !_depth.texture.isMemoryless;
    const bool storeShadow = promoteDepth16 && stores(_depth.store) && !_depth.texture.isMemoryless;
    const bool resolveShadow = promoteDepth16 && resolves(_depth.store) && _depth.resolveTexture;
    bool shadowWritten = false;
    if (matters || !partial) {
        AdrenoTexture *shadowDepth = nil, *shadowResolve = nil;
        if (promoteDepth16) {
            shadowDepth = shadowDepthFor(recording.device, _depth.texture, _depth.level, _layers, _samples,
                                         !loadShadow && !storeShadow);
            if (!shadowDepth || ![shadowDepth findMemory]) return recording.failWithoutMemoryFor(@"a depth attachment");
            recording.upkeep.retain(shadowDepth);
            if (resolveShadow) {
                shadowResolve = shadowDepthFor(recording.device, _depth.resolveTexture, _depth.resolveLevel, _layers,
                                               VK_SAMPLE_COUNT_1_BIT, false);
                if (!shadowResolve) return recording.failWithoutMemoryFor(@"a depth resolve attachment");
                recording.upkeep.retain(shadowResolve);
            }
        }

        bool found = true;
        forEachAttachment([&](const Attachment &one) {
            if (&one == &_depth && promoteDepth16 && one.texture.isMemoryless) return;
            found &= !one.texture || [one.texture findMemory];
        });
        if (!found) return recording.failWithoutMemoryFor(@"a memoryless texture");

        const VkRect2D area = partial && drawn.extent.width && drawn.extent.height ? inWholeBlocks(drawn, recording.device->_gpu)
                                                                                   : VkRect2D{{0, 0}, {_width, _height}};
        if (loadShadow) {
            hazards.beginScope();
            for (PassPart *part : parts) {
                for (const PassPart::FenceUse &wait : part->waits) {
                    if (wait.fence) recording.waitForFence(wait.fence, bit(UnitTransfer));
                    else hazards.wait(everyUnit, bit(UnitTransfer));
                }
                hazards.wait(part->before);
            }
            recording.upkeep.retain(_depth.texture);
            hazards.access(_depth.texture->_memory, bit(UnitTransfer), 0);
            hazards.access(shadowDepth->_memory, 0, bit(UnitTransfer));
            recording.recordBarrier();
            blitDepth(commands, _depth.texture, _depth.level, _depth.slice, shadowDepth, 0, 0, _layers, area);
        }

        hazards.beginScope();
        for (PassPart *part : parts) {
            for (const PassPart::FenceUse &wait : part->waits) {
                if (wait.fence) recording.waitForFence(wait.fence, wait.units);
                else hazards.wait(everyUnit, wait.units);
            }
            hazards.wait(part->before);
            hazards.access(part->accesses);
            for (const PassPart::Query &query : part->queries) vkCmdResetQueryPool(commands, query.pool, query.index, 1);
        }

        Attachment activeDepth = _depth;
        if (promoteDepth16) {
            activeDepth.texture = shadowDepth;
            activeDepth.level = 0;
            activeDepth.slice = 0;
            if (resolveShadow) {
                activeDepth.resolveTexture = shadowResolve;
                activeDepth.resolveLevel = 0;
                activeDepth.resolveSlice = 0;
            }
            if (_depth.load == MTLLoadActionClear) {
                // Quantize normalized [0, 1] clearDepth to 16-bit unorm (UINT16_MAX = 65535 for VK_FORMAT_D16_UNORM)
                // so in-pass depth comparisons against the D32_SFLOAT shadow target match Depth16Unorm precision.
                const float clamped = std::clamp(_depth.clear.depthStencil.depth, 0.0f, 1.0f);
                activeDepth.clear.depthStencil.depth = std::round(clamped * float(UINT16_MAX)) / float(UINT16_MAX);
            }
        }

        auto trackAttachment = [&](const Attachment &one) {
            if (!one.texture) return;
            // A memoryless one is of no use to anyone after its pass, and the commands do not refer to it: its memory is free for the next.
            if (!one.texture.isMemoryless) recording.upkeep.retain(one.texture);
            hazards.access(one.texture->_memory, one.load == MTLLoadActionLoad ? bit(UnitAttachment) : 0, bit(UnitAttachment));
            if (!resolves(one.store) || !one.resolveTexture) return;
            recording.upkeep.retain(one.resolveTexture);
            hazards.access(one.resolveTexture->_memory, 0, bit(UnitAttachment));
        };
        for (uint32_t i = 0; i < _colors; i++) trackAttachment(_color[i]);
        trackAttachment(activeDepth);
        trackAttachment(_stencil);
        recording.recordBarrier();

        VkRenderingAttachmentInfo colors[8];
        for (uint32_t i = 0; i < _colors; i++) colors[i] = renderingInfo(_color[i], _layers);
        const VkRenderingAttachmentInfo depth = renderingInfo(activeDepth, _layers), stencil = renderingInfo(_stencil, _layers);
        const VkRenderingInfo rendering = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
            // What is not drawn to need not be loaded and stored again, if the pass does nothing else to it.
            .renderArea = area,
            .layerCount = _layers,
            .colorAttachmentCount = _colors,
            .pColorAttachments = colors,
            .pDepthAttachment = activeDepth.texture ? &depth : nullptr,
            .pStencilAttachment = _stencil.texture ? &stencil : nullptr,
        };
        vkCmdBeginRendering(commands, &rendering);
        for (PassPart *part : parts)
            if (part->commandsMatter()) vkCmdExecuteCommands(commands, 1, &part->commands);
        vkCmdEndRendering(commands);

        if (storeShadow || resolveShadow) {
            shadowWritten = true;
            hazards.beginScope();
            if (storeShadow) {
                recording.upkeep.retain(_depth.texture);
                hazards.access(shadowDepth->_memory, bit(UnitTransfer), 0);
                hazards.access(_depth.texture->_memory, 0, bit(UnitTransfer));
            }
            if (resolveShadow) {
                recording.upkeep.retain(_depth.resolveTexture);
                hazards.access(shadowResolve->_memory, bit(UnitTransfer), 0);
                hazards.access(_depth.resolveTexture->_memory, 0, bit(UnitTransfer));
            }
            recording.recordBarrier();
            if (storeShadow) blitDepth(commands, shadowDepth, 0, 0, _depth.texture, _depth.level, _depth.slice, _layers, area);
            if (resolveShadow)
                blitDepth(commands, shadowResolve, 0, 0, _depth.resolveTexture, _depth.resolveLevel, _depth.resolveSlice, _layers, area);
        }

        targets.writeBack(recording);
        for (PassPart *part : parts) part->copies.writeBack(recording);
    } else {
        hazards.beginScope();
        for (PassPart *part : parts) {
            for (const PassPart::FenceUse &wait : part->waits) {
                if (wait.fence) recording.waitForFence(wait.fence, wait.units);
                else hazards.wait(everyUnit, wait.units);
            }
            hazards.wait(part->before);
            hazards.access(part->accesses);
            for (const PassPart::Query &query : part->queries) vkCmdResetQueryPool(commands, query.pool, query.index, 1);
        }
    }

    bool counted = false;
    for (PassPart *part : parts) counted |= !part->queries.empty();
    if (counted) {
        hazards.beginScope();
        hazards.access(_visibility->_memory, 0, bit(UnitTransfer));
        recording.recordBarrier();
        recording.upkeep.retain(_visibility);
    }
    for (PassPart *part : parts) {
        for (const PassPart::Query &query : part->queries)
            adreno::copyResult(commands, query.pool, query.index, _visibility->_address + query.offset);
        for (const PassPart::FenceUse &update : part->updates)
            recording.updateFence(update.fence, update.units | (shadowWritten ? bit(UnitTransfer) : 0));
        hazards.wait(part->after);
        recording.upkeep.absorb(std::move(part->upkeep));
    }
}
