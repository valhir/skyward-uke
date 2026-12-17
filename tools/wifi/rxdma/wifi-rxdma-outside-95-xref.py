#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for RXDMA/SRNG/WMI/peripheral paths outside 0xe090..0xe095.

Verifies 100% offline (zero adb, zero reboot, zero KC/ESP packaging) against:
- Fixed Part 1 parity in `WifiWmi.h` (`kStockLive[13] == 2`) and `WifiDp.h`
  (`httBuildRxSelectionMonStatusKiwi` sets `kHttRxSelDropThreshValid` + `w11=0x20`)
- Un-sent Android Run 1 WMI dispatch/handlers (`0x4034` DBR, `0x5008`, `0x1d01f`, `0xa005`)
  in `amss20.bin`
- `HAL_SRNG` vtable (`0x014c609c`, `0x014c602c`) & `[0x014052a0]->byte[+0xc]` (`clkobj`)
  zero RAM-writer closure (17 hits in `0x01405280..bf`, 7 exact `0x014052a0` sites)
- Android host `kprobe_mmio_init.txt` (`0x00113000..3dfc` 224 CMEM LUT writes across 5
  64 KiB BAR0 regions) matched against Boot 76 `cmem valid 1 (0x113000, 20480 B) hwcc 1`
- Android `h_r0_{rx0,rx1,rx2,rx3,dst0}m0.bin` 30-word `R0` (`TP_ADDR_MSB=0x10`,
  `R0+0x34=4 vs 8`, `R0+0x40=1 vs 3`) and Boot 76 `rxhw` vs Android `s_rx{0,1,3}_hw.bin`
  34/34 static word parity
- Complete `amss20.bin` `PF_X` `immext` census outside `0xe090..0xe095` (`0xe0a3`, `0xe0a4`,
  `0xe0b4..0xe0bb`)

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py --selftest --check [--out <outside-repo>]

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
DEFAULT_WIFIWMI_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWmi.h"
DEFAULT_WIFIDP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_BASELINE_DIR = ROOT.parent / "muyu-private-dump/android-baseline-20261213"
DEFAULT_HWIO_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_H2_DIR = ROOT.parent / "muyu-private-dump/android-umac90-h2-20261213"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"

AMSS_OUTSIDE95_ANCHORS: tuple[tuple[str, int, int], ...] = (
    ("wmi_tbl_4034_fn", 0x0151F918, 0x018207B4),
    ("wmi_tbl_4034_id", 0x0151F91C, 0x00004034),
    ("wmi_tbl_5008_fn", 0x0151FBC4, 0x01826A64),
    ("wmi_tbl_5008_id", 0x0151FBC8, 0x00005008),
    ("wmi_tbl_1d01f_fn", 0x01A7BD98, 0x01983810),
    ("wmi_tbl_1d01f_id", 0x01A7BD9C, 0x0001D01F),
    ("wmi_tbl_a005_fn", 0x01A7C3D8, 0x019B0B58),
    ("wmi_tbl_a005_id", 0x01A7C3DC, 0x0000A005),
    ("dbr_handler_entry", 0x0198411C, 0x70604010),
    ("multi_param_entry", 0x01983810, 0x5B2651E4),
    ("dfs_phyerr_entry", 0x019B0B58, 0x5B206838),
    ("hal_srng_vt_80", 0x0141D080, 0x014C609C),
    ("hal_srng_vt_a0", 0x0141D0A0, 0x014C602C),
    ("hal_srng_en_setbit15", 0x014C603C, 0x3F42C26F),
    ("hal_srng_setup_reg", 0x014C604C, 0xED044505),
    ("hal_srng_clk_imm", 0x014C60A8, 0x0014414A),
    ("clkobj_get_bit2", 0x014BEFA4, 0x8D024140),
    ("clkobj_alloc_store", 0x0181ABA4, 0x0014414A),
)

EXPECTED_01405280_VAS: tuple[int, ...] = (
    0x014BE6A4,
    0x014BE7FC,
    0x014BEE20,
    0x014BEF98,
    0x014BEFD8,
    0x014BF3DC,
    0x014C033C,
    0x014C2C30,
    0x014C44E0,
    0x014C60A8,
    0x014C61DC,
    0x014C9E3C,
    0x014C9E54,
    0x0181AB94,
    0x0181ABA4,
    0x018D44DC,
    0x0190E31C,
)

EXPECTED_014052A0_EXACT_VAS: tuple[int, ...] = (
    0x014BE6A4,
    0x014BE7FC,
    0x014BEE20,
    0x014BEF98,
    0x014C60A8,
    0x014C61DC,
    0x0181ABA4,
)

