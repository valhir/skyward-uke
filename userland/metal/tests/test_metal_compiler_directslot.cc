// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z45 ASan/UBSan offline A735 (FD735, chipID=0x43030b00) compiler unit test verifying:
//   1. directSlot() provenance: ONLY fragment recordAddress (push constant offset 8, stride 4) promotes to set 1;
//      dereferenceable constant argument buffers, vertex record loads (offset 0), and wrong-stride casts stay set 0!
//   2. Clean-room ir3 zero-spill rollback: IR3_DOUBLE_ONLY -> IR3_SINGLE_ONLY when pvtmem_size > 0!
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "tu_shader.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_shader.h"
#include "compiler/nir/nir_builder.h"
#include "vk_alloc.h"
#include "../shader_abi.h"
#include "../compiler/machine_code.h"

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                           \
        }                                                                                       \
    } while (0)

namespace {

enum class SlotSource {
    FragmentRecordPack,
    FragmentRecordSplit,
    ArgBufferConstant,      // Z44 false-positive crash case!
    VertexRecordOffset0,
    WrongStrideCast,
};

nir_shader *makeFragWithSource(const nir_shader_compiler_options *options, SlotSource source, uint32_t texOffset, uint32_t sampOffset) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options, "directslot_test");
    nir_shader *s = b.shader;

    nir_variable *uvVar = nir_variable_create(s, nir_var_shader_in, glsl_vec2_type(), "uv");
    uvVar->data.location = VARYING_SLOT_VAR0;
    uvVar->data.interpolation = INTERP_MODE_SMOOTH;
    nir_def *uv = nir_load_var(&b, uvVar);

    const auto access = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER | ACCESS_CAN_SPECULATE);
    nir_def *baseAddr = nullptr;
    unsigned stride = 4;

    switch (source) {
    case SlotSource::FragmentRecordPack: {
        nir_def *pc = nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Fragment)),
                                             .base = 0, .range = shader::pushConstantBytes(false));
        baseAddr = nir_pack_64_2x32(&b, pc);
        break;
    }
    case SlotSource::FragmentRecordSplit: {
        nir_def *pc = nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Fragment)),
                                             .base = 0, .range = shader::pushConstantBytes(false));
        baseAddr = nir_pack_64_2x32_split(&b, nir_channel(&b, pc, 0), nir_channel(&b, pc, 1));
        break;
    }
    case SlotSource::ArgBufferConstant: {
        // Load buffer(0)'s 64-bit GPU address from the fragment record, then load texture/sampler MTLResourceIDs
        // from that dereferenceable constant argument buffer at offsets matching texOffset/sampOffset!
        nir_def *recAddr = nir_pack_64_2x32(
            &b, nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Fragment)),
                                       .base = 0, .range = shader::pushConstantBytes(false)));
        nir_deref_instr *rec = nir_build_deref_cast_with_alignment(
            &b, recAddr, nir_var_mem_global, glsl_array_type(glsl_uvec2_type(), 0, 4), 0, 16, 0);
        nir_def *bufWords = nir_load_deref_with_access(&b, nir_build_deref_array(&b, rec, nir_imm_int64(&b, 0)), access);
        baseAddr = nir_pack_64_2x32(&b, bufWords);
        break;
    }
    case SlotSource::VertexRecordOffset0: {
        nir_def *pc = nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Vertex)),
                                             .base = 0, .range = shader::pushConstantBytes(false));
        baseAddr = nir_pack_64_2x32(&b, pc);
        break;
    }
    case SlotSource::WrongStrideCast: {
        nir_def *pc = nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Fragment)),
                                             .base = 0, .range = shader::pushConstantBytes(false));
        baseAddr = nir_pack_64_2x32(&b, pc);
        stride = 8;
        break;
    }
    }

    nir_deref_instr *arr = nir_build_deref_cast_with_alignment(
        &b, baseAddr, nir_var_mem_global, glsl_array_type(glsl_uint_type(), 0, stride), 0, 16, 0);
    nir_def *texSlot = nir_load_deref_with_access(&b, nir_build_deref_array(&b, arr, nir_imm_int64(&b, texOffset / 4)), access);
    nir_def *sampSlot = nir_load_deref_with_access(&b, nir_build_deref_array(&b, arr, nir_imm_int64(&b, sampOffset / 4)), access);

    nir_tex_instr *tex = nir_tex_instr_create(s, 3);
    tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
    tex->dest_type = nir_type_float32;
    tex->op = nir_texop_tex;
    tex->coord_components = 2;
    tex->src[0] = {nir_src_for_ssa(uv), nir_tex_src_coord};
    tex->src[1] = {nir_src_for_ssa(texSlot), nir_tex_src_texture_heap_offset};
    tex->src[2] = {nir_src_for_ssa(sampSlot), nir_tex_src_sampler_heap_offset};
    nir_def_init(&tex->instr, &tex->def, 4, 32);
    nir_builder_instr_insert(&b, &tex->instr);

    nir_variable *outVar = nir_variable_create(s, nir_var_shader_out, glsl_vec4_type(), "color");
    outVar->data.location = FRAG_RESULT_DATA0;
    nir_store_var(&b, outVar, &tex->def, 0xf);
    return s;
}

