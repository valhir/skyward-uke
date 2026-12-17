#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for D2 WCN7850 (kiwi_v2) Q6 RXDMA HAL ROM windows,
full 88/88 vtable/ops coverage (0x0141a1c0..0x0141a31c), exhaustive 0xe094xxxx HWIO audit,
HTT 0x0c vs HTT 0x12 handler split, and rx3 0x1234 marker stamper.

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-rom-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-rom-xref.py --check [--out <outside-repo>]

Pure offline analysis. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import struct
import sys
from collections import Counter
from typing import Sequence

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_D2_DIR = ROOT.parent / "muyu-private-dump/android-q6rom-rxdma-20261213"
DEFAULT_HWIO_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_CACHE = pathlib.Path(
    "/Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch"
)

# WLAN User-PD disassembly files only — excludes Root-PD seg2/seg3/seg5 overlapping seg16.
WLAN_PD_ASM_NAMES = (
    "seg7_01362000.asm",
    "seg10_01418000.asm",
    "seg11_014ad000.asm",
    "seg16_01792000.asm",
)

VTABLE_BASE = 0x0141A1C0
VTABLE_SLOTS = 88
PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"

EXPECTED_D2_READS: tuple[tuple[str, int, int], ...] = (
    ("probe_hi", 0x01C01D00, 64),
    ("w_1e52600", 0x01E52600, 4608),
    ("w_1e53800", 0x01E53800, 4096),
    ("w_1287200", 0x01287200, 4096),
    ("w_1288200", 0x01288200, 4096),
    ("w_1267200", 0x01267200, 5632),
    ("w_1c1f400", 0x01C1F400, 512),
    ("probe_hi_end", 0x01C01D00, 64),
)

DIRECT_LEAF_SLOTS: dict[int, int] = {
    14: 0x01C1F4E0,
    36: 0x01C1F448,
    72: 0x01C1F478,
}

ADJACENT_OPS_SLOTS: dict[int, int] = {
    83: 0x012672A0,
    84: 0x01267518,
    85: 0x01267604,
    86: 0x01267618,
    87: 0x01267784,
}

# Closed whitelist of ALL 0xe0940000..0xe0947fff literals (incl. immext page prefixes
# and decoded Hexagon negative signed immediates) across all 6 D2 ROM windows.
ALLOWED_D2_E094_LITERALS: frozenset[int] = frozenset(
    {
        # SRNG R0 bases & immext prefixes (0x01e54208 / 0x01e5426c)
        0xE0942400,
        0xE0942438,
        0xE0942580,
        0xE09425A0,
        0xE0942780,
        # SRNG R2 status read helper (0x01c1f4a0..4ac)
        0xE0943040,
        0xE0943068,
        0xE094306C,
        # Control block registers & immext prefixes
        0xE0944000,
        0xE0944040,
        0xE0944054,
        0xE0944058,
        0xE0944064,
        0xE0944078,
        0xE0945500,
        0xE0945508,
        0xE094550C,
        0xE0945510,
        0xE0945538,
        0xE0945540,
        0xE0945558,
    }
)

REMAINING_10_NON4078: tuple[int, ...] = (
    0xE094405C,
    0xE0944084,
    0xE0944088,
    0xE0944090,
    0xE0944094,
    0xE094409C,
    0xE0945550,
    0xE0946750,
    0xE0945564,
    0xE0945568,
)

MASK_35BIT_ADDRS: tuple[int, ...] = (
    0xE0944014,
    0xE0944018,
    0xE0945514,
    0xE0945518,
    0xE0945520,
    0xE0945524,
    0xE094552C,
    0xE0945530,
    0xE0946714,
    0xE0946718,
    0xE0946720,
    0xE0946724,
    0xE094672C,
    0xE0946730,
)

LINE_RE = re.compile(
    r"^\s*([0-9a-f]{7,8}):\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{2}\s+[0-9a-f]{8}\s+(.*)$"
)
POS_E09_RE = re.compile(r"\b0x(e09[0-9a-f]{5})\b", re.IGNORECASE)
NEG_1F_RE = re.compile(r"-0x(1f[0-9a-f]{6})\b", re.IGNORECASE)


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


