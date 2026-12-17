#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Hexagon disassembly & retention-table verifier for all 30 Boot 78 diffs.

Verifies 100% offline (zero adb, zero reboot) using amss20.bin, Q6 ROM windows,
kprobe_mmio_init.txt, and boot78-wifi.log:
1. Confirms all 30 before-scan diffs reported by tools/wifi/boot/wifi-boot78-h4-compare.py
   partition 1-to-1 into 6 disjoint classes (2 + 3 + 2 + 5 + 5 + 13 = 30).
2. Confirms 0 host BAR0 writes in kprobe_mmio_init.txt to any of the 30 addresses.
3. Disassembles Hexagon ELF32/ROM anchors (skipping seg2 PBL overlay) and checks
   seg13 retention/descriptor tables to explain every class, including why
   dual-MAC +0xc388 differs (ROM writes 0x1000/0x1100; seg13 retention list
   0x0152bf90 omits 0x00a8c388 so Android PMM sleep drops it to 0x0).

Usage:
    python3 tools/wifi/boot/wifi-boot78-30diffs-xref.py --selftest
    python3 tools/wifi/boot/wifi-boot78-30diffs-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/boot/wifi-boot78-30diffs-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository (exits with code 2).
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
PRIVATE_DIR = ROOT.parent / "muyu-private-dump"
DEFAULT_FW = PRIVATE_DIR / "os4040/firmware/kiwi/amss20.bin"
DEFAULT_ROM_RXDMA = PRIVATE_DIR / "android-q6rom-rxdma-20261213/w_1e53800.bin"
DEFAULT_ROM_F1 = PRIVATE_DIR / "android-q6rom-f1-20261213/w_1c20200.bin"
DEFAULT_H2_DIR = PRIVATE_DIR / "android-srng-h2-20261213"
DEFAULT_H4_DIR = PRIVATE_DIR / "android-rxpcu-wbm-h4-20261214"
DEFAULT_BOOT78_LOG = PRIVATE_DIR / "boot78-wifi.log"
DEFAULT_KPROBE = PRIVATE_DIR / "android-baseline-20261213/kprobe_mmio_init.txt"

EXPECTED_AMSS_SHA256 = "bccb924d0482c1da5b960a7eef4a6e2850c25c211b5464db36acce877256832d"
ROM_RXDMA_BASE = 0x01E53800
ROM_F1_BASE = 0x01C20200

DIFF_GROUPS: dict[str, tuple[int, ...]] = {
    "g1_umac_irq_status": (0x00903000, 0x00903038),
    "g2_pmm_sleep_status": (0x00906014, 0x00909014, 0x00909020),
    "g3_rxpcu_c388_retention_omit": (0x00A8C388, 0x00ACC388),
    "g4_umac_wbm_reo_live": (
        0x00A300F0,
        0x00A3011C,
        0x00A34074,
        0x00A38024,
        0x00A38030,
    ),
    "g5_m0_rxpcu_ro_status_idx": (
        0x00A8C084,
        0x00A8C4F4,
        0x00A8C4FC,
        0x00A8CA7C,
        0x00A8CDFC,
    ),
    "g6_m1_unstarted": (
        0x00ACC084,
        0x00ACC09C,
        0x00ACCA5C,
        0x00ACCA60,
        0x00ACCA64,
        0x00ACCA68,
        0x00ACCA6C,
        0x00ACCA70,
        0x00ACCA74,
        0x00ACCA80,
        0x00ACCA84,
        0x00ACCA88,
        0x00ACCA8C,
    ),
}

EXPECTED_903000_IMMEXT = [0x014BE69C, 0x014BE804, 0x014BEE18, 0x014C9380]
EXPECTED_C380_IMMEXT = [
    0x01369094,
    0x013690E0,
    0x01369118,
    0x01369130,
    0x017A1920,
    0x017A193C,
]
EXPECTED_C4C0_IMMEXT = [0x014C86C0, 0x017A0374, 0x017A1B5C]
EXPECTED_A38024_IMMEXT = [0x014BFB08, 0x014C15D8]

