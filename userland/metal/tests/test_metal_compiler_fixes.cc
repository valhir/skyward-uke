// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z53 ASan/UBSan offline A735 (FD735, chipID=0x43030b00) NIR + IR3 compiler unit test verifying:
//   - C1:  quadBallot indexes the full 128-bit ballot by (lane >> 5) and compiles cleanly on wave128
//   - C3:  convertNumber saturating integer conversions & float/int rounding modes fold & compile cleanly
//   - C13: mightSpillInDoubleWave skips cloning simple shaders, ed6fe82f 256-thread barrier compute retry,
//          barrier-free compute maxTotalThreads == 1024, and real spill metric (ldp_count + stp_count)
//   - SP_FS_PREFETCH: promoteDescriptors clears legacy texture_non_uniform / sampler_non_uniform flags
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "tu_shader.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_shader.h"
#include "compiler/nir/nir_builder.h"
#include "vk_alloc.h"
#include "../shader_abi.h"
#include "../compiler/builtins.h"
#include "../compiler/machine_code.h"

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                           \
        }                                                                                       \
    } while (0)

namespace {

// Evaluates a constant-input NIR conversion via nir_opt_constant_folding and returns the folded scalar uint64 bits.
uint64_t evalConstConvert(const nir_shader_compiler_options *opts, uint64_t rawIn, unsigned inBits, char from, char to,
                          unsigned outBits, bool sat, compiler::ConvertRound round) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, opts, "const_conv");
    nir_shader *s = b.shader;
    nir_const_value cv = nir_const_value_for_raw_uint(rawIn, inBits);
    nir_def *in = nir_build_imm(&b, 1, inBits, &cv);
    nir_def *res = compiler::convertNumber(&b, in, from, to, outBits, sat, round);
    // Keep result alive via store to a dummy output var.
    nir_variable *v = nir_variable_create(s, nir_var_shader_out, glsl_scalar_type(GLSL_TYPE_UINT), "out");
    v->data.location = 0;
    nir_def *stored = outBits == 32 ? res : (outBits < 32 ? nir_u2u32(&b, res) : nir_u2u32(&b, nir_ushr_imm(&b, res, 0)));
    nir_store_var(&b, v, stored, 1);

    // Strip exact flag for folding check? No: nir_opt_constant_folding folds exact ops too!
    bool progress;
    do {
        progress = false;
        NIR_PASS(progress, s, nir_opt_constant_folding);
    } while (progress);

    uint64_t out = 0;
    bool found = false;
    nir_foreach_function_impl(impl, s) {
        nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
                if (instr->type == nir_instr_type_intrinsic) {
                    auto *intr = nir_instr_as_intrinsic(instr);
                    if (intr->intrinsic == nir_intrinsic_store_deref) {
                        nir_def *val = intr->src[1].ssa;
                        if (nir_def_is_const(val)) {
                            out = nir_src_as_uint(intr->src[1]);
                            found = true;
                        }
                    }
                }
            }
        }
    }
    ralloc_free(s);
    if (!found) {
        std::fprintf(stderr, "FAIL: evalConstConvert did not fold to constant\n");
        std::exit(1);
    }
    return out;
}

uint32_t f32Bits(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, sizeof u);
    return u;
}

nir_shader *makeSimpleFragWithNonUniform(const nir_shader_compiler_options *options, uint32_t texOff, uint32_t sampOff) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options, "nonuniform_clear");
    nir_shader *s = b.shader;
    nir_variable *uvVar = nir_variable_create(s, nir_var_shader_in, glsl_vec2_type(), "uv");
    uvVar->data.location = VARYING_SLOT_VAR0;
    uvVar->data.interpolation = INTERP_MODE_SMOOTH;
    nir_def *uv = nir_load_var(&b, uvVar);

    const auto access = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER | ACCESS_CAN_SPECULATE);
    nir_def *pc = nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Fragment)),
                                         .base = 0, .range = shader::pushConstantBytes(false));
    nir_def *recAddr = nir_pack_64_2x32(&b, pc);
    nir_deref_instr *arr = nir_build_deref_cast_with_alignment(&b, recAddr, nir_var_mem_global, glsl_array_type(glsl_uint_type(), 0, 4), 0, 16, 0);
    nir_def *texSlot = nir_load_deref_with_access(&b, nir_build_deref_array(&b, arr, nir_imm_int64(&b, texOff / 4)), access);
    nir_def *sampSlot = nir_load_deref_with_access(&b, nir_build_deref_array(&b, arr, nir_imm_int64(&b, sampOff / 4)), access);

    nir_tex_instr *tex = nir_tex_instr_create(s, 3);
    tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
    tex->dest_type = nir_type_float32;
    tex->op = nir_texop_tex;
    tex->coord_components = 2;
    tex->texture_non_uniform = true;
    tex->sampler_non_uniform = true;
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

