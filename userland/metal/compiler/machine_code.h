// SPDX-License-Identifier: BSD-2-Clause-Patent
// NIR into what the back end loads, by Turnip's compiler. No device is involved.
#pragma once
#include "translator.h"

struct tu_compiler;

namespace compiler {

// Rewrites heap-offset texture/sampler/image accesses to bindless descriptors; promotes verified fragment argument-record slots to set 1.
void promoteDescriptors(nir_shader *shader, const shader::CompiledStage &stage, bool isFragment, uint8_t &usedDirectTextures, uint8_t &usedDirectSamplers);

// Returns true when SHADER has enough instructions, control flow, or barriers that a spill-rollback NIR clone is warranted.
bool mightSpillInDoubleWave(const nir_shader *shader);

class CodeGenerator {
public:
    CodeGenerator();
    ~CodeGenerator();
    const nir_shader_compiler_options *options() const;

    // Consumes the shaders of one Metal stage, in pipeline order: one, or vertex, tessellation control and evaluation. Appends the
    // code of each and completes the header. A maxTotalThreads of zero leaves the limit of a threadgroup open. Returns how often the code
    // reaches private memory.
    unsigned generate(std::vector<nir_shader *> shaders, const shader::CompileKey &, unsigned maxTotalThreads, shader::CompiledStage &, std::vector<uint8_t> &code);

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace compiler