RETENTION_DESC_ADDR = 0x01517008
RETENTION_LIST_ADDR = 0x0152BF90
RETENTION_LIST_COUNT = 1277
PAIR_TABLE_ADDR = 0x015293A8
PAIR_TABLE_END = 0x0152BF90
IDX_TABLE_ADDR = 0x01528BC8

KPROBE_REG_RE = re.compile(r"\breg=0x([0-9a-fA-F]+)\b")


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def load_module(path: pathlib.Path, name: str) -> Any:
    spec = importlib.util.spec_from_file_location(name, path)
    if not spec or not spec.loader:
        raise RuntimeError(f"Cannot load module {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def resolve_objdump() -> str:
    found = shutil.which("llvm-objdump")
    if found:
        return found
    hb = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")
    if hb.is_file():
        return str(hb)
    raise FileNotFoundError("llvm-objdump not found in PATH or Homebrew LLVM")


def decode_immext(word: int) -> int | None:
    """Decode Hexagon constant-extender word (`immext(#u26:6)`)."""
    if (word >> 28) != 0:
        return None
    val = (((word >> 16) & 0xFFF) << 14) | (word & 0x3FFF)
    return (val << 6) & 0xFFFFFFFF


def parse_elf32_segments(data: bytes) -> list[tuple[int, int, int, int, int]]:
    """Return all non-seg2 PT_LOAD segments as (idx, vaddr, offset, filesz, flags)."""
    if data[:4] != b"\x7fELF" or data[4] != 1:
        raise ValueError("Not an ELF32 binary")
    e_phoff = struct.unpack_from("<I", data, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        if i == 2:  # skip PBL overlay colliding with VA 0x01400000
            continue
        p_type, p_off, p_va, _pa, p_fsz, _msz, p_flags, _align = struct.unpack_from(
            "<8I", data, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_fsz > 0:
            segs.append((i, p_va, p_off, p_fsz, p_flags))
    return segs


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int]], va: int, size: int) -> tuple[bytes, int]:
    for i, s_va, s_off, s_fsz, _flags in segs:
        if s_va <= va and va + size <= s_va + s_fsz:
            off = s_off + (va - s_va)
            return data[off : off + size], i
    raise KeyError(f"VA 0x{va:08x}+{size:#x} not found in segments")


def read_u32(data: bytes, segs: list[tuple[int, int, int, int, int]], va: int) -> int:
    buf, _ = read_va(data, segs, va, 4)
    return struct.unpack_from("<I", buf, 0)[0]


def read_cstr(data: bytes, segs: list[tuple[int, int, int, int, int]], va: int) -> str:
    for _i, s_va, s_off, s_fsz, _flags in segs:
        if s_va <= va < s_va + s_fsz:
            start = s_off + (va - s_va)
            end = data.find(b"\x00", start, min(len(data), start + 256))
            return data[start:end].decode("ascii", errors="replace")
    raise KeyError(f"String VA 0x{va:08x} not mapped")


def scan_immext(
    data: bytes, segs: list[tuple[int, int, int, int, int]], targets: set[int]
) -> dict[int, list[int]]:
    """Scan all runtime PF_X segments for exact `immext` values."""
    hits: dict[int, list[int]] = {t: [] for t in targets}
    for _i, s_va, s_off, s_fsz, s_flags in segs:
        if not (s_flags & 1):
            continue
        words = struct.unpack_from(f"<{s_fsz // 4}I", data, s_off)
        for idx, w in enumerate(words):
            val = decode_immext(w)
            if val in hits:
                hits[val].append(s_va + idx * 4)
    return hits


def disasm_bytes(objdump: str, wrap_elf_fn: Any, buf: bytes, base_va: int) -> str:
    with tempfile.NamedTemporaryFile(suffix=".elf") as tmp:
        wrap_elf_fn(buf, base_va, pathlib.Path(tmp.name))
        return subprocess.check_output(
            [objdump, "-d", "--mcpu=hexagonv68", tmp.name],
            text=True,
        )


