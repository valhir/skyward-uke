#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline closure verifier following Boot 80 (piano-wifi-q6peek=3).

What it verifies 100% offline (zero adb, zero device flash/reboot):
1. Boot 80 Level 7 VDEV +12 ms Q6 assert (0x1c01bfc:0x1cbbedc, line#845):
   - amss20.bin 0x014fbff9 == "cmnos_thread_patch.c" (0x04d8 == 1240), matching
     boot80-wifi.log Q6-SFR.bin string and BHI debug (0000000d 014fbff9 000004d8).
   - w_c00c00.bin (0x01c00c00) instruction chain at 0x01c01a3c..0x01c01a68 & 0x01c01bf8.
   - Quantitative progression across before-scan -> after-scan -> RDDM q6dump.
2. Complete amss20.bin closure of all 5 remaining Boot 80 H5 diff blocks
   (accounting for overlapping SEG[2] vs SEG[16] around 0x017a0690):
   - wcss_b5_0200 (WFSS_PMM_R0_* / LPM / sleep FSM & 0x01405b38..68 PMM table).
   - wcss_b5_0000 (0xe0b5001c zero PF_X/seg13 refs; sole 0xe0b50000 immext @ 0x0181a360).
   - wcss_b4_0000 (+0x58/+0x68 match Android before-scan, shift only after-scan;
     0x0136286c/cec & SEG[16] 0x017a0660/690/6f4; 0xe0b40000 only in table 0x01a6a548).
   - wcss_ba_0000 (+0x50/+0x54 zero PF_X immext hits; seg13 covers 0xe0ba0080..0170 only).
   - s_pmm_r2 (15/32 cold-boot zeros vs 17 Android WoW snapshot entries).
3. Official RXDMA ring strings (RX_SRC_RING_LOCAL_* / whal_rxdma_release_ring_leaked),
   all 33 distinct 0xe094xxxx PF_X immext bases in amss20.bin, and full 54-cluster
   (799 non-IOVA words) Boot 76 / Boot 80 HRAM diff classification vs Android.

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
ROM_C00C00_BIN = PRIVATE_DUMP / "android-q6rom-20261213/w_c00c00.bin"
BOOT80_LOG = PRIVATE_DUMP / "boot80-wifi.log"
BOOT76_LOG = PRIVATE_DUMP / "boot76-wifi.log"
H5_DIR = PRIVATE_DUMP / "android-wcss-umac14-h5-20261214"
SCAN_DIR = PRIVATE_DUMP / "android-athdiag-scan-20261213"
BASE_DIR = PRIVATE_DUMP / "android-baseline-20261213"

C00C00_BASE = 0x01C00C00
HRAM_BASE = 0x0147F000
SEG16_INDEX = 16


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (prevents private output leaks)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def decode_hexagon_immext(word: int) -> int | None:
    """Decode Hexagon immext(#imm26) instruction encoding, or None if not immext."""
    if (word & 0xF0000000) == 0x00000000:
        return ((((word & 0x0FFF0000) >> 2) | (word & 0x3FFF)) << 6) & 0xFFFFFFFF
    return None


def parse_elf_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit LE ELF amss20.bin preserving segment index."""
    e_phoff, = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[dict[str, int]] = []
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from("<8I", fw, off)
        if p_type == 1:
            segs.append(
                {
                    "idx": idx,
                    "va": p_vaddr,
                    "off": p_offset,
                    "filesz": p_filesz,
                    "memsz": p_memsz,
                    "flags": p_flags,
                }
            )
    return segs


def read_va(fw: bytes, segs: list[dict[str, int]], va: int, size: int, prefer_highest: bool = True) -> bytes:
    """Read virtual bytes from ELF PT_LOAD; prefer_highest picks SEG[16] over overlapping SEG[2]."""
    matches = [s for s in segs if s["va"] <= va and va + size <= s["va"] + s["filesz"]]
    if not matches:
        raise KeyError(f"VA 0x{va:08x} (+{size}) not backed by amss20.bin PT_LOAD")
    seg = matches[-1] if prefer_highest else matches[0]
    rel = va - seg["va"]
    return fw[seg["off"] + rel : seg["off"] + rel + size]


def read_cstr(fw: bytes, segs: list[dict[str, int]], va: int, maxlen: int = 128) -> str:
    """Read NUL-terminated ASCII string from amss20.bin."""
    raw = read_va(fw, segs, va, maxlen)
    return raw.split(b"\x00", 1)[0].decode("ascii", "strict")


def group_hram_diff_clusters(diffs: list[tuple[int, int, int, int | None]], max_gap: int = 16) -> list[list[tuple[int, int, int, int | None]]]:
    """Group sorted (addr, b76_val, android_val, b80_val) diffs into clusters with gap <= max_gap."""
    clusters: list[list[tuple[int, int, int, int | None]]] = []
    for item in diffs:
        if not clusters or item[0] - clusters[-1][-1][0] > max_gap:
            clusters.append([item])
        else:
            clusters[-1].append(item)
    return clusters


def apply_b5_0230_pmm_masks(init_word: int, and_mask: int, clear_wake_mask: int = 0x10) -> int:
    """Simulate amss20.bin 0x01405b38..44 PMM wake/sleep bit masks."""
    return (init_word & and_mask) & (~clear_wake_mask & 0xFFFFFFFF)


def verify_boot80_assert_and_progression(fw: bytes, segs: list[dict[str, int]], rom_c00: bytes, log_text: str) -> dict[str, Any]:
    """Verify VDEV +12 ms line#845 assert and Boot 80 quantitative state transitions."""
    assert read_cstr(fw, segs, 0x014FBFF9, 32) == "cmnos_thread_patch.c"
    assert "cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845" in log_text
    assert "debug 0000000d 014fbff9 000004d8" in log_text
    assert 0x04D8 == 1240

    expected_rom_words = {
        0x01C01A3C: 0x5A4A5CB8,
        0x01C01A48: 0x5A4A6194,
        0x01C01A50: 0x5A4A5CDC,
        0x01C01A5C: 0x7E0369A0,
        0x01C01A60: 0x1000C0CE,
        0x01C01A64: 0x5A4A5D80,
        0x01C01BF8: 0x5A12D1B2,
    }
    for va, exp in expected_rom_words.items():
        got, = struct.unpack_from("<I", rom_c00, va - C00C00_BASE)
        assert got == exp, f"w_c00c00 @0x{va:08x}: expected 0x{exp:08x}, got 0x{got:08x}"

    assert "q6peek before-scan tp @0147f300: 00000000 00000000 00000000 00000000" in log_text
    assert "q6peek before-scan tp @0147f320: 00000010 00000000" in log_text
    assert "q6peek after-scan summary: r2(rx1=0000003c/00000000 rx0=00000034/00000000 rx3=0000003c/00000000 dst0=000000d0/00000090) tp(rx0=00000024 rx1=00000000 rx3=00000000 dst0_hp=000000d0)" in log_text
    assert "q6 rxdma ptrs: rx1_tp[@0147f318]=00000000 dst0_hp[@0147f320]=000000d0 rx0_tp[@0147f30c]=00000034 rx3_tp[@0147f31c]=00000000 rx3_r0=e09424b0" in log_text
    assert "q6 rx_ring[0].hw @015189f8 [+020]: 0147f30c 00000000 e0943028 00000000 00000001 00000000 00000001 00040002" in log_text
    assert "q6 rx_ring[0].hw @015189f8 [+040]: 00000034 00000000" in log_text
    assert "q6 rx_ring[0].hw @015189f8 [+080]: 00000000 00000000 000000c0 00000000 00000040 00000010" in log_text
    assert "q6 rx_ring[1].hw @01518b28 [+020]: 0147f318 00000000 e0943018 00000000 00000001 00000000 00000000 003e003e" in log_text
    assert "q6 rx_ring[1].hw @01518b28 [+080]: 00000000 00000000 000000c0 00000000 00000040 00000040" in log_text
    assert "q6 rx_ring[3].hw @01518d88 [+020]: 0147f31c 00000000 e0943050 00000000 00000001 00000000 00000001 003e003e" in log_text
    assert "q6 rx_ring[3].hw @01518d88 [+080]: 00000000 00000000 000000c0 00000000 00000040 00000040" in log_text

    return {
        "assert_file": "cmnos_thread_patch.c",
        "assert_line_dec": 1240,
        "assert_line_hex": "0x04d8",
        "rx_tp_progression": {
            "before_scan": {"dst0_hp": "0x10", "rx0_tp": "0x0", "rx1_tp": "0x0", "rx3_tp": "0x0"},
            "after_scan": {"dst0_hp": "0xd0", "dst0_tp": "0x90", "rx0_tp": "0x24", "rx1_tp": "0x0", "rx3_tp": "0x0"},
            "rddm": {"dst0_hp": "0xd0", "rx0_tp": "0x34", "rx1_tp": "0x0", "rx3_tp": "0x0"},
        },
        "rom_words_verified": len(expected_rom_words),
    }


def scan_pf_x_immexts(fw: bytes, segs: list[dict[str, int]]) -> dict[int, list[tuple[int, int]]]:
    """Scan all PF_X segments for Hexagon immext(#imm26) instructions."""
    hits: dict[int, list[tuple[int, int]]] = {}
    for seg in segs:
        if not (seg["flags"] & 1):
            continue
        blob = fw[seg["off"] : seg["off"] + seg["filesz"]]
        for j in range(0, len(blob), 4):
            w, = struct.unpack_from("<I", blob, j)
            imm = decode_hexagon_immext(w)
            if imm is not None:
                hits.setdefault(imm, []).append((seg["idx"], seg["va"] + j))
    return hits


def verify_h5_five_diff_blocks(fw: bytes, segs: list[dict[str, int]], log_text: str) -> dict[str, Any]:
    """Close all 5 remaining Boot 80 H5 diff blocks against amss20.bin and Android H5."""
    # Confirm SEG[2] vs SEG[16] overlap around 0x017a0690 explicitly
    overlap_segs = [s["idx"] for s in segs if s["va"] <= 0x017A0690 < s["va"] + s["filesz"]]
    assert overlap_segs == [2, 16], f"Expected [2, 16] overlap at 0x017a0690, got {overlap_segs}"

    imm_hits = scan_pf_x_immexts(fw, segs)

    # 1. wcss_b5_0200 (WFSS_PMM_R0_*)
    assert read_cstr(fw, segs, 0x014FAA25, 64) == "whal_wmac_fw_assisted_sleep_pmm_wlan_seq_hwdtim___RAM"
    assert read_cstr(fw, segs, 0x014FAA5B, 64) == "WFSS_PMM_R0_WLAN0_STATUS_REG2/WLAN0_SM"
    assert read_cstr(fw, segs, 0x014FAA82, 64) == "WFSS_PMM_R0_WLAN1_STATUS_REG2/WLAN1_SM"

    b5_200_vas = {va for _, va in imm_hits.get(0xE0B50200, [])}
    b5_240_vas = {va for _, va in imm_hits.get(0xE0B50240, [])}
    for va in (0x014C34CC, 0x014C0E34, 0x014C02DC, 0x014C02FC, 0x014C5E8C, 0x014C5EA4, 0x014C5FB4, 0x014C5FDC):
        assert va in b5_200_vas, f"Missing 0xe0b50200 immext at 0x{va:08x}"
    for va in (0x014C0E2C, 0x014C0E50, 0x014C1668, 0x014C169C, 0x014C1814, 0x014C1820):
        assert va in b5_240_vas, f"Missing 0xe0b50240 immext at 0x{va:08x}"

    pmm_tbl = struct.unpack("<13I", read_va(fw, segs, 0x01405B38, 52))
    assert pmm_tbl[0] == 0xE0B50230 and pmm_tbl[1] == 0x11111111
    assert pmm_tbl[2] == 0xE0B50230 and pmm_tbl[3] == 0xEFFEFEFF
    assert pmm_tbl[12] == 0xE0B50220
    assert apply_b5_0230_pmm_masks(pmm_tbl[1], pmm_tbl[3]) == 0x01101001
    assert (apply_b5_0230_pmm_masks(pmm_tbl[1], pmm_tbl[3]) & 0x00100000) == 0x00100000

    # Verify exact PF_X zero direct immext/32-bit hits on unmapped-in-SW status offsets
    all_u32: dict[int, list[tuple[int, int]]] = {}
    for s in segs:
        blob = fw[s["off"] : s["off"] + s["filesz"]]
        for j in range(0, len(blob) - 3, 4):
            w, = struct.unpack_from("<I", blob, j)
            if (0xE0B40000 <= w < 0xE0B60000) or (0xE0BA0000 <= w < 0xE0BB0000) or (0x00B40000 <= w < 0x00B60000) or (0x00BA0000 <= w < 0x00BB0000):
                all_u32.setdefault(w, []).append((s["idx"], s["va"] + j))

    # 2. wcss_b5_0000: only 1 immext(#0xe0b50000) hit @ 0x0181a360 (-0x1f4affec = 0xe0b50014)
    b5_000_hits = imm_hits.get(0xE0B50000, [])
    assert b5_000_hits == [(16, 0x0181A360)], f"Unexpected 0xe0b50000 hits: {b5_000_hits}"
    w_a364, = struct.unpack_from("<I", read_va(fw, segs, 0x0181A364, 4), 0)
    assert w_a364 == 0x78004285  # r5 = ##-0x1f4affec (0xe0b50014)
    assert 0xE0B5001C not in all_u32 and 0x00B5001C not in all_u32

    # 3. wcss_b4_0000: before-scan matches Android on +0x58=0x1008 & +0x68=0x80001; shifts in after-scan
    assert "q6peek before-scan wcss_b4_0000 @e0b40000: 00000080 " in log_text
    assert "q6peek before-scan wcss_b4_0000 @e0b40040: 6c366c6c 026c026c 0202026c 02020202 00020202 00000000 00001008 00000001" in log_text
    assert "q6peek before-scan wcss_b4_0000 @e0b40060: 12000085 00001001 00080001 00000101" in log_text
    assert "q6peek after-scan wcss_b4_0000 @e0b40000: 00000180 " in log_text
    assert "q6peek after-scan wcss_b4_0000 @e0b40040: 6c366c6c 026c026c 0202026c 02020202 00020202 00000000 00001018 00000001" in log_text
    assert "q6peek after-scan wcss_b4_0000 @e0b40060: 12000085 00001001 00080014 00000101" in log_text

    b4_00_hits = imm_hits.get(0xE0B40000, [])
    assert b4_00_hits == [], f"Expected 0 immext(#0xe0b40000), got {b4_00_hits}"
    b4_tbl = struct.unpack("<4I", read_va(fw, segs, 0x01A6A548, 16))
    assert b4_tbl == (0xE0B40000, 0x00B40000, 0x0, 0x718), f"Unexpected 0x01a6a548 tuple: {b4_tbl}"
    b4_40_hits = imm_hits.get(0xE0B40040, [])
    for seg_va in ((7, 0x0136286C), (7, 0x01362CEC), (16, 0x017A0660), (16, 0x017A0690), (16, 0x017A06F4)):
        assert seg_va in b4_40_hits, f"Missing 0xe0b40040 hit {seg_va}"

    # 4. wcss_ba_0000: 0 immext hits in 0xe0ba0000..0xe0ba007f; seg13 0x01528998..cc only covers 0xe0ba0080..170
    assert imm_hits.get(0xE0BA0000, []) == [] and imm_hits.get(0xE0BA0040, []) == []
    seg13_ba = struct.unpack("<14I", read_va(fw, segs, 0x01528998, 56))
    assert all(0xE0BA0080 <= w <= 0xE0BA0170 for w in seg13_ba)
    assert (10, 0x014B4D60) in imm_hits.get(0xE0BA0080, []) or (11, 0x014B4D60) in imm_hits.get(0xE0BA0080, [])

    # 5. s_pmm_r2: Android H5 has 15 zeros + 17 non-zero WoW snapshots; Boot 80 macOS has 0 across all 32 words
    and_pmm = struct.unpack("<32I", (H5_DIR / "s_pmm_r2.bin").read_bytes())
    assert sum(1 for x in and_pmm if x == 0) == 15 and sum(1 for x in and_pmm if x != 0) == 17

    # 6. Confirm zero host writes to H5 domains in kprobe_mmio_init.txt
    host_h5_writes = 0
    for line in (BASE_DIR / "kprobe_mmio_init.txt").read_text().splitlines():
        m = re.search(r"reg=(0x[0-9a-fA-F]+)", line)
        if m:
            r = int(m.group(1), 16)
            if 0xB40000 <= r < 0xBB0000 or 0x140000 <= r < 0x145000 or 0x900000 <= r < 0x901000 or 0x94B000 <= r < 0x94C000:
                host_h5_writes += 1
    assert host_h5_writes == 0

    return {
        "overlap_0x017a0690_segs": overlap_segs,
        "wcss_b5_0200_table_ok": True,
        "wcss_b5_0000_sole_immext": "0x0181a360 (-0x1f4affec = 0xe0b50014)",
        "wcss_b4_0000_table": "0x01a6a548 (0xe0b40000, size=0x718)",
        "wcss_ba_seg13_count": len(seg13_ba),
        "s_pmm_r2_android_nonzero": 17,
        "host_kprobe_h5_writes": host_h5_writes,
    }


def parse_hram_from_log(path: pathlib.Path) -> dict[int, int]:
    """Parse crash: q6dump hram @xxxxxxxx words from a PianoWifi log."""
    res: dict[int, int] = {}
    for line in path.read_text(errors="replace").splitlines():
        m = re.search(r"q6dump hram @([0-9a-f]+):\s*(.+)", line)
        if m:
            addr = int(m.group(1), 16)
            for i, tok in enumerate(m.group(2).split()):
                if len(tok) == 8:
                    try:
                        res[addr + i * 4] = int(tok, 16)
                    except ValueError:
                        pass
    return res


def verify_rxdma_names_and_hram_clusters(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify official RXDMA names, 33 0xe094xxxx immext bases, and 54-cluster HRAM closure."""
    expected_strings = {
        0x01A4AA5B: "whal_rxdma_release_ring_leaked",
        0x01A4AAD4: "RX_SRC_RING_LOCAL_STATUS",
        0x01A4AAED: "RX_SRC_RING_LOCAL_PKT",
        0x01A4AB03: "RX_SRC_RING_REMOTE_PKT",
        0x01A4AB1A: "RX_SRC_RING_LOCAL_DESC",
        0x01A4ABBC: "RX_DEST_RING_FW_DEST",
    }
    for va, exp in expected_strings.items():
        assert read_cstr(fw, segs, va, 48) == exp

    imm_hits = scan_pf_x_immexts(fw, segs)
    e094_bases = sorted(k for k in imm_hits if 0xE0940000 <= k < 0xE0950000)
    assert len(e094_bases) == 33, f"Expected 33 0xe094xxxx immext bases, got {len(e094_bases)}"
    assert any(va == 0x018D6604 for _, va in imm_hits[0xE0943000])
    assert any(va == 0x014C6704 or va == 0x014C69DC for _, va in imm_hits[0xE0942140])

    b76_hram = parse_hram_from_log(BOOT76_LOG)
    b80_hram = parse_hram_from_log(BOOT80_LOG)
    assert len(b76_hram) == 2944 and len(b80_hram) == 2944

    s_hram = b"".join((SCAN_DIR / f"s_hram_{i:02d}.bin").read_bytes() for i in range(10))
    c1_hram = b"".join((SCAN_DIR / f"c1_hram_{i:02d}.bin").read_bytes() for i in range(10))

    diffs: list[tuple[int, int, int, int | None]] = []
    for addr in sorted(b76_hram):
        o = addr - HRAM_BASE
        if 0 <= o <= len(s_hram) - 4:
            sv, = struct.unpack_from("<I", s_hram, o)
            cv, = struct.unpack_from("<I", c1_hram, o)
            bv = b76_hram[addr]
            if sv == cv and bv != sv:
                if not (0x98000000 <= bv <= 0x9FFFFFFF or 0x98000000 <= sv <= 0x9FFFFFFF):
                    diffs.append((addr, bv, sv, b80_hram.get(addr)))

    clusters = group_hram_diff_clusters(diffs, max_gap=16)
    assert len(diffs) == 799, f"Expected 799 non-IOVA diffs, got {len(diffs)}"
    assert len(clusters) == 54, f"Expected 54 HRAM clusters, got {len(clusters)}"

    # Spot-check structural clusters across Boot 76, Boot 80, and Android
    starts = {cl[0][0]: cl for cl in clusters}
    assert starts[0x0147F508][0][1:3] == (0x01000401, 0x01070401)
    assert starts[0x0147FE24][0][1:3] == (0x0, 0x02000134)
    assert len(starts[0x014825D4]) == 33 and starts[0x0148273C][0][1:3] == (0x100000, 0x70000)
    assert len(starts[0x01484B20]) == 2 and len(starts[0x01484DC8]) == 30
    assert [0x0148B98C + i * 0x5E0 for i in range(5)] == [
        0x0148B98C,
        0x0148BF6C,
        0x0148C54C,
        0x0148CB2C,
        0x0148D10C,
    ]
    for a in (0x0148B98C, 0x0148BF6C, 0x0148C54C, 0x0148CB2C, 0x0148D10C):
        assert starts[a][0][1:3] == (0x0, 0x07000000) and starts[a][0][3] == 0x0

    return {
        "rxdma_names_verified": len(expected_strings),
        "e094_immext_bases": len(e094_bases),
        "hram_non_iova_diff_words": len(diffs),
        "hram_clusters": len(clusters),
    }


def run_selftest() -> None:
    """Fast self-contained checks on immext, path guard, PMM bit-mask, and cluster grouping."""
    assert is_inside_repo(ROOT / "tools/_bad.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok.json")) is False
    assert decode_hexagon_immext(0x0E0B5400) == 0xE0B50000
    assert decode_hexagon_immext(0x0E0B5001) == 0xE0B40040
    assert decode_hexagon_immext(0x78004285) is None
    assert apply_b5_0230_pmm_masks(0x11111111, 0xEFFEFEFF, 0x10) == 0x01101001
    assert (apply_b5_0230_pmm_masks(0x11111111, 0xEFFEFEFF, 0x10) & 0x00100000) == 0x00100000
    grp = group_hram_diff_clusters([(0x100, 1, 2, 1), (0x10C, 3, 4, 3), (0x130, 5, 6, 5)], max_gap=16)
    assert len(grp) == 2 and len(grp[0]) == 2 and len(grp[1]) == 1


def run_checks() -> dict[str, Any]:
    """Run all Boot 80 offline closure verifications."""
    fw = AMSS20_BIN.read_bytes()
    segs = parse_elf_segments(fw)
    rom_c00 = ROM_C00C00_BIN.read_bytes()
    log_text = BOOT80_LOG.read_text(errors="replace")
    return {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "assert_and_progression": verify_boot80_assert_and_progression(fw, segs, rom_c00, log_text),
        "h5_five_diff_blocks": verify_h5_five_diff_blocks(fw, segs, log_text),
        "rxdma_and_hram_clusters": verify_rxdma_names_and_hram_clusters(fw, segs),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify all offline Boot 80 closure assertions")
    ap.add_argument("--out", type=pathlib.Path, help="Optional JSON report path outside repo")
    args = ap.parse_args(argv)

    if args.out is not None and is_inside_repo(args.out):
        print(f"Refusing to write output inside git repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        ap.print_help()
        return 0

    if args.selftest:
        run_selftest()
        print("SELFTEST: PASS")

    report: dict[str, Any] = {}
    if args.check:
        report = run_checks()
        print(
            "CHECK: PASS "
            f"(assert={report['assert_and_progression']['assert_file']}:{report['assert_and_progression']['assert_line_dec']}, "
            f"overlap={report['h5_five_diff_blocks']['overlap_0x017a0690_segs']}, "
            f"e094_bases={report['rxdma_and_hram_clusters']['e094_immext_bases']}, "
            f"hram_clusters={report['rxdma_and_hram_clusters']['hram_clusters']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"Wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
