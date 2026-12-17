#!/usr/bin/env python3
"""Offline cross-reference and verifier for WCN7850 (kiwi_v2) RXDMA control blocks,
RING_MISC bit 7 (SRNG_IS_IDLE), and the amss20.bin RXDMA HAL vtable (0x0141a1c0..0x0141a31c).

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-ctl-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-ctl-xref.py --check [--out <outside-repo>]

Pure offline analysis. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import struct
import sys
from collections import Counter
from typing import Sequence

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_CACHE = pathlib.Path(
    "/Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch"
)

# WLAN User-PD disassembly files only — explicitly excludes Root-PD seg2/seg3/seg5
# which overlap seg16 VAs (e.g. 0x01795000..0x017a7504).
WLAN_PD_ASM_NAMES = (
    "seg7_01362000.asm",
    "seg10_01418000.asm",
    "seg11_014ad000.asm",
    "seg16_01792000.asm",
)

VTABLE_BASE = 0x0141A1C0
VTABLE_SLOTS = 88
RX1_TLV_TABLE_VA = 0x01401A70

# Complete 88-word specification of Android captured RXDMA control windows:
#   (va, expected_val, category, writer_summary)
# Categories:
#   HOLE                 (7)  - 0xdeadc0de HWIO decode hole
#   ZERO                 (25) - verified 0x00000000 in steady state
#   SHARED_MATCH         (13) - 8 Boot-75-verified + 5 MAC1 mirrors (6700/34/38/3c/40)
#   RAM_PROVEN           (16) - newly captured non-zero proven from amss20 RAM + .data
#   MASK_35BIT           (14) - uniform 0x0007ffff / 0x0000ffff x 7 pairs
#   QDSS_TRACE           (2)  - QDSS funnel 0xe0904000 trace-bus filter (0x01a24700)
#   UNCAPTURED_ROM_OR_HW (11) - initialized in uncaptured ROM (0x01e53800..47ff / 0x01287200..90ff) or HW reset
CTL_SPEC: list[tuple[int, int, str, str]] = [
    # h_ctl4000 (0xe0944000..0xe094401c, 8 words)
    (0xE0944000, 0x00000800, "SHARED_MATCH", "wal_rx_ring_setup idx=2 MAC0 buf_size=0x800 (0x0189c36c->4ac)"),
    (0xE0944004, 0x00000000, "ZERO", "MAC0 rx2 cfg word1 = 0"),
    (0xE0944008, 0x01100000, "RAM_PROVEN", "0x013665d8 (0x01366a18..a44) HTT 0x0c pkt_off=0x110 attn=0"),
    (0xE094400C, 0x00000090, "RAM_PROVEN", "0x013665d8 (0x01366a48..a74) HTT 0x0c mpdu_end=0 mpdu_start=0x90"),
    (0xE0944010, 0x00000000, "ZERO", "0x013665d8 (0x01366a78..a8c) HTT 0x0c msdu_start=0 msdu_end=0"),
    (0xE0944014, 0x0007FFFF, "MASK_35BIT", "rx2.m0 uniform 35-bit mask lo (HW reset or ROM 0x012874f8..812c)"),
    (0xE0944018, 0x0000FFFF, "MASK_35BIT", "rx2.m0 uniform 35-bit mask hi (HW reset or ROM 0x012874f8..812c)"),
    (0xE094401C, 0x00000800, "SHARED_MATCH", "wal_rx_ring_setup idx=2 MAC1 buf_size=0x800 (0x0189c378->4ac)"),
    # h_ctl4040 (0xe0944040..0xe094409c, 24 words)
    (0xE0944040, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944044, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944048, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE094404C, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944050, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944054, 0x00000000, "ZERO", "unused/zero"),
    (0xE0944058, 0x00000240, "SHARED_MATCH", "wal_rx_ring_setup (0x0189c0fc..11c) MAC0 bit6 + MAC1 bit9"),
    (0xE094405C, 0x00000010, "UNCAPTURED_ROM_OR_HW", "no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0944060, 0x00000000, "ZERO", "wal_rx_ring_setup idx=2 MAC0 map0 0x018d6cc8(0x3ff,30,0)=0"),
    (0xE0944064, 0x000C00DB, "RAM_PROVEN", "wal_rx_ring_setup idx=2 MAC0 map1 0x036db6db & ~0x07e3fe00"),
    (0xE0944068, 0x00000000, "ZERO", "wal_rx_ring_setup idx=2 MAC1 map0 0x018d6cc8(0x3ff,30,0)=0"),
    (0xE094406C, 0x000C00DB, "RAM_PROVEN", "wal_rx_ring_setup idx=2 MAC1 map1 0x036db6db & ~0x07e3fe00"),
    (0xE0944070, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944074, 0xDEADC0DE, "HOLE", "unmapped HWIO decode hole"),
    (0xE0944078, 0x00000021, "UNCAPTURED_ROM_OR_HW", "bit0 proven via 0x01e54b00->5538=2; bit5 (0x20) ROM/HW"),
    (0xE094407C, 0x9320E43F, "QDSS_TRACE", "0x01a24700 case 0x26 QDSS trace-bus event selector"),
    (0xE0944080, 0xC2000019, "QDSS_TRACE", "0x01a24700 case 0x26 QDSS trace-bus event selector"),
    (0xE0944084, 0x00007007, "UNCAPTURED_ROM_OR_HW", "no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0944088, 0x00000400, "UNCAPTURED_ROM_OR_HW", "no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE094408C, 0x00000000, "ZERO", "unused/zero"),
    (0xE0944090, 0x00070A3F, "UNCAPTURED_ROM_OR_HW", "bit16 toggled by 0x017a48c8/0x01369bd8; rest ROM/HW"),
    (0xE0944094, 0x1030C003, "UNCAPTURED_ROM_OR_HW", "no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0944098, 0x00000000, "ZERO", "unused/zero"),
    (0xE094409C, 0x55555545, "UNCAPTURED_ROM_OR_HW", "no RAM/captured-ROM writer (ROM init or HW reset)"),
    # h_ctl5500 (0xe0945500..0xe094557c, 32 words)
    (0xE0945500, 0x00000350, "SHARED_MATCH", "wal_rx_ring_setup idx=1 MAC0 rx1 buf_size=0x350"),
    (0xE0945504, 0x00000000, "ZERO", "MAC0 rx1 cfg word1 = 0"),
    (0xE0945508, 0x01480128, "RAM_PROVEN", "0x013665d8 (0x01366740..76c) from amss20 0x01401a70+8"),
    (0xE094550C, 0x01100008, "RAM_PROVEN", "0x013665d8 (0x01366770..794) from amss20 0x01401a70+8"),
    (0xE0945510, 0x00000088, "RAM_PROVEN", "0x013665d8 (0x01366798..7a8) from amss20 0x01401a70+8"),
    (0xE0945514, 0x0007FFFF, "MASK_35BIT", "rx1.m0 uniform 35-bit mask lo"),
    (0xE0945518, 0x0000FFFF, "MASK_35BIT", "rx1.m0 uniform 35-bit mask hi"),
    (0xE094551C, 0x00000400, "RAM_PROVEN", "wal_rx_ring_setup idx=0 MAC0 rx0 buf_size=0x400 (0x0189c064->4ac)"),
    (0xE0945520, 0x0007FFFF, "MASK_35BIT", "rx0.m0 uniform 35-bit mask lo"),
    (0xE0945524, 0x0000FFFF, "MASK_35BIT", "rx0.m0 uniform 35-bit mask hi"),
    (0xE0945528, 0x00000800, "RAM_PROVEN", "wal_rx_ring_setup idx=4 & 0x01366834..864 MAC0 rx4 buf_size=0x800"),
    (0xE094552C, 0x0007FFFF, "MASK_35BIT", "rx4.m0 uniform 35-bit mask lo"),
    (0xE0945530, 0x0000FFFF, "MASK_35BIT", "rx4.m0 uniform 35-bit mask hi"),
    (0xE0945534, 0x00000080, "SHARED_MATCH", "wal_rx_ring_setup idx=3 MAC0 rx3 buf_size=0x80"),
    (0xE0945538, 0x00000002, "SHARED_MATCH", "0x01e54b00 [0x0141a278] / 0x01e54c0c [0x0141a284] bit1=1"),
    (0xE094553C, 0x09249249, "SHARED_MATCH", "wal_rx_ring_setup (0x0189c120..18c) MAC0 map0 val=1"),
    (0xE0945540, 0x01249249, "SHARED_MATCH", "wal_rx_ring_setup (0x0189c120..18c) MAC0 map1 val=1"),
    (0xE0945544, 0x00000000, "ZERO", "MAC0 zero"),
    (0xE0945548, 0x00000007, "RAM_PROVEN", "0x018d3328 (0x018d3360) unconditional #0x7"),
    (0xE094554C, 0x00000000, "ZERO", "MAC0 zero"),
    (0xE0945550, 0x00000007, "UNCAPTURED_ROM_OR_HW", "MAC0 no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0945554, 0x00000000, "ZERO", "MAC0 zero"),
    (0xE0945558, 0x00000000, "ZERO", "MAC0 threshold reg = 0 in steady state"),
    (0xE094555C, 0x00000000, "ZERO", "0x01366534 / 0x014c2de0 MAC0 threshold reg = 0"),
    (0xE0945560, 0x00000000, "ZERO", "MAC0 threshold reg = 0"),
    (0xE0945564, 0x00010000, "UNCAPTURED_ROM_OR_HW", "MAC0 no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0945568, 0x00000001, "UNCAPTURED_ROM_OR_HW", "MAC0 no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE094556C, 0x00000000, "ZERO", "0x0191a57c..5d4 MAC0 on-demand reg = 0"),
    (0xE0945570, 0x00000000, "ZERO", "0x0191a57c..5d4 MAC0 on-demand reg = 0"),
    (0xE0945574, 0x00000000, "ZERO", "0x0191a57c..5d4 MAC0 on-demand reg = 0"),
    (0xE0945578, 0x00000000, "ZERO", "MAC0 zero"),
    (0xE094557C, 0x00000000, "ZERO", "MAC0 zero"),
    # h_ctl6700 (0xe0946700..0xe094675c, 24 words)
    (0xE0946700, 0x00000350, "SHARED_MATCH", "wal_rx_ring_setup idx=1 MAC1 rx1 buf_size=0x350 (mirror)"),
    (0xE0946704, 0x00000000, "ZERO", "MAC1 rx1 cfg word1 = 0"),
    (0xE0946708, 0x01480128, "RAM_PROVEN", "0x013665d8 (0x01366740..76c) MAC1 from amss20 0x01401a70+8"),
    (0xE094670C, 0x01100008, "RAM_PROVEN", "0x013665d8 (0x01366770..794) MAC1 from amss20 0x01401a70+8"),
    (0xE0946710, 0x00000088, "RAM_PROVEN", "0x013665d8 (0x01366798..7a8) MAC1 from amss20 0x01401a70+8"),
    (0xE0946714, 0x0007FFFF, "MASK_35BIT", "rx1.m1 uniform 35-bit mask lo"),
    (0xE0946718, 0x0000FFFF, "MASK_35BIT", "rx1.m1 uniform 35-bit mask hi"),
    (0xE094671C, 0x00000400, "RAM_PROVEN", "wal_rx_ring_setup idx=0 MAC1 rx0 buf_size=0x400 (0x0189c070->4ac)"),
    (0xE0946720, 0x0007FFFF, "MASK_35BIT", "rx0.m1 uniform 35-bit mask lo"),
    (0xE0946724, 0x0000FFFF, "MASK_35BIT", "rx0.m1 uniform 35-bit mask hi"),
    (0xE0946728, 0x00000800, "RAM_PROVEN", "wal_rx_ring_setup idx=4 & 0x01366834..864 MAC1 rx4 buf_size=0x800"),
    (0xE094672C, 0x0007FFFF, "MASK_35BIT", "rx4.m1 uniform 35-bit mask lo"),
    (0xE0946730, 0x0000FFFF, "MASK_35BIT", "rx4.m1 uniform 35-bit mask hi"),
    (0xE0946734, 0x00000080, "SHARED_MATCH", "wal_rx_ring_setup idx=3 MAC1 rx3 buf_size=0x80 (mirror)"),
    (0xE0946738, 0x00000002, "SHARED_MATCH", "0x01e54b00 / 0x01e54c0c MAC1 bit1=1 (mirror)"),
    (0xE094673C, 0x24924924, "SHARED_MATCH", "wal_rx_ring_setup (0x0189c120..18c) MAC1 map0 val=4"),
    (0xE0946740, 0x04924924, "SHARED_MATCH", "wal_rx_ring_setup (0x0189c120..18c) MAC1 map1 val=4"),
    (0xE0946744, 0x00000000, "ZERO", "MAC1 zero"),
    (0xE0946748, 0x00000007, "RAM_PROVEN", "0x018d3328 (0x018d336c) unconditional #0x7"),
    (0xE094674C, 0x00000000, "ZERO", "MAC1 zero"),
    (0xE0946750, 0x00000007, "UNCAPTURED_ROM_OR_HW", "MAC1 no RAM/captured-ROM writer (ROM init or HW reset)"),
    (0xE0946754, 0x00000000, "ZERO", "MAC1 zero"),
    (0xE0946758, 0x00000000, "ZERO", "0x01366534 / 0x014c2de0 MAC1 threshold reg = 0"),
    (0xE094675C, 0x00000000, "ZERO", "0x01366534 / 0x014c2de0 MAC1 threshold reg = 0"),
]

EXPECTED_CAT_COUNTS = {
    "HOLE": 7,
    "ZERO": 25,
    "SHARED_MATCH": 13,
    "RAM_PROVEN": 16,
    "MASK_35BIT": 14,
    "QDSS_TRACE": 2,
    "UNCAPTURED_ROM_OR_HW": 11,
}


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def check_out_outside_repo(out_path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> None:
    resolved_out = out_path.resolve()
    resolved_root = repo_root.resolve()
    try:
        resolved_out.relative_to(resolved_root)
    except ValueError:
        return
    raise SystemExit(f"REFUSED: --out {resolved_out} must be outside repo {resolved_root}")


def sim_rxdma_ring_map(mask: int, width_bits: int, val: int) -> int:
    """Reproduce 0x018d6cc8: pack 3-bit val into each slot where mask bit is set."""
    out = 0
    for slot in range(width_bits // 3):
        if (mask >> slot) & 1:
            out = (out & ~(0x7 << (slot * 3))) | ((val & 0x7) << (slot * 3))
    return out


def sim_ctl4064_vliw_clear(init_val: int) -> int:
    """Reproduce wal_rx_ring_setup 0x0189c310..0x0189c340 Hexagon VLIW non-.new r3 clear sequence.

    Packet trace:
      0189c314: r3 = -0xe01 (~0x00000e00)
      0189c31c: { r3 = -0x7001; memw(r2) &= r3 }    -> applies old r3 (~0x00000e00)
      0189c324: { r3 = -0x38001; memw(r2) &= r3 }   -> applies old r3 (~0x00007000)
      0189c330: { r3 = -0xe00001; memw(r2) &= r3 }  -> applies old r3 (~0x00038000)
      0189c33c: { memw(r2) &= r3 }                  -> applies old r3 (~0x00e00000)
      0189c340: { memw(r2) &= r23 }                 -> applies r23   (~0x07000000)
    """
    val = init_val & 0xFFFFFFFF
    for mask in (~0x00000E00, ~0x00007000, ~0x00038000, ~0x00E00000, ~0x07000000):
        val &= mask & 0xFFFFFFFF
    return val


def pack_rx1_tlv_offsets(table5: Sequence[int], hdr_bytes: int = 8) -> tuple[int, int, int]:
    """Reproduce wal_rx_ring_setup (0x0189c638..698) + 0x013665d8 (0x01366740..7a8)."""
    require(len(table5) == 5, "table5 must contain 5 halfwords")
    v = [(x + hdr_bytes) & 0xFFFF for x in table5]
    # i=0->+0x20, i=1->+0x22, i=2->+0x1e, i=3->+0x1c, i=4->+0x1a
    h20, h22, h1e, h1c, h1a = v
    w08 = ((h1a << 16) | h1c) & 0x0FF80FF8
    w0c = ((h1e << 16) | h20) & 0x0FF80FF8
    w10 = h22 & 0x0FF8
    return w08, w0c, w10


def pack_rx2_htt0c_offsets(
    pkt_off: int,
    attn_off: int,
    mpdu_end_off: int,
    mpdu_start_off: int,
    msdu_start_off: int,
    msdu_end_off: int,
) -> tuple[int, int, int]:
    """Reproduce 0x013665d8 (0x01366a18..a8c) for host rx2 HTT 0x0c TLV offsets."""
    w08 = ((pkt_off << 16) | attn_off) & 0x0FF80FF8
    w0c = ((mpdu_end_off << 16) | mpdu_start_off) & 0x0FF80FF8
    w10 = ((msdu_start_off << 16) | msdu_end_off) & 0x0FF80FF8
    return w08, w0c, w10


def decode_ring_misc(val: int) -> dict[str, int | bool]:
    """Decode R0 + 0x10 (RING_MISC) per 0x014c61d0..0x014c6278."""
    return {
        "raw": val,
        "srng_enable": bool(val & (1 << 6)),
        "srng_is_idle": bool(val & (1 << 7)),
        "bit15": bool(val & (1 << 15)),
        "hi_flags": val >> 16,
    }


def parse_wlan_pd_elf_segments(fw: bytes) -> list[tuple[int, int, int, int]]:
    """Return WLAN User-PD PT_LOAD segments (vaddr_start, vaddr_end, file_off, flags).

    Excludes Root-PD segments (flags & 0x3000000 == 0x3000000, i.e. seg2..seg6) whose VAs
    overlap seg16.
    """
    e_phoff, = struct.unpack_from("<I", fw, 0x1C)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 0x2A)
    segs: list[tuple[int, int, int, int]] = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, p_flags, _p_align = struct.unpack_from(
            "<8I", fw, off
        )
        if p_type != 1 or p_filesz == 0:
            continue
        if (p_flags & 0x3000000) == 0x3000000:
            continue
        segs.append((p_vaddr, p_vaddr + p_filesz, p_offset, p_flags))
    return segs


def read_elf_va(fw: bytes, segs: Sequence[tuple[int, int, int, int]], va: int, size: int) -> bytes:
    for s, e, off, _fl in segs:
        if s <= va and va + size <= e:
            return fw[off + (va - s) : off + (va - s) + size]
    raise KeyError(f"VA 0x{va:08x} (+0x{size:x}) not in WLAN-PD ELF segments")


def classify_vtable_slot(
    pc: int,
    ram_ranges: Sequence[tuple[int, int]],
    captured_rom_ranges: Sequence[tuple[int, int]],
) -> str:
    if pc == 0:
        return "NULL"
    for s, e in ram_ranges:
        if s <= pc < e:
            return "RAM"
    for s, e in captured_rom_ranges:
        if s <= pc < e:
            return "ROM_CAPTURED"
    if 0x01E53800 <= pc < 0x01E54800:
        return "ROM_WIN_1E53800"
    if 0x01287200 <= pc < 0x01289100:
        return "ROM_WIN_1287200"
    if 0x01267200 <= pc < 0x01268800:
        return "ROM_WIN_1267200"
    return "ROM_OTHER"


def load_asm_index(cache_dir: pathlib.Path) -> tuple[dict[int, str], list[tuple[int, int]]]:
    """Load WLAN-PD seg*.asm (excluding Root-PD seg2/3/5) and q6rom/rom_*.asm."""
    pc_map: dict[int, str] = {}
    rom_ranges: list[tuple[int, int]] = []
    line_re = re.compile(
        r"^\s*([0-9a-f]{7,8}):\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{8}\s+(.*)$"
    )
    for name in WLAN_PD_ASM_NAMES:
        p = cache_dir / name
        require(p.is_file(), f"missing WLAN-PD asm cache: {p}")
        for ln in p.read_text(encoding="utf-8", errors="replace").splitlines():
            m = line_re.match(ln)
            if m:
                pc_map[int(m.group(1), 16)] = m.group(2).strip()
    rom_dir = cache_dir / "q6rom"
    require(rom_dir.is_dir(), f"missing q6rom dir: {rom_dir}")
    for rf in sorted(rom_dir.glob("rom_*.asm")):
        addrs: list[int] = []
        for ln in rf.read_text(encoding="utf-8", errors="replace").splitlines():
            m = line_re.match(ln)
            if m:
                pc = int(m.group(1), 16)
                pc_map[pc] = m.group(2).strip()
                addrs.append(pc)
        if addrs:
            rom_ranges.append((min(addrs), max(addrs) + 4))
    return pc_map, rom_ranges


def run_selftest() -> None:
    # 1. Hexagon VLIW non-.new mask pipeline for 0xe0944064 / 0xe094406c
    raw_map1 = sim_rxdma_ring_map(0x1FF, 27, 3)
    require(raw_map1 == 0x036DB6DB, f"expected 0x036db6db, got {raw_map1:#x}")
    cleared = sim_ctl4064_vliw_clear(raw_map1)
    require(cleared == 0x000C00DB, f"expected 0x000c00db, got {cleared:#x}")
    require(sim_rxdma_ring_map(0x3FF, 30, 0) == 0, "map0 val=0 should be 0")
    require(sim_rxdma_ring_map(0x3FF, 30, 1) == 0x09249249, "MAC0 553c sim mismatch")
    require(sim_rxdma_ring_map(0x1FF, 27, 1) == 0x01249249, "MAC0 5540 sim mismatch")
    require(sim_rxdma_ring_map(0x3FF, 30, 4) == 0x24924924, "MAC1 673c sim mismatch")
    require(sim_rxdma_ring_map(0x1FF, 27, 4) == 0x04924924, "MAC1 6740 sim mismatch")

    # 2. rx1 TLV table packer (amss20 0x01401a70 + 8)
    rx1_packed = pack_rx1_tlv_offsets((0x0, 0x80, 0x108, 0x120, 0x140), 8)
    require(rx1_packed == (0x01480128, 0x01100008, 0x00000088), f"rx1 pack mismatch: {rx1_packed}")

    # 3. rx2 host HTT 0x0c packer (Kiwi 272 B layout)
    rx2_packed = pack_rx2_htt0c_offsets(272, 0, 0, 144, 0, 0)
    require(rx2_packed == (0x01100000, 0x00000090, 0x00000000), f"rx2 pack mismatch: {rx2_packed}")

    # 4. RING_MISC bit6/bit7 decoder
    m_android = decode_ring_misc(0x000080C0)
    m_macos = decode_ring_misc(0x00008040)
    m_dst0 = decode_ring_misc(0x004080C0)
    require(m_android["srng_enable"] and m_android["srng_is_idle"], "android misc decode failed")
    require(m_macos["srng_enable"] and not m_macos["srng_is_idle"], "macos misc decode failed")
    require(m_dst0["srng_enable"] and m_dst0["srng_is_idle"], "dst0 misc decode failed")

    # 5. Vtable classifier & CTL_SPEC internal accounting
    ram_r = [(0x01362000, 0x01380000)]
    rom_r = [(0x01E54800, 0x01E54D00)]
    require(classify_vtable_slot(0, ram_r, rom_r) == "NULL", "NULL classify failed")
    require(classify_vtable_slot(0x013665D8, ram_r, rom_r) == "RAM", "RAM classify failed")
    require(classify_vtable_slot(0x01E54B00, ram_r, rom_r) == "ROM_CAPTURED", "ROM_CAPTURED classify failed")
    require(classify_vtable_slot(0x01E53898, ram_r, rom_r) == "ROM_WIN_1E53800", "ROM_WIN_1E53800 classify failed")
    require(classify_vtable_slot(0x012872B0, ram_r, rom_r) == "ROM_WIN_1287200", "ROM_WIN_1287200 classify failed")
    require(classify_vtable_slot(0x01267DC4, ram_r, rom_r) == "ROM_WIN_1267200", "ROM_WIN_1267200 classify failed")
    require(classify_vtable_slot(0x01C1F4E0, ram_r, rom_r) == "ROM_OTHER", "ROM_OTHER classify failed")

    spec_counts = Counter(cat for _, _, cat, _ in CTL_SPEC)
    require(len(CTL_SPEC) == 88, f"CTL_SPEC length {len(CTL_SPEC)} != 88")
    require(dict(spec_counts) == EXPECTED_CAT_COUNTS, f"CTL_SPEC counts mismatch: {dict(spec_counts)}")

    # 6. Repo output guard
    blocked = False
    try:
        check_out_outside_repo(ROOT / "forbidden-report.txt")
    except SystemExit:
        blocked = True
    require(blocked, "repo output guard did not trigger")

    print("wifi-rxdma-ctl-xref selftest: all passed")


def main() -> int:
    ap = argparse.ArgumentParser(description="Offline WCN7850 RXDMA control-block & HAL vtable verifier")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--dir", type=pathlib.Path, default=DEFAULT_DIR)
    ap.add_argument("--fw", type=pathlib.Path, default=DEFAULT_FW)
    ap.add_argument("--cache", type=pathlib.Path, default=DEFAULT_CACHE)
    ap.add_argument("--out", type=pathlib.Path)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        run_selftest()
        return 0

    if args.out is not None:
        check_out_outside_repo(args.out)

    out_lines: list[str] = []
    emit = out_lines.append

    # 1. Load live Android HWIO control binaries (88 words total)
    blocks = [
        ("h_ctl4000.bin", 0xE0944000, 32),
        ("h_ctl4040.bin", 0xE0944040, 96),
        ("h_ctl5500.bin", 0xE0945500, 128),
        ("h_ctl6700.bin", 0xE0946700, 96),
    ]
    live_words: dict[int, int] = {}
    for fname, base, exp_len in blocks:
        raw = (args.dir / fname).read_bytes()
        if args.check:
            require(len(raw) == exp_len, f"{fname}: len {len(raw)} != {exp_len}")
        for off in range(0, len(raw), 4):
            live_words[base + off] = struct.unpack_from("<I", raw, off)[0]

    emit("=== (1) 88-Word Android RXDMA Control Block Classification ===")
    cat_counts: Counter[str] = Counter()
    mismatches = 0
    for va, exp_val, cat, note in CTL_SPEC:
        got = live_words[va]
        cat_counts[cat] += 1
        ok = got == exp_val
        if not ok:
            mismatches += 1
        emit(f"  0x{va:08x}: live=0x{got:08x} exp=0x{exp_val:08x} [{cat:20s}] {note}")
    emit(f"  Summary counts ({sum(cat_counts.values())} words): {dict(cat_counts)}")
    if args.check:
        require(len(live_words) == 88 and len(CTL_SPEC) == 88, "control word count != 88")
        require(mismatches == 0, f"{mismatches} live control words differed from spec")
        require(dict(cat_counts) == EXPECTED_CAT_COUNTS, f"category count mismatch: {dict(cat_counts)}")

    # 2. Formula proofs against amss20.bin & live HWIO
    fw = args.fw.read_bytes()
    segs = parse_wlan_pd_elf_segments(fw)
    ram_ranges = [(s, e) for s, e, _off, _fl in segs]

    rx1_tbl = struct.unpack("<5H", read_elf_va(fw, segs, RX1_TLV_TABLE_VA, 10))
    rx1_sim = pack_rx1_tlv_offsets(rx1_tbl, 8)
    rx2_sim = pack_rx2_htt0c_offsets(272, 0, 0, 144, 0, 0)
    ctl4064_sim = sim_ctl4064_vliw_clear(sim_rxdma_ring_map(0x1FF, 27, 3))
    ctl553c_sim = (sim_rxdma_ring_map(0x3FF, 30, 1), sim_rxdma_ring_map(0x1FF, 27, 1))
    ctl673c_sim = (sim_rxdma_ring_map(0x3FF, 30, 4), sim_rxdma_ring_map(0x1FF, 27, 4))

    emit("\n=== (2) Firmware Formula Proofs vs Live Android HWIO ===")
    emit(f"  amss20 0x{RX1_TLV_TABLE_VA:08x} raw={tuple(hex(x) for x in rx1_tbl)} +8 -> "
         f"({rx1_sim[0]:#010x}, {rx1_sim[1]:#010x}, {rx1_sim[2]:#010x})")
    emit(f"  HTT 0x0c rx2 (272,0,0,144,0,0) -> ({rx2_sim[0]:#010x}, {rx2_sim[1]:#010x}, {rx2_sim[2]:#010x})")
    emit(f"  wal_rx_ring_setup idx=2 VLIW clear -> 0x{ctl4064_sim:08x}")
    emit(f"  wal_rx_ring_setup idx=1 MAC0/1 map -> "
         f"MAC0=({ctl553c_sim[0]:#010x},{ctl553c_sim[1]:#010x}) MAC1=({ctl673c_sim[0]:#010x},{ctl673c_sim[1]:#010x})")
    if args.check:
        require(rx1_tbl == (0x0, 0x80, 0x108, 0x120, 0x140), f"unexpected 0x01401a70 table: {rx1_tbl}")
        require(
            rx1_sim == (live_words[0xE0945508], live_words[0xE094550C], live_words[0xE0945510]),
            "MAC0 rx1 TLV offset formula mismatch",
        )
        require(
            rx1_sim == (live_words[0xE0946708], live_words[0xE094670C], live_words[0xE0946710]),
            "MAC1 rx1 TLV offset formula mismatch",
        )
        require(
            rx2_sim == (live_words[0xE0944008], live_words[0xE094400C], live_words[0xE0944010]),
            "MAC0 rx2 HTT 0x0c TLV offset formula mismatch",
        )
        require(
            ctl4064_sim == live_words[0xE0944064] == live_words[0xE094406C],
            "4064/406c VLIW clear mismatch",
        )
        require(
            ctl553c_sim == (live_words[0xE094553C], live_words[0xE0945540]),
            "553c/5540 ring map mismatch",
        )
        require(
            ctl673c_sim == (live_words[0xE094673C], live_words[0xE0946740]),
            "673c/6740 ring map mismatch",
        )

    # 3. Verify live s_rxhw.bin wal_rx_ring descriptors (0x015189f8 + idx*0x130 + mac*0x98)
    rxhw = (args.dir / "s_rxhw.bin").read_bytes()
    rxhw_base = 0x015189E0
    emit("\n=== (3) Live s_rxhw.bin wal_rx_ring Descriptors (0x015189f8) ===")
    rxhw_parsed: dict[tuple[int, int], tuple[int, int]] = {}
    for idx in range(6):
        for mac in range(2):
            va = 0x015189F8 + idx * 0x130 + mac * 0x98
            off = va - rxhw_base
            base_lo, _base_hi, ring_sz_ent, flag14 = struct.unpack_from("<4I", rxhw, off + 0x08)
            tp_addr, = struct.unpack_from("<I", rxhw, off + 0x20)
            rxhw_parsed[(idx, mac)] = (base_lo, tp_addr)
            emit(
                f"  idx={idx} mac={mac} @0x{va:08x}: base_lo=0x{base_lo:08x} "
                f"+10=0x{ring_sz_ent:08x} +14={flag14} tp_addr=0x{tp_addr:08x}"
            )
    if args.check:
        require(rxhw_parsed[(0, 0)] == (0x01482910, 0x0147F30C), "rx0.m0 s_rxhw mismatch")
        require(rxhw_parsed[(1, 0)] == (0x01484AA8, 0x0147F318), "rx1.m0 s_rxhw mismatch")
        require(rxhw_parsed[(3, 0)] == (0x01484BB0, 0x0147F31C), "rx3.m0 s_rxhw mismatch")
        require(rxhw_parsed[(0, 1)] == (0x014835C0, 0x0147F314), "rx0.m1 s_rxhw mismatch")
        require(rxhw_parsed[(1, 1)] == (0x01484CC0, 0x0147F324), "rx1.m1 s_rxhw mismatch")
        require(rxhw_parsed[(3, 1)] == (0x01484DC8, 0x0147F328), "rx3.m1 s_rxhw mismatch")

    # 4. RXDMA HAL vtable (0x0141a1c0..0x0141a31c, 88 slots) & disassembly anchors
    pc_map, rom_ranges = load_asm_index(args.cache)
    vt_bytes = read_elf_va(fw, segs, VTABLE_BASE, VTABLE_SLOTS * 4)
    vt_counts: Counter[str] = Counter()
    ram_slots: list[tuple[int, int]] = []
    emit(f"\n=== (4) RXDMA HAL Vtable 0x{VTABLE_BASE:08x}..0x{VTABLE_BASE + VTABLE_SLOTS*4 - 4:08x} ({VTABLE_SLOTS} slots) ===")
    for i in range(VTABLE_SLOTS):
        va = VTABLE_BASE + i * 4
        target, = struct.unpack_from("<I", vt_bytes, i * 4)
        cls = classify_vtable_slot(target, ram_ranges, rom_ranges)
        vt_counts[cls] += 1
        if cls == "RAM":
            ram_slots.append((i * 4, target))
    emit(f"  Slot classes: {dict(vt_counts)}")
    emit("  RAM overrides: " + ", ".join(f"+0x{o:03x}=0x{t:08x}" for o, t in ram_slots))

    if args.check:
        require(vt_counts["RAM"] == 12, f"expected 12 RAM overrides, got {vt_counts['RAM']}")
        require(vt_counts["ROM_CAPTURED"] == 16, f"expected 16 ROM_CAPTURED, got {vt_counts['ROM_CAPTURED']}")
        require(vt_counts["NULL"] == 1, f"expected 1 NULL, got {vt_counts['NULL']}")
        uncap = vt_counts["ROM_WIN_1E53800"] + vt_counts["ROM_WIN_1287200"] + vt_counts["ROM_WIN_1267200"] + vt_counts["ROM_OTHER"]
        require(uncap == 59, f"expected 59 uncaptured ROM slots, got {uncap}")
        require(vt_counts["ROM_WIN_1E53800"] == 28, f"expected 28 slots in 0x01e53800..4800, got {vt_counts['ROM_WIN_1E53800']}")
        require(vt_counts["ROM_WIN_1287200"] == 14, f"expected 14 slots in 0x01287200..9100, got {vt_counts['ROM_WIN_1287200']}")
        require(vt_counts["ROM_WIN_1267200"] == 14, f"expected 14 slots in 0x01267200..8800, got {vt_counts['ROM_WIN_1267200']}")
        require(vt_counts["ROM_OTHER"] == 3, f"expected 3 slots in ROM_OTHER, got {vt_counts['ROM_OTHER']}")

    # 5. Disassembly anchors (strictly WLAN-PD + captured ROM)
    anchors = [
        # RING_MISC bit 7 = SRNG_IS_IDLE (0x014c61d0..278)
        (0x014C6218, "tstbit(r2,#0x7)"),
        (0x014C621C, "#0xbc"),
        (0x014C6224, "setbit(r2,#0x6)"),
        (0x014C6230, "clrbit(r2,#0x6)"),
        (0x014C6234, "#0x28"),
        (0x014C6240, "tstbit(r2,#0x7)"),
        (0x014C6278, "#0xb6"),
        # 0xe0944090 bit 16 writers (seg16 0x017a48c8 & seg7 0x01369bd8)
        (0x017A48E4, "0xe0944080"),
        (0x017A48E8, "0xe0944090"),
        (0x017A48EC, "setbit(r3,#0x10)"),
        (0x017A4908, "clrbit(r3,#0x10)"),
        (0x01369BE0, "0xe0944090"),
        (0x01369BE4, "setbit(r3,#0x10)"),
        (0x01369C08, "clrbit(r3,#0x10)"),
        # 0x018d3328 unconditional 5548/6748 = 7
        (0x018D3360, "memw(r3+#0x0) = #0x7"),
        (0x018D336C, "memw(r4+#0x0) = #0x7"),
        # 0x01e54b00 4078 bit0 -> 5538/6738 bit1
        (0x01E54B04, "0xe0944078"),
        (0x01E54B24, "0xe0945538"),
        (0x01E54B3C, "0xe0946738"),
        # wal_rx_ring_setup 4064/406c VLIW clears & 0x01401a70 rx1 loader
        (0x0189C314, "-0xe01"),
        (0x0189C31C, "#-0x7001"),
        (0x0189C328, "-0x38001"),
        (0x0189C334, "-0xe00001"),
        (0x0189C638, "call 0x1e54be8"),
        (0x01E54BFC, "0x1401a70"),
        # HTT 0x0c handler 0x0191a32c -> uncaptured ROM 0x01e54400 / 0x01e542c4 & wal_rx_attach 0x0191a71c -> 0x01e5388c
        (0x0191A3D4, "call 0x1e54400"),
        (0x0191A474, "call 0x1e542c4"),
        (0x0191A71C, "call 0x1e5388c"),
    ]
    emit(f"\n=== (5) WLAN-PD + Captured ROM Disassembly Anchors ({len(anchors)} checked) ===")
    for pc, needle in anchors:
        ins = pc_map.get(pc, "<MISSING>")
        emit(f"  0x{pc:08x}: {ins}")
        if args.check:
            require(needle in ins, f"anchor 0x{pc:08x}: expected {needle!r} in {ins!r}")

    # 6. Android live R0 RING_MISC check (0x000080c0 bit7=1 on rx0/1/3)
    emit("\n=== (6) Live Android R0 RING_MISC Bit 6/7 Check ===")
    for nm in ("rx0m0", "rx1m0", "rx3m0", "dst0m0", "rx2m0", "rx4m0"):
        raw = (args.dir / f"h_r0_{nm}.bin").read_bytes()
        misc, = struct.unpack_from("<I", raw, 0x10)
        dec = decode_ring_misc(misc)
        emit(f"  {nm:6s}: misc=0x{misc:08x} enable={int(dec['srng_enable'])} is_idle={int(dec['srng_is_idle'])}")
        if args.check:
            require(dec["srng_enable"] and dec["srng_is_idle"], f"{nm}: expected enable=1 & is_idle=1, got {misc:#x}")

    report = "\n".join(out_lines) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(report, encoding="utf-8")
    else:
        sys.stdout.write(report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
