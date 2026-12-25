// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "machine_code.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <utility>

#include "tu_descriptor_set.h"
#include "tu_shader.h"
#include "util/blob.h"
#include "vk_alloc.h"

namespace compiler {

struct CodeGenerator::State {
    struct fd_dev_id id{};
    struct fd_dev_info info{};
    tu_compiler compiler{};
};

CodeGenerator::CodeGenerator() : state(std::make_unique<State>()) {
    state->id.chip_id = shader::chipID;
    state->info = fd_dev_info(&state->id);
    tu_compiler_options options{};
    options.no_multi_pos = true;                       // or the most views allowed would be what every draw has
    if (tu_compiler_init(&state->compiler, &state->id, &state->info, &options, state->info.props.max_sets - 1, state->info.props.supports_double_threadsize, shader::ucheTrapBase,
                         vk_default_allocator()) != VK_SUCCESS)
        throw Refusal("The GPU's compiler does not start");
}

CodeGenerator::~CodeGenerator() { tu_compiler_finish(&state->compiler); }

const nir_shader_compiler_options *CodeGenerator::options() const { return ir3_get_compiler_options(state->compiler.ir3); }

namespace {

// Slots of the argument record lead to descriptors that exist whether or not the code that uses them runs.
bool fromRecord(nir_def *slot) {
    auto scalar = nir_scalar_resolved(slot, 0);
    while (nir_scalar_is_alu(scalar) && (nir_scalar_alu_op(scalar) == nir_op_u2u32 || nir_scalar_alu_op(scalar) == nir_op_u2u64 || nir_scalar_alu_op(scalar) == nir_op_iadd))
        scalar = nir_scalar_chase_alu_src(scalar, 0);
    return nir_scalar_is_intrinsic(scalar) && nir_scalar_intrinsic_op(scalar) == nir_intrinsic_load_deref &&
           (nir_intrinsic_access(nir_instr_as_intrinsic(nir_def_instr(scalar.def))) & ACCESS_CAN_SPECULATE);
}

struct DescriptorContext {
    const shader::CompiledStage *stage = nullptr;
    bool isFragment = false;
    uint8_t usedDirectTextures = 0;
    uint8_t usedDirectSamplers = 0;
};

bool isFragPushConstWord(nir_scalar s, uint32_t expectedByteOffset) {
    if (!nir_scalar_is_intrinsic(s)) return false;
    auto *intr = nir_instr_as_intrinsic(nir_def_instr(s.def));
    if (intr->intrinsic != nir_intrinsic_load_push_constant || intr->def.bit_size != 32) return false;
    if (!nir_src_is_const(intr->src[0])) return false;
    const uint64_t byteOffset = uint64_t(nir_intrinsic_base(intr)) + nir_src_as_uint(intr->src[0]) + uint64_t(s.comp) * 4;
    return byteOffset == expectedByteOffset;
}

// Verifies that ADDR traces directly back to recordAddress(shader::Stage::Fragment) (push constant at offset 8).
bool isFragmentRecordAddress(nir_def *addr) {
    if (!addr) return false;
    const uint32_t baseOffset = shader::recordAddressOffset(shader::Stage::Fragment);
    const nir_scalar s = nir_scalar_resolved(addr, 0);
    if (nir_scalar_is_intrinsic(s)) {
        auto *intr = nir_instr_as_intrinsic(nir_def_instr(s.def));
        if (intr->intrinsic != nir_intrinsic_load_push_constant || intr->def.bit_size != 64) return false;
        if (!nir_src_is_const(intr->src[0])) return false;
        const uint64_t byteOffset = uint64_t(nir_intrinsic_base(intr)) + nir_src_as_uint(intr->src[0]) + uint64_t(s.comp) * 8;
        return byteOffset == baseOffset;
    }
    if (!nir_scalar_is_alu(s)) return false;
    auto *alu = nir_instr_as_alu(nir_def_instr(s.def));
    if (alu->op == nir_op_pack_64_2x32) {
        nir_def *src = alu->src[0].src.ssa;
        const nir_scalar lo = nir_scalar_resolved(src, alu->src[0].swizzle[0]);
        const nir_scalar hi = nir_scalar_resolved(src, alu->src[0].swizzle[1]);
        return isFragPushConstWord(lo, baseOffset) && isFragPushConstWord(hi, baseOffset + 4);
    }
    if (alu->op == nir_op_pack_64_2x32_split) {
        const nir_scalar lo = nir_scalar_chase_alu_src(s, 0);
        const nir_scalar hi = nir_scalar_chase_alu_src(s, 1);
        return isFragPushConstWord(lo, baseOffset) && isFragPushConstWord(hi, baseOffset + 4);
    }
    return false;
}

// If SLOT is a constant-offset load from the fragment argument record for a direct fragment texture/sampler slot, return its set 1 index.
std::optional<uint32_t> directSlot(const DescriptorContext &ctx, nir_def *slot, bool isTexture) {
    if (!ctx.isFragment || !ctx.stage) return std::nullopt;
    const auto &stage = *ctx.stage;
    if (!(isTexture ? stage.directTextures : stage.directSamplers)) return std::nullopt;
    auto scalar = nir_scalar_resolved(slot, 0);
    while (nir_scalar_is_alu(scalar)) {
        const nir_op op = nir_scalar_alu_op(scalar);
        if (op == nir_op_u2u32 || op == nir_op_u2u64) {
            scalar = nir_scalar_chase_alu_src(scalar, 0);
            continue;
        }
        if (op == nir_op_iadd) {
            const auto s1 = nir_scalar_chase_alu_src(scalar, 1);
            if (nir_scalar_is_const(s1) && nir_scalar_as_uint(s1) == 0) {
                scalar = nir_scalar_chase_alu_src(scalar, 0);
                continue;
            }
        }
        break;
    }
    if (!nir_scalar_is_intrinsic(scalar) || nir_scalar_intrinsic_op(scalar) != nir_intrinsic_load_deref) return std::nullopt;
    auto *load = nir_instr_as_intrinsic(nir_def_instr(scalar.def));
    if (!(nir_intrinsic_access(load) & ACCESS_CAN_SPECULATE)) return std::nullopt;
    nir_deref_instr *deref = nir_src_as_deref(load->src[0]);
    if (!deref || deref->deref_type != nir_deref_type_array || !nir_src_is_const(deref->arr.index)) return std::nullopt;
    if (nir_deref_instr_array_stride(deref) != 4) return std::nullopt;
    nir_deref_instr *parent = nir_deref_instr_parent(deref);
    if (!parent || parent->deref_type != nir_deref_type_cast || !nir_deref_mode_is(parent, nir_var_mem_global)) return std::nullopt;
    if (!isFragmentRecordAddress(parent->parent.ssa)) return std::nullopt;
    const uint64_t index = nir_src_as_uint(deref->arr.index);
    if (index > UINT32_MAX / 4) return std::nullopt;
    const uint32_t offset = uint32_t(index * 4);
    if (isTexture) {
        for (unsigned i = 0; i < shader::directTextureCount; ++i)
            if ((stage.directTextures >> i & 1) && stage.arguments.textureOffset(i) == offset) return i;
        return std::nullopt;
    }
    for (unsigned i = 0; i < shader::directSamplerCount; ++i)
        if ((stage.directSamplers >> i & 1) && stage.arguments.samplerOffset(i) == offset) return shader::directSamplerBase + i;
    for (unsigned i = 0; i < shader::directConstSamplerCount; ++i)
        if ((stage.directSamplers >> (4 + i) & 1) && stage.arguments.samplerOffset(16 + i) == offset)
            return shader::directConstSamplerBase + i;
    return std::nullopt;
}

nir_def *descriptor(nir_builder *b, nir_def *slot) {
    return nir_bindless_resource_ir3(b, 32, slot, .desc_set = 0, .access = fromRecord(slot) ? ACCESS_CAN_SPECULATE : gl_access_qualifier(0));
}

bool useDescriptors(nir_builder *b, nir_instr *instruction, void *data) {
    auto *ctx = static_cast<DescriptorContext *>(data);
    b->cursor = nir_before_instr(instruction);
    if (instruction->type == nir_instr_type_tex) {
        auto *tex = nir_instr_as_tex(instruction);
        int texSrc = -1, sampSrc = -1;
        for (unsigned i = 0; i < tex->num_srcs; ++i) {
            if (tex->src[i].src_type == nir_tex_src_texture_heap_offset) texSrc = int(i);
            else if (tex->src[i].src_type == nir_tex_src_sampler_heap_offset) sampSrc = int(i);
        }
        // Only promote to direct set 1 when both texture and sampler are constant-offset record loads so both share desc_set=1.
        if (texSrc >= 0 && sampSrc >= 0 && ctx) {
            const auto dTex = directSlot(*ctx, tex->src[texSrc].src.ssa, true);
            const auto dSamp = directSlot(*ctx, tex->src[sampSrc].src.ssa, false);
            if (dTex && dSamp) {
                nir_src_rewrite(&tex->src[texSrc].src, nir_bindless_resource_ir3(b, 32, nir_imm_int(b, int(*dTex)), .desc_set = 1, .access = ACCESS_CAN_SPECULATE));
                tex->src[texSrc].src_type = nir_tex_src_texture_handle;
                nir_src_rewrite(&tex->src[sampSrc].src, nir_bindless_resource_ir3(b, 32, nir_imm_int(b, int(*dSamp)), .desc_set = 1, .access = ACCESS_CAN_SPECULATE));
                tex->src[sampSrc].src_type = nir_tex_src_sampler_handle;
                ctx->usedDirectTextures |= uint8_t(1u << *dTex);
                ctx->usedDirectSamplers |= uint8_t(1u << (*dSamp - shader::directSamplerBase));
                return true;
            }
        }
        bool progress = false;
        for (unsigned i = 0; i < tex->num_srcs; ++i) {
            const auto kind = tex->src[i].src_type;
            if (kind != nir_tex_src_texture_heap_offset && kind != nir_tex_src_sampler_heap_offset) continue;
            nir_src_rewrite(&tex->src[i].src, descriptor(b, tex->src[i].src.ssa));
            tex->src[i].src_type = kind == nir_tex_src_texture_heap_offset ? nir_tex_src_texture_handle : nir_tex_src_sampler_handle;
            progress = true;
        }
        return progress;
    }
    if (instruction->type != nir_instr_type_intrinsic) return false;
    auto *image = nir_instr_as_intrinsic(instruction);
    switch (image->intrinsic) {
    case nir_intrinsic_image_heap_load: case nir_intrinsic_image_heap_store: case nir_intrinsic_image_heap_atomic: case nir_intrinsic_image_heap_atomic_swap:
        nir_rewrite_image_intrinsic(image, descriptor(b, image->src[0].ssa), nir_image_intrinsic_type_bindless);
        return true;
    default: return false;
    }
}

}  // namespace

void promoteDescriptors(nir_shader *shader, const shader::CompiledStage &stage, bool isFragment, uint8_t &usedDirectTextures, uint8_t &usedDirectSamplers) {
    DescriptorContext descCtx{.stage = &stage, .isFragment = isFragment};
    NIR_PASS(_, shader, nir_shader_instructions_pass, useDescriptors, nir_metadata_control_flow, &descCtx);
    usedDirectTextures = descCtx.usedDirectTextures;
    usedDirectSamplers = descCtx.usedDirectSamplers;
}

void CodeGenerator::generate(std::vector<nir_shader *> shaders, const shader::CompileKey &key, unsigned maxTotalThreads, shader::CompiledStage &stage, std::vector<uint8_t> &code) {
    auto &compiler = state->compiler;
    nir_shader *nir[MESA_SHADER_STAGES]{};
    tu_shader_key keys[MESA_SHADER_STAGES]{};
    const unsigned requestedWidth = stage.threadExecutionWidth;
    const unsigned doubleWidth = state->info.threadsize_base * 2;
    const shader::CompiledStage initialStage = stage;

    struct CloneGuard {
        nir_shader *clones[MESA_SHADER_STAGES]{};
        void release() {
            for (auto *&c : clones) {
                if (c) {
                    ralloc_free(c);
                    c = nullptr;
                }
            }
        }
        ~CloneGuard() { release(); }
    } saved;

    auto prepareStage = [&](nir_shader *s, tu_shader_key &k, shader::CompiledStage &outStage) {
        const auto which = s->info.stage;
        const unsigned width = state->info.threadsize_base * (k.real_wavesize == IR3_DOUBLE_ONLY ? 2 : 1);
        s->info.api_subgroup_size = s->info.min_subgroup_size = s->info.max_subgroup_size = width;
        if (requestedWidth) splitWaves(s, width, requestedWidth);
        else outStage.threadExecutionWidth = width;
        if (which == MESA_SHADER_COMPUTE) orderThreads(s);
        uint8_t usedDirectTex = 0, usedDirectSamp = 0;
        promoteDescriptors(s, initialStage, which == MESA_SHADER_FRAGMENT, usedDirectTex, usedDirectSamp);
        if (which == MESA_SHADER_FRAGMENT) {
            outStage.directTextures = usedDirectTex;
            outStage.directSamplers = usedDirectSamp;
        }
        tu_preprocess_nir(&compiler, s, &k);
    };

    const bool allowRollback = requestedWidth != doubleWidth;
    for (auto *s : shaders) {
        const auto which = s->info.stage;
        nir[which] = s;
        auto &k = keys[which];
        if (key.amplification > 1) k.multiview_mask = (1u << key.amplification) - 1;
        if (which == MESA_SHADER_FRAGMENT) {           // as Turnip fills it for dynamic rendering with colour input attachments only
            k.dynamic_renderpass = true;
            k.read_only_input_attachments = uint16_t(~BITFIELD_MASK(TU_DYN_INPUT_ATT_OFFSET + MAX_RTS));
        }
        tu_shader_key_subgroup_size(&k, false, false, nullptr, &compiler);
        if (allowRollback && (shaders.size() > 1 || k.real_wavesize != IR3_SINGLE_ONLY))
            saved.clones[which] = nir_shader_clone(nullptr, s);
        prepareStage(s, k, stage);
    }

    tu_pipeline_layout layout{};
    layout.push_constant_size = shader::pushConstantBytes;
    tu_shader *compiled[MESA_SHADER_STAGES]{};
    VkPipelineCreationFeedback feedback[MESA_SHADER_STAGES]{};
    const VkResult result = tu_compile_nir(&compiler, nir, keys, &layout, nullptr, false, compiled, nullptr, feedback);

    // Clean-room zero-spill rollback: if IR3_DOUBLE_ONLY spilled to private memory (pvtmem_size > 0), retry once with
    // IR3_SINGLE_ONLY (2x register budget per thread) and adopt it whenever spill is eliminated or cut by more than 50%.
    auto stageSpill = [](const tu_shader *s) -> uint32_t {
        if (!s || !s->variant) return 0;
        uint32_t spill = s->variant->pvtmem_size;
        if (s->variant->binning) spill = std::max(spill, s->variant->binning->pvtmem_size);
        return spill;
    };
    if (result == VK_SUCCESS && allowRollback) {
        bool shouldRetry = false;
        uint32_t origSpill = 0;
        for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
            const uint32_t spill = stageSpill(compiled[i]);
            origSpill += spill;
            if (spill > 0 && keys[i].real_wavesize != IR3_SINGLE_ONLY && saved.clones[i]) shouldRetry = true;
        }
        if (shouldRetry) {
            nir_shader *retryNir[MESA_SHADER_STAGES]{};
            tu_shader_key retryKeys[MESA_SHADER_STAGES]{};
            shader::CompiledStage retryStage = initialStage;
            for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
                if (!saved.clones[i]) continue;
                retryNir[i] = std::exchange(saved.clones[i], nullptr);
                retryKeys[i] = keys[i];
                if (stageSpill(compiled[i]) > 0 && retryKeys[i].real_wavesize != IR3_SINGLE_ONLY)
                    retryKeys[i].api_wavesize = retryKeys[i].real_wavesize = IR3_SINGLE_ONLY;
                prepareStage(retryNir[i], retryKeys[i], retryStage);
            }
            tu_shader *retryCompiled[MESA_SHADER_STAGES]{};
            VkPipelineCreationFeedback retryFeedback[MESA_SHADER_STAGES]{};
            const VkResult retryResult = tu_compile_nir(&compiler, retryNir, retryKeys, &layout, nullptr, false, retryCompiled, nullptr, retryFeedback);
            uint32_t retrySpill = 0;
            for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) retrySpill += stageSpill(retryCompiled[i]);
            if (retryResult == VK_SUCCESS && (retrySpill == 0 || retrySpill * 2 < origSpill)) {
                for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
                    if (compiled[i]) tu_shader_free(compiled[i], compiler.alloc);
                    compiled[i] = retryCompiled[i];
                }
                stage.threadExecutionWidth = retryStage.threadExecutionWidth;
                stage.directTextures = retryStage.directTextures;
                stage.directSamplers = retryStage.directSamplers;
            } else {
                for (auto *s : retryCompiled)
                    if (s) tu_shader_free(s, compiler.alloc);
            }
        }
    }
    // Release any unconsumed NIR clones before allocating output blobs to keep peak RSS bounded inside MTLCompilerService.
    saved.release();

    unsigned written = 0;
    for (auto *s : compiled) {
        if (!s) continue;
        if (result == VK_SUCCESS) {
            blob bytes;
            blob_init(&bytes);
            tu_shader_write(s, &bytes);
            stage.codeBytes[written++] = bytes.size;
            code.insert(code.end(), bytes.data, bytes.data + bytes.size);
            blob_finish(&bytes);
            if (s->variant->type == MESA_SHADER_COMPUTE)
                stage.maxTotalThreads = std::min<unsigned>(maxTotalThreads, s->variant->info.max_waves * s->variant->info.subgroup_size);
        }
        tu_shader_free(s, compiler.alloc);
    }
    if (result != VK_SUCCESS) throw Refusal("The GPU's compiler does not take this function");
}

}  // namespace compiler
