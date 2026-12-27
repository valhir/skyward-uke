// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave Z61c host unit test for SM8635 Adreno 735 (gen7_11_0 / A7XX, chipID=0x43030b00) GPU-written ICB packets & invariants.
// Verifies:
//   1. All 4 A8XX -> A7XX register adaptations (PC_CNTL=0x9b00, VPC_PC_CNTL=0x9109, PC_RESTART_INDEX=0x9803,
//      SP_SHARED_CONSTANT_GFX=0xab40) plus unchanged VFD registers (0xa00e, 0xa010).
//   2. All 17+ odd-parity PM4 Type4/Type7 packet headers against an independent odd-parity checker (matching AdrenoPM4.c).
//   3. DrawCommands layout/stride math, max 31 VB/31 FB bounds, and push-constant / buffersApart ABI (SP_FS_PREFETCH compat).
//   4. Source-level invariants: Mesa 0031 A7XX PFP/ME WFM fix, Conversion::Nanoseconds + Conversion::Copy,
//      3 Compiled() call sites, hasIndirectWrites propagation, TURNIP_METAL_ICB_MODE 2-stage gating, and H1-H4 annotations.
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "../shader_abi.h"

namespace {

std::string readFile(const char *path) {
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "FAIL: cannot open %s\n", path);
        std::abort();
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Independent odd-parity bit validator matching drivers/soc/gpu/kits/AdrenoPM4/AdrenoPM4.c.
constexpr bool validType4(uint32_t hdr, uint32_t expectedReg, uint32_t expectedCount) {
    const uint32_t type = hdr >> 28;
    const uint32_t regParity = (hdr >> 27) & 1u;
    const uint32_t reg = (hdr >> 8) & 0x7ffffu;
    const uint32_t cntParity = (hdr >> 7) & 1u;
    const uint32_t cnt = hdr & 0x7fu;
    const bool regOk = (std::popcount(reg) & 1) != int(regParity);
    const bool cntOk = (std::popcount(cnt) & 1) != int(cntParity);
    return type == 4u && reg == expectedReg && cnt == expectedCount && regOk && cntOk;
}

constexpr bool validType7(uint32_t hdr, uint32_t expectedOpcode, uint32_t expectedWords) {
    const uint32_t type = hdr >> 28;
    const uint32_t opParity = (hdr >> 23) & 1u;
    const uint32_t op = (hdr >> 16) & 0x7fu;
    const uint32_t lenParity = (hdr >> 15) & 1u;
    const uint32_t len = hdr & 0x7fffu;
    const bool opOk = (std::popcount(op) & 1) != int(opParity);
    const bool lenOk = (std::popcount(len) & 1) != int(lenParity);
    return type == 7u && op == expectedOpcode && len == expectedWords && opOk && lenOk;
}

void testA7xxRegistersAndHeaders() {
    using namespace shader;
    using DC = DrawCommands;

    // 1. A7XX register offsets (verified against Mesa 410402205e a6xx.xml).
    static_assert(chipID == 0x43030b00u);
    static_assert(PC_CNTL == 0x9b00u);              // A8XX was 0x9b01
    static_assert(VPC_PC_CNTL == 0x9109u);          // A8XX was 0x930f
    static_assert(PC_RESTART_INDEX == 0x9803u);     // A8XX was 0x9b15
    static_assert(SP_SHARED_CONSTANT_GFX == 0xab40u); // A8XX was 0xab30 (len 128); A7XX len 64
    static_assert(VFD_INDEX_OFFSET == 0xa00eu);
    static_assert(VFD_VERTEX_BUFFER == 0xa010u);

    // Push constant layout fits comfortably inside A7XX SP_SHARED_CONSTANT_GFX (64 dwords = 256 B).
    static_assert(pushConstantBytes(false) == 16u);
    static_assert(pushConstantBytes(true) == 48u);
    static_assert(mostPushConstantBytes / 4u == 12u && mostPushConstantBytes / 4u <= 64u);
    static_assert(recordAddressOffset(Stage::Vertex) == 0u);
    static_assert(recordAddressOffset(Stage::Fragment) == 8u);
    static_assert(bufferTableOffset(Stage::Fragment) == 16u);
    static_assert(bufferTableOffset(Stage::Vertex) == 24u);
    static_assert(baseVertexOffset == 32u);
    static_assert(baseInstanceOffset == 36u);

    // 2. All 17 odd-parity PM4 packet headers:
    //    (1..4)   PC_CNTL, VPC_PC_CNTL, PC_RESTART_INDEX, VFD_INDEX_OFFSET
    //    (5..6)   tablesPacket (SP_SHARED_CONSTANT_GFX+4,4), baseVertex/Instance (SP_SHARED_CONSTANT_GFX+8,2)
    //    (7..11)  CP_NOP(0), CP_NOP(3), CP_DRAW_INDX_OFFSET(3), CP_DRAW_INDX_OFFSET(7), CP_INDIRECT_BUFFER_CHAIN(3)
    //    (12..17) CP_INDIRECT_BUFFER(3), CP_MEM_TO_MEM(9), CP_WAIT_MEM_WRITES(0), CP_WAIT_FOR_ME(0),
    //             CP_SET_DRAW_STATE(6), VFD_VERTEX_BUFFER(0,3)
    constexpr uint32_t h1  = registerPacket(PC_CNTL, 1);
    constexpr uint32_t h2  = registerPacket(VPC_PC_CNTL, 1);
    constexpr uint32_t h3  = registerPacket(PC_RESTART_INDEX, 1);
    constexpr uint32_t h4  = registerPacket(VFD_INDEX_OFFSET, 2);
    constexpr uint32_t h5  = DC::tablesPacket;
    constexpr uint32_t h6  = registerPacket(SP_SHARED_CONSTANT_GFX + baseVertexOffset / 4, 2);
    constexpr uint32_t h7  = nothing;
    constexpr uint32_t h8  = DC::plainRest;
    constexpr uint32_t h9  = DC::plainDraw;
    constexpr uint32_t h10 = DC::drawPackets[12];
    constexpr uint32_t h11 = packet(0x57, 3); // CP_INDIRECT_BUFFER_CHAIN
    constexpr uint32_t h12 = packet(0x3f, 3); // CP_INDIRECT_BUFFER
    constexpr uint32_t h13 = packet(0x73, 9); // CP_MEM_TO_MEM (3-src 64-bit)
    constexpr uint32_t h14 = packet(0x12, 0); // CP_WAIT_MEM_WRITES
    constexpr uint32_t h15 = packet(0x13, 0); // CP_WAIT_FOR_ME
    constexpr uint32_t h16 = packet(0x43, 6); // CP_SET_DRAW_STATE (2 states * 3 dwords)
    constexpr uint32_t h17 = DC::vertexPacket(0);

    static_assert(h1 == 0x409b0001u && validType4(h1, 0x9b00u, 1));
    static_assert(h2 == 0x40910901u && validType4(h2, 0x9109u, 1));
    static_assert(h3 == 0x40980301u && validType4(h3, 0x9803u, 1));
    static_assert(h4 == 0x40a00e02u && validType4(h4, 0xa00eu, 2));
    static_assert(h5 == 0x40ab4404u && validType4(h5, 0xab44u, 4));
    static_assert(h6 == 0x40ab4802u && validType4(h6, 0xab48u, 2));
    static_assert(h7 == 0x70108000u && validType7(h7, 0x10u, 0));
    static_assert(h8 == 0x70108003u && validType7(h8, 0x10u, 3));
    static_assert(h9 == 0x70388003u && validType7(h9, 0x38u, 3));
    static_assert(h10 == 0x70380007u && validType7(h10, 0x38u, 7));
    static_assert(h11 == 0x70578003u && validType7(h11, 0x57u, 3));
    static_assert(validType7(h12, 0x3fu, 3));
    static_assert(validType7(h13, 0x73u, 9));
    static_assert(validType7(h14, 0x12u, 0));
    static_assert(validType7(h15, 0x13u, 0));
    static_assert(validType7(h16, 0x43u, 6));
    static_assert(validType4(h17, 0xa010u, 3));

    // Verify drawPackets[] embeds the exact A7XX headers at the expected word slots.
    static_assert(DC::drawPackets[0] == h1);
    static_assert(DC::drawPackets[2] == h2);
    static_assert(DC::drawPackets[4] == h3);
    static_assert(DC::drawPackets[6] == h4);
    static_assert(DC::drawPackets[9] == h6);
    static_assert(DC::drawPackets[12] == h10);

    // Also verify all 31 vertex buffer descriptor packets (0..30) fit in A7XX's 32-slot VFD_VERTEX_BUFFER array.
    for (uint32_t n = 0; n < 31; ++n) {
        assert(validType4(DC::vertexPacket(n), 0xa010u + 4u * n, 3u));
    }

    // Verify initiator & strip constants.
    static_assert(DC::primitives == 0x64329u);
    static_assert(DC::plain == ((1u << 8) | (2u << 6)));
    static_assert(DC::indices16 == ((1u << 8) | (1u << 10)));
    static_assert(DC::indices32 == ((1u << 8) | (2u << 10)));
    static_assert(DC::strips == 0b10100u);
}

void testDrawCommandsLayoutAndPrefetchCompat() {
    using namespace shader;
    using DC = DrawCommands;

    static_assert(sizeof(DC) == 64);
    constexpr DC normal = DC::make(6, false, 3, 2);
    constexpr DC inheriting = DC::make(6, true, 3, 2);
    constexpr DC widest = DC::make(1, false, 31, 31);

    static_assert(normal.count == 6 && normal.vertexBuffers == 3 && normal.fragmentBuffers == 2);
    static_assert(normal.fragmentTable == 24 + 16 * 3 && normal.draw == 24 + 16 * 5);
    static_assert(normal.stride == 192 && normal.last == nothing);
    static_assert(inheriting.stride == 88 && inheriting.draw == 0 && inheriting.copied() == 0);
    static_assert(widest.stride == 1104);
    // record.cc Work::firsts[12]/counts[12] supports stride < 4096 (std::bit_width <= 13).
    static_assert(std::bit_width(widest.stride) <= 12);

    // SP_FS_PREFETCH compatibility: with buffersApart=1, textureOffset/samplerOffset exclude buffer count.
    Arguments a{};
    a.buffers = 0b111u;
    a.textures[0] = 0b11u;
    a.samplers = 0b11u;
    assert(a.bufferOffset(2) == 16u);
    assert(a.textureOffset(0) == 24u);
    assert(a.samplerOffset(0) == 32u);

    a.buffersApart = 1;
    assert(a.bufferOffset(2) == 2u * bufferTableStride);
    assert(a.textureOffset(0) == 0u);
    assert(a.textureOffset(1) == 4u);
    assert(a.samplerOffset(0) == 8u);
    assert(a.samplerOffset(1) == 12u);

    // CompileKey layout uniqueness & takesCommands bitfield.
    static_assert(std::has_unique_object_representations_v<CompileKey>);
    CompileKey k{};
    k.flipsPointCoord = 1;
    k.takesCommands = 1;
    assert(k.flipsPointCoord == 1 && k.takesCommands == 1);
}

void testSourceInvariants() {
    // Mesa 0031 patch + license + series (never touching 0001..0030).
    const std::string p0031 = readFile("userland/metal/mesa/0031-tu-Draw-with-packets-from-memory.patch");
    assert(p0031.find("if (CHIP < A8XX)") != std::string::npos);
    assert(p0031.find("TU_CMD_FLAG_WAIT_FOR_ME") != std::string::npos);
    assert(p0031.find("draw_wfm(cmd);") != std::string::npos);
    assert(p0031.find("draw_wfm(cmd);") < p0031.find("tu6_draw_common<CHIP>(cmd, cs, true, draw_count);"));
    assert(p0031.find("TU_GENX(tu_draw_memory);") != std::string::npos);
    const std::string lic = readFile("userland/metal/mesa/0031-tu-Draw-with-packets-from-memory.patch.license");
    assert(lic.find("SPDX-License-Identifier: MIT") != std::string::npos);
    const std::string series = readFile("userland/metal/mesa/series");
    assert(series.find("0030-ir3-mark-loop-fmad-divergent.patch\n0031-tu-Draw-with-packets-from-memory.patch") != std::string::npos);

    // Conversion::Nanoseconds preserved, Conversion::Copy added as 4th enum item.
    const std::string adrenoH = readFile("userland/metal/backend/adreno.h");
    assert(adrenoH.find("enum class Conversion : uint8_t { Decode, Encode, Nanoseconds, Copy };") != std::string::npos);
    const std::string devH = readFile("userland/metal/backend/device.h");
    assert(devH.find("VkPipeline conversions[4] = {};") != std::string::npos);
    const std::string builtinsCc = readFile("userland/metal/backend/builtin_shaders.cc");
    assert(builtinsCc.find("{decode, encode, nanoseconds, copy}") != std::string::npos);

    // record.cc A7XX assertions + H1-H4 SM8635 annotations + A7XX timestamp preserved.
    const std::string recCc = readFile("userland/metal/backend/record.cc");
    assert(recCc.find("REG_A6XX_PC_CNTL") != std::string::npos);
    assert(recCc.find("REG_A7XX_VPC_PC_CNTL") != std::string::npos);
    assert(recCc.find("REG_A6XX_PC_RESTART_INDEX") != std::string::npos);
    assert(recCc.find("REG_A7XX_SP_SHARED_CONSTANT_GFX(0)") != std::string::npos);
    assert(recCc.find("CP_ALWAYS_ON_COUNTER(A7XX)") != std::string::npos);
    assert(recCc.find("tu_cs_emit_pkt7(cs, CP_BARRIER") == std::string::npos);
    assert(recCc.find("H1:") != std::string::npos && recCc.find("H2:") != std::string::npos);
    assert(recCc.find("H3:") != std::string::npos && recCc.find("H4:") != std::string::npos);
    assert(recCc.find("\xe5\xbe\x85\xe5\xaf\xb9\xe7\x85\xa7 muyu \xe5\xae\x9e\xe6\x97\xb6 FDT/\xe5\x8e\x82\xe5\x95\x86\xe6\xa8\xa1\xe5\x9d\x97\xe6\xa0\xb8\xe5\xae\x9e") != std::string::npos);

    // All 3 Compiled(...) call sites in machine_code.cpp pass pushConstantBytes.
    const std::string mc = readFile("userland/metal/compiler/machine_code.cpp");
    assert(mc.find("Compiled best(compiler, nir, keys, activeMost, pushConstantBytes);") != std::string::npos);
    assert(mc.find("Compiled roomy(compiler, roomyNir, roomyKeys, 256, pushConstantBytes);") != std::string::npos);
    assert(mc.find("Compiled retry(compiler, retryNir, retryKeys, activeMost, pushConstantBytes);") != std::string::npos);

    // Draws.mm propagates hasIndirectWrites, gates Stage 2 via TURNIP_METAL_ICB_MODE, keeps SP_FS_PREFETCH set 1.
    const std::string drawsMm = readFile("userland/metal/driver/Draws.mm");
    assert(drawsMm.find("hasIndirectWrites = true;") != std::string::npos);
    assert(drawsMm.find("hazards.markIndirectWrites(") != std::string::npos);
    assert(drawsMm.find("icbMode() != IcbMode::Stage2") != std::string::npos);
    assert(drawsMm.find("bindDirectDescriptors(") != std::string::npos);

    // IndirectCommands.h inherits AdrenoResource (zero-ARC _retainer) and exposes TURNIP_METAL_ICB_MODE switch.
    const std::string icbH = readFile("userland/metal/driver/IndirectCommands.h");
    assert(icbH.find("@interface AdrenoIndirectCommands : AdrenoResource") != std::string::npos);
    assert(icbH.find("TURNIP_METAL_ICB_MODE") != std::string::npos);
    assert(icbH.find("return IcbMode::Stage1;") != std::string::npos);
    assert(icbH.find("return IcbMode::Cpu;") != std::string::npos);
    assert(icbH.find("return IcbMode::Stage2;") != std::string::npos);
}

}  // namespace

int main() {
    testA7xxRegistersAndHeaders();
    testDrawCommandsLayoutAndPrefetchCompat();
    testSourceInvariants();
    std::printf("PASS: test_metal_icb_a735_packets (4 A7XX regs, 17+ odd-parity PM4 headers, DrawCommands layout, SP_FS_PREFETCH, Mesa 0031, ICB env gates)\n");
    return 0;
}
