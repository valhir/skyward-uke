#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier closing all 9 Boot 77 UMAC/RXOLE (0xe090/91/92) register diffs.

Verifies 100% offline (zero adb, zero reboot, zero driver/KC touch) against:
- Boot 77 serial capture (`boot77-wifi.log`) + Android H2/H3 raw register captures
- Host MMIO init kprobe (`kprobe_mmio_init.txt`: 0 host BAR0 writes to the 9 regs)
- Android Q6 SRAM captures (`s_14052a0_obj.bin`, `s_pdev0.bin`, `s_pdev1.bin`)
- Android WMI_INIT sequence (`kprobe_wmi_init_full.txt`: Init #1 vs #2 cfg[13]=0 vs 2)
  against `drivers/soc/wifi/PianoWifi/WifiWmi.h` (`kStockLive[13]`)
- Android `HTT 0x0c` mon_status selection (`kprobe_cold_init.txt`)
- Stock Hexagon ELF32 (`amss20.bin`) vtables, instruction anchors, and `0xe091f014` scan

Usage:
    python3 tools/wifi/boot/wifi-boot77-9diffs-xref.py --selftest
    python3 tools/wifi/boot/wifi-boot77-9diffs-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/boot/wifi-boot77-9diffs-xref.py --selftest --check [--out <outside-repo>]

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
DEFAULT_LOG = ROOT.parent / "muyu-private-dump/boot77-wifi.log"
DEFAULT_H2_DIR = ROOT.parent / "muyu-private-dump/android-umac90-h2-20261213"
DEFAULT_H3_DIR = ROOT.parent / "muyu-private-dump/android-rxole-h3-20261213"
DEFAULT_HALMAC_DIR = ROOT.parent / "muyu-private-dump/android-halmac-4090-20261213"
DEFAULT_BASELINE_DIR = ROOT.parent / "muyu-private-dump/android-baseline-20261213"
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_WIFIWMI_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWmi.h"

HOLE_SENTINEL = 0xDEADC0DE

# (name, cohort, filename, bar0, word_count, hole_mask)
H2H3_BLOCKS: tuple[tuple[str, str, str, int, int, int], ...] = (
    ("u_3080", "h2", "u_3080.bin", 0x00903080, 16, 0x00000000),
    ("u_0000", "h2", "u_0000.bin", 0x00900000, 24, 0x00000000),
    ("u_c000", "h2", "u_c000.bin", 0x0090C000, 8, 0x00000000),
    ("u_f000", "h2", "u_f000.bin", 0x0090F000, 8, 0x000000E0),
    ("r91_0000", "h3", "r91_0000.bin", 0x00910000, 16, 0x0000FF80),
    ("r91_3000", "h3", "r91_3000.bin", 0x00913000, 16, 0x0000FF80),
    ("r91_e000", "h3", "r91_e000.bin", 0x0091E000, 16, 0x0000FF00),
    ("r91_f000", "h3", "r91_f000.bin", 0x0091F000, 16, 0x00000000),
    ("r92_1000", "h3", "r92_1000.bin", 0x00921000, 32, 0x7E07E040),
    ("r92_1080", "h3", "r92_1080.bin", 0x00921080, 32, 0x002F0F09),
    ("r92_1200", "h3", "r92_1200.bin", 0x00921200, 32, 0xFF002F0F),
    ("r92_4000", "h3", "r92_4000.bin", 0x00924000, 32, 0x7E07E040),
    ("r93_9000", "h3", "r93_9000.bin", 0x00939000, 16, 0x00000000),
    ("r93_a000", "h3", "r93_a000.bin", 0x0093A000, 16, 0x00000000),
    ("r93_b000", "h3", "r93_b000.bin", 0x0093B000, 16, 0x00000000),
    ("r95_4000", "h3", "r95_4000.bin", 0x00954000, 32, 0x00000000),
    ("r95_a500", "h3", "r95_a500.bin", 0x0095A500, 32, 0xFD0D802A),
    ("r95_c000", "h3", "r95_c000.bin", 0x0095C000, 16, 0x0000802A),
)

# Exact 9 differences observed in Boot 77 (before-scan) vs Android H2+H3:
# (bar0, android_val, macos_val, classification)
EXPECTED_9_DIFFS: tuple[tuple[int, int, int, str], ...] = (
    (0x00903084, 0x00007FFF, 0x00000000, "UMAC error IRQ enable mask (0xe0903080==0, non-blocking)"),
    (0x0090C00C, 0x00000000, 0x00004000, "Cold UMAC init bit 14 (0x018d3fbc, zero RAM clearers)"),
    (0x0090F008, 0x00000000, 0x00000008, "Cold UMAC init val 8 (0x018d3fb8, zero RAM clearers)"),
    (0x0091E00C, 0x000BE008, 0x000BE009, "FISA HTT 0x15 bit0 cleared on dual-MAC idle/suspend"),
    (0x0091F014, 0x000000D4, 0x00000000, "RXOLE HW/RO counter (0 direct FW refs; 0 frames pre-scan)"),
    (0x00921000, 0x00231080, 0x00231020, "HTT 0x0c ring_id=1 mon_status skipped via kPreNoMonStatusRxSel"),
    (0x00921088, 0x00000FFF, 0x00000AAA, "HTT 0x0c ring_id=1 mon_status mask skipped (0x01367878)"),
    (0x0092123C, 0x00610073, 0x00610070, "WMI_INIT cfg[13]=0 RAW (kStockLive FTM) vs 2 ETHERNET"),
    (0x00924000, 0x00231080, 0x00231020, "MAC1 symmetric HTT 0x0c ring_id=1 mon_status skip"),
)

# Exact amss20.bin ELF32 anchors: (label, vaddr, expected_u32)
AMSS_ANCHORS: tuple[tuple[str, int, int], ...] = (
    ("vtable_err_irq_en", 0x0141A82C, 0x014BE69C),
    ("vtable_err_isr", 0x0141A828, 0x014BE7EC),
    ("vtable_fisa_en", 0x0141A21C, 0x018D45F0),
    ("vtable_fisa_clr", 0x0141A220, 0x01366B24),
    ("vtable_rxsel_cfg", 0x0141A2A0, 0x0188842C),
    ("vtable_rxsel_mask", 0x0141A2AC, 0x01367878),
    ("vtable_decap_mode", 0x0141A1D4, 0x01888754),
    ("err_irq_en_imm", 0x014BE69C, 0x0E0940C0),
    ("cold_90f008_imm", 0x018D3FAC, 0x0E0943C0),
    ("cold_90c00c_imm", 0x018D3FC8, 0x0E094300),
    ("cold_90f008_st", 0x018D3FD0, 0x3C52C008),
    ("cold_90c00c_sb", 0x018D3FD4, 0x3F42C06E),
    ("fisa_en_imm", 0x018D4620, 0x0E094780),
    ("fisa_clr_imm", 0x01366B24, 0x0E094900),
    ("rxsel_cfg_asl", 0x01888488, 0xC6444282),
    ("rxsel_cfg_cmp", 0x0188848C, 0x7502C001),
    ("rxsel_cfg_128", 0x01888490, 0x7E205002),
    ("rxsel_mask_imm", 0x01367884, 0x0E094A40),
    ("decap_entry", 0x01888754, 0x9120C003),
    ("decap_st52", 0x01888760, 0xA183410D),
    ("decap_imm_m1", 0x0188876C, 0x0E094908),
    ("decap_sb_m1", 0x01888780, 0x3F43C062),
    ("decap_sb_m0", 0x018887A0, 0x3F43C062),
    ("decap_imm_m0", 0x018887A8, 0x0E094848),
)

EXPECTED_91F_WORDS: tuple[tuple[int, int], ...] = (
    (0xF0000A50, 0xE091F004),
    (0xF0000A54, 0xE091F008),
    (0xF0000A58, 0xE091F00C),
)

EXPECTED_91F_IMMEXT_VAS: tuple[int, ...] = (
    0x014C2A2C,
    0x014C2AE4,
    0x014C9658,
    0x017B90B8,
    0x018D6804,
    0x01A23FA0,
    0x01A24744,
)

UMAC_ROW_RE = re.compile(
    r"level 6: umac h2h3 \((?P<when>[a-z0-9-]+)\) (?P<name>[a-z0-9_]+) "
    r"@(?P<addr>[0-9a-fA-F]{8}): (?P<words>(?:[0-9a-fA-F]{8}\s+){7}[0-9a-fA-F]{8})"
)
PW_INIT_RE = re.compile(
    r"pw_init_(?P<part>\d+):.*len=(?P<length>\d+)\s+cmd=(?P<cmd>0x[0-9a-fA-F]+)\s+(?P<rest>.*)"
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def unpack_words(raw: bytes) -> tuple[int, ...]:
    """Unpack little-endian uint32 words from a binary blob."""
    if len(raw) % 4 != 0:
        raise ValueError(f"Unaligned byte length {len(raw)}")
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def parse_elf_loads(elf: bytes) -> list[tuple[int, int, int, int, int]]:
    """Parse ELF32 PT_LOAD program headers as (idx, vaddr, offset, filesz, flags)."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("Expected little-endian ELF32 image")
    e_phoff, = struct.unpack_from("<I", elf, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf, 42)
    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        if i == 2:  # overlapping PBL segment is shadowed by SEG[16] in amss20.bin
            continue
        p_type, p_offset, p_vaddr, _paddr, p_filesz, _memsz, p_flags, _align = struct.unpack_from(
            "<8I", elf, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
            segs.append((i, p_vaddr, p_offset, p_filesz, p_flags))
    return segs


def read_elf_u32(elf: bytes, segs: list[tuple[int, int, int, int, int]], va: int) -> int:
    """Read a little-endian uint32 at ELF virtual address va."""
    for _idx, vaddr, offset, filesz, _flags in segs:
        if vaddr <= va and va + 4 <= vaddr + filesz:
            return struct.unpack_from("<I", elf, offset + (va - vaddr))[0]
    raise ValueError(f"Virtual address 0x{va:08x} not mapped in ELF PT_LOAD")


def is_hexagon_immext_for(word: int, page_base: int) -> bool:
    """Return True if word is a Hexagon immext encoding the upper 26 bits of page_base."""
    if (word >> 28) != 0:
        return False
    top12 = (page_base >> 20) & 0xFFF
    low14 = (page_base >> 6) & 0x3FFF
    return ((word >> 16) & 0xFFF) == top12 and (word & 0x3FFF) == low14


def scan_elf_immext(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], page_base: int
) -> list[int]:
    """Scan all PF_X segments for Hexagon immext matching upper 26 bits of page_base."""
    hits: list[int] = []
    for _idx, vaddr, offset, filesz, flags in segs:
        if (flags & 1) == 0:
            continue
        words = struct.unpack_from(f"<{filesz // 4}I", elf, offset)
        for i, w in enumerate(words):
            if is_hexagon_immext_for(w, page_base):
                hits.append(vaddr + i * 4)
    return hits


def scan_elf_u32_range(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], lo: int, hi: int
) -> list[tuple[int, int]]:
    """Scan all PT_LOAD segments for 4-byte aligned uint32 values in [lo, hi]."""
    hits: list[tuple[int, int]] = []
    for _idx, vaddr, offset, filesz, _flags in segs:
        words = struct.unpack_from(f"<{filesz // 4}I", elf, offset)
        for i, w in enumerate(words):
            if lo <= w <= hi:
                hits.append((vaddr + i * 4, w))
    return hits


def parse_boot77_before_scan(log_text: str) -> tuple[dict[int, int], str]:
    """Parse Boot 77 before-scan umac h2h3 rows into {bar0: val}, verifying 47 rows & holes."""
    phases: dict[str, dict[str, dict[int, tuple[int, ...]]]] = {}
    row_counts: dict[str, int] = {}
    for line in log_text.splitlines():
        m = UMAC_ROW_RE.search(line)
        if not m:
            continue
        when = m.group("when")
        name = m.group("name")
        addr = int(m.group("addr"), 16)
        words = tuple(int(w, 16) for w in m.group("words").split())
        phases.setdefault(when, {}).setdefault(name, {})[addr] = words
        row_counts[when] = row_counts.get(when, 0) + 1

    if "before-scan" not in phases:
        raise ValueError("Missing 'before-scan' umac h2h3 dump in log")
    if row_counts["before-scan"] != 47:
        raise ValueError(f"Expected 47 before-scan rows, got {row_counts['before-scan']}")

    reg_map: dict[int, int] = {}
    bmap = phases["before-scan"]
    for name, _cohort, _fname, bar0, wc, hole_mask in H2H3_BLOCKS:
        if name not in bmap:
            raise ValueError(f"Missing block {name} in before-scan")
        rows = bmap[name]
        words: list[int] = []
        for off in range(0, wc, 8):
            addr = bar0 + off * 4
            if addr not in rows:
                raise ValueError(f"{name}: missing row @0x{addr:08x}")
            words.extend(rows[addr])
        for i, val in enumerate(words):
            if (hole_mask >> i) & 1:
                if val != HOLE_SENTINEL:
                    raise ValueError(f"{name}+{i*4:#x}: hole expected 0xdeadc0de, got 0x{val:08x}")
            else:
                reg_map[bar0 + i * 4] = val
    return reg_map, log_text


def parse_wmi_init_commands(kprobe_text: str) -> list[list[int]]:
    """Reconstruct all 93-word cmd=0x1 WMI_INIT payloads from pw_init_* kprobe lines."""
    cmds: list[dict[str, Any]] = []
    cur: dict[str, Any] | None = None
    for line in kprobe_text.splitlines():
        m = PW_INIT_RE.search(line)
        if not m:
            continue
        part = int(m.group("part"))
        length = int(m.group("length"))
        cmd = int(m.group("cmd"), 16)
        words = {int(k): int(v, 16) for k, v in re.findall(r"w(\d+)=(0x[0-9a-fA-F]+)", m.group("rest"))}
        if part == 0:
            cur = {"len": length, "cmd": cmd, "words": {}}
            cmds.append(cur)
        if cur is not None:
            cur["words"].update(words)

    inits: list[list[int]] = []
    for entry in cmds:
        if entry["cmd"] == 0x1:
            if entry["len"] != 372:
                raise ValueError(f"Unexpected WMI_INIT len={entry['len']} (expected 372)")
            arr = [entry["words"].get(i, -1) for i in range(93)]
            if any(v < 0 for v in arr):
                raise ValueError("Incomplete word reconstruction in WMI_INIT")
            inits.append(arr)
    return inits


def parse_kstocklive(wifi_wmi_h: pathlib.Path) -> list[int]:
    """Extract the 83-word kStockLive array from WifiWmi.h."""
    txt = wifi_wmi_h.read_text(encoding="utf-8")
    m = re.search(r"kStockLive\[kWmiResourceConfigWords\]\s*=\s*\{(.*?)\};", txt, re.S)
    if not m:
        raise ValueError(f"kStockLive array not found in {wifi_wmi_h}")
    body = re.sub(r"//.*", "", m.group(1))
    vals = [int(tok.rstrip("uU"), 0) for tok in re.findall(r"(?:0x[0-9a-fA-F]+|\d+)u?", body)]
    if len(vals) != 83:
        raise ValueError(f"Expected 83 kStockLive words, got {len(vals)}")
    return vals


def run_checks(
    log_path: pathlib.Path,
    h2_dir: pathlib.Path,
    h3_dir: pathlib.Path,
    halmac_dir: pathlib.Path,
    baseline_dir: pathlib.Path,
    amss_path: pathlib.Path,
    wifi_wmi_h: pathlib.Path,
) -> dict[str, Any]:
    """Execute all offline cross-checks linking Boot 77's 9 diffs to firmware & host proof."""
    mac_regs, log_text = parse_boot77_before_scan(log_path.read_text(encoding="utf-8", errors="replace"))

    and_regs: dict[int, int] = {}
    for _name, cohort, fname, bar0, wc, hole_mask in H2H3_BLOCKS:
        src = (h2_dir if cohort == "h2" else h3_dir) / fname
        words = unpack_words(src.read_bytes())
        if len(words) != wc:
            raise ValueError(f"{src}: expected {wc} words, got {len(words)}")
        for i, val in enumerate(words):
            if ((hole_mask >> i) & 1) == 0:
                and_regs[bar0 + i * 4] = val

    assert set(mac_regs) == set(and_regs) and len(mac_regs) == 275
    diffs = sorted(
        (addr, and_regs[addr], mac_regs[addr])
        for addr in and_regs
        if and_regs[addr] != mac_regs[addr]
    )
    expected_pairs = [(b, a, m) for b, a, m, _ in EXPECTED_9_DIFFS]
    if diffs != expected_pairs:
        raise ValueError(f"Boot 77 diff mismatch:\n  got={diffs}\n  exp={expected_pairs}")

    # Companion context proving non-error state and 0x01888754 execution on both OSes
    if mac_regs[0x00903080] != 0 or and_regs[0x00903080] != 0:
        raise ValueError("Expected zero UMAC error IRQ status at 0x00903080")
    if mac_regs[0x009030A4] != 0x0000003F or and_regs[0x009030A4] != 0x0000003F:
        raise ValueError("Expected 0x009030a4 == 0x0000003f parity")
    if mac_regs[0x00921240] != 0x00000004 or and_regs[0x00921240] != 0x00000004:
        raise ValueError("Expected 0x00921240 bit2==1 on both Android and macOS")
    if "(ext 0x10)" not in log_text:
        raise ValueError("Boot 77 log missing kWmiInitExtStockLive (ext 0x10)")
    m_l6 = re.search(r"piano-wifi-l6pre=0x([0-9a-fA-F]+)", log_text)
    if not m_l6:
        raise ValueError("Boot 77 log missing piano-wifi-l6pre")
    l6pre = int(m_l6.group(1), 16)
    if ((l6pre >> 13) & 1) != 1:
        raise ValueError(f"Expected kPreNoMonStatusRxSel (bit 13) set in l6pre=0x{l6pre:x}")

    # Host MMIO kprobe: 0 writes to all 9 BAR0 offsets
    mmio_txt = (baseline_dir / "kprobe_mmio_init.txt").read_text(encoding="utf-8", errors="replace").lower()
    for bar0, *_ in EXPECTED_9_DIFFS:
        needle = f"{bar0:06x}"
        if needle in mmio_txt:
            raise ValueError(f"Unexpected host MMIO hit for {needle} in kprobe_mmio_init.txt")

    # Android Q6 SRAM checks
    clk_obj = unpack_words((h2_dir / "s_14052a0_obj.bin").read_bytes())
    if clk_obj != (0x00007FFF, 0, 0, 0, 0, 0, 0, 0):
        raise ValueError(f"Unexpected s_14052a0_obj.bin words: {clk_obj}")

    for pdev_name in ("s_pdev0.bin", "s_pdev1.bin"):
        pwords = unpack_words((halmac_dir / pdev_name).read_bytes())
        if len(pwords) != 128:
            raise ValueError(f"{pdev_name}: expected 128 words, got {len(pwords)}")
        if (pwords[52 // 4], pwords[68 // 4], pwords[468 // 4], pwords[472 // 4], pwords[476 // 4]) != (
            2,
            0,
            0x1F,
            0xFFFFFFFF,
            1,
        ):
            raise ValueError(f"{pdev_name} WHAL rx_ctx state mismatch")

    # Android WMI_INIT #1 (con_mode=4 FTM) vs #2 (con_mode=0 Mission) & kStockLive[13]
    inits = parse_wmi_init_commands((baseline_dir / "kprobe_wmi_init_full.txt").read_text(encoding="utf-8"))
    if len(inits) != 2:
        raise ValueError(f"Expected 2 WMI_INIT cmds in kprobe_wmi_init_full.txt, got {len(inits)}")
    init1, init2 = inits
    wmi_diffs = [i for i in range(93) if init1[i] != init2[i]]
    if wmi_diffs != [22] or init1[22] != 0 or init2[22] != 2:
        raise ValueError(f"Expected WMI_INIT #1/#2 diff only at w[22] (0 vs 2), got {wmi_diffs}")

    kstock_live = parse_kstocklive(wifi_wmi_h)
    if kstock_live != init2[9:92]:
        raise ValueError("WifiWmi.h kStockLive mismatch vs Android Mission WMI_INIT #2")
    cfg_diffs = [i for i in range(83) if kstock_live[i] != init1[9 + i]]
    if cfg_diffs != [13] or kstock_live[13] != 2 or init1[9 + 13] != 0:
        raise ValueError(f"Expected Mission-fixed kStockLive vs FTM Init #1 diff only at cfg[13], got {cfg_diffs}")

    # Android HTT 0x0c mon_status check
    cold_txt = (baseline_dir / "kprobe_cold_init.txt").read_text(encoding="utf-8")
    for w0_hex in ("0x801010c", "0x801020c"):
        if w0_hex not in cold_txt:
            raise ValueError(f"Android kprobe_cold_init.txt missing mon_status {w0_hex}")

    # amss20.bin ELF32 anchors & 0xe091f014 zero-ref scan
    elf = amss_path.read_bytes()
    segs = parse_elf_loads(elf)
    verified_anchors: dict[str, dict[str, str]] = {}
    for label, va, exp in AMSS_ANCHORS:
        actual = read_elf_u32(elf, segs, va)
        if actual != exp:
            raise ValueError(f"amss20.bin {label} @0x{va:08x}: expected 0x{exp:08x}, got 0x{actual:08x}")
        verified_anchors[label] = {"va": f"0x{va:08x}", "word": f"0x{actual:08x}"}

    u32_91f = scan_elf_u32_range(elf, segs, 0xE091F000, 0xE091F03F)
    if tuple(u32_91f) != EXPECTED_91F_WORDS:
        raise ValueError(f"0xe091f000..3f 32-bit word refs mismatch: {u32_91f}")
    imm_91f = scan_elf_immext(elf, segs, 0xE091F000)
    if tuple(imm_91f) != EXPECTED_91F_IMMEXT_VAS:
        raise ValueError(f"0xe091f000..3f immext refs mismatch: {[hex(x) for x in imm_91f]}")

    return {
        "boot77_safe_words_checked": len(mac_regs),
        "boot77_identical_words": len(mac_regs) - len(diffs),
        "boot77_l6pre": f"0x{l6pre:08x}",
        "diffs": [
            {
                "bar0": f"0x{b:08x}",
                "va": f"0x{b + 0xE0000000:08x}",
                "android": f"0x{a:08x}",
                "macos": f"0x{m:08x}",
                "closure": note,
            }
            for b, a, m, note in EXPECTED_9_DIFFS
        ],
        "host_mmio_hits": 0,
        "wmi_init_diff_indices": wmi_diffs,
        "kstocklive_13_mission": kstock_live[13],
        "boot77_prefx_ftm_cfg_13": init1[9 + 13],
        "kprobe_mission_cfg_13": init2[9 + 13],
        "amss_anchors_verified": len(verified_anchors),
        "rxole_91f000_u32_refs": [[f"0x{va:08x}", f"0x{val:08x}"] for va, val in u32_91f],
        "rxole_91f000_immext_refs": [f"0x{va:08x}" for va in imm_91f],
    }


def run_selftest() -> None:
    """Run synthetic unit tests requiring no external dumps."""
    # 1. Repo-path output guard
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "boot77_9diffs.json") is False

    # 2. Hexagon immext matcher
    assert is_hexagon_immext_for(0x0E0947C0, 0xE091F000) is True
    assert is_hexagon_immext_for(0x0E094780, 0xE091E000) is True
    assert is_hexagon_immext_for(0x0E0947C0, 0xE0921000) is False
    assert is_hexagon_immext_for(0x1E0947C0, 0xE091F000) is False

    # 3. Synthetic WMI_INIT 93-word reconstruction & 1-word diff detection
    def make_kprobe_init(cfg13: int) -> list[str]:
        words = [0] * 93
        words[22] = cfg13
        lines = []
        for part in range(6):
            lo = part * 16
            hi = min(93, lo + 16)
            kv = " ".join(f"w{i}=0x{words[i]:x}" for i in range(lo, hi))
            lines.append(f"pw_init_{part}: (wmi) len=372 cmd=0x1 {kv}")
        return lines

    synth_kprobe = "\n".join(make_kprobe_init(0) + make_kprobe_init(2))
    parsed = parse_wmi_init_commands(synth_kprobe)
    assert len(parsed) == 2 and parsed[0][22] == 0 and parsed[1][22] == 2
    assert [i for i in range(93) if parsed[0][i] != parsed[1][i]] == [22]

    # 4. 9-diff table uniqueness & alignment
    assert len(EXPECTED_9_DIFFS) == 9
    bar0s = [x[0] for x in EXPECTED_9_DIFFS]
    assert len(set(bar0s)) == 9 and all((b & 3) == 0 for b in bar0s)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic offline unit tests")
    parser.add_argument("--check", action="store_true", help="Run full offline 9-diff verification")
    parser.add_argument("--log", type=pathlib.Path, default=DEFAULT_LOG)
    parser.add_argument("--h2-dir", type=pathlib.Path, default=DEFAULT_H2_DIR)
    parser.add_argument("--h3-dir", type=pathlib.Path, default=DEFAULT_H3_DIR)
    parser.add_argument("--halmac-dir", type=pathlib.Path, default=DEFAULT_HALMAC_DIR)
    parser.add_argument("--baseline-dir", type=pathlib.Path, default=DEFAULT_BASELINE_DIR)
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--wifi-wmi-h", type=pathlib.Path, default=DEFAULT_WIFIWMI_H)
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
            log_path=args.log,
            h2_dir=args.h2_dir,
            h3_dir=args.h3_dir,
            halmac_dir=args.halmac_dir,
            baseline_dir=args.baseline_dir,
            amss_path=args.amss,
            wifi_wmi_h=args.wifi_wmi_h,
        )
        print(
            f"check: PASS ({report['boot77_identical_words']}/{report['boot77_safe_words_checked']} equal, "
            f"9 diffs closed, kStockLive[13]={report['kstocklive_13_mission']} "
            f"(Mission-aligned; Boot 77 pre-fix={report['boot77_prefx_ftm_cfg_13']}), "
            f"{report['amss_anchors_verified']} amss anchors verified)"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