def decode_hex_neg_u32(neg_mag: int) -> int:
    """Convert a Hexagon negative signed literal magnitude (-0x1f......) to u32 address."""
    return (0x100000000 - neg_mag) & 0xFFFFFFFF


def extract_e09_literals(insn: str) -> list[int]:
    """Extract all 0xe09xxxxx addresses (positive and signed-negative) from a Hexagon asm line."""
    found: list[int] = []
    for m in POS_E09_RE.finditer(insn):
        found.append(int(m.group(1), 16))
    for m in NEG_1F_RE.finditer(insn):
        val = decode_hex_neg_u32(int(m.group(1), 16))
        if 0xE0900000 <= val < 0xE0A00000:
            found.append(val)
    return found


def sim_rx3_buf_init(buf_size: int = 0x80) -> bytes:
    """Simulate [0x0141a288]=0x01e54c40 -> [0x0141a1fc]=0x01e5416c(buf, 0x80)."""
    buf = bytearray(buf_size)
    # 0x01e5416c stamps memh(buf + off + 2) = 0x1234 for off in (+0x20..+0x70)
    for off in (0x20, 0x30, 0x40, 0x50, 0x60, 0x70):
        if off + 4 <= buf_size:
            struct.pack_into("<H", buf, off + 2, 0x1234)
    # 0x01e54c60 writes memb(buf + 0) = 0x61
    buf[0] = 0x61
    return bytes(buf)


def toggle_ctl4090_bit16(val: int, enable: bool) -> int:
    """Simulate 0x017a48c8 / 0x01369bd8 toggling bit 16 of 0xe0944090."""
    return (val | (1 << 16)) if enable else (val & ~(1 << 16))


def parse_wlan_pd_elf_segments(fw: bytes) -> list[tuple[int, int, int, int]]:
    """Return WLAN User-PD PT_LOAD segments (vaddr_start, vaddr_end, file_off, flags)."""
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
        if (p_flags & 0x03000000) == 0x03000000:
            continue
        segs.append((p_vaddr, p_vaddr + p_filesz, p_offset, p_flags))
    return segs


def read_elf_va(fw: bytes, segs: Sequence[tuple[int, int, int, int]], va: int, size: int) -> bytes:
    for s, e, off, _fl in segs:
        if s <= va and va + size <= e:
            return fw[off + (va - s) : off + (va - s) + size]
    raise KeyError(f"VA 0x{va:08x} (+0x{size:x}) not in WLAN-PD ELF segments")


def read_elf_cstr(fw: bytes, segs: Sequence[tuple[int, int, int, int]], va: int, max_len: int = 96) -> str:
    for s, e, off, _fl in segs:
        if s <= va < e:
            span = min(max_len, e - va)
            raw = fw[off + (va - s) : off + (va - s) + span]
            return raw.split(b"\x00", 1)[0].decode("ascii", errors="replace")
    raise KeyError(f"C-string VA 0x{va:08x} not in WLAN-PD ELF segments")


def load_asm_map(paths: Sequence[pathlib.Path]) -> dict[int, str]:
    pc_map: dict[int, str] = {}
    for p in paths:
        require(p.is_file(), f"missing asm file: {p}")
        for ln in p.read_text(encoding="utf-8", errors="replace").splitlines():
            m = LINE_RE.match(ln)
            if m:
                pc_map[int(m.group(1), 16)] = m.group(2).strip()
    return pc_map