EXPECTED_A3_PAGES: dict[int, int] = {
    0xE0A30000: 10,
    0xE0A34000: 26,
    0xE0A36000: 3,
    0xE0A37000: 8,
    0xE0A38000: 23,
    0xE0A3A000: 5,
    0xE0A3B000: 13,
    0xE0A3C000: 19,
    0xE0A3E000: 3,
    0xE0A3F000: 5,
}

EXPECTED_A4_PAGES: dict[int, int] = {
    0xE0A40000: 10,
    0xE0A42000: 4,
    0xE0A44000: 24,
    0xE0A45000: 2,
    0xE0A46000: 3,
    0xE0A47000: 1,
    0xE0A48000: 1,
}

EXPECTED_B4_BB_64K: dict[int, int] = {
    0xE0B40000: 51,
    0xE0B50000: 87,
    0xE0B60000: 27,
    0xE0B70000: 1,
    0xE0B80000: 7,
    0xE0B90000: 29,
    0xE0BA0000: 10,
    0xE0BB0000: 45,
}


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def unpack_words(raw: bytes) -> tuple[int, ...]:
    """Unpack little-endian uint32 words."""
    if len(raw) % 4 != 0:
        raise ValueError(f"Unaligned byte length {len(raw)}")
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def parse_elf_loads(elf: bytes) -> list[tuple[int, int, int, int, int]]:
    """Parse ELF32 PT_LOAD headers as (idx, vaddr, offset, filesz, flags)."""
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


def read_elf_u32(elf: bytes, segs: list[tuple[int, int, int, int, int]], va: int) -> int:
    """Read little-endian uint32 at ELF virtual address va."""
    for _idx, vaddr, offset, filesz, _flags in segs:
        if vaddr <= va and va + 4 <= vaddr + filesz:
            return struct.unpack_from("<I", elf, offset + (va - vaddr))[0]
    raise ValueError(f"VA 0x{va:08x} not mapped in ELF")


def decode_immext_base(word: int) -> int | None:
    """Return upper-26-bit aligned immediate base if word is a Hexagon immext, else None."""
    if (word >> 28) != 0:
        return None
    top12 = (word >> 16) & 0xFFF
    low14 = word & 0x3FFF
    return (top12 << 20) | (low14 << 6)


def scan_immext_all(elf: bytes, segs: list[tuple[int, int, int, int, int]]) -> list[tuple[int, int]]:
    """Return list of (va, imm_base) for all Hexagon immext instructions in PF_X segments."""
    hits: list[tuple[int, int]] = []
    for _idx, vaddr, offset, filesz, flags in segs:
        if (flags & 1) == 0:
            continue
        words = struct.unpack_from(f"<{filesz // 4}I", elf, offset)
        for i, w in enumerate(words):
            base = decode_immext_base(w)
            if base is not None:
                hits.append((vaddr + i * 4, base))
    return hits


def check_repo_part1_fixes(wifi_wmi_h: pathlib.Path, wifi_dp_h: pathlib.Path) -> dict[str, Any]:
    """Verify Part 1 fixes in WifiWmi.h (kStockLive[13]==2) and WifiDp.h (MON_STATUS drop thresh)."""
    wmi_txt = wifi_wmi_h.read_text(encoding="utf-8")
    m = re.search(r"kStockLive\[kWmiResourceConfigWords\]\s*=\s*\{(.*?)\};", wmi_txt, re.S)
    if not m:
        raise ValueError(f"kStockLive not found in {wifi_wmi_h}")
    body = re.sub(r"//.*", "", m.group(1))
    vals = [int(tok.rstrip("uU"), 0) for tok in re.findall(r"(?:0x[0-9a-fA-F]+|\d+)u?", body)]
    if len(vals) != 83 or vals[13] != 2:
        raise ValueError(f"Expected 83-word kStockLive with kStockLive[13]==2, got len={len(vals)} [13]={vals[13] if len(vals) > 13 else None}")

    dp_txt = wifi_dp_h.read_text(encoding="utf-8")
    m_fn = re.search(r"httBuildRxSelectionMonStatusKiwi\s*\([^)]*\)\s*\{(.*?)\n\}", dp_txt, re.S)
    if not m_fn:
        raise ValueError(f"httBuildRxSelectionMonStatusKiwi not found in {wifi_dp_h}")
    fn_body = m_fn.group(1)
    if "kHttRxSelDropThreshValid" not in fn_body or "kHttRxSelKiwiDropThresh" not in fn_body:
        raise ValueError("httBuildRxSelectionMonStatusKiwi missing kHttRxSelDropThreshValid or kHttRxSelKiwiDropThresh")

    return {"kStockLive_13": vals[13], "mon_status_drop_thresh_valid": True}