def disasm_va(
    objdump: str,
    wrap_elf_fn: Any,
    data: bytes,
    segs: list[tuple[int, int, int, int, int]],
    va: int,
    size: int,
) -> str:
    buf, _ = read_va(data, segs, va, size)
    return disasm_bytes(objdump, wrap_elf_fn, buf, va)


def run_selftest() -> dict[str, Any]:
    assert decode_immext(0x0000430E) == 0xC380
    assert decode_immext(0x0E0940C0) == 0xE0903000
    assert decode_immext(0x10000000) is None

    all_addrs: list[int] = []
    for addrs in DIFF_GROUPS.values():
        all_addrs.extend(addrs)
    assert len(all_addrs) == 30, f"Expected 30 partitioned diffs, got {len(all_addrs)}"
    assert len(set(all_addrs)) == 30, "Overlapping addresses across groups"
    assert is_inside_repo(ROOT / "tmp_refuse.json")
    assert not is_inside_repo(ROOT.parent / "tmp_outside.json")
    return {
        "immext_decoder": "ok",
        "group_counts": {k: len(v) for k, v in DIFF_GROUPS.items()},
        "total_partitioned": len(all_addrs),
        "out_guard": "ok",
    }


def check_live_partition(
    h2_dir: pathlib.Path, h4_dir: pathlib.Path, boot78_log: pathlib.Path, kprobe_path: pathlib.Path
) -> dict[str, Any]:
    cmp78 = load_module(ROOT / "tools/wifi/boot/wifi-boot78-h4-compare.py", "wifi_boot78_h4_compare")
    base = cmp78.load_android_baseline(h2_dir, h4_dir)
    parsed = cmp78.parse_boot78_log(boot78_log.read_text(encoding="utf-8", errors="replace"))
    if "before-scan" not in parsed["phases"]:
        raise AssertionError("Missing before-scan phase in boot78-wifi.log")
    bscan = cmp78.compare_phase(parsed["phases"]["before-scan"], base["blocks"])
    assert bscan["safe_matches"] == 257, f"Expected 257 matches, got {bscan['safe_matches']}"
    assert bscan["hole_ok"] == 9 and len(bscan["hole_bad"]) == 0
    observed = {int(d["bar0"], 16) for d in bscan["diffs"]}
    expected = {a for addrs in DIFF_GROUPS.values() for a in addrs}
    assert observed == expected, f"Diff set mismatch: extra={observed - expected}, missing={expected - observed}"

    kprobe_hits = 0
    for ln in kprobe_path.read_text(errors="replace").splitlines():
        m = KPROBE_REG_RE.search(ln)
        if m and int(m.group(1), 16) in expected:
            kprobe_hits += 1
    assert kprobe_hits == 0, f"Expected 0 host BAR0 writes to the 30 diffs, saw {kprobe_hits}"
    return {
        "boot78_safe_matches": bscan["safe_matches"],
        "boot78_diffs": len(observed),
        "partition_exact_match": True,
        "kprobe_host_writes_to_30diffs": kprobe_hits,
    }


