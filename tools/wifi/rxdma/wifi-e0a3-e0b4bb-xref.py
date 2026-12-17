#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for amss20.bin 0xe0a3xxxx (WBM/REO), 0xe0b4..0xe0bb (PMM/CXC),
and the complete 38-entry WCN7850 MMIO region descriptor table.

Usage:
    python3 tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_WIFIHW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h"
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"

AMSS_E0A3_E0B4BB_ANCHORS: tuple[tuple[str, int, int], ...] = (
    ("mmio_tbl_a47000", 0x01A6AFC0, 0xE0A47000),
    ("mmio_tbl_a30000", 0x01A6B088, 0xE0A30000),
    ("mmio_tbl_a38000", 0x01A6B0B0, 0xE0A38000),
    ("mmio_tbl_a3c000", 0x01A6B0D8, 0xE0A3C000),
    ("mmio_tbl_a34000", 0x01A6B100, 0xE0A34000),
    ("mmio_tbl_942000", 0x01A6B1A0, 0xE0942000),
    ("mmio_tbl_a80000", 0x01A6B3A8, 0xE0A80000),
    ("mmio_tbl_ac0000", 0x01A6B510, 0xE0AC0000),
    ("reo_gen_en_imm", 0x01888AC8, 0x0E0A4E00),
    ("reo_rxdma2reo_r2", 0x01888C64, 0x0E0950C1),
    ("wbm2rxdma_r2", 0x014CA864, 0x0E0950C1),
    ("rxdma2wbm_r2", 0x014CA8C4, 0x0E0950C2),
    ("srng_pause_rx1_imm", 0x014C69DC, 0x0E095085),
    ("cmn_fc_a3_imm", 0x014C6B30, 0x0E0A4C03),
    ("cmn_100_90_imm", 0x014C6BB8, 0x0E094004),
    ("cmn_100_a3_imm", 0x014C6BC4, 0x0E0A4C04),
    ("wmi_reo_ro_imm", 0x01823DC8, 0x0E0A4EC1),
    ("pmm_sleep_b5_imm", 0x014C1668, 0x0E0B5409),
    ("pmm_gdscr_b6_imm", 0x013642C0, 0x0E0B5807),
    ("cxc_coex_bb_imm", 0x018FF228, 0x0E0B6C00),
)

EXPECTED_SEG12_STRINGS: tuple[tuple[str, int, bytes, bool], ...] = (
    ("pmm_dmac_pwr_check", 0x014FAAA9, b"whal_wmac_fw_assisted_sleep_pmm_wlan_seq_dmac_pwr_check___RAM", False),
    ("wcore_dmac_gdscr", 0x014FAAE7, b"WCORE_DMAC_GDSCR/PWR_ON", False),
    ("rxdma2wbm_rel_ring", 0x014FAF94, b"RXDMA2WBM_REL_RING\x00", True),
    ("rxdma2reo_cmd_ring", 0x014FAFA7, b"RXDMA2REO_CMD_RING\x00", True),
    ("wbm2rxdma_desc_ring", 0x014FAFBA, b"WBM2RXDMA_DESC_RING\x00", True),
    ("umac_module_idle", 0x014FAFCE, b"whal_umac_request_individual_module_idle", False),
)

MMIO_TABLE_START_VA = 0x01A6AF00
MMIO_TABLE_END_VA = 0x01A6B600

EXPECTED_TCL_REGIONS: tuple[tuple[int, int], ...] = (
    (0xE0A47000, 0x0DC),
    (0xE0A44000, 0x8B0),
    (0xE0A40000, 0x2010),
)

EXPECTED_WBM_REO_REGIONS: tuple[tuple[int, int], ...] = (
    (0xE0A30000, 0x514),
    (0xE0A38000, 0x30B0),
    (0xE0A3C000, 0x3040),
    (0xE0A34000, 0x3108),
)

EXPECTED_UMAC_REGIONS: tuple[tuple[int, int], ...] = (
    (0xE094B000, 0x7058),
    (0xE0903000, 0x700C),
    (0xE0900000, 0x514),
    (0xE0942000, 0x5504),
    (0xE091E000, 0x6260),
    (0xE0954000, 0x1418),
    (0xE0939000, 0x245C),
    (0xE090C000, 0x701C),
    (0xE0957000, 0x5530),
    (0xE0918000, 0x100C),
    (0xE091B000, 0x100C),
    (0xE0930000, 0x700),
    (0xE0927000, 0x100C),
)