unsigned findTexDescSet(nir_shader *s) {
    nir_foreach_function_impl(impl, s) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type != nir_instr_type_tex) continue;
                auto *tex = nir_instr_as_tex(instr);
                for (unsigned i = 0; i < tex->num_srcs; i++) {
                    if (tex->src[i].src_type == nir_tex_src_texture_handle) {
                        auto *intr = nir_instr_as_intrinsic(nir_def_instr(tex->src[i].src.ssa));
                        return nir_intrinsic_desc_set(intr);
                    }
                }
            }
        }
    }
    return 999;
}

// Builds a compute shader with N live 32-bit SSA values across a workgroup barrier to exercise register pressure & zero-spill rollback.
nir_shader *makeComputeWithLiveRegs(const nir_shader_compiler_options *options, unsigned liveCount, bool withBarrier) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options, "spill_rollback_test");
    nir_shader *s = b.shader;
    s->info.workgroup_size[0] = 256;
    s->info.workgroup_size[1] = 1;
    s->info.workgroup_size[2] = 1;

    nir_def *recAddr = nir_pack_64_2x32(
        &b, nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Compute)),
                                   .base = 0, .range = shader::pushConstantBytes(false)));
    nir_deref_instr *rec = nir_build_deref_cast_with_alignment(
        &b, recAddr, nir_var_mem_global, glsl_array_type(glsl_uvec2_type(), 0, 4), 0, 16, 0);
    const auto ro = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER | ACCESS_CAN_SPECULATE);
    nir_def *bufAddr = nir_pack_64_2x32(&b, nir_load_deref_with_access(&b, nir_build_deref_array(&b, rec, nir_imm_int64(&b, 0)), ro));

    nir_def *gid = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
    nir_deref_instr *buf = nir_build_deref_cast_with_alignment(
        &b, bufAddr, nir_var_mem_global, glsl_array_type(glsl_float_type(), 0, 4), 0, 4, 0);

    std::vector<nir_def *> vals;
    vals.reserve(liveCount);
    for (unsigned i = 0; i < liveCount; ++i) {
        nir_def *idx = nir_u2u64(&b, nir_iadd_imm(&b, nir_imul_imm(&b, gid, liveCount), int(i)));
        vals.push_back(nir_load_deref(&b, nir_build_deref_array(&b, buf, idx)));
    }
    if (withBarrier) {
        nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP, .memory_scope = SCOPE_WORKGROUP,
                    .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_mem_global);
    }
    nir_def *acc = nir_imm_float(&b, 1.0f);
    for (unsigned i = 0; i < liveCount; ++i) acc = nir_fadd(&b, acc, vals[i]);
    for (unsigned i = 0; i < liveCount; ++i) {
        nir_def *outVal = nir_fmul(&b, vals[i], acc);
        nir_def *idx = nir_u2u64(&b, nir_iadd_imm(&b, nir_imul_imm(&b, gid, liveCount), int(i)));
        nir_store_deref(&b, nir_build_deref_array(&b, buf, idx), outVal, 1);
    }
    return s;
}

}  // namespace