def run_check(args: argparse.Namespace) -> dict[str, Any]:
    objdump = resolve_objdump()
    xref = load_module(ROOT / "tools/wifi/firmware/wifi-q6-rxring-xref.py", "wifi_q6_rxring_xref")
    wrap_elf = xref.wrap_elf

    amss = args.fw.read_bytes()
    amss_sha = hashlib.sha256(amss).hexdigest()
    assert amss_sha == EXPECTED_AMSS_SHA256, f"amss20.bin sha256 mismatch: {amss_sha}"
    segs = parse_elf32_segments(amss)

    rom_rxdma = args.rom_rxdma.read_bytes()
    rom_f1 = args.rom_f1.read_bytes()

    live = check_live_partition(args.h2_dir, args.h4_dir, args.log, args.kprobe)

    imm = scan_immext(
        amss,
        segs,
        {0xE0903000, 0xC380, 0xC4C0, 0xE0A300C0, 0xE0A30100, 0xE0A34040, 0xE0A38000},
    )

    # Group 1: UMAC IRQ raw status (0x00903000, 0x00903038)
    assert imm[0xE0903000] == EXPECTED_903000_IMMEXT, f"903000 immext={imm[0xE0903000]}"
    asm_g1_b0 = disasm_va(objdump, wrap_elf, amss, segs, 0x014BE828, 0x30)
    assert "memw(r19+#0x40)" in asm_g1_b0 and "memw(r19+#0x0)" in asm_g1_b0
    asm_g1_b14 = disasm_va(objdump, wrap_elf, amss, segs, 0x014BED88, 0x60)
    assert "memw(r19+#0x38)" in asm_g1_b14 and "memw(r19+#0x78)" in asm_g1_b14

    # Group 2: PMM sleep history & wake status (0x00906014, 0x00909014, 0x00909020)
    assert read_cstr(amss, segs, 0x01A4A74E) == "_whal_pmm_wlan_pwr_seq_sleep_cmn___RAM"
    assert read_cstr(amss, segs, 0x01A4A775) == "PMM_TOP_AON_INT_RAW_STAT"
    asm_g2_sleep = disasm_va(objdump, wrap_elf, amss, segs, 0x01364E94, 0x80)
    assert "##-0x1f6f9fec" in asm_g2_sleep  # 0xe0906014
    asm_g2_wr = disasm_va(objdump, wrap_elf, amss, segs, 0x01364F94, 0x20)
    assert "r0 = #0x6" in asm_g2_wr and "add(r18,##0x3000)" in asm_g2_wr and "memw(r18+#0x0) |= r0" in asm_g2_wr
    asm_g2_rom = disasm_bytes(objdump, wrap_elf, rom_rxdma[0x01E5410C - ROM_RXDMA_BASE : 0x01E54130 - ROM_RXDMA_BASE], 0x01E5410C)
    assert "##0xe0909020" in asm_g2_rom and "##-0x1f6f9fe0" in asm_g2_rom and "extractu(r2,#0x1,#0x5)" in asm_g2_rom

    # Group 3: Dual-MAC +0xc388 (0x1000 vs 0) & PMM retention omission
    assert imm[0xC380] == EXPECTED_C380_IMMEXT, f"c380 immext={imm[0xC380]}"
    for va in imm[0xC380]:
        snippet = disasm_va(objdump, wrap_elf, amss, segs, va, 0x10)
        assert "##0xc384" in snippet and "##0xc388" not in snippet, f"Unexpected +c388 touch at 0x{va:08x}"
    assert read_u32(amss, segs, 0x0141A1F0) == 0x0185224C
    asm_patch = disasm_va(objdump, wrap_elf, amss, segs, 0x0185224C, 0x14)
    assert "jump 0x1e54040" in asm_patch and "##0xcdd4" in asm_patch
    asm_caller = disasm_va(objdump, wrap_elf, amss, segs, 0x0191A748, 0x18)
    assert "call 0x1e54034" in asm_caller
    asm_c388_rom = disasm_bytes(objdump, wrap_elf, rom_rxdma[0x01E54048 - ROM_RXDMA_BASE : 0x01E54100 - ROM_RXDMA_BASE], 0x01E54048)
    assert "r17 = #0x1000" in asm_c388_rom and "r1 = #0x3200" in asm_c388_rom
    assert "memw(r2+##0xc384) = r1" in asm_c388_rom and "memw(r2+##0xc388)" in asm_c388_rom

    desc0 = struct.unpack("<6I", read_va(amss, segs, RETENTION_DESC_ADDR, 24)[0])
    desc1 = struct.unpack("<6I", read_va(amss, segs, RETENTION_DESC_ADDR + 24, 24)[0])
    assert desc0 == (RETENTION_LIST_ADDR, RETENTION_LIST_COUNT, 0x11, 0, 0xE0000000, 0)
    assert desc1 == (RETENTION_LIST_ADDR, RETENTION_LIST_COUNT, 0x11, 1, 0xE0040000, 0)
    ret_set = set(struct.unpack(f"<{RETENTION_LIST_COUNT}I", read_va(amss, segs, RETENTION_LIST_ADDR, RETENTION_LIST_COUNT * 4)[0]))
    for must_have in (0x00A8C384, 0x00A8C38C, 0x00A8C390, 0x00A8C398, 0x00A8CDD4):
        assert must_have in ret_set, f"Missing expected saved reg 0x{must_have:08x}"
    assert 0x00A8C388 not in ret_set, "+c388 unexpectedly present in retention list"
    asm_ret_walk = disasm_va(objdump, wrap_elf, amss, segs, 0x01889490, 0x80)
    assert "##0x151700c" in asm_ret_walk

    # Group 4: UMAC 0xe0a300f0/011c, WBM 0xe0a34074, REO 0xe0a38024/8030
    for a38 in EXPECTED_A38024_IMMEXT:
        assert a38 in imm[0xE0A38000]
    assert "r2 = memw(r7=##0xe0a38024)" in disasm_va(objdump, wrap_elf, amss, segs, 0x014C15D8, 0x10)
    asm_bfb0 = disasm_va(objdump, wrap_elf, amss, segs, 0x014BFB08, 0x20)
    assert "##0xe0a38000" in asm_bfb0 and "r2 = memw(r16+#0x24)" in asm_bfb0
    # Confirm zero writes via immext to 0xe0a300f0, 0xe0a3011c, 0xe0a34074, 0xe0a38030 in amss20.bin PF_X
    for base, bad_tokens in (
        (0xE0A300C0, ("0xe0a300f0", "-0x1f5cff10", "+#0x30")),
        (0xE0A30100, ("0xe0a3011c", "-0x1f5cfee4", "+#0x1c")),
        (0xE0A34040, ("0xe0a34074", "-0x1f5cbf8c", "+#0x34")),
        (0xE0A38000, ("0xe0a38030", "-0x1f5c7fd0", "+#0x30")),
    ):
        for va in imm[base]:
            txt = disasm_va(objdump, wrap_elf, amss, segs, va, 0x10)
            for tok in bad_tokens:
                assert tok not in txt, f"Unexpected access token {tok} at 0x{va:08x}"
    pair_buf, _ = read_va(amss, segs, PAIR_TABLE_ADDR, PAIR_TABLE_END - PAIR_TABLE_ADDR)
    pair_regs = set(struct.unpack(f"<{len(pair_buf) // 4}I", pair_buf))
    for present in (0x00A300D8, 0x00A300DC, 0x00A300E8, 0x00A300F4, 0x00A34040, 0x00A34058, 0x00A3407C, 0x00A38000, 0x00A38024, 0x00A38030, 0x00A38050):
        assert present in pair_regs, f"Missing 0x{present:08x} in seg13 HWIO block"
    for omitted in (0x00A300F0, 0x00A3011C, 0x00A34074):
        assert omitted not in pair_regs, f"Unexpected 0x{omitted:08x} in seg13 HWIO block"

    # Group 5: MAC0 RXPCU read-only status (+c4f4/+c4fc/+ca7c/+cdfc) & indexed +c084
    assert imm[0xC4C0] == EXPECTED_C4C0_IMMEXT
    assert "memw(r2+#0x0) = setbit(#0x6)" in disasm_va(objdump, wrap_elf, amss, segs, 0x017A0374, 0x10)  # +0xc4f0 only
    assert "r2 = add(r2,##0xc4f4)" in disasm_va(objdump, wrap_elf, amss, segs, 0x014C86C0, 0x10)
    assert "r3 = memw(r3+##0xc4f4)" in disasm_va(objdump, wrap_elf, amss, segs, 0x017A1B5C, 0x10)
    asm_rom_f1 = disasm_bytes(objdump, wrap_elf, rom_f1[0x01C207D8 - ROM_F1_BASE : 0x01C20810 - ROM_F1_BASE], 0x01C207D8)
    assert "##0xc4ec" in asm_rom_f1 and "##0xc4f4" not in asm_rom_f1 and "##0xc4fc" not in asm_rom_f1
    for ro_reg in (0x00A8C4F4, 0x00A8C4FC, 0x00A8CA7C, 0x00A8CDFC):
        assert ro_reg not in ret_set
    for rw_nbr in (0x00A8C4EC, 0x00A8C4F0, 0x00A8C4F8, 0x00A8CA5C, 0x00A8CA74, 0x00A8CDD4):
        assert rw_nbr in ret_set
    assert read_u32(amss, segs, IDX_TABLE_ADDR + 3 * 4) == 0x00A8C084
    assert 0x00A8C084 in ret_set
    assert "r2 = #0x580" in disasm_va(objdump, wrap_elf, amss, segs, 0x0187185C, 0x18)
    assert "call 0x14c49e4" in disasm_va(objdump, wrap_elf, amss, segs, 0x01871868, 0x0C)

    # Group 6: MAC1 unstarted state (13 regs; MAC0 equivalents all in retention table)
    for addr in DIFF_GROUPS["g6_m1_unstarted"]:
        m0 = addr - 0x40000
        assert m0 in ret_set, f"MAC1 unstarted reg 0x{addr:08x} M0 equiv 0x{m0:08x} missing from retention list"
    assert "##0xc09c" in disasm_va(objdump, wrap_elf, amss, segs, 0x018D3CA0, 0x10)
    assert "##0xca5c" in disasm_va(objdump, wrap_elf, amss, segs, 0x01369C14, 0x14)
    assert "##0xca74" in disasm_va(objdump, wrap_elf, amss, segs, 0x017A3C68, 0x10)

    return {
        "amss_sha256": amss_sha,
        "live_partition": live,
        "groups": {k: [f"0x{a:08x}" for a in v] for k, v in DIFF_GROUPS.items()},
        "anchors_verified": {
            "g1_903000_immext": [f"0x{a:08x}" for a in imm[0xE0903000]],
            "g3_c380_immext": [f"0x{a:08x}" for a in imm[0xC380]],
            "g3_patch_slot_141a1f0": "0x0185224c",
            "g3_retention_desc": f"ptr=0x{RETENTION_LIST_ADDR:08x}, cnt={RETENTION_LIST_COUNT}, +c388_omitted=True",
            "g4_a38024_immext": [f"0x{a:08x}" for a in EXPECTED_A38024_IMMEXT],
            "g4_hwio_block_15293a8_words": len(pair_buf) // 4,
            "g5_c4c0_immext": [f"0x{a:08x}" for a in imm[0xC4C0]],
            "g5_idx_table_3": "0x00a8c084",
            "g6_m0_in_retention": len(DIFF_GROUPS["g6_m1_unstarted"]),
        },
        "actionable_host_bugs": 0,
    }


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--check", action="store_true")
    p.add_argument("--fw", type=pathlib.Path, default=DEFAULT_FW)
    p.add_argument("--rom-rxdma", type=pathlib.Path, default=DEFAULT_ROM_RXDMA)
    p.add_argument("--rom-f1", type=pathlib.Path, default=DEFAULT_ROM_F1)
    p.add_argument("--h2-dir", type=pathlib.Path, default=DEFAULT_H2_DIR)
    p.add_argument("--h4-dir", type=pathlib.Path, default=DEFAULT_H4_DIR)
    p.add_argument("--log", type=pathlib.Path, default=DEFAULT_BOOT78_LOG)
    p.add_argument("--kprobe", type=pathlib.Path, default=DEFAULT_KPROBE)
    p.add_argument("--out", type=pathlib.Path)
    args = p.parse_args(argv)

    if not args.selftest and not args.check:
        p.print_help()
        return 2

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside git repository: {args.out}", file=sys.stderr)
        return 2

    report: dict[str, Any] = {}
    if args.selftest:
        report["selftest"] = run_selftest()
        print("SELFTEST: PASS (groups=6, partitioned_diffs=30, immext_decoder=ok)")
    if args.check:
        res = run_check(args)
        report["check"] = res
        lp = res["live_partition"]
        print(
            f"CHECK: PASS (matched={lp['boot78_safe_matches']}/287, diffs={lp['boot78_diffs']}/30 classified, "
            f"kprobe_writes={lp['kprobe_host_writes_to_30diffs']}, +c388_ret_omitted=True, actionable_host_bugs=0)"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