EXPECTED_MAC0_REGIONS: tuple[tuple[int, int], ...] = (
    (0xE0A92000, 0x1078),
    (0xE0A95000, 0x5154),
    (0xE0A83000, 0x0514),
    (0xE0A80000, 0x106C),
    (0xE0A89000, 0x123C),
    (0xE0A9E000, 0x1084),
    (0xE0A8C000, 0x1234),
    (0xE0A86000, 0x17B4),
    (0xE0A8F000, 0x214C),
)

EXPECTED_MAC1_REGIONS: tuple[tuple[int, int], ...] = tuple(
    (va + 0x40000, sz) for va, sz in EXPECTED_MAC0_REGIONS
)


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


def extract_mmio_region_table(
    elf: bytes,
    segs: list[tuple[int, int, int, int, int]],
    start_va: int = MMIO_TABLE_START_VA,
    end_va: int = MMIO_TABLE_END_VA,
) -> list[tuple[int, int, int]]:
    """Extract (entry_va, hwio_va, size) entries from the WCN7850 MMIO descriptor table."""
    raw = read_elf_bytes(elf, segs, start_va, end_va - start_va)
    entries: list[tuple[int, int, int]] = []
    pos = 0
    while pos + 16 <= len(raw):
        va, bar0, w2, size = struct.unpack_from("<4I", raw, pos)
        if (
            (va & 0xFF000000) == 0xE0000000
            and (va & 0x00FFFFFF) == bar0
            and w2 == 0
            and 0 < size < 0x100000
        ):
            entries.append((start_va + pos, va, size))
            pos += 16
        else:
            pos += 4
    return entries


def check_wifihw_ring_misc(wifi_hw_h: pathlib.Path) -> dict[str, Any]:
    """Verify WifiHw.h defines kRingMisc=0x10, kRingMiscEnable=1u<<6, kRingMiscReset=1u<<7."""
    txt = wifi_hw_h.read_text(encoding="utf-8")
    checks = {
        "kRingMisc": r"constexpr\s+uint32_t\s+[^;]*\bkRingMisc\s*=\s*0x10\b",
        "kRingMiscEnable": r"constexpr\s+uint32_t\s+[^;]*\bkRingMiscEnable\s*=\s*1u\s*<<\s*6\b",
        "kRingMiscReset": r"constexpr\s+uint32_t\s+[^;]*\bkRingMiscReset\s*=\s*1u\s*<<\s*7\b",
    }
    for name, pat in checks.items():
        if re.search(pat, txt) is None:
            raise AssertionError(f"WifiHw.h missing expected definition for {name}")
    rx1_imm_base = decode_immext_base(0x0E095085)
    if rx1_imm_base != 0xE0942140:
        raise AssertionError(f"Unexpected srng_pause_rx1_imm base 0x{rx1_imm_base:08x}")
    return {
        "kRingMisc": "0x10",
        "kRingMiscEnable_bit": 6,
        "kRingMiscReset_bit": 7,
        "srng_pause_rx1_imm_base": f"0x{rx1_imm_base:08x}",
        "boot76_rx1_misc_delta": "0x80c0->0x8040 (bit7)",
    }


