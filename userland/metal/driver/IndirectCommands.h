// SPDX-License-Identifier: BSD-2-Clause-Patent
// Indirect command buffers. When TURNIP_METAL_ICB_MODE is "1"/"stage1" (default) or "2"/"stage2", draws are the PM4 packets of a
// shader::DrawCommands (A7XX register layout), which the CPU and shaders write alike and the GPU runs where they lie via IB3.
// TURNIP_METAL_ICB_MODE="0"/"cpu" selects the safe CPU-replay fallback. Shaders cannot write dispatches: those stay CPU-replayed.
//
// SM8635 Adreno 735 (gen7_11_0) SQE runtime behaviors 待对照 muyu 实时 FDT/厂商模块核实:
//   H1: IB3 + SDS depth; H2: CP_INDIRECT_BUFFER_CHAIN (0x57) at IB3 (gated behind stage2);
//   H3: 3-src 64-bit CP_MEM_TO_MEM (0x73) under BV+BR (gated behind stage2);
//   H4: mid-IB3 Type4 SP_SHARED_CONSTANT_GFX (0xab40) updates with OPC_STSC preamble reloads.
#pragma once
#import "Buffer.h"

#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

NS_ASSUME_NONNULL_BEGIN

@class AdrenoRenderPipeline;
class Draws;
class Dispatches;

enum class IcbMode : uint8_t {
    Cpu = 0,     // Safe CPU replay fallback (TURNIP_METAL_ICB_MODE=0 or cpu)
    Stage1 = 1,  // GPU-written ICB packets + fixed-range IB3 CP_INDIRECT_BUFFER (default; 1 or stage1)
    Stage2 = 2,  // Stage 1 + GPU-computed indirect range via 0x57/0x73 (2 or stage2)
};

inline IcbMode icbMode() {
    static const IcbMode mode = []() -> IcbMode {
        const char *env = std::getenv("TURNIP_METAL_ICB_MODE");
        if (!env || !env[0]) return IcbMode::Stage1;
        if (std::strcmp(env, "0") == 0 || std::strcmp(env, "cpu") == 0 || std::strcmp(env, "CPU") == 0)
            return IcbMode::Cpu;
        if (std::strcmp(env, "2") == 0 || std::strcmp(env, "stage2") == 0 || std::strcmp(env, "STAGE2") == 0)
            return IcbMode::Stage2;
        return IcbMode::Stage1;
    }();
    return mode;
}

template <typename Target> struct IndirectCommand {
    using Call = std::function<void(Target &)>;
    std::map<uint32_t, Call> state;                    // one call for each thing that can be set
    Call run;                                          // the draw or dispatch
    bool barrier;                                      // it waits for the commands before it
};

@interface AdrenoIndirectCommands : AdrenoResource <MTLIndirectCommandBuffer> {
@public
    bool _gpuPackets;                                  // true when draws live as PM4 packets in _buffer (Stage 1 / Stage 2)
    shader::DrawCommands _layout;                      // of no commands, when dispatches or CPU replay
    AdrenoBuffer *_Nullable _buffer;                   // header and commands (when _gpuPackets is true)
    std::vector<IndirectCommand<Draws>> _render;       // CPU replay fallback (when !_gpuPackets)
    std::vector<IndirectCommand<Dispatches>> _compute; // compute dispatches (always CPU replay)
    NSString *_Nullable _refused;                      // a method that sets what a command cannot have
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                  count:(NSUInteger)count
                                options:(MTLResourceOptions)options;
- (uint64_t)addressOfCommand:(NSUInteger)index;
// Calls DRAW for each part of RANGE whose draws have one PIPELINE, null for the encoder's; false when they cannot be executed.
- (bool)forEachPartOf:(NSRange)range draw:(NS_NOESCAPE void (^)(AdrenoRenderPipeline *_Nullable pipeline, NSRange part))draw;
- (bool)executeRange:(NSRange)range withDraws:(Draws &)draws;
- (bool)executeRange:(NSRange)range withDispatches:(Dispatches &)dispatches;

// What the CPU keeps of a copy or reset that the GPU makes of the rest (and CPU replay helpers).
- (void)forget:(NSRange)range;
- (void)recall:(NSRange)range of:(AdrenoIndirectCommands *)other at:(NSUInteger)index;
- (void)copyRange:(NSRange)range to:(AdrenoIndirectCommands *)other at:(NSUInteger)index;
@end

NS_ASSUME_NONNULL_END
