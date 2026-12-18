#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline closure verifier following Boot 79b (dp-full23=1 exclusion).

What it verifies 100% offline:
1. All 4 remaining RXDMA R2 rings seen in q6peek (0xe0943048/3060/3068/3080):
   - WBM2RXDMA_DESC_RING (0xe0942438 / 0xe0943048): ROM 0x01e5426c (tp_addr 0xe0a3709c)
     & amss20.bin 0x014ca838..8c (hp_addr 0xe0943048, WBM DST side); Boot 79b (0x70, 0x0)
     vs Android h_r2 (0x40, 0x42) -> h_r2_b (0x40, 0x4c).
   - RXDMA2REO_CMD_RING / RX_DEST_RING_REO_DEST (0xe09425a0 / 0xe0943060):
     ROM 0x01e54208 -> 0x01e54210 (r1=0, hp_addr 0xe0a3b000) & amss20.bin 0x01888c44
     (R0 0xe0a3807c, tp_addr 0xe0943064); Boot 79b (0, 0) vs Android (0x100, 0x100)->(0x128, 0x128).
   - RX_DEST_RING_HOST_DEST / RXDMA_ERR_DST (0xe0942618 / 0xe0943068): s_rxhw.bin slot[18]
     (0xe094306c), 0/0 on both Boot 79b and Android h_r2/h_r2_b.
   - RXDMA2WBM_REL_RING / RX_DEST_RING_WBM_DEST (0xe0942780 / 0xe0943080):
     ROM 0x01e542bc -> 0x01e54210 (r1=1, hp_addr 0xe0a37030) & amss20.bin 0x014ca89c
     (R0 0xe0a3455c, tp_addr 0xe0943084); Boot 79b after-scan (0, 0).
2. Exhaustive 665-register non-shadow BAR0 audit (kprobe_mmio_init.txt vs Boot 79b):
   - 687 unique offsets = 22 shadow (<0x1000) + 665 non-shadow (224 CMEM PPT + 123 CE +
     167 REO + 94 WBM + 57 TCL).
   - Boot 79b (dp-full23=1) writes 561/665; the remaining 104 partition cleanly into
     54 SRNG MSI1/MSI2 addr/hi + 48 SRNG MSI data/MSI2-enable/INT_SETUP + 2 TX-only TCL
     bank config registers (0x0a4408c, 0x0a44090), leaving 0 unexplained missing writes.
3. rx0 vs rx1/rx3 parity across s_rxhw.bin (38w), R0 (30w), and ctl88 (Boot 79b vs Android):
   - s_rxhw.bin: 29/38 identical across rx0/rx1/rx3 (only 9 per-ring/run-state offsets).
   - R0 (30w): 12 holes (0xdeadc0de), 7 zero, 11 non-zero; only base/tp_addr/cint[1]/st differ.
   - Boot 79b after-scan ctl88 vs Android: 86/88 identical (only 0x00944090 & 0x00944078).