def run_selftest() -> None:
    # 1. Hexagon signed negative immediate decoder
    require(decode_hex_neg_u32(0x1F6BC000) == 0xE0944000, "neg decode 4000 failed")
    require(decode_hex_neg_u32(0x1F6BBFAC) == 0xE0944054, "neg decode 4054 failed")
    require(decode_hex_neg_u32(0x1F6BBF88) == 0xE0944078, "neg decode 4078 failed")
    require(
        extract_e09_literals("r2 = ##-0x1f6bbfac; immext(#0xe0944040)") == [0xE0944040, 0xE0944054],
        "extract_e09_literals mismatch",
    )

    # 2. rx3 0x1234 stamper simulation (0x01e5416c + 0x01e54c40)
    rx3_buf = sim_rx3_buf_init(0x80)
    require(len(rx3_buf) == 0x80, "rx3 buf length != 0x80")
    require(rx3_buf[0] == 0x61, "rx3 buf[0] != 0x61")
    for off in (0x22, 0x32, 0x42, 0x52, 0x62, 0x72):
        val, = struct.unpack_from("<H", rx3_buf, off)
        require(val == 0x1234, f"rx3 buf +0x{off:x} != 0x1234 (got {val:#x})")

    # 3. 0xe0944090 bit 16 toggle
    require(toggle_ctl4090_bit16(0x00060A3F, True) == 0x00070A3F, "4090 set bit16 failed")
    require(toggle_ctl4090_bit16(0x00070A3F, False) == 0x00060A3F, "4090 clr bit16 failed")

    # 4. Repo output guard
    blocked = False
    try:
        check_out_outside_repo(ROOT / "forbidden.txt")
    except SystemExit:
        blocked = True
    require(blocked, "repo output guard did not trigger")

    print("wifi-rxdma-rom-xref selftest: all passed")


