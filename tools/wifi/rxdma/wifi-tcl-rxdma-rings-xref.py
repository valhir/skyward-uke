#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for amss20.bin 0xe0a4xxxx (TCL), the complete 874-hit
0xe0xxxxxx PF_X immext census, the 4 firmware ring name tables, Android s_rxhw
vs s_tp_a layout, and Boot 75/76 R2 TP vs Q6 SRAM 0x0147f3xx parity.

Usage:
    python3 tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository.
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
import pathlib
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_HWIO_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_BOOT75_LOG = ROOT.parent / "muyu-private-dump/boot75-wifi.log"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"

AMSS_TCL_RXDMA_ANCHORS: tuple[tuple[str, int, int], ...] = (
    ("tcl_cmn_0034", 0x014BEFE0, 0x0E0A5000),
    ("tcl_ring_en_4a00", 0x014C68F4, 0x0E0A5128),
    ("tcl_r2_6000", 0x01888FB4, 0x0E0A5180),
    ("tcl_r2_6044", 0x0188931C, 0x0E0A5181),
    ("tcl_stat_708c", 0x018D80A4, 0x0E0A51C2),
    ("mac0_base_imm", 0x014C79B8, 0x0E0A6000),
    ("mac1_base_imm", 0x014C79D4, 0x0E0A7000),
    ("hwio_base_imm", 0x018C3CE8, 0x0E004000),
    ("vt_rxdma_leaked", 0x014225B0, 0x01368EE4),
    ("vt_rxdma_unpause", 0x014225B4, 0x01369160),
    ("vt_rxdma_flush", 0x014225BC, 0x01368784),
    ("vt_get_src_srng", 0x014225C4, 0x013691DC),
    ("vt_get_dst_srng", 0x014225C8, 0x013691F4),
    ("vt_rxdma_base_ref", 0x01692B34, 0x0142245C),
    ("rxpcu_bufsz_imm", 0x01369084, 0x00154649),
    ("rxdma_snap_20bc", 0x014C5CA8, 0x0E095082),
    ("rxdma_stall_b5_imm", 0x014C5E8C, 0x0E0B5408),
    ("rxdma_setup_r2_3018", 0x0189C0D0, 0x0E0950C0),
    ("rxdma_setup_9249", 0x0189C4F4, 0x00925249),
    ("rxdma_full_empty_imm", 0x018D6604, 0x0E0950C0),
    ("rxdma_hp_tp_imm", 0x018D6AE4, 0x0E0950C1),
    ("rxdma_reo_copy_imm", 0x01936DF0, 0x0E0950C1),
    ("ring_tbl_r2_imm", 0x01926BCC, 0x001A52AA),
    ("ring_tbl_r3_imm", 0x01926BEC, 0x001A52AE),
)

EXPECTED_A4_SEGS: dict[int, int] = {11: 21, 16: 24}

EXPECTED_A4_PAGES: dict[int, int] = {
    0xE0A40000: 10,
    0xE0A42000: 4,
    0xE0A44000: 24,
    0xE0A45000: 2,
    0xE0A46000: 3,
    0xE0A47000: 1,
    0xE0A48000: 1,
}

EXPECTED_RING_TABLES: tuple[tuple[str, int, tuple[str, ...]], ...] = (
    (
        "tcl_tqm_wbm",
        0x014FAC08,
        (
            "TCL_GSE_CMD_RING",
            "TCL_GSE_STATUS_RING",
            "TCL2FW_OUTPUT_RING",
            "TQM_HIPRI_CMD_RING",
            "TQM_LOWPRI_CMD_RING",
            "FW2TQM_ENT_RING",
            "TQM_HIPRI_STATUS_RING",
            "TQM_LOWPRI_STATUS_RING",
            "TCL2TQM_ENT_RING",
            "WBM2TQM_DESC_RING",
            "TQM2WBM_REL_RING",
            "WBM2REO_DESC_RING",
        ),
    ),
    (
        "rxdma_wbm_reo",
        0x014FAF70,
        (
            "RXDMA2WBM_REL_RING",
            "RXDMA2REO_CMD_RING",
            "WBM2RXDMA_DESC_RING",
        ),
    ),
    (
        "rx_src_rings",
        0x01A4AA80,
        (
            "RX_SRC_RING_LOCAL_STATUS",
            "RX_SRC_RING_LOCAL_PKT",
            "RX_SRC_RING_REMOTE_PKT",
            "RX_SRC_RING_LOCAL_DESC",
            "RX_SRC_RING_MONITOR_STATUS",
            "RX_SRC_RING_MONITOR_PKT",
            "RX_SRC_RING_MONITOR_DESC",
        ),
    ),
    (
        "rx_dest_rings",
        0x01A4AB80,
        (
            "RX_DEST_RING_FW_DEST",
            "RX_DEST_RING_MONITOR_DEST",
            "RX_DEST_RING_HOST_DEST",
            "RX_DEST_RING_REO_DEST",
            "RX_DEST_RING_WBM_DEST",
        ),
    ),
)