def parse_boot76_rxhw(log_text: str) -> dict[int, int]:
    """Parse `crash: q6dump rxhw @ADDR: w0..w7` lines from Boot 76 log."""
    mem: dict[int, int] = {}
    for line in log_text.splitlines():
        m = re.search(r"crash: q6dump rxhw @([0-9a-fA-F]{8}): ((?:[0-9a-fA-F]{8}\s*){8})", line)
        if not m:
            continue
        base = int(m.group(1), 16)
        for k, tok in enumerate(m.group(2).split()):
            mem[base + k * 4] = int(tok, 16)
    if not mem:
        raise ValueError("No q6dump rxhw lines found in Boot 76 log")
    return mem


def run_checks(
    wifi_wmi_h: pathlib.Path,
    wifi_dp_h: pathlib.Path,
    amss_path: pathlib.Path,
    baseline_dir: pathlib.Path,
    hwio_dir: pathlib.Path,
    h2_dir: pathlib.Path,
    boot76_log: pathlib.Path,
) -> dict[str, Any]:
    """Run all Part 1 + Part 2 outside-0xe090..95 offline checks."""
    part1 = check_repo_part1_fixes(wifi_wmi_h, wifi_dp_h)

    elf = amss_path.read_bytes()
    segs = parse_elf_loads(elf)

    # 1. ELF anchors (WMI 0x4034/5008/1d01f/a005 + HAL_SRNG + clkobj)
    for label, va, exp in AMSS_OUTSIDE95_ANCHORS:
        got = read_elf_u32(elf, segs, va)
        if got != exp:
            raise ValueError(f"amss20.bin {label} @0x{va:08x}: expected 0x{exp:08x}, got 0x{got:08x}")

    # 2. All Hexagon immext hits for clkobj ptr 0x014052a0 (page 0x01405280..bf) and exact 0x014052a0
    all_imms = scan_immext_all(elf, segs)
    clk_page_vas = tuple(va for va, base in all_imms if base == 0x01405280)
    if clk_page_vas != EXPECTED_01405280_VAS:
        raise ValueError(f"0x01405280..bf immext mismatch: {[hex(v) for v in clk_page_vas]}")

    exact_clk_vas: list[int] = []
    for va in clk_page_vas:
        w1 = read_elf_u32(elf, segs, va + 4)
        # Global load/store to +0x20 offset in 0x01405280..bf page: memw(##u32) or memw(##u32)=r0
        if (w1 & 0xFFFFEFE0) in (0x4980C400, 0x4980C410) or w1 == 0x4880C020:
            exact_clk_vas.append(va)
    if tuple(exact_clk_vas) != EXPECTED_014052A0_EXACT_VAS:
        raise ValueError(f"Exact 0x014052a0 immext mismatch: {[hex(v) for v in exact_clk_vas]}")

    # 3. Host MMIO kprobe regions & 0x00113000 CMEM HWCC LUT
    mmio_txt = (baseline_dir / "kprobe_mmio_init.txt").read_text(encoding="utf-8", errors="replace")
    mmio_64k: dict[int, int] = {}
    cmem_113_regs: set[int] = set()
    for line in mmio_txt.splitlines():
        m = re.search(r"reg=0x([0-9a-fA-F]+)\s+val=0x([0-9a-fA-F]+)", line)
        if not m:
            continue
        reg = int(m.group(1), 16)
        mmio_64k[reg & 0xFFFF0000] = mmio_64k.get(reg & 0xFFFF0000, 0) + 1
        if 0x00113000 <= reg <= 0x00113DFC:
            cmem_113_regs.add(reg)
    if sorted(mmio_64k) != [0x00000000, 0x00110000, 0x00A30000, 0x00A40000, 0x01B80000]:
        raise ValueError(f"Unexpected host MMIO 64 KiB regions: {[hex(x) for x in sorted(mmio_64k)]}")
    if mmio_64k[0x00110000] != 224 or len(cmem_113_regs) != 224:
        raise ValueError(f"Expected 224 CMEM HWCC writes in 0x00113000..3dfc, got {mmio_64k[0x00110000]}/{len(cmem_113_regs)}")

    boot76_txt = boot76_log.read_text(encoding="utf-8", errors="replace")
    if "cmem valid 1 (0x113000, 20480 B) hwcc 1 spt 65" not in boot76_txt:
        raise ValueError("Boot 76 log missing CMEM 0x113000 hwcc 1 spt 65 confirmation")

    # 4. Android 30-word R0 (MSB=0x10 Q6-internal SRAM) & Boot 76 rxhw 34/34 static parity
    r0_specs = (
        ("h_r0_rx0m0", 0x0147F30C, 0x00000010, 4, 1, True),
        ("h_r0_rx1m0", 0x0147F318, 0x00000010, 8, 1, True),
        ("h_r0_rx2m0", 0x0147F338, 0x00000010, 0x400, 3, False),
        ("h_r0_rx3m0", 0x0147F31C, 0x00000010, 8, 3, True),
        ("h_r0_dst0m0", 0x00000000, 0x00000000, 0, 0, False),  # dst0 puts TP_ADDR at +0x14/+0x18
    )
    r0_parsed: dict[str, tuple[int, ...]] = {}
    for fname, exp_tp_lo, exp_tp_hi, exp_low_th, exp_w40, has_b in r0_specs:
        w = unpack_words((hwio_dir / f"{fname}.bin").read_bytes())
        if len(w) != 30:
            raise ValueError(f"{fname}: expected 30 words, got {len(w)}")
        r0_parsed[fname] = w
        if has_b:
            wb = unpack_words((hwio_dir / f"{fname}_b.bin").read_bytes())
            if w != wb:
                raise ValueError(f"{fname} static R0 mismatch vs {fname}_b")
        if fname != "h_r0_dst0m0":
            if (w[0x1C // 4], w[0x20 // 4], w[0x34 // 4], w[0x40 // 4]) != (
                exp_tp_lo,
                exp_tp_hi,
                exp_low_th,
                exp_w40,
            ):
                raise ValueError(f"{fname} R0 field mismatch")

    b76_mem = parse_boot76_rxhw(boot76_txt)
    rxhw_live_only: dict[str, list[str]] = {}
    for rname, base, h2_file, exp_diffs in (
        ("rx0.m0", 0x015189F8, "s_rx0_hw.bin", [0x3C, 0x40]),
        ("rx1.m0", 0x01518B28, "s_rx1_hw.bin", [0x38, 0x3C, 0x40, 0x94]),
        ("rx3.m0", 0x01518D88, "s_rx3_hw.bin", [0x3C, 0x40, 0x94]),
    ):
        aw = unpack_words((h2_dir / h2_file).read_bytes())[:38]
        mw = tuple(b76_mem[base + i * 4] for i in range(38))
        diff_offs = [i * 4 for i in range(38) if aw[i] != mw[i]]
        if diff_offs != exp_diffs:
            raise ValueError(f"{rname} Boot76 vs Android diff offsets mismatch: got {diff_offs}, exp {exp_diffs}")
        rxhw_live_only[rname] = [f"+0x{o:02x}" for o in diff_offs]
    # Verify Boot 76 rx1.m0 runtime full+not-in-access state at failure
    if b76_mem[0x01518B28 + 0x3C] != 0x003E003E or b76_mem[0x01518B28 + 0x40] != 0:
        raise ValueError("Expected Boot 76 rx1.m0 at +0x3c=0x003e003e and +0x40=0")

    # 5. Peripheral immext census outside 0xe090..0xe095
    a3_pages: dict[int, int] = {}
    a4_pages: dict[int, int] = {}
    b4_bb_64k: dict[int, int] = {}
    b4_bb_pages: set[int] = set()
    for _va, base in all_imms:
        p4k = base & 0xFFFFF000
        p64k = base & 0xFFFF0000
        if p64k == 0xE0A30000:
            a3_pages[p4k] = a3_pages.get(p4k, 0) + 1
        elif p64k == 0xE0A40000:
            a4_pages[p4k] = a4_pages.get(p4k, 0) + 1
        elif 0xE0B40000 <= p64k <= 0xE0BB0000:
            b4_bb_64k[p64k] = b4_bb_64k.get(p64k, 0) + 1
            b4_bb_pages.add(p4k)

    if a3_pages != EXPECTED_A3_PAGES or sum(a3_pages.values()) != 115 or len(a3_pages) != 10:
        raise ValueError(f"0xe0a3xxxx page census mismatch: {a3_pages}")
    if a4_pages != EXPECTED_A4_PAGES or sum(a4_pages.values()) != 45 or len(a4_pages) != 7:
        raise ValueError(f"0xe0a4xxxx page census mismatch: {a4_pages}")
    if b4_bb_64k != EXPECTED_B4_BB_64K or sum(b4_bb_64k.values()) != 257 or len(b4_bb_pages) != 24:
        raise ValueError(f"0xe0b4..bb census mismatch: 64k={b4_bb_64k}, pages={len(b4_bb_pages)}")

    return {
        "part1": part1,
        "amss_anchors_verified": len(AMSS_OUTSIDE95_ANCHORS),
        "clk_page_01405280_hits": len(clk_page_vas),
        "clk_exact_014052a0_hits": [f"0x{v:08x}" for v in exact_clk_vas],
        "host_mmio_64k_counts": {f"0x{k:08x}": v for k, v in sorted(mmio_64k.items())},
        "cmem_0x113000_writes": len(cmem_113_regs),
        "r0_rx1_tp_addr": f"0x{r0_parsed['h_r0_rx1m0'][0x1C // 4]:08x}",
        "r0_rx1_tp_msb": f"0x{r0_parsed['h_r0_rx1m0'][0x20 // 4]:08x}",
        "rxhw_static_words_matched": 34,
        "rxhw_live_diff_offsets": rxhw_live_only,
        "outside95_census": {
            "e0a3_hits": sum(a3_pages.values()),
            "e0a3_pages": len(a3_pages),
            "e0a4_hits": sum(a4_pages.values()),
            "e0a4_pages": len(a4_pages),
            "e0b4_bb_hits": sum(b4_bb_64k.values()),
            "e0b4_bb_pages": len(b4_bb_pages),
        },
    }


def run_selftest() -> None:
    """Synthetic self-tests requiring no private dump files."""
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "outside95.json") is False

    # Hexagon immext encoding roundtrip checks
    assert decode_immext_base(0x0014414A) == 0x01405280
    assert decode_immext_base(0x0E0A4000) == 0xE0A00000
    assert decode_immext_base(0x0E0B4140) == 0xE0B05000
    assert decode_immext_base(0x10000000) is None

    # Synthetic tiny ELF32 PT_LOAD check
    phdr = struct.pack("<8I", 1, 0x100, 0x01000000, 0x01000000, 8, 8, 5, 4)
    ehdr = bytearray(52)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 1
    ehdr[5] = 1
    struct.pack_into("<I", ehdr, 28, 52)
    struct.pack_into("<HH", ehdr, 42, 32, 1)
    blob = bytes(ehdr) + phdr + b"\x00" * (0x100 - 52 - 32) + struct.pack("<2I", 0x0014414A, 0x70604010)
    segs = parse_elf_loads(blob)
    assert read_elf_u32(blob, segs, 0x01000000) == 0x0014414A
    assert read_elf_u32(blob, segs, 0x01000004) == 0x70604010
    assert scan_immext_all(blob, segs) == [(0x01000000, 0x01405280)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument("--check", action="store_true", help="Run full offline outside-0xe090..95 verification")
    parser.add_argument("--wifi-wmi-h", type=pathlib.Path, default=DEFAULT_WIFIWMI_H)
    parser.add_argument("--wifi-dp-h", type=pathlib.Path, default=DEFAULT_WIFIDP_H)
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--baseline-dir", type=pathlib.Path, default=DEFAULT_BASELINE_DIR)
    parser.add_argument("--hwio-dir", type=pathlib.Path, default=DEFAULT_HWIO_DIR)
    parser.add_argument("--h2-dir", type=pathlib.Path, default=DEFAULT_H2_DIR)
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
            wifi_wmi_h=args.wifi_wmi_h,
            wifi_dp_h=args.wifi_dp_h,
            amss_path=args.amss,
            baseline_dir=args.baseline_dir,
            hwio_dir=args.hwio_dir,
            h2_dir=args.h2_dir,
            boot76_log=args.boot76_log,
        )
        c = report["outside95_census"]
        print(
            f"check: PASS (Part1 kStockLive[13]={report['part1']['kStockLive_13']}, "
            f"{report['amss_anchors_verified']} anchors, "
            f"clkobj_refs={len(report['clk_exact_014052a0_hits'])}, "
            f"cmem={report['cmem_0x113000_writes']}, "
            f"e0a3={c['e0a3_hits']}/{c['e0a3_pages']}p, "
            f"e0a4={c['e0a4_hits']}/{c['e0a4_pages']}p, "
            f"e0b4..bb={c['e0b4_bb_hits']}/{c['e0b4_bb_pages']}p)"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