def main() -> int:
    ap = argparse.ArgumentParser(description="Offline D2 WCN7850 RXDMA HAL ROM verifier")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--d2-dir", type=pathlib.Path, default=DEFAULT_D2_DIR)
    ap.add_argument("--hwio-dir", type=pathlib.Path, default=DEFAULT_HWIO_DIR)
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

    # 1. Verify D2 capture manifest & raw .bin files
    manifest_path = args.d2_dir / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    emit("=== (1) D2 Q6 ROM Capture Manifest & Binary Integrity ===")
    total_bytes = 0
    by_name: dict[str, dict[str, object]] = {}
    for rec in manifest:
        name = str(rec["name"])
        va_int = int(str(rec["va"]), 16)
        length = int(rec["len"])
        total_bytes += length
        bin_path = args.d2_dir / f"{name}.bin"
        raw = bin_path.read_bytes()
        got_sha = hashlib.sha256(raw).hexdigest()
        by_name[name] = rec
        emit(
            f"  {name:14s}: va=0x{va_int:08x} len={length:5d} rc={rec['rc']} "
            f"wifi_ok={rec['wifi_ok']} sha256={got_sha[:16]}..."
        )
        if args.check:
            require(rec["mem_type"] == "0x25", f"{name}: mem_type != 0x25")
            require(rec["rc"] == 0, f"{name}: rc != 0")
            require(rec["got_len"] == length == len(raw), f"{name}: length mismatch")
            require(rec["hard_alerts"] == [] and rec["soft_alerts"] == [], f"{name}: alerts non-empty")
            require(rec["wifi_ok"] is True, f"{name}: wifi_ok != True")
            require(got_sha == rec["sha256"], f"{name}: sha256 mismatch")

    emit(f"  Total: {len(manifest)} reads, {total_bytes} bytes")
    if args.check:
        require(len(manifest) == len(EXPECTED_D2_READS) == 8, f"expected 8 reads, got {len(manifest)}")
        require(total_bytes == 23168, f"expected 23168 total bytes, got {total_bytes}")
        actual_order = tuple((str(r["name"]), int(str(r["va"]), 16), int(r["len"])) for r in manifest)
        require(actual_order == EXPECTED_D2_READS, f"manifest layout mismatch: {actual_order}")
        require(
            by_name["probe_hi"]["sha256"] == by_name["probe_hi_end"]["sha256"] == PROBE_HI_SHA256,
            "probe_hi / probe_hi_end sha256 mismatch",
        )

    # 2. Load WLAN-PD ELF + RAM/R1/D2 disassemblies and verify 88/88 coverage
    fw = args.fw.read_bytes()
    segs = parse_wlan_pd_elf_segments(fw)
    ram_insns = load_asm_map([args.cache / n for n in WLAN_PD_ASM_NAMES])
    r1_files = sorted((args.cache / "q6rom").glob("rom_*.asm"))
    d2_files = sorted((args.cache / "q6rom_d2").glob("rom_*.asm"))
    r1_insns = load_asm_map(r1_files)
    d2_insns = load_asm_map(d2_files)
    all_insns = {**d2_insns, **r1_insns, **ram_insns}

    emit(
        f"\n=== (2) Full 88/88 Vtable & Ops Coverage (0x{VTABLE_BASE:08x}..0x{VTABLE_BASE + VTABLE_SLOTS*4 - 4:08x}) ==="
    )
    emit(f"  Loaded insns: RAM={len(ram_insns)}, ROM_R1={len(r1_insns)}, ROM_D2={len(d2_insns)} ({len(d2_files)} files)")

    vt_bytes = read_elf_va(fw, segs, VTABLE_BASE, VTABLE_SLOTS * 4)
    src_counts: Counter[str] = Counter()
    rom_kind_counts: Counter[str] = Counter()
    tramp_failures: list[tuple[int, int, int]] = []
    for slot in range(VTABLE_SLOTS):
        slot_va = VTABLE_BASE + slot * 4
        fn, = struct.unpack_from("<I", vt_bytes, slot * 4)
        if fn == 0:
            src = "NULL"
        elif fn in ram_insns:
            src = "RAM"
        elif fn in r1_insns:
            src = "ROM_R1"
        elif fn in d2_insns:
            src = "ROM_D2"
        else:
            src = "MISSING"
        src_counts[src] += 1

        if src in ("ROM_R1", "ROM_D2"):
            t_joined = " | ".join(all_insns.get(fn + off, "") for off in (-0xC, -0x8, -0x4)).lower()
            if f"{slot_va:x}" in t_joined and "jumpr r7" in t_joined:
                rom_kind_counts["TRAMPOLINE_12B"] += 1
            elif DIRECT_LEAF_SLOTS.get(slot) == fn:
                rom_kind_counts["DIRECT_LEAF_1C1F400"] += 1
            elif ADJACENT_OPS_SLOTS.get(slot) == fn:
                rom_kind_counts["ADJACENT_OPS_141A30C"] += 1
            else:
                rom_kind_counts["UNEXPECTED"] += 1
                tramp_failures.append((slot, slot_va, fn))

    emit(f"  Slot sources: {dict(src_counts)}")
    emit(f"  ROM slot structure (75 total): {dict(rom_kind_counts)}")
    if args.check:
        require(len(d2_files) == 6, f"expected 6 D2 asm files, got {len(d2_files)}")
        require(len(d2_insns) == 5759, f"expected 5759 D2 instructions, got {len(d2_insns)}")
        require(src_counts["RAM"] == 12, f"expected 12 RAM slots, got {src_counts['RAM']}")
        require(src_counts["ROM_R1"] == 16, f"expected 16 ROM_R1 slots, got {src_counts['ROM_R1']}")
        require(src_counts["ROM_D2"] == 59, f"expected 59 ROM_D2 slots, got {src_counts['ROM_D2']}")
        require(src_counts["NULL"] == 1, f"expected 1 NULL slot, got {src_counts['NULL']}")
        require(src_counts["MISSING"] == 0, f"expected 0 MISSING slots, got {src_counts['MISSING']}")
        require(rom_kind_counts["TRAMPOLINE_12B"] == 67, f"expected 67 12B trampolines, got {rom_kind_counts}")
        require(rom_kind_counts["DIRECT_LEAF_1C1F400"] == 3, f"expected 3 direct leaf slots, got {rom_kind_counts}")
        require(rom_kind_counts["ADJACENT_OPS_141A30C"] == 5, f"expected 5 adjacent ops slots, got {rom_kind_counts}")
        require(not tramp_failures, f"unexpected ROM slot structure: {tramp_failures}")
        # Verify adjacent ops struct ref in rom_01267200.asm
        require("141a314" in d2_insns.get(0x012672B4, "").lower(), "missing 0x141a314 ref at 0x012672b4")
        require("141a314" in d2_insns.get(0x01267794, "").lower(), "missing 0x141a314 ref at 0x01267794")

    # 3. Exhaustive 0xe094xxxx HWIO audit across all 5,759 D2 ROM instructions
    emit("\n=== (3) Exhaustive 0xe094xxxx Literal Audit Across All 6 D2 ROM Windows ===")
    d2_e094_hits: dict[int, list[int]] = {}
    for pc, ins in sorted(d2_insns.items()):
        for addr in extract_e09_literals(ins):
            if 0xE0940000 <= addr < 0xE0948000:
                d2_e094_hits.setdefault(addr, []).append(pc)
    for addr, pcs in sorted(d2_e094_hits.items()):
        pc_list = ", ".join(f"0x{p:08x}" for p in pcs)
        emit(f"  0x{addr:08x}: {pc_list}")
    unexpected_e094 = sorted(set(d2_e094_hits) - ALLOWED_D2_E094_LITERALS)
    hit_remaining = [a for a in REMAINING_10_NON4078 if a in d2_e094_hits]
    hit_masks = [a for a in MASK_35BIT_ADDRS if a in d2_e094_hits]
    emit(f"  Unique 0xe094xxxx literals: {len(d2_e094_hits)}, unexpected: {len(unexpected_e094)}")
    emit(f"  Remaining 10 non-4078 ctl hits: {len(hit_remaining)}, MASK_35BIT hits: {len(hit_masks)}")
    if args.check:
        require(not unexpected_e094, f"unexpected 0xe094xxxx in D2 ROM: {[hex(x) for x in unexpected_e094]}")
        require(not hit_remaining, f"remaining ctl words hit in D2 ROM: {[hex(x) for x in hit_remaining]}")
        require(not hit_masks, f"MASK_35BIT addrs hit in D2 ROM: {[hex(x) for x in hit_masks]}")

    # 4. Verify ELF strings, disassembly anchors, and live Android cross-checks
    emit("\n=== (4) ELF Handler Strings, Disassembly Anchors & Live Android Cross-Checks ===")
    expected_strings = (
        (0x01A5B00E, "wal_rx_fisa_config_msg_handler"),
        (0x01A5B02D, "wal_rx_fse_msg_handler"),
        (0x01A5B044, "wal_rx_ring_setup_msg_handler"),
    )
    for sva, exp_s in expected_strings:
        got_s = read_elf_cstr(fw, segs, sva)
        emit(f"  str @0x{sva:08x}: {got_s!r}")
        if args.check:
            require(got_s == exp_s, f"string @0x{sva:08x}: got {got_s!r}, expected {exp_s!r}")

    anchors: tuple[tuple[int, str], ...] = (
        # Per-MAC WMAC HWIO bases (0xe0500000 / 0xe0800000) disjoint from 0xe094xxxx
        (0x0181A1B4, "0xe0500540"),
        (0x0181A1BC, "0xe0800540"),
        # [0x0141a1c0]=0x01e53898 writes WMAC +0xc064/+0xc068 (not 0xe094xxxx)
        (0x01E538A8, "memw(r4+##0xc064) = r1"),
        (0x01E538B4, "memw(r4+##0xc068) = r2"),
        # [0x0141a1fc]=0x01e5416c stamps 0x1234 into rx3 +0x22..+0x72 via [0x0141a288]=0x01e54c40
        (0x01E541C0, "memh(r12+#0x2) = ##0x1234"),
        (0x01E541E8, "memh(r12+#0x2) = ##0x1234"),
        (0x01E54C4C, "0x141a1fc"),
        (0x01E54C58, "##0x80"),
        (0x01E54C60, "memb(r16+#0x0) = #0x61"),
        (0x0189C79C, "call 0x1e54c34"),
        (0x0189C7A4, "add(r18,#0x80)"),
        # [0x0141a204]=0x01e5426c clears 0xe0944054 bit 0
        (0x01E542A4, "-0x1f6bbfac"),
        (0x01E542A8, "clrbit(#0x0)"),
        # [0x0141a2b4]=0x0128894c mirrors 0xe0944078 bit 0 -> 5538/6738 bit 1 (never bit 5)
        (0x01288950, "-0x1f6bbf88"),
        (0x01288958, "insert(r1,#0x1,#0x0)"),
        (0x0128896C, "-0x1f6baac8"),
        (0x01288974, "##0x26c0"),
        (0x0128897C, "insert(r3,#0x1,#0x1)"),
        (0x0191A1A4, "call 0x1288940"),
        # 0x0191a32c is FSE/FST (HTT 0x12) -> 0x01e5440c / 0x01e542d0 (RXOLE 0xe091exxx / 0xe09270d4)
        (0x0191A3D4, "call 0x1e54400"),
        (0x0191A474, "call 0x1e542c4"),
        (0x01E54410, "-0x1f6e1fa8"),
        (0x01E54418, "0xe09270d4"),
        (0x01E542DC, "-0x1f6e1f54"),
        # 0x0189c800 is true HTT 0x0c (wal_rx_ring_setup_msg_handler) -> 0x1288438 -> 0x013665d8 & 0x136fa90
        (0x0189C828, "0x1a5b044"),
        (0x0189CA5C, "call 0x1288438"),
        (0x0189CA64, "call 0x136fa90"),
        (0x0189CA8C, "call 0x1288438"),
    )
    for pc, needle in anchors:
        ins = all_insns.get(pc, "<MISSING>")
        emit(f"  0x{pc:08x}: {ins}")
        if args.check:
            require(needle in ins, f"anchor 0x{pc:08x}: expected {needle!r} in {ins!r}")

    # Live Android cross-check: s_hcram_rx3_dst0.bin (base 0x014a9880; rx3.m0 @+0x0, rx3.m1 @+0xa80)
    rx3_raw = (args.hwio_dir / "s_hcram_rx3_dst0.bin").read_bytes()
    m0_hits = sum(
        1 for i in range(12) if struct.unpack_from("<H", rx3_raw, i * 0x80 + 0x22)[0] == 0x1234
    )
    m1_hits = sum(
        1 for i in range(12) if struct.unpack_from("<H", rx3_raw, 0xA80 + i * 0x80 + 0x22)[0] == 0x1234
    )
    ctl4040 = (args.hwio_dir / "h_ctl4040.bin").read_bytes()
    ctl4054, = struct.unpack_from("<I", ctl4040, 0x14)
    ctl4090, = struct.unpack_from("<I", ctl4040, 0x50)
    emit(f"  Live s_hcram_rx3_dst0.bin (+0x22 == 0x1234): rx3.m0={m0_hits}/12, rx3.m1={m1_hits}/12 ({m0_hits + m1_hits}/24)")
    emit(f"  Live h_ctl4040.bin: 4054=0x{ctl4054:08x}, 4090=0x{ctl4090:08x} (base 0x{toggle_ctl4090_bit16(ctl4090, False):08x} | bit16)")
    if args.check:
        require(len(rx3_raw) == 5312, f"unexpected s_hcram_rx3_dst0.bin len {len(rx3_raw)}")
        require(m0_hits == 12 and m1_hits == 12, f"expected 24/24 rx3 0x1234 markers, got m0={m0_hits}, m1={m1_hits}")
        require(ctl4054 == 0x00000000, f"expected live 4054 == 0, got {ctl4054:#x}")
        require(ctl4090 == 0x00070A3F, f"expected live 4090 == 0x00070a3f, got {ctl4090:#x}")
        require(toggle_ctl4090_bit16(0x00060A3F, True) == ctl4090, "4090 bit16 relation failed")

    report = "\n".join(out_lines) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(report, encoding="utf-8")
    else:
        sys.stdout.write(report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