SRXHW_VA_BASE = 0x015189E0
SRC_TBL_VA = 0x015189F8
DST_TBL_VA = 0x01519250


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf_loads(elf: bytes) -> list[tuple[int, int, int, int, int]]:
    """Parse ELF32 PT_LOAD headers as (phdr_idx, vaddr, offset, filesz, flags)."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("Expected little-endian ELF32 image")
    e_phoff, = struct.unpack_from("<I", elf, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf, 42)
    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _paddr, p_filesz, _memsz, p_flags, _align = struct.unpack_from(
            "<8I", elf, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
            segs.append((i, p_vaddr, p_offset, p_filesz, p_flags))
    return segs


def read_elf_bytes(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], va: int, size: int
) -> bytes:
    """Read size bytes starting at ELF virtual address va."""
    for _idx, vaddr, offset, filesz, _flags in segs:
        if vaddr <= va and va + size <= vaddr + filesz:
            start = offset + (va - vaddr)
            return elf[start : start + size]
    raise ValueError(f"VA range 0x{va:08x}+0x{size:x} not mapped in ELF")


def read_elf_u32(elf: bytes, segs: list[tuple[int, int, int, int, int]], va: int) -> int:
    """Read little-endian uint32 at ELF virtual address va."""
    return struct.unpack("<I", read_elf_bytes(elf, segs, va, 4))[0]


def decode_immext_base(word: int) -> int | None:
    """Return upper-26-bit aligned immediate base if word is a Hexagon immext, else None."""
    if (word >> 28) != 0:
        return None
    top12 = (word >> 16) & 0xFFF
    low14 = word & 0x3FFF
    return (top12 << 20) | (low14 << 6)


def scan_immext_with_seg(
    elf: bytes, segs: list[tuple[int, int, int, int, int]]
) -> list[tuple[int, int, int]]:
    """Return (phdr_idx, va, imm_base) for all Hexagon immext instructions in PF_X segments."""
    hits: list[tuple[int, int, int]] = []
    for idx, vaddr, offset, filesz, flags in segs:
        if (flags & 1) == 0:
            continue
        words = struct.unpack_from(f"<{filesz // 4}I", elf, offset)
        for i, w in enumerate(words):
            base = decode_immext_base(w)
            if base is not None:
                hits.append((idx, vaddr + i * 4, base))
    return hits


def cluster_vas(vas: list[int], max_gap: int = 0x200) -> list[tuple[int, int, int]]:
    """Cluster sorted VAs using consecutive gap > max_gap."""
    if not vas:
        return []
    ordered = sorted(vas)
    clusters: list[tuple[int, int, int]] = []
    start = ordered[0]
    prev = ordered[0]
    count = 1
    for va in ordered[1:]:
        if va - prev > max_gap:
            clusters.append((start, prev, count))
            start = va
            count = 1
        else:
            count += 1
        prev = va
    clusters.append((start, prev, count))
    return clusters


def parse_ring_name_table(
    elf: bytes,
    segs: list[tuple[int, int, int, int, int]],
    table_va: int,
    count: int,
) -> list[tuple[int, int, int, str]]:
    """Read count 12-byte (id, len, str_va) ring-table entries from ELF."""
    raw = read_elf_bytes(elf, segs, table_va, count * 12)
    out: list[tuple[int, int, int, str]] = []
    for idx in range(count):
        rid, slen, str_va = struct.unpack_from("<3I", raw, idx * 12)
        s_raw = read_elf_bytes(elf, segs, str_va, slen)
        if not s_raw.endswith(b"\x00"):
            raise AssertionError(
                f"Ring table 0x{table_va:08x}[{idx}] missing NUL terminator at 0x{str_va:08x}"
            )
        out.append((rid, slen, str_va, s_raw[:-1].decode("ascii")))
    return out


def check_s_rxhw_layout(hwio_dir: pathlib.Path) -> dict[str, Any]:
    """Verify Android s_rxhw.bin (0x015189e0) and s_tp_a.bin (0x0147f300) struct layout."""
    rxhw = (hwio_dir / "s_rxhw.bin").read_bytes()
    tp_raw = (hwio_dir / "s_tp_a.bin").read_bytes()
    if len(rxhw) != 3680 or len(tp_raw) != 64:
        raise AssertionError(f"Unexpected dump sizes: s_rxhw={len(rxhw)}, s_tp_a={len(tp_raw)}")
    s_tp_a = struct.unpack("<16I", tp_raw)

    def u32(off: int) -> int:
        return struct.unpack_from("<I", rxhw, off)[0]

    src0 = SRC_TBL_VA - SRXHW_VA_BASE  # 0x18
    src_stride = 304  # 2 * 152 B/MAC
    dst0 = DST_TBL_VA - SRXHW_VA_BASE  # 0x870

    expected_src: tuple[tuple[str, int, dict[int, int]], ...] = (
        (
            "rx0.m0",
            0,
            {
                0x08: 0x01482910,
                0x20: 0x0147F30C,
                0x28: 0xE0943028,
                0x40: s_tp_a[3],
                0x68: 0xE0942258,
                0x74: 0x00040000,
            },
        ),
        (
            "rx1.m0",
            1,
            {
                0x08: 0x01484AA8,
                0x20: 0x0147F318,
                0x28: 0xE0943018,
                0x40: s_tp_a[6],
                0x68: 0xE0942168,
                0x74: 0x00080000,
            },
        ),
        (
            "rx2.m0",
            2,
            {
                0x20: 0x0147F338,
                0x28: 0xE0943000,
                0x68: 0xE0942000,
            },
        ),
        (
            "rx3.m0",
            3,
            {
                0x08: 0x01484BB0,
                0x20: 0x0147F31C,
                0x28: 0xE0943050,
                0x40: s_tp_a[7],
                0x68: 0xE09424B0,
                0x74: 0x00080000,
            },
        ),
        (
            "rx4.m0",
            4,
            {
                0x28: 0xE0943038,
                0x68: 0xE0942348,
            },
        ),
    )

    for label, slot, fields in expected_src:
        base_off = src0 + slot * src_stride
        for f_off, exp in fields.items():
            got = u32(base_off + f_off)
            if got != exp:
                raise AssertionError(
                    f"s_rxhw {label} +0x{f_off:02x}: got 0x{got:08x}, expected 0x{exp:08x}"
                )

    expected_dst0 = {
        0x20: 0xE0943074,
        0x28: 0x0147F320,
        0x38: 0xE0942690,
        0x70: s_tp_a[8],
    }
    for f_off, exp in expected_dst0.items():
        got = u32(dst0 + f_off)
        if got != exp:
            raise AssertionError(
                f"s_rxhw dst0.m0 +0x{f_off:02x}: got 0x{got:08x}, expected 0x{exp:08x}"
            )

    return {
        "rx0_tp_live": f"0x{s_tp_a[3]:08x}",
        "rx1_tp_live": f"0x{s_tp_a[6]:08x}",
        "rx3_tp_live": f"0x{s_tp_a[7]:08x}",
        "dst0_hp_live": f"0x{s_tp_a[8]:08x}",
    }


def check_boot75_76_logs(boot75_log: pathlib.Path, boot76_log: pathlib.Path) -> dict[str, Any]:
    """Verify Boot 75 & Boot 76 R2 BAR0 zero-TP vs Q6 SRAM rx0 wrap / rx1,rx3 pin."""
    b76 = boot76_log.read_text(encoding="utf-8", errors="ignore")
    b76_required = (
        (
            "b76_after_scan",
            "rxdma snap after-scan: rx1=(hp=0000003e tp=00000000 st=003e0000 misc=00008040) "
            "rx3=(hp=0000003e tp=00000000) rx0=(hp=00000036 tp=00000000) "
            "dst0=(hp=000000d8 tp=00000098",
        ),
        (
            "b76_src_r2",
            "rxdma src r2: r00=(00001ffe 00000000) r08=(00001ffe 00000000) "
            "r10=(deadc0de deadc0de) rx1=(0000003e 00000000) m1_rx1=(00000018 00000000) "
            "rx0=(00000006 00000000) rx3=(0000003e 00000000)",
        ),
        (
            "b76_crash_ptrs",
            "crash: q6 rxdma ptrs: rx1_tp[@0147f318]=00000000 dst0_hp[@0147f320]=000000d8 "
            "rx0_tp[@0147f30c]=00000036 rx3_tp[@0147f31c]=00000000",
        ),
    )
    for tag, sub in b76_required:
        if sub not in b76:
            raise AssertionError(f"boot76-wifi.log missing {tag}: {sub!r}")

    b75 = boot75_log.read_text(encoding="utf-8", errors="ignore")
    b75_required = (
        (
            "b75_src_r2",
            "rxdma src r2: r00=(00001ffe 00000000) r08=(00001ffe 00000000) "
            "r10=(deadc0de deadc0de) rx1=(0000003e 00000000) m1_rx1=(00000018 00000000) "
            "rx0=(0000003a 00000000) rx3=(0000003e 00000000)",
        ),
        (
            "b75_crash_ptrs",
            "crash: q6 rxdma ptrs: rx1_tp[@0147f318]=00000000 dst0_hp[@0147f320]=000000a8 "
            "rx0_tp[@0147f30c]=0000002a rx3_tp[@0147f31c]=00000000",
        ),
    )
    for tag, sub in b75_required:
        if sub not in b75:
            raise AssertionError(f"boot75-wifi.log missing {tag}: {sub!r}")

    return {
        "boot76_rx0_bar0_wrap_hp": "0x36->0x06",
        "boot76_rx0_bar0_tp": 0,
        "boot76_rx0_sram_tp": "0x36",
        "boot75_rx0_bar0_hp": "0x3a",
        "boot75_rx0_sram_tp": "0x2a",
        "rx1_rx3_pinned_hp": "0x3e",
    }


def run_checks(
    amss_path: pathlib.Path,
    hwio_dir: pathlib.Path,
    boot75_log: pathlib.Path,
    boot76_log: pathlib.Path,
) -> dict[str, Any]:
    """Execute all 5 offline verification checks."""
    elf = amss_path.read_bytes()
    segs = parse_elf_loads(elf)

    # 1. 24 exact ELF32 u32 anchors
    anchors_out: dict[str, str] = {}
    for name, va, expected in AMSS_TCL_RXDMA_ANCHORS:
        got = read_elf_u32(elf, segs, va)
        if got != expected:
            raise AssertionError(
                f"Anchor {name} @ 0x{va:08x}: got 0x{got:08x}, expected 0x{expected:08x}"
            )
        anchors_out[name] = f"0x{got:08x}"

    # 2. Global 0xe0xxxxxx PF_X immext partition & 0xe0a4xxxx (TCL) census
    imm_hits = scan_immext_with_seg(elf, segs)
    e0_hits = [(seg, va, base) for seg, va, base in imm_hits if 0xE0000000 <= base < 0xE1000000]
    blocks_64k = Counter(base & 0xFFFF0000 for _seg, _va, base in e0_hits)
    if len(e0_hits) != 874 or len(blocks_64k) != 43:
        raise AssertionError(
            f"Global 0xe0xxxxxx hits/blocks={len(e0_hits)}/{len(blocks_64k)} != 874/43"
        )

    part_umac = sum(v for k, v in blocks_64k.items() if 0xE0900000 <= k <= 0xE0950000)
    part_a3 = blocks_64k[0xE0A30000]
    part_a4 = blocks_64k[0xE0A40000]
    part_b4_bb = sum(v for k, v in blocks_64k.items() if 0xE0B40000 <= k <= 0xE0BB0000)
    part_mac0_mac1 = blocks_64k[0xE0A80000] + blocks_64k[0xE0AC0000]
    part_rem = sum(
        v
        for k, v in blocks_64k.items()
        if (k < 0xE0900000) or (k >= 0xE0C00000)
    )
    if (
        part_umac != 360
        or part_a3 != 115
        or part_a4 != 45
        or part_b4_bb != 257
        or part_mac0_mac1 != 2
        or blocks_64k[0xE0A80000] != 1
        or blocks_64k[0xE0AC0000] != 1
        or part_rem != 95
        or (part_umac + part_a3 + part_a4 + part_b4_bb + part_mac0_mac1 + part_rem) != 874
    ):
        raise AssertionError(
            f"Unexpected 0xe0xxxxxx partition: umac={part_umac}, a3={part_a3}, a4={part_a4}, "
            f"b4..bb={part_b4_bb}, mac={part_mac0_mac1}, rem={part_rem}"
        )

    a4_hits = [(seg, va, base) for seg, va, base in e0_hits if 0xE0A40000 <= base < 0xE0A50000]
    a4_clusters = cluster_vas([va for _seg, va, _base in a4_hits])
    a4_segs = dict(sorted(Counter(seg for seg, _va, _base in a4_hits).items()))
    a4_pages = dict(sorted(Counter(base & 0xFFFFF000 for _seg, _va, base in a4_hits).items()))
    if len(a4_clusters) != 18 or a4_segs != EXPECTED_A4_SEGS or a4_pages != EXPECTED_A4_PAGES:
        raise AssertionError(
            f"0xe0a4xxxx mismatch: clusters={len(a4_clusters)}, segs={a4_segs}, pages={a4_pages}"
        )

    # 3. All 4 firmware ring name tables (27 entries total)
    ring_tables_out: dict[str, list[str]] = {}
    total_rings = 0
    for tbl_name, tbl_va, exp_names in EXPECTED_RING_TABLES:
        entries = parse_ring_name_table(elf, segs, tbl_va, len(exp_names))
        for idx, (rid, slen, _sva, rname) in enumerate(entries):
            exp_name = exp_names[idx]
            if rid != idx or rname != exp_name or slen != len(exp_name) + 1:
                raise AssertionError(
                    f"Ring table {tbl_name}[{idx}] mismatch: got ({rid}, {slen}, {rname!r}), "
                    f"expected ({idx}, {len(exp_name) + 1}, {exp_name!r})"
                )
        ring_tables_out[tbl_name] = [r[3] for r in entries]
        total_rings += len(entries)
    if total_rings != 27:
        raise AssertionError(f"Expected 27 total ring table entries, got {total_rings}")

    # 4. Android s_rxhw.bin vs s_tp_a.bin layout
    rxhw_layout = check_s_rxhw_layout(hwio_dir)

    # 5. Boot 75 & Boot 76 R2 TP vs SRAM parity
    boot_logs = check_boot75_76_logs(boot75_log, boot76_log)

    return {
        "anchors_verified": len(anchors_out),
        "anchors": anchors_out,
        "global_e0_census": {
            "total_hits": len(e0_hits),
            "blocks_64k": len(blocks_64k),
            "umac_90_95": part_umac,
            "wbm_reo_a3": part_a3,
            "tcl_a4": part_a4,
            "pmm_cxc_b4_bb": part_b4_bb,
            "mac0_mac1_a8_ac": part_mac0_mac1,
            "hwio_soc_alu_rem": part_rem,
        },
        "tcl_a4": {
            "clusters": len(a4_clusters),
            "segs": a4_segs,
            "pages": {f"0x{k:08x}": v for k, v in a4_pages.items()},
        },
        "ring_tables": {"total_entries": total_rings, "tables": ring_tables_out},
        "s_rxhw_layout": rxhw_layout,
        "boot75_76": boot_logs,
    }


def _build_synthetic_elf(segs_spec: list[tuple[int, int, bytes]]) -> bytes:
    """Build minimal valid little-endian ELF32 from [(vaddr, flags, payload), ...]."""
    ehdr_sz = 52
    phdr_sz = 32
    offset = ((ehdr_sz + phdr_sz * len(segs_spec)) + 15) & ~15
    phdrs = bytearray()
    chunks = [bytearray(offset)]
    for vaddr, flags, data in segs_spec:
        phdrs += struct.pack("<8I", 1, offset, vaddr, vaddr, len(data), len(data), flags, 4)
        chunks.append(data)
        offset += len(data)
    blob = bytearray(b"".join(chunks))
    blob[0:4] = b"\x7fELF"
    blob[4] = 1
    blob[5] = 1
    struct.pack_into("<I", blob, 28, ehdr_sz)
    struct.pack_into("<HH", blob, 42, phdr_sz, len(segs_spec))
    blob[ehdr_sz : ehdr_sz + len(phdrs)] = phdrs
    return bytes(blob)


def run_selftest() -> None:
    """Synthetic self-tests requiring no private dump files."""
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "tcl_rxdma.json") is False

    # Hexagon immext encoding checks for TCL, MAC0, MAC1, HWIO, RXPCU
    assert decode_immext_base(0x0E0A5000) == 0xE0A40000
    assert decode_immext_base(0x0E0A5128) == 0xE0A44A00
    assert decode_immext_base(0x0E0A6000) == 0xE0A80000
    assert decode_immext_base(0x0E0A7000) == 0xE0AC0000
    assert decode_immext_base(0x0E004000) == 0xE0000000
    assert decode_immext_base(0x00154649) == 0x01519240
    assert decode_immext_base(0x10000000) is None

    assert cluster_vas([0x1000, 0x1080, 0x1281, 0x1400]) == [
        (0x1000, 0x1080, 2),
        (0x1281, 0x1400, 2),
    ]

    # Synthetic ELF32 with one ring-name table entry + PF_X immext
    str_bytes = b"RX_SRC_RING_LOCAL_PKT\x00"
    str_va = 0x01A40040
    tbl_va = 0x01A40000
    tbl_blob = struct.pack("<3I", 0, len(str_bytes), str_va) + b"\x00" * (str_va - tbl_va - 12) + str_bytes
    code_blob = struct.pack("<2I", 0x0E0A5128, 0x0E0A7000)
    elf = _build_synthetic_elf([(0x01800000, 5, code_blob), (tbl_va, 4, tbl_blob)])
    segs = parse_elf_loads(elf)
    assert parse_ring_name_table(elf, segs, tbl_va, 1) == [
        (0, len(str_bytes), str_va, "RX_SRC_RING_LOCAL_PKT")
    ]
    assert scan_immext_with_seg(elf, segs) == [
        (0, 0x01800000, 0xE0A44A00),
        (0, 0x01800004, 0xE0AC0000),
    ]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Run offline TCL, global 0xe0xxxx census, ring-table, and Boot 75/76 verification",
    )
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--hwio-dir", type=pathlib.Path, default=DEFAULT_HWIO_DIR)
    parser.add_argument("--boot75-log", type=pathlib.Path, default=DEFAULT_BOOT75_LOG)
    parser.add_argument("--boot76-log", type=pathlib.Path, default=DEFAULT_BOOT76_LOG)
    parser.add_argument("--out", type=pathlib.Path, default=None)
    args = parser.parse_args(argv)

    if not args.selftest and not args.check:
        parser.error("Specify at least one of --selftest or --check")

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if args.selftest:
        run_selftest()
        print("selftest: PASS")

    report: dict[str, Any] = {}
    if args.check:
        report = run_checks(
            amss_path=args.amss,
            hwio_dir=args.hwio_dir,
            boot75_log=args.boot75_log,
            boot76_log=args.boot76_log,
        )
        g = report["global_e0_census"]
        t = report["tcl_a4"]
        print(
            f"check: PASS ({report['anchors_verified']} anchors, "
            f"e0={g['total_hits']}/{g['blocks_64k']}b[umac={g['umac_90_95']},a3={g['wbm_reo_a3']},"
            f"a4={g['tcl_a4']},b4..bb={g['pmm_cxc_b4_bb']},mac={g['mac0_mac1_a8_ac']},rem={g['hwio_soc_alu_rem']}], "
            f"tcl_clusters={t['clusters']}, rings={report['ring_tables']['total_entries']}, "
            f"rx1_tp={report['s_rxhw_layout']['rx1_tp_live']}, b76_rx0={report['boot75_76']['boot76_rx0_bar0_wrap_hp']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