int main() {
    compiler::CodeGenerator gen;
    const nir_shader_compiler_options *opts = gen.options();

    shader::CompiledStage st{};
    st.arguments.buffers = 1u << 0;
    st.arguments.textures[0] = 1ull << 0;
    st.arguments.samplers = 1u << 0;
    st.directTextures = 1u << 0;
    st.directSamplers = 1u << 0;
    const uint32_t texOff = st.arguments.textureOffset(0);   // 8
    const uint32_t sampOff = st.arguments.samplerOffset(0);  // 12

    // 1A: True positive (pack_64_2x32 of Fragment push constant offset 8) -> set 1.
    {
        nir_shader *fs = makeFragWithSource(opts, SlotSource::FragmentRecordPack, texOff, sampOff);
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 1 && ds == 1);
        CHECK(findTexDescSet(fs) == 1);
        ralloc_free(fs);
    }

    // 1B: True positive (pack_64_2x32_split of Fragment push constant offset 8, 12) -> set 1.
    {
        nir_shader *fs = makeFragWithSource(opts, SlotSource::FragmentRecordSplit, texOff, sampOff);
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 1 && ds == 1);
        CHECK(findTexDescSet(fs) == 1);
        ralloc_free(fs);
    }

    // 1C: CRITICAL Z44 CRASH FIX — dereferenceable constant ArgumentBuffer at matching byte offsets MUST stay set 0!
    {
        nir_shader *fs = makeFragWithSource(opts, SlotSource::ArgBufferConstant, texOff, sampOff);
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 0 && ds == 0);
        CHECK(findTexDescSet(fs) == 0);
        ralloc_free(fs);
    }

    // 1D: Vertex record address (push constant offset 0) MUST NOT promote in fragment shader!
    {
        nir_shader *fs = makeFragWithSource(opts, SlotSource::VertexRecordOffset0, texOff, sampOff);
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 0 && ds == 0);
        CHECK(findTexDescSet(fs) == 0);
        ralloc_free(fs);
    }

    // 1E: Wrong array stride (8 instead of 4) MUST NOT promote!
    {
        nir_shader *fs = makeFragWithSource(opts, SlotSource::WrongStrideCast, texOff, sampOff);
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 0 && ds == 0);
        CHECK(findTexDescSet(fs) == 0);
        ralloc_free(fs);
    }

    // 2A: Low-register compute shader compiles cleanly without spill (FD735 threadsize_base == 64).
    {
        shader::CompileKey key{.stage = shader::Stage::Compute};
        shader::CompiledStage csStage{};
        csStage.arguments.buffers = 1u << 0;
        std::vector<uint8_t> code;
        gen.generate({makeComputeWithLiveRegs(opts, 4, false)}, key, 1024, csStage, code);
        CHECK(!code.empty());
        CHECK(csStage.threadExecutionWidth == 64);
        CHECK(csStage.maxTotalThreads >= 256);
    }

    // 2B: High-register barrier compute shader (spills under IR3_SINGLE_OR_DOUBLE barrier budget -> clean-room zero-spill rollback to IR3_SINGLE_ONLY).
    {
        shader::CompileKey key{.stage = shader::Stage::Compute};
        shader::CompiledStage csStage{};
        csStage.arguments.buffers = 1u << 0;
        std::vector<uint8_t> code;
        gen.generate({makeComputeWithLiveRegs(opts, 110, true)}, key, 1024, csStage, code);
        CHECK(!code.empty());
        CHECK(csStage.threadExecutionWidth == 64);
        CHECK(csStage.codeBytes[0] == code.size());
    }

    // 2C: Full CodeGenerator::generate end-to-end check on fragment ArgBuffer false-positive -> directTextures/directSamplers stay 0!
    {
        shader::CompileKey key{.stage = shader::Stage::Fragment};
        shader::CompiledStage fsStage = st;
        std::vector<uint8_t> code;
        gen.generate({makeFragWithSource(opts, SlotSource::ArgBufferConstant, texOff, sampOff)}, key, 1024, fsStage, code);
        CHECK(!code.empty());
        CHECK(fsStage.directTextures == 0 && fsStage.directSamplers == 0);
    }

    // 2D: Full CodeGenerator::generate end-to-end check on verified fragment record load -> directTextures==1, directSamplers==1!
    {
        shader::CompileKey key{.stage = shader::Stage::Fragment};
        shader::CompiledStage fsStage = st;
        std::vector<uint8_t> code;
        gen.generate({makeFragWithSource(opts, SlotSource::FragmentRecordPack, texOff, sampOff)}, key, 1024, fsStage, code);
        CHECK(!code.empty());
        CHECK(fsStage.directTextures == 1 && fsStage.directSamplers == 1);
    }

    std::printf("PASS: test_metal_compiler_directslot (provenance_pack=set1, provenance_split=set1, argbuf=set0, vertex_rec=set0, bad_stride=set0, e2e_argbuf=0, e2e_direct=1, spill_rollback_ok)\n");
    return 0;
}
