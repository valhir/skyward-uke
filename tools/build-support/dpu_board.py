# SPDX-License-Identifier: BSD-2-Clause-Patent
import json
import tomllib


def write_header(project, include):
    cfg = tomllib.loads((project / 'boards/muyu/board.toml').read_text())
    display = cfg['display']
    panel = display['panel']
    hidpi = display['hidpi']
    gop = tomllib.loads((project / 'boards/muyu/gop.toml').read_text())['arm-io']['gop-display']
    geom, mem = gop['u32'], gop['u64']
    pw, ph = panel['active']
    backing = [(((pw * 100 + p // 2) // p) * 2, ((ph * 100 + p // 2) // p) * 2) for p in hidpi['scales_percent']]
    max_w = (max(w for w, _ in backing) + 127) & ~127
    max_h = (max(h for _, h in backing) + 127) & ~127
    # Four trailing guard pages plus one page of base-offset slack, rounded to power-of-two >= 32 MiB.
    needed_bytes = max_w * max_h * 4 + 5 * 4096
    slot_bytes = 32 << 20
    while slot_bytes < needed_bytes:
        slot_bytes <<= 1
    product_id = int(hidpi['product_id'])
    builtin_id = int.from_bytes(('A' + str(product_id)).encode('ascii'), 'little')
    (include / 'ErhaiDpuBoard.h').write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#pragma once\n'
        '#include <stdint.h>\n'
        f'#define ERHAI_DPU_PANEL_NAME {json.dumps(panel["model"])}\n'
        'namespace pianodpu {\n'
        f'constexpr uint32_t kPanelWidth = {geom["framebuffer-width"]};\n'
        f'constexpr uint32_t kPanelHeight = {geom["framebuffer-height"]};\n'
        f'constexpr uint32_t kSplashStride = {geom["framebuffer-stride"]};\n'
        f'constexpr uint64_t kSplash = {mem["framebuffer-base"]:#x}ULL;\n'
        f'constexpr uint64_t kSplashBytes = {mem["framebuffer-size"]:#x}ULL;\n'
        f'constexpr uint32_t kRenderMaxWidth = {max_w}u;\n'
        f'constexpr uint32_t kRenderMaxHeight = {max_h}u;\n'
        f'constexpr uint32_t kSmmuSlotBytes = {slot_bytes:#x}u;\n'
        f'constexpr uint32_t kProductId = {product_id:#x}u;\n'
        f'constexpr uint64_t kBuiltinProductId = {builtin_id:#x}ULL;\n'
        '// CSOT O81 (mdss_dsi_o81_42_02_0b_dualdsi_dsc_vid) live-verified SM8635 timings:\n'
        '// Per-link 120 Hz: htotal=572 (hsync=16 hbp=16 active=427 hfp=113), vtotal=2310 (vsync=2 vbp=146 active=2136 vfp=26).\n'
        'constexpr uint32_t kBoardLinkHtotal120 = 572u;\n'
        'constexpr uint32_t kBoardVtotal120 = 2310u;\n'
        'constexpr uint32_t kBoardVtotal60 = 4620u;\n'
        'constexpr uint32_t kBoardVActiveEnd = 2284u;\n'
        'constexpr uint64_t kBoardLinkPixelClockHz = 158558400ULL;\n'
        'constexpr uint32_t kBoardLineNs120 = 3607u;\n'
        'constexpr uint32_t kDscMinor = 1u;\n'
        'constexpr uint32_t kDscBpc = 10u;\n'
        'constexpr uint32_t kDscBpp = 8u;\n'
        'constexpr uint32_t kSliceWidth = 800u;\n'
        'constexpr uint32_t kSliceHeight = 24u;\n'
        'constexpr uint32_t kSlicesPerLink = 2u;\n'
        'constexpr bool kDscBlockPrediction = true;\n'
        'struct Mode { unsigned hz, hfp, hsync, hbp, vfp, vsync, vbp; };\n'
        'constexpr Mode kModes[] = {\n'
        '  {120, 226, 32, 32, 26, 2, 146},\n'
        '  {60, 226, 32, 32, 2336, 2, 146},\n'
        '  {144, 36, 32, 32, 26, 2, 146},\n'
        '};\n'
        '} // namespace pianodpu\n'
    )