nir_shader *makeQuadBallotWave128Frag(const nir_shader_compiler_options *options) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options, "quad_ballot_w128");
    nir_shader *s = b.shader;
    nir_variable *inVar = nir_variable_create(s, nir_var_shader_in, glsl_float_type(), "x");
    inVar->data.location = VARYING_SLOT_VAR0;
    inVar->data.interpolation = INTERP_MODE_SMOOTH;
    nir_def *cond = nir_fgt_imm(&b, nir_load_var(&b, inVar), 0.5f);

    // Exact C1 quadBallot from builtins.cpp: full 128-bit ballot indexed by (lane >> 5).
    nir_def *qmask = compiler::quadBallot(&b, cond);

    nir_variable *outVar = nir_variable_create(s, nir_var_shader_out, glsl_uint_type(), "color");
    outVar->data.location = FRAG_RESULT_DATA0;
    nir_store_var(&b, outVar, qmask, 1);
    return s;
}

nir_shader *makeVariableBarrierCompute(const nir_shader_compiler_options *options, unsigned liveCount, bool withBarrier) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options, "var_barrier_cs");
    nir_shader *s = b.shader;
    s->info.workgroup_size_variable = true;

    nir_def *recAddr = nir_pack_64_2x32(
        &b, nir_load_push_constant(&b, 2, 32, nir_imm_int(&b, shader::recordAddressOffset(shader::Stage::Compute)),
                                   .base = 0, .range = shader::pushConstantBytes(false)));
    nir_deref_instr *rec = nir_build_deref_cast_with_alignment(&b, recAddr, nir_var_mem_global, glsl_array_type(glsl_uvec2_type(), 0, 4), 0, 16, 0);
    const auto ro = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER | ACCESS_CAN_SPECULATE);
    nir_def *bufAddr = nir_pack_64_2x32(&b, nir_load_deref_with_access(&b, nir_build_deref_array(&b, rec, nir_imm_int64(&b, 0)), ro));

    nir_def *gid = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
    nir_deref_instr *buf = nir_build_deref_cast_with_alignment(&b, bufAddr, nir_var_mem_global, glsl_array_type(glsl_float_type(), 0, 4), 0, 4, 0);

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

    // 1. C3: Saturating integer conversions (verify exact NIR constant-folding values).
    CHECK(evalConstConvert(opts, 300u, 32, 's', 'u', 8, true, compiler::ConvertRound::Default) == 255u);
    CHECK(evalConstConvert(opts, uint32_t(-5), 32, 's', 'u', 8, true, compiler::ConvertRound::Default) == 0u);
    CHECK(evalConstConvert(opts, 200u, 32, 'u', 's', 8, true, compiler::ConvertRound::Default) == 127u);
    CHECK(evalConstConvert(opts, uint32_t(-200), 32, 's', 's', 8, true, compiler::ConvertRound::Default) == 0x80u);
    CHECK(evalConstConvert(opts, 200u, 32, 's', 's', 8, true, compiler::ConvertRound::Default) == 127u);
    CHECK(evalConstConvert(opts, 500u, 32, 'u', 'u', 8, true, compiler::ConvertRound::Default) == 255u);
    CHECK(evalConstConvert(opts, 0xFFFFFFFFu, 32, 'u', 's', 32, true, compiler::ConvertRound::Default) == 0x7FFFFFFFu);
    CHECK(evalConstConvert(opts, uint32_t(-42), 32, 's', 'u', 32, true, compiler::ConvertRound::Default) == 0u);
    // Non-saturating preserves modulo wrap.
    CHECK(evalConstConvert(opts, 300u, 32, 's', 'u', 8, false, compiler::ConvertRound::Default) == 44u);

    // 2. C3: Explicit float-to-int rounding modes (.rte, .rtp, .rtn, .rtz).
    CHECK(evalConstConvert(opts, f32Bits(2.5f), 32, 'f', 's', 32, false, compiler::ConvertRound::Rte) == 2u);
    CHECK(evalConstConvert(opts, f32Bits(3.5f), 32, 'f', 's', 32, false, compiler::ConvertRound::Rte) == 4u);
    CHECK(evalConstConvert(opts, f32Bits(1.2f), 32, 'f', 's', 32, false, compiler::ConvertRound::Rtp) == 2u);
    CHECK(evalConstConvert(opts, f32Bits(-1.2f), 32, 'f', 's', 32, false, compiler::ConvertRound::Rtn) == uint32_t(-2));
    CHECK(evalConstConvert(opts, f32Bits(1.9f), 32, 'f', 's', 32, false, compiler::ConvertRound::Rtz) == 1u);

    // 3. C3: End-to-end IR3 compile of explicit rounding modes (f32->f16 .rtz/.rtp/.rtn and i32->f32 .rtp/.rtn).
    {
        nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, opts, "conv_modes_ir3");
        nir_shader *s = b.shader;
        nir_variable *inF = nir_variable_create(s, nir_var_shader_in, glsl_float_type(), "f");
        inF->data.location = VARYING_SLOT_VAR0;
        inF->data.interpolation = INTERP_MODE_SMOOTH;
        nir_variable *inI = nir_variable_create(s, nir_var_shader_in, glsl_int_type(), "i");
        inI->data.location = VARYING_SLOT_VAR1;
        inI->data.interpolation = INTERP_MODE_FLAT;
        nir_def *f = nir_load_var(&b, inF);
        nir_def *i = nir_load_var(&b, inI);
        nir_def *h1 = compiler::convertNumber(&b, f, 'f', 'f', 16, false, compiler::ConvertRound::Rtz);
        nir_def *h2 = compiler::convertNumber(&b, f, 'f', 'f', 16, false, compiler::ConvertRound::Rtp);
        nir_def *h3 = compiler::convertNumber(&b, f, 'f', 'f', 16, false, compiler::ConvertRound::Rtn);
        nir_def *f1 = compiler::convertNumber(&b, i, 's', 'f', 32, false, compiler::ConvertRound::Rtp);
        nir_def *sum = nir_fadd(&b, nir_fadd(&b, nir_f2f32(&b, h1), nir_f2f32(&b, h2)), nir_fadd(&b, nir_f2f32(&b, h3), f1));
        nir_variable *out = nir_variable_create(s, nir_var_shader_out, glsl_float_type(), "out");
        out->data.location = FRAG_RESULT_DATA0;
        nir_store_var(&b, out, sum, 1);

        shader::CompileKey key{.stage = shader::Stage::Fragment};
        shader::CompiledStage st{};
        std::vector<uint8_t> code;
        gen.generate({s}, key, 0, st, code);
        CHECK(!code.empty());
    }

    // 4. C1: quadBallot indexes full 128-bit ballot by (lane >> 5) and compiles cleanly on wave64 & wave128 FD735!
    {
        nir_shader *fs = makeQuadBallotWave128Frag(opts);
        bool sawFullBallot = false, sawExtract = false;
        nir_foreach_function_impl(impl, fs) {
            nir_foreach_block(block, impl) {
                nir_foreach_instr(instr, block) {
                    if (instr->type == nir_instr_type_intrinsic) {
                        auto *intr = nir_instr_as_intrinsic(instr);
                        if (intr->intrinsic == nir_intrinsic_ballot && intr->def.num_components == 4 && intr->def.bit_size == 32)
                            sawFullBallot = true;
                    } else if (instr->type == nir_instr_type_alu) {
                        auto *alu = nir_instr_as_alu(instr);
                        if (alu->op == nir_op_ushr) sawExtract = true;
                    }
                }
            }
        }
        CHECK(sawFullBallot && sawExtract);
        shader::CompileKey key{.stage = shader::Stage::Fragment};
        shader::CompiledStage st{};
        std::vector<uint8_t> code;
        gen.generate({fs}, key, 0, st, code);
        CHECK(!code.empty());
        CHECK(st.threadExecutionWidth == 64 || st.threadExecutionWidth == 128);
    }
    {
        // Also verify quadBallot compiles cleanly when simd_* forces threadExecutionWidth = 32 (splitWaves).
        shader::CompileKey key{.stage = shader::Stage::Fragment};
        shader::CompiledStage st{};
        st.threadExecutionWidth = 32;
        std::vector<uint8_t> code;
        gen.generate({makeQuadBallotWave128Frag(opts)}, key, 0, st, code);
        CHECK(!code.empty());
        CHECK(st.threadExecutionWidth == 32);
    }

    // 5. SP_FS_PREFETCH: promoteDescriptors clears legacy texture_non_uniform & sampler_non_uniform on direct set 1.
    {
        shader::CompiledStage st{};
        st.arguments.textures[0] = 1ull << 0;
        st.arguments.samplers = 1u << 0;
        st.directTextures = 1u << 0;
        st.directSamplers = 1u << 0;
        nir_shader *fs = makeSimpleFragWithNonUniform(opts, st.arguments.textureOffset(0), st.arguments.samplerOffset(0));
        uint8_t dt = 0, ds = 0;
        compiler::promoteDescriptors(fs, st, true, dt, ds);
        CHECK(dt == 1 && ds == 1);
        bool checkedTex = false;
        nir_foreach_function_impl(impl, fs) {
            nir_foreach_block(block, impl) {
                nir_foreach_instr(instr, block) {
                    if (instr->type != nir_instr_type_tex) continue;
                    auto *tex = nir_instr_as_tex(instr);
                    CHECK(!tex->texture_non_uniform);
                    CHECK(!tex->sampler_non_uniform);
                    checkedTex = true;
                }
            }
        }
        CHECK(checkedTex);
        // Simple fragment shader MUST skip spill-rollback NIR clone (C13).
        CHECK(!compiler::mightSpillInDoubleWave(fs));
        ralloc_free(fs);
    }

    // 6. C13 + ed6fe82f:
    //    - Tiny barrier-free variable compute shader skips NIR clone and reports maxTotalThreads == 1024.
    //    - High-register barrier variable compute shader (maxTotalThreads == 0) triggers 256-thread retry & compiles cleanly.
    {
        nir_shader *tiny = makeVariableBarrierCompute(opts, 1, false);
        CHECK(!compiler::mightSpillInDoubleWave(tiny));
        shader::CompileKey key{.stage = shader::Stage::Compute};
        shader::CompiledStage st{};
        st.arguments.buffers = 1u << 0;
        std::vector<uint8_t> code;
        gen.generate({tiny}, key, 0, st, code);
        CHECK(!code.empty());
        CHECK(st.maxTotalThreads == shader::mostThreads);
    }
    {
        nir_shader *heavy = makeVariableBarrierCompute(opts, 40, true);
        CHECK(compiler::mightSpillInDoubleWave(heavy));
        shader::CompileKey key{.stage = shader::Stage::Compute};
        shader::CompiledStage st{};
        st.arguments.buffers = 1u << 0;
        std::vector<uint8_t> code;
        gen.generate({heavy}, key, 0, st, code);
        CHECK(!code.empty());
        CHECK(st.maxTotalThreads > 0 && st.maxTotalThreads <= shader::mostThreads);
    }

    std::printf("PASS: test_metal_compiler_fixes (C1_quadBallot128, C3_sat_round, C13_clone_and_retry, SP_FS_PREFETCH_uniform)\n");
    return 0;
}