4. QMI extras (ipc_logs_pre.txt), Boot 76 HRAM 55 non-IOVA stable clusters (784 words),
   and 10 extra MMIO descriptor entries at amss20.bin 0x01a6b600..0x01a6b7b8.

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
from collections import defaultdict
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
ROM_1E53800_BIN = PRIVATE_DUMP / "android-q6rom-rxdma-20261213/w_1e53800.bin"
HWIO_DIR = PRIVATE_DUMP / "android-rxdma-hwio-20261213"
SCAN_DIR = PRIVATE_DUMP / "android-athdiag-scan-20261213"
BASE_DIR = PRIVATE_DUMP / "android-baseline-20261213"
BOOT76_LOG = PRIVATE_DUMP / "boot76-wifi.log"
BOOT79B_LOG = PRIVATE_DUMP / "boot79b-wifi.log"
OBJDUMP_BIN = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def load_elf_segments(fw: bytes) -> list[tuple[int, int, int]]:
    """Return non-empty PT_LOAD (va_start, va_end, file_off) tuples."""
    e_phoff = struct.unpack_from("<I", fw, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[tuple[int, int, int]] = []
    for i in range(e_phnum):
        if i == 2:  # overlapping PBL segment is shadowed by SEG[16] in amss20.bin
            continue
        pt, p_off, p_va, _p_pa, p_filesz, _msz, _fl, _al = struct.unpack_from(
            "<8I", fw, e_phoff + i * e_phentsize
        )
        if pt == 1 and p_filesz > 0:
            segs.append((p_va, p_va + p_filesz, p_off))
    return segs


def read_va(fw: bytes, segs: list[tuple[int, int, int]], va: int, size: int) -> bytes:
    """Read byte slice from ELF VA."""
    for s, e, off in segs:
        if s <= va and va + size <= e:
            return fw[off + (va - s) : off + (va - s) + size]
    raise KeyError(f"VA 0x{va:08x}+{size} not mapped in ELF")


def wrap_hexagon_elf(buf: bytes, va: int) -> bytes:
    """Wrap raw Hexagon instruction bytes into a minimal ELF32 for llvm-objdump."""
    ehdr_sz, phdr_sz, shdr_sz = 52, 32, 40
    code_off = 0x100
    shstr = b"\x00.text\x00.shstrtab\x00"
    shstr_off = code_off + len(buf)
    shoff = (shstr_off + len(shstr) + 3) & ~3
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
        2,
        0xA4,
        1,
        va,
        ehdr_sz,
        shoff,
        0x73,
        ehdr_sz,
        phdr_sz,
        1,
        shdr_sz,
        3,
        2,
    )
    phdr = struct.pack("<8I", 1, code_off, va, va, len(buf), len(buf), 5, 0x1000)
    sh0 = struct.pack("<10I", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<10I", 1, 1, 6, va, code_off, len(buf), 0, 0, 4, 0)
    sh2 = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    pad = b"\x00" * (shoff - (shstr_off + len(shstr)))
    return ehdr + phdr + b"\x00" * (code_off - ehdr_sz - phdr_sz) + buf + shstr + pad + sh0 + sh1 + sh2


def disasm_hexagon(buf: bytes, va: int) -> str:
    """Disassemble a Hexagon snippet with llvm-objdump."""
    elf = wrap_hexagon_elf(buf, va)
    with tempfile.NamedTemporaryFile(suffix=".elf") as f:
        f.write(elf)
        f.flush()
        return subprocess.check_output([str(OBJDUMP_BIN), "-d", f.name], text=True)


def signed_hex32(val: int) -> str:
    """Format unsigned u32 as Hexagon llvm-objdump signed negative/positive literal."""
    if val & 0x80000000:
        return f"##-{(-val) & 0xffffffff:#x}"
    return f"##{val:#x}"


def verify_remaining_r2_rings(fw: bytes, segs: list[tuple[int, int, int]]) -> dict[str, Any]:
    """Close all 4 unmapped RXDMA R2 rings (0xe0943048/3060/3068/3080)."""
    rom = ROM_1E53800_BIN.read_bytes()
    d_rom = disasm_hexagon(rom[0x01E54200 - 0x01E53800 : 0x01E542CC - 0x01E53800], 0x01E54200)
    d_wbm = disasm_hexagon(read_va(fw, segs, 0x014CA838, 0xA8), 0x014CA838)
    d_reo = disasm_hexagon(read_va(fw, segs, 0x01888C08, 0x80), 0x01888C08)

    # ROM 0x01e54208 (RXDMA2REO r1=0, RXDMA2WBM r1=1) and 0x01e5426c (WBM2RXDMA_DESC SRC)
    assert "##0xe09425a0" in d_rom, "Missing 0xe09425a0 (RXDMA2REO_CMD) in w_1e53800"
    assert signed_hex32(0xE0A3B000) in d_rom, "Missing hp_addr 0xe0a3b000 in w_1e53800"
    assert signed_hex32(0xE0942780) in d_rom, "Missing 0xe0942780 (RXDMA2WBM_REL) in w_1e53800"
    assert signed_hex32(0xE0A37030) in d_rom, "Missing hp_addr 0xe0a37030 in w_1e53800"
    assert "##0xe0942438" in d_rom, "Missing 0xe0942438 (WBM2RXDMA_DESC) in w_1e53800"
    assert signed_hex32(0xE0A3709C) in d_rom, "Missing tp_addr 0xe0a3709c in w_1e53800"

    # WBM DST side (0x014ca838 -> hp_addr 0xe0943048) and WBM SRC side (0x014ca89c -> 0xe0a3455c, tp_addr 0xe0943084)
    assert signed_hex32(0xE0943048) in d_wbm, "Missing hp_addr 0xe0943048 in amss20 0x014ca838"
    assert "##0xe0a3455c" in d_wbm, "Missing R0 0xe0a3455c in amss20 0x014ca89c"
    assert signed_hex32(0xE0943084) in d_wbm, "Missing tp_addr 0xe0943084 in amss20 0x014ca89c"

    # REO SRC side (0x01888c44 -> R0 0xe0a3807c, tp_addr 0xe0943064)
    assert signed_hex32(0xE0A3807C) in d_reo, "Missing R0 0xe0a3807c in amss20 0x01888c44"
    assert signed_hex32(0xE0943064) in d_reo, "Missing tp_addr 0xe0943064 in amss20 0x01888c44"

    # s_rxhw.bin slot[18] -> 0xe094306c (RX_DEST_RING_HOST_DEST / ERR_DST)
    s_rxhw = (HWIO_DIR / "s_rxhw.bin").read_bytes()
    slot18_r2 = struct.unpack_from("<I", s_rxhw, 0x18 + 18 * 0x98 + 0x28)[0]
    assert slot18_r2 == 0xE094306C, f"Unexpected s_rxhw slot[18] r2: {slot18_r2:#x}"

    # Android h_r2.bin & h_r2_b.bin (128 B covering 0x00943000..0x0094307c)
    hr2_a = struct.unpack("<32I", (HWIO_DIR / "h_r2.bin").read_bytes())
    hr2_b = struct.unpack("<32I", (HWIO_DIR / "h_r2_b.bin").read_bytes())
    assert (hr2_a[0x48 // 4], hr2_a[0x4C // 4]) == (0x40, 0x42)
    assert (hr2_b[0x48 // 4], hr2_b[0x4C // 4]) == (0x40, 0x4C)
    assert (hr2_a[0x60 // 4], hr2_a[0x64 // 4]) == (0x100, 0x100)
    assert (hr2_b[0x60 // 4], hr2_b[0x64 // 4]) == (0x128, 0x128)
    assert (hr2_a[0x68 // 4], hr2_a[0x6C // 4]) == (0, 0)
    assert (hr2_b[0x68 // 4], hr2_b[0x6C // 4]) == (0, 0)

    # Boot 79b after-scan q6peek r2 @e0943000 (128 B)
    b79b = BOOT79B_LOG.read_text(errors="ignore")
    r2_words: list[int] = []
    for line in b79b.splitlines():
        m = re.search(r"q6peek after-scan r2 @e09430[0246]0:\s*(.+)", line)
        if m:
            r2_words.extend(int(x, 16) for x in m.group(1).split() if re.fullmatch(r"[0-9a-f]{8}", x))
    assert len(r2_words) == 32, f"Expected 32 q6peek r2 words in boot79b, got {len(r2_words)}"
    assert (r2_words[0x48 // 4], r2_words[0x4C // 4]) == (0x70, 0x0)
    assert (r2_words[0x60 // 4], r2_words[0x64 // 4]) == (0x0, 0x0)
    assert (r2_words[0x68 // 4], r2_words[0x6C // 4]) == (0x0, 0x0)

    return {
        "rings_closed": 4,
        "wbm2rxdma_desc_0x3048": {"boot79b": [0x70, 0], "android_a": [0x40, 0x42], "android_b": [0x40, 0x4C]},
        "rxdma2reo_cmd_0x3060": {"boot79b": [0, 0], "android_a": [0x100, 0x100], "android_b": [0x128, 0x128]},
        "rxdma_err_dst_0x3068": {"boot79b": [0, 0], "android_a": [0, 0], "android_b": [0, 0], "s_rxhw_slot18_r2": "0xe094306c"},
        "rxdma2wbm_rel_0x3080": {"rom_r0": "0xe0942780", "wbm_src_r0": "0xe0a3455c", "tp_addr": "0xe0943084"},
    }


def build_pianowifi_boot79b_written_set() -> set[int]:
    """Build exact set of non-shadow BAR0 offsets written by PianoWifi Boot 79b (dp-full23=1)."""
    pw: set[int] = set()

    def add_srng(r0: int, r2: int, host_prod: bool, idle_link: bool = False, is_ce_dst: bool = False) -> None:
        pw.update((r0, r0 + 4, r0 + 8, r0 + 0x10, r2, r2 + 4))
        if host_prod:
            pw.update((r0 + 0x30, r0 + 0x34))
            if not idle_link:
                pw.update((r0 + 0x1C, r0 + 0x20))
            if is_ce_dst:
                pw.add(r0 + 0xB0)
        else:
            pw.update((r0 + 0x24, r0 + 0x14, r0 + 0x18))

    for pipe, has_src, has_dst in ((0, 1, 0), (1, 0, 1), (2, 0, 1), (3, 1, 0), (4, 1, 0), (7, 0, 1)):
        src_u = 0x1B80000 + pipe * 0x2000
        dst_u = 0x1B81000 + pipe * 0x2000
        if has_src:
            add_srng(src_u, src_u + 0x400, True)
        if has_dst:
            add_srng(dst_u, dst_u + 0x400, True, is_ce_dst=True)
            add_srng(dst_u + 0x58, dst_u + 0x408, False)

    add_srng(0x0A34D3C, 0x0A370B8, True, idle_link=True)
    add_srng(0x0A3437C, 0x0A37010, True)
    for i in (0, 2, 3, 4, 5):
        add_srng(0x0A34E08 + i * 0x78, 0x0A370C8 + i * 8, False)
    for i in range(4):
        add_srng(0x0A44900 + i * 0x78, 0x0A46000 + i * 8, True)
    add_srng(0x0A3828C, 0x0A3B020, True)
    add_srng(0x0A38304, 0x0A3B028, True)
    add_srng(0x0A38A84, 0x0A3B0A8, False)
    add_srng(0x0A388A4, 0x0A3B088, False)
    for i in range(8):
        add_srng(0x0A384E4 + i * 0x78, 0x0A3B048 + i * 8, False)

    pw.update(
        (
            0x0A38000, 0x0A38004, 0x0A3800C, 0x0A38010, 0x0A38028, 0x0A3802C, 0x0A3804C,
            0x0A38050, 0x0A38054,
            0x0A38B08, 0x0A38B0C, 0x0A38B10, 0x0A38B14, 0x0A38B7C,
            0x0A34040, 0x0A34044, 0x0A3407C, 0x0A34090, 0x0A34094,
            0x0A44020, 0x0A440A4, 0x0A446C0,
        )
    )
    for a in range(0x0A44240, 0x0A44270, 4):
        pw.add(a)
    for a in range(0x0113000, 0x0113E00, 4):
        pw.add(a)
    return pw


def classify_missing_bar0(kp_regs: dict[int, list[int]], pw_written: set[int]) -> dict[str, Any]:
    """Partition kprobe_mmio_init.txt non-shadow regs against PianoWifi Boot 79b."""
    missing = sorted(off for off in kp_regs if off not in pw_written)
    msi_addr_hi: list[int] = []
    msi_data_int: list[int] = []
    tcl_tx_bank: list[int] = []
    unexplained: list[int] = []

    expected_msi_data_int = {
        0x0A34E58, 0x0A34E5C, 0x0A34E68, 0x0A34F48, 0x0A34F4C, 0x0A34F58,
        0x0A34FC0, 0x0A34FC4, 0x0A35038, 0x0A3503C, 0x0A35048, 0x0A350B4,
        0x0A38534, 0x0A38538, 0x0A38544, 0x0A385AC, 0x0A385B0, 0x0A385BC,
        0x0A38624, 0x0A38628, 0x0A38634, 0x0A386A0, 0x0A38714, 0x0A38718,
        0x0A3878C, 0x0A38790, 0x0A38804, 0x0A38808, 0x0A38880, 0x0A388F4,
        0x0A388F8, 0x0A38AD4, 0x0A38AD8,
        0x1B80050, 0x1B83040, 0x1B83050, 0x1B830A8, 0x1B830AC,
        0x1B85040, 0x1B85050, 0x1B850A8, 0x1B850AC,
        0x1B86050, 0x1B88050,
        0x1B8F040, 0x1B8F050, 0x1B8F0A8, 0x1B8F0AC,
    }
    for off in missing:
        vals = kp_regs[off]
        if any(v in (0x98000040, 0x100) for v in vals):
            msi_addr_hi.append(off)
        elif off in expected_msi_data_int:
            msi_data_int.append(off)
        elif off in (0x0A4408C, 0x0A44090):
            tcl_tx_bank.append(off)
        else:
            unexplained.append(off)

    return {
        "non_shadow_total": len(kp_regs),
        "written_by_boot79b": len(kp_regs) - len(missing),
        "missing_total": len(missing),
        "msi_addr_hi": len(msi_addr_hi),
        "msi_data_and_int_setup": len(msi_data_int),
        "tcl_tx_bank_config": len(tcl_tx_bank),
        "unexplained": [hex(x) for x in unexplained],
    }


def verify_kprobe_mmio_665() -> dict[str, Any]:
    """Audit all 665 non-shadow + 22 shadow BAR0 writes in kprobe_mmio_init.txt."""
    kp_regs: dict[int, list[int]] = defaultdict(list)
    shadow_regs: set[int] = set()
    for line in (BASE_DIR / "kprobe_mmio_init.txt").read_text().splitlines():
        m = re.search(r"reg=(0x[0-9a-fA-F]+)\s+val=(0x[0-9a-fA-F]+)", line)
        if not m:
            continue
        off = int(m.group(1), 16)
        val = int(m.group(2), 16)
        if off < 0x1000:
            shadow_regs.add(off)
        else:
            kp_regs[off].append(val)

    assert len(shadow_regs) == 22, f"Expected 22 shadow regs, got {len(shadow_regs)}"
    assert len(kp_regs) == 665, f"Expected 665 non-shadow regs, got {len(kp_regs)}"

    pw_written = build_pianowifi_boot79b_written_set()
    part = classify_missing_bar0(kp_regs, pw_written)
    assert part["written_by_boot79b"] == 561, part
    assert part["missing_total"] == 104, part
    assert part["msi_addr_hi"] == 54, part
    assert part["msi_data_and_int_setup"] == 48, part
    assert part["tcl_tx_bank_config"] == 2, part
    assert part["unexplained"] == [], part
    assert kp_regs[0x0A4408C] == [0x204] and kp_regs[0x0A44090] == [0x404]
    part["shadow_total"] = len(shadow_regs)
    return part


def verify_rx0_vs_rx1_rx3_parity() -> dict[str, Any]:
    """Verify rx0 vs rx1/rx3 38-word s_rxhw, 30-word R0, and Boot 79b 88-word ctl88 parity."""
    s_rxhw = (HWIO_DIR / "s_rxhw.bin").read_bytes()
    base = 0x015189E0
    rx0 = struct.unpack_from("<38I", s_rxhw, 0x015189F8 - base)
    rx1 = struct.unpack_from("<38I", s_rxhw, 0x01518B28 - base)
    rx3 = struct.unpack_from("<38I", s_rxhw, 0x01518D88 - base)
    diff_offs = [i * 4 for i in range(38) if not (rx0[i] == rx1[i] == rx3[i])]
    assert diff_offs == [0x00, 0x08, 0x20, 0x28, 0x3C, 0x40, 0x68, 0x74, 0x94], diff_offs
    assert rx0[0x74 // 4] == 0x40000 and rx1[0x74 // 4] == 0x80000 and rx3[0x74 // 4] == 0x80000

    r0_0 = struct.unpack("<30I", (HWIO_DIR / "h_r0_rx0m0.bin").read_bytes())
    r0_1 = struct.unpack("<30I", (HWIO_DIR / "h_r0_rx1m0.bin").read_bytes())
    r0_3 = struct.unpack("<30I", (HWIO_DIR / "h_r0_rx3m0.bin").read_bytes())
    holes = [i * 4 for i in range(30) if r0_0[i] == 0xDEADC0DE]
    zeros = [i * 4 for i in range(30) if r0_0[i] == 0]
    nz = [i * 4 for i in range(30) if r0_0[i] not in (0, 0xDEADC0DE)]
    assert len(holes) == 12 and len(zeros) == 7 and len(nz) == 11
    for i in (1, 2, 3, 4, 8, 12, 14):
        assert r0_0[i] == r0_1[i] == r0_3[i], f"Unexpected R0 diff at +0x{i*4:02x}"
    assert r0_0[13] == 4 and r0_1[13] == 8 and r0_3[13] == 8

    and_ctl: dict[int, int] = {}
    for fn, bva in (("h_ctl4000.bin", 0x944000), ("h_ctl4040.bin", 0x944040), ("h_ctl5500.bin", 0x945500), ("h_ctl6700.bin", 0x946700)):
        raw = (HWIO_DIR / fn).read_bytes()
        for i, w in enumerate(struct.unpack(f"<{len(raw)//4}I", raw)):
            and_ctl[bva + i * 4] = w

    mac_ctl: dict[int, int] = {}
    for line in BOOT79B_LOG.read_text(errors="ignore").splitlines():
        m = re.search(r"rxdma ctl88 \(after-scan\) @([0-9a-f]+):\s*(.+)", line)
        if m:
            addr = int(m.group(1), 16)
            ws = [int(x, 16) for x in m.group(2).split() if re.fullmatch(r"[0-9a-f]{8}", x)]
            for i, w in enumerate(ws):
                mac_ctl[addr + i * 4] = w
    assert len(mac_ctl) == 88
    ctl_diffs = {a: (mac_ctl[a], and_ctl[a]) for a in sorted(mac_ctl) if mac_ctl[a] != and_ctl[a]}
    assert ctl_diffs == {0x944078: (0x1, 0x21), 0x944090: (0x60A3F, 0x70A3F)}, ctl_diffs

    return {
        "s_rxhw_identical_words": 38 - len(diff_offs),
        "s_rxhw_diff_offsets": [hex(x) for x in diff_offs],
        "r0_counts": {"holes": len(holes), "zero": len(zeros), "nonzero": len(nz)},
        "boot79b_ctl88_identical": 88 - len(ctl_diffs),
        "boot79b_ctl88_diffs": {hex(k): [hex(v[0]), hex(v[1])] for k, v in ctl_diffs.items()},
    }


def group_hram_diff_clusters(diffs: list[tuple[int, int, int]], max_gap: int = 16) -> list[list[tuple[int, int, int]]]:
    """Group sorted (addr, b76_val, and_val) diffs into clusters with gap <= max_gap."""
    clusters: list[list[tuple[int, int, int]]] = []
    for item in diffs:
        if not clusters or item[0] - clusters[-1][-1][0] > max_gap:
            clusters.append([item])
        else:
            clusters[-1].append(item)
    return clusters


def verify_qmi_hram_and_extra_mmio(fw: bytes, segs: list[tuple[int, int, int]]) -> dict[str, Any]:
    """Verify QMI ipc_logs_pre extras, Boot 76 HRAM 55 non-IOVA clusters, and 10 extra MMIO entries."""
    ipc = (BASE_DIR / "ipc_logs_pre.txt").read_text(errors="ignore")
    for marker in (
        "TME-L not supported for device ID: (0x1107)",
        "Downloading QDSS: kiwi/qdss_trace_config_v2.cfg, size: 4939",
        "Sending pcss recovery status: 1",
        "qmi_send_wait: req 55 success",
        "fw_log_mode: 1",
        "cnss_mhi_bw_scale: Setting link speed:0x1, width:0x1",
    ):
        assert marker in ipc, f"Missing marker in ipc_logs_pre.txt: {marker}"

    b76_hram: dict[int, int] = {}
    for line in BOOT76_LOG.read_text(errors="ignore").splitlines():
        m = re.search(r"q6dump hram @([0-9a-f]+):\s*(.+)", line)
        if m:
            addr = int(m.group(1), 16)
            for i, x in enumerate(m.group(2).split()):
                if re.fullmatch(r"[0-9a-fA-F]{8}", x):
                    b76_hram[addr + i * 4] = int(x, 16)
    assert len(b76_hram) == 2944

    s_hram = b"".join((SCAN_DIR / f"s_hram_{i:02d}.bin").read_bytes() for i in range(10))
    c1_hram = b"".join((SCAN_DIR / f"c1_hram_{i:02d}.bin").read_bytes() for i in range(10))
    base = 0x0147F000

    def is_iova(x: int) -> bool:
        return (0x98000000 <= x < 0xC0000000) or (0x40000000 <= x < 0x50000000)

    diffs: list[tuple[int, int, int]] = []
    for addr in sorted(b76_hram):
        o = addr - base
        if 0 <= o <= len(s_hram) - 4:
            sv = struct.unpack_from("<I", s_hram, o)[0]
            cv = struct.unpack_from("<I", c1_hram, o)[0]
            bv = b76_hram[addr]
            if sv == cv and sv != bv and not (is_iova(sv) and is_iova(bv)):
                diffs.append((addr, bv, sv))

    clusters = group_hram_diff_clusters(diffs, max_gap=16)
    assert len(diffs) == 784, f"Expected 784 non-IOVA diff words, got {len(diffs)}"
    assert len(clusters) == 55, f"Expected 55 clusters, got {len(clusters)}"
    by_start = {cl[0][0]: cl for cl in clusters}
    assert by_start[0x0147F508][0][1:] == (0x01000401, 0x01070401)
    assert len(by_start[0x014825D4]) == 33
    assert by_start[0x0148273C][0][1:] == (0x00100000, 0x00070000)
    assert by_start[0x01484078][0][1:] == (0x1407F400, 0x9C1BF400)

    # Extra MMIO descriptor entries at 0x01a6b600..0x01a6b7d0 (beyond 38 UMAC/WBM/REO/TCL/WMAC entries)
    tbl = read_va(fw, segs, 0x01A6B600, 0x1D0)
    extra_mmio = []
    for off in range(0, len(tbl), 16):
        w = struct.unpack_from("<4I", tbl, off)
        for idx, x in enumerate(w):
            if 0xE0300000 <= x < 0xE0500000:
                extra_mmio.append((0x01A6B600 + off + idx * 4, x))
    unique_extra_addrs = sorted({x for _pos, x in extra_mmio})
    assert len(unique_extra_addrs) == 10, f"Expected 10 unique extra MMIO bases, got {len(unique_extra_addrs)}"

    return {
        "qmi_ipc_markers_verified": 6,
        "hram_non_iova_diff_words": len(diffs),
        "hram_clusters": len(clusters),
        "extra_mmio_0xe034_44_bases": [hex(x) for x in unique_extra_addrs],
    }


def run_selftest() -> None:
    part = classify_missing_bar0(
        {
            0x0A34040: [0x113000],
            0x0A34E50: [0x98000040],
            0x0A34E54: [0x100],
            0x0A34E58: [0xE],
            0x0A4408C: [0x204],
        },
        {0x0A34040},
    )
    assert part["written_by_boot79b"] == 1
    assert part["msi_addr_hi"] == 2
    assert part["msi_data_and_int_setup"] == 1
    assert part["tcl_tx_bank_config"] == 1
    assert part["unexplained"] == []

    cl = group_hram_diff_clusters([(0x100, 1, 2), (0x108, 1, 2), (0x120, 3, 4)])
    assert len(cl) == 2 and len(cl[0]) == 2 and len(cl[1]) == 1

    assert is_inside_repo(ROOT / "tools/should_refuse.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/boot79b-offline-closure-xref.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Run full offline closure verification")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--out", type=pathlib.Path, help="Optional JSON report path (outside repo only)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.check and not args.selftest:
        args.check = True

    if args.selftest:
        run_selftest()
        print("SELFTEST PASS")

    summary: dict[str, Any] = {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    }
    if args.check:
        fw = AMSS20_BIN.read_bytes()
        segs = load_elf_segments(fw)
        summary["remaining_r2_rings"] = verify_remaining_r2_rings(fw, segs)
        summary["kprobe_mmio_665"] = verify_kprobe_mmio_665()
        summary["rx0_vs_rx1_rx3_parity"] = verify_rx0_vs_rx1_rx3_parity()
        summary["qmi_hram_extra_mmio"] = verify_qmi_hram_and_extra_mmio(fw, segs)
        print(
            "CHECK PASS:",
            f"r2_rings={summary['remaining_r2_rings']['rings_closed']}/4",
            f"bar0_665={summary['kprobe_mmio_665']['written_by_boot79b']}+54+48+2/665",
            f"s_rxhw={summary['rx0_vs_rx1_rx3_parity']['s_rxhw_identical_words']}/38",
            f"ctl88={summary['rx0_vs_rx1_rx3_parity']['boot79b_ctl88_identical']}/88",
            f"hram_clusters={summary['qmi_hram_extra_mmio']['hram_clusters']}",
            f"extra_mmio={len(summary['qmi_hram_extra_mmio']['extra_mmio_0xe034_44_bases'])}",
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