def run_checks(amss_path: pathlib.Path, wifi_hw_h: pathlib.Path) -> dict[str, Any]:
    """Execute all 5 offline verification checks against amss20.bin and WifiHw.h."""
    elf = amss_path.read_bytes()
    segs = parse_elf_loads(elf)

    # 1. Exact ELF32 u32 anchors
    anchors_out: dict[str, str] = {}
    for name, va, expected in AMSS_E0A3_E0B4BB_ANCHORS:
        got = read_elf_u32(elf, segs, va)
        if got != expected:
            raise AssertionError(
                f"Anchor {name} @ 0x{va:08x}: got 0x{got:08x}, expected 0x{expected:08x}"
            )
        anchors_out[name] = f"0x{got:08x}"

    # 2. Complete 38-entry WCN7850 MMIO region descriptor table
    mmio_entries = extract_mmio_region_table(elf, segs)
    if len(mmio_entries) != 38:
        raise AssertionError(f"MMIO table count={len(mmio_entries)} != 38")

    va_size = [(va, sz) for _eva, va, sz in mmio_entries]
    tcl = [(va, sz) for va, sz in va_size if (va & 0xFFFF0000) == 0xE0A40000]
    wbm_reo = [(va, sz) for va, sz in va_size if (va & 0xFFFF0000) == 0xE0A30000]
    umac = [(va, sz) for va, sz in va_size if 0xE0900000 <= va < 0xE0960000]
    mac0 = [(va, sz) for va, sz in va_size if 0xE0A80000 <= va < 0xE0AA0000]
    mac1 = [(va, sz) for va, sz in va_size if 0xE0AC0000 <= va < 0xE0AE0000]
    b4_bb_in_tbl = [(va, sz) for va, sz in va_size if 0xE0B40000 <= va < 0xE0BC0000]

    for label, got_list, exp_tuple in (
        ("TCL", tcl, EXPECTED_TCL_REGIONS),
        ("WBM_REO", wbm_reo, EXPECTED_WBM_REO_REGIONS),
        ("UMAC", umac, EXPECTED_UMAC_REGIONS),
        ("MAC0", mac0, EXPECTED_MAC0_REGIONS),
        ("MAC1", mac1, EXPECTED_MAC1_REGIONS),
    ):
        if tuple(got_list) != exp_tuple:
            raise AssertionError(f"MMIO table {label} mismatch: {got_list!r}")

    if b4_bb_in_tbl:
        raise AssertionError(f"Unexpected 0xe0b4..0xe0bb entries in MMIO table: {b4_bb_in_tbl!r}")
    if len(tcl) + len(wbm_reo) + len(umac) + len(mac0) + len(mac1) != 38:
        raise AssertionError("MMIO table domain partition does not sum to 38")

    # 3. Exact seg12 hardware strings
    seg12_out: dict[str, str] = {}
    for name, va, expected_bytes, exact in EXPECTED_SEG12_STRINGS:
        got_bytes = read_elf_bytes(elf, segs, va, len(expected_bytes))
        if got_bytes != expected_bytes:
            raise AssertionError(
                f"seg12 string {name} @ 0x{va:08x}: got {got_bytes!r}, expected {expected_bytes!r}"
            )
        if exact and not got_bytes.endswith(b"\x00"):
            raise AssertionError(f"seg12 string {name} missing NUL terminator")
        seg12_out[name] = got_bytes.rstrip(b"\x00").decode("ascii")

    # 4. PF_X immext counts & clusters (gap > 0x200)
    imm_hits = scan_immext_with_seg(elf, segs)
    a3_hits = [(seg, va, base) for seg, va, base in imm_hits if 0xE0A30000 <= base < 0xE0A40000]
    b4_ba_hits = [(seg, va, base) for seg, va, base in imm_hits if 0xE0B40000 <= base < 0xE0BB0000]
    b50_hits = [(seg, va, base) for seg, va, base in b4_ba_hits if 0xE0B50000 <= base < 0xE0B51000]
    bb_hits = [(seg, va, base) for seg, va, base in imm_hits if 0xE0BB0000 <= base < 0xE0BC0000]
    bb0_hits = [(seg, va, base) for seg, va, base in bb_hits if 0xE0BB0000 <= base < 0xE0BB1000]

    a3_clusters = cluster_vas([va for _seg, va, _base in a3_hits])
    b50_clusters = cluster_vas([va for _seg, va, _base in b50_hits])
    bb0_clusters = cluster_vas([va for _seg, va, _base in bb0_hits])
    bb0_segs = sorted({seg for seg, _va, _base in bb0_hits})

    if len(a3_hits) != 115 or len(a3_clusters) != 28:
        raise AssertionError(
            f"0xe0a3xxxx hits/clusters={len(a3_hits)}/{len(a3_clusters)} != 115/28"
        )
    if len(b4_ba_hits) != 212 or len(b50_hits) != 67 or len(b50_clusters) != 29:
        raise AssertionError(
            f"0xe0b4..ba={len(b4_ba_hits)}, b50={len(b50_hits)}/{len(b50_clusters)} "
            "!= 212, 67/29"
        )
    if len(bb_hits) != 45 or len(bb0_hits) != 35 or len(bb0_clusters) != 7 or bb0_segs != [16]:
        raise AssertionError(
            f"0xe0bb={len(bb_hits)}, bb0={len(bb0_hits)}/{len(bb0_clusters)} segs={bb0_segs} "
            "!= 45, 35/7 segs=[16]"
        )

    # 5. WifiHw.h kRingMisc / kRingMiscEnable / kRingMiscReset parity
    ring_misc = check_wifihw_ring_misc(wifi_hw_h)

    return {
        "anchors_verified": len(anchors_out),
        "anchors": anchors_out,
        "mmio_table": {
            "total": len(mmio_entries),
            "tcl": len(tcl),
            "wbm_reo": len(wbm_reo),
            "umac": len(umac),
            "mac0": len(mac0),
            "mac1": len(mac1),
            "e0b4_bb": len(b4_bb_in_tbl),
            "entries": [
                {"entry_va": f"0x{eva:08x}", "hwio_va": f"0x{va:08x}", "size": f"0x{sz:x}"}
                for eva, va, sz in mmio_entries
            ],
        },
        "seg12_strings": seg12_out,
        "immext_clusters": {
            "e0a3_hits": len(a3_hits),
            "e0a3_clusters": len(a3_clusters),
            "e0b4_ba_hits": len(b4_ba_hits),
            "e0b50_hits": len(b50_hits),
            "e0b50_clusters": len(b50_clusters),
            "e0bb_hits": len(bb_hits),
            "e0bb0_hits": len(bb0_hits),
            "e0bb0_clusters": len(bb0_clusters),
            "e0bb0_seg_indices": bb0_segs,
        },
        "ring_misc": ring_misc,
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
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "e0a3_e0b4bb.json") is False

    # Hexagon immext encoding checks matching key peripheral anchors
    assert decode_immext_base(0x0E0A4E00) == 0xE0A38000
    assert decode_immext_base(0x0E095085) == 0xE0942140
    assert decode_immext_base(0x0E0B5409) == 0xE0B50240
    assert decode_immext_base(0x0E0B5807) == 0xE0B601C0
    assert decode_immext_base(0x0E0B6C00) == 0xE0BB0000
    assert decode_immext_base(0x10000000) is None

    # Clustering gap > 0x200 semantics
    assert cluster_vas([0x1000, 0x1100, 0x1300, 0x1504]) == [
        (0x1000, 0x1300, 3),
        (0x1504, 0x1504, 1),
    ]

    # Synthetic ELF MMIO descriptor extraction (one valid + one non-matching word stride)
    table_blob = struct.pack(
        "<I4I4I",
        0x12345678,
        0xE0A38000,
        0x00A38000,
        0,
        0x30B0,
        0xE0B50000,
        0x00B50001,  # bar0 mismatch -> ignored
        0,
        0x100,
    )
    code_blob = struct.pack("<2I", 0x0E0A4E00, 0x0E0B6C00)
    elf = _build_synthetic_elf(
        [(0x01800000, 5, code_blob), (MMIO_TABLE_START_VA, 4, table_blob)]
    )
    segs = parse_elf_loads(elf)
    assert extract_mmio_region_table(
        elf, segs, MMIO_TABLE_START_VA, MMIO_TABLE_START_VA + len(table_blob)
    ) == [(MMIO_TABLE_START_VA + 4, 0xE0A38000, 0x30B0)]
    assert scan_immext_with_seg(elf, segs) == [
        (0, 0x01800000, 0xE0A38000),
        (0, 0x01800004, 0xE0BB0000),
    ]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument(
        "--check", action="store_true", help="Run offline 0xe0a3/0xe0b4..bb/MMIO table verification"
    )
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--wifi-hw-h", type=pathlib.Path, default=DEFAULT_WIFIHW_H)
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
        report = run_checks(amss_path=args.amss, wifi_hw_h=args.wifi_hw_h)
        c = report["immext_clusters"]
        m = report["mmio_table"]
        print(
            f"check: PASS ({report['anchors_verified']} anchors, "
            f"mmio_tbl={m['total']}[tcl={m['tcl']},wbm_reo={m['wbm_reo']},"
            f"umac={m['umac']},mac0={m['mac0']},mac1={m['mac1']}], "
            f"e0a3={c['e0a3_hits']}/{c['e0a3_clusters']}c, "
            f"e0b4..ba={c['e0b4_ba_hits']}[b50={c['e0b50_hits']}/{c['e0b50_clusters']}c], "
            f"e0bb={c['e0bb_hits']}[bb0={c['e0bb0_hits']}/{c['e0bb0_clusters']}c@seg{c['e0bb0_seg_indices']}])"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
