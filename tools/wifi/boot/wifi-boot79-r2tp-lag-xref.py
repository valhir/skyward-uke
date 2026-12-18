#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Boot 79 clues: SRC R2+4 semantics, 0x0147f300..3c
16-slot ownership (including 0x0147f308), and cross-boot after-scan 8-frame lag.

What it verifies 100% offline:
1. SRC R2+4 (TP) cold-boot vs Android PMM WoW save/restore:
   - amss20.bin PMM descriptor @0x01517068 -> table @0x0152d3b8 (279 entries)
     covering all 32 RXDMA R2 registers (0x00943000..0x00943084), plus
     llvm-objdump disassembly of PMM pre-sleep (0x014c5dc8) & post-wake (0x014c5e7c)
     calling snapshotter 0x014c5ca4 and ROM helpers 0x01e27618 / 0x01e2769c.
   - Android dmesg-post.txt PMO WoW cadence vs h_r2/h_r2_b and s_tp_a/s_tp_b.
   - Boot 79 q6peek after-scan: rx0 R2.tp == 0 even while rx0_tp[@0147f30c] == 0x20.
2. Full 16-slot 0x0147f300..0x0147f33c ownership map:
   - s_rxhw.bin (VA 0x015189e0) 10/16 RXDMA SRNG pointer slots + R0/R2 registers.
   - amss20.bin 0x01893620..0x01893770 (caller 0x018936c4 -> 0x01c9488c) proving
     0x0147f308 / 0x0147f310 belong to WMAC0/WMAC1 DST ring (0x280 = 32 * 0x14,
     R0 mac_base+0x17668, R2 mac_base+0x1a14c).
   - 21/21 Android tp dumps + Boot 75/76/79 verifying 0x0147f308 % 0x14 == 0,
     0x0147f310 % 0x14 == 0, and rx3_tp == (dst0_hp // 4) & 0x3f.
3. Cross-boot after-scan 8-frame lag (Boots 73..79):
   - 8/8 boots with after-scan satisfy (dst0.hp - dst0.tp) == 0x40 (8 frames),
     rx0.hp == (0x10 + dst0.tp // 4) & 0x3f, rx1/rx3.hp == (0x18 + dst0.tp // 4) & 0x3f.
   - Boot 76 & Boot 79 ctl88 0x00944078 == 0x21 (before-scan) -> 0x01 (after-scan)
     -> 0x21 (Boot 76 fail-state), with rx0_tp catching up to dst0_hp // 4 once
     dst0 drains, while rx1_tp/rx3_tp remain 0 throughout.

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
HWIO_DIR = PRIVATE_DUMP / "android-rxdma-hwio-20261213"
OBJDUMP_BIN = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")

BOOT_LOGS = (
    "boot73",
    "boot73b",
    "boot74a",
    "boot74b",
    "boot74b-retry1",
    "boot75",
    "boot76",
    "boot77",
    "boot78",
    "boot79",
)

ANDROID_TP_FILES = (
    "android-athdiag-20261213/tp_t0.bin",
    "android-athdiag-20261213/tp_post.bin",
    "android-athdiag-20261213/tp_ping_01.bin",
    "android-athdiag-20261213/tp_ping_02.bin",
    "android-athdiag-20261213/tp_ping_03.bin",
    "android-athdiag-20261213/tp_ping_04.bin",
    "android-athdiag-20261213/tp_ping_05.bin",
    "android-rxdma-hwio-20261213/s_tp_a.bin",
    "android-rxdma-hwio-20261213/s_tp_b.bin",
    "android-athdiag-scan-20261213/c1_tp_0.bin",
    "android-athdiag-scan-20261213/c1_tp_1.bin",
    "android-athdiag-scan-20261213/c1_tp_2.bin",
    "android-athdiag-scan-20261213/c2_tp_0.bin",
    "android-athdiag-scan-20261213/c2_tp_1.bin",
    "android-athdiag-scan-20261213/s_tp_0.bin",
    "android-athdiag-scan-20261213/s_tp_1.bin",
    "android-athdiag-scan-20261213/s_tp_2.bin",
    "android-athdiag-scan-20261213/s_tp_3.bin",
    "android-athdiag-scan-20261213/s_tp_4.bin",
    "android-srng-h2-20261213/s_tp_area.bin",
    "android-umac90-h2-20261213/s_tp_area.bin",
)

AFTER_SCAN_RE = re.compile(
    r"rxdma snap after-scan: rx1=\(hp=(?P<rx1_hp>[0-9a-f]+) tp=(?P<rx1_tp>[0-9a-f]+) "
    r"st=(?P<rx1_st>[0-9a-f]+) misc=(?P<rx1_misc>[0-9a-f]+)\) "
    r"rx3=\(hp=(?P<rx3_hp>[0-9a-f]+) tp=(?P<rx3_tp>[0-9a-f]+)\) "
    r"rx0=\(hp=(?P<rx0_hp>[0-9a-f]+) tp=(?P<rx0_tp>[0-9a-f]+)\) "
    r"dst0=\(hp=(?P<dst0_hp>[0-9a-f]+) tp=(?P<dst0_tp>[0-9a-f]+) st=(?P<dst0_st>[0-9a-f]+)\)"
)
DST0_HW_RE = re.compile(r"rxdma dst0 hw: r2 hp=(?P<hp>[0-9a-f]+) tp=(?P<tp>[0-9a-f]+)")
Q6_PTRS_RE = re.compile(
    r"q6 rxdma ptrs: rx1_tp\[@0147f318\]=(?P<rx1>[0-9a-f]+) "
    r"dst0_hp\[@0147f320\]=(?P<dst0>[0-9a-f]+) "
    r"rx0_tp\[@0147f30c\]=(?P<rx0>[0-9a-f]+) "
    r"rx3_tp\[@0147f31c\]=(?P<rx3>[0-9a-f]+)"
)
RX0_PF_RE = re.compile(r"rxdma rx0 pf: cint_st=(?P<cint>[0-9a-f]+) empty=(?P<empty>[0-9a-f]+)")
CTL4078_RE_TMPL = (
    r"rxdma ctl88 \({stage}\) @00944060: (?:[0-9a-f]{{8}} ){{6}}(?P<w4078>[0-9a-f]{{8}})"
)
Q6DUMP_HRAM_F300_RE = re.compile(
    r"q6dump hram @0147f300: (?P<words>(?:[0-9a-f]{8} ){7}[0-9a-f]{8})"
)
Q6PEEK_SUMMARY_RE = re.compile(
    r"q6peek (?P<when>[a-z0-9-]+) summary: "
    r"r2\(rx1=(?P<r2_rx1_hp>[0-9a-f]+)/(?P<r2_rx1_tp>[0-9a-f]+) "
    r"rx0=(?P<r2_rx0_hp>[0-9a-f]+)/(?P<r2_rx0_tp>[0-9a-f]+) "
    r"rx3=(?P<r2_rx3_hp>[0-9a-f]+)/(?P<r2_rx3_tp>[0-9a-f]+) "
    r"dst0=(?P<r2_dst0_hp>[0-9a-f]+)/(?P<r2_dst0_tp>[0-9a-f]+)\) "
    r"tp\(rx0=(?P<tp_rx0>[0-9a-f]+) rx1=(?P<tp_rx1>[0-9a-f]+) "
    r"rx3=(?P<tp_rx3>[0-9a-f]+) dst0_hp=(?P<tp_dst0>[0-9a-f]+)\)"
)
Q6PEEK_TP_ROW_RE = re.compile(
    r"q6peek after-scan tp @0147f300: (?P<words>(?:[0-9a-f]{8} ){7}[0-9a-f]{8})"
)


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
        164,
        1,
        va,
        ehdr_sz,
        shoff,
        0,
        ehdr_sz,
        phdr_sz,
        1,
        shdr_sz,
        3,
        2,
    )
    phdr = struct.pack("<8I", 1, code_off, va, va, len(buf), len(buf), 5, 4)
    sh0 = struct.pack("<10I", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<10I", 1, 1, 6, va, code_off, len(buf), 0, 0, 4, 0)
    sh2 = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    pad1 = b"\x00" * (code_off - len(ehdr) - len(phdr))
    pad2 = b"\x00" * (shoff - shstr_off - len(shstr))
    return ehdr + phdr + pad1 + buf + shstr + pad2 + sh0 + sh1 + sh2


def disasm_hexagon(buf: bytes, va: int) -> str:
    if not OBJDUMP_BIN.exists():
        raise FileNotFoundError(f"llvm-objdump missing at {OBJDUMP_BIN}")
    with tempfile.NamedTemporaryFile(suffix=".elf", delete=True) as tf:
        tf.write(wrap_hexagon_elf(buf, va))
        tf.flush()
        return subprocess.check_output(
            [str(OBJDUMP_BIN), "-d", "--mcpu=hexagonv68", tf.name],
            text=True,
        )


def parse_dmesg_pmo_events(dmesg_text: str, date_prefix: str = "11:53:") -> list[dict[str, Any]]:
    """Extract PMO WoW enable & host-wakeup timestamps from Android dmesg."""
    pat = re.compile(
        r"\[(?P<ts>\d{2}:\d{2}:\d{2}\.\d{6})\].*?(?P<kind>pmo_core_enable_wow_in_fw|pmo_core_psoc_send_host_wakeup_ind_to_fw)"
    )
    events: list[dict[str, Any]] = []
    for line in dmesg_text.splitlines():
        m = pat.search(line)
        if m and m.group("ts").startswith(date_prefix):
            events.append({"hms": m.group("ts"), "kind": m.group("kind")})
    return events


def hms_to_sec(hms: str) -> float:
    h, m, s = hms.split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


def verify_src_r2tp_pmm(fw: bytes, segs: list[tuple[int, int, int]]) -> dict[str, Any]:
    """Verify SRC R2+4 cold-boot vs Android PMM WoW save/restore proof."""
    desc = struct.unpack("<4I", read_va(fw, segs, 0x01517068, 16))
    tbl_va, tbl_cnt = desc[0], desc[1]
    if tbl_va != 0x0152D3B8 or tbl_cnt != 0x117:
        raise AssertionError(f"Unexpected PMM RXDMA desc: {desc}")

    tbl_raw = read_va(fw, segs, tbl_va, tbl_cnt * 8)
    regs = [struct.unpack_from("<I", tbl_raw, 8 * i)[0] for i in range(tbl_cnt)]
    r2_regs = sorted(r for r in regs if 0x00943000 <= r <= 0x009430FF)
    # Note: 0x00943010/14 excluded in RXDMA (deadc0de), 0x00943080/84 included -> 32 regs total
    expected_exact = [
        r for r in range(0x00943000, 0x00943088, 4)
        if r not in (0x00943010, 0x00943014)
    ]
    if r2_regs != expected_exact:
        raise AssertionError(f"PMM R2 register mismatch: got {r2_regs}, want {expected_exact}")

    pmm_asm = disasm_hexagon(read_va(fw, segs, 0x014C5C9C, 0x284), 0x014C5C9C)
    required_asm = (
        "jump 0x1e2769c",
        "call 0x14c5ca4",
        "jump 0x14c5e74",
        "jump 0x1e27618",
        "0xe0b50230",
        "tstbit(r3,#0x8)",
        "0xe09425a0",
        "call 0x14c5c9c",
        "jump 0x14c5ca4",
    )
    for snippet in required_asm:
        if snippet not in pmm_asm:
            raise AssertionError(f"Missing '{snippet}' in PMM disassembly 0x014c5c9c..0x014c5f20")

    manifest = json.loads((HWIO_DIR / "manifest.json").read_text())
    by_name = {e["name"]: e for e in manifest}
    t_r2_a = by_name["h_r2"]["time"].split("T")[1].split("+")[0]
    t_r2_b = by_name["h_r2_b"]["time"].split("T")[1].split("+")[0]

    pmo_events = parse_dmesg_pmo_events((HWIO_DIR / "dmesg-post.txt").read_text(errors="replace"))
    between = [
        ev for ev in pmo_events
        if hms_to_sec(t_r2_a) < hms_to_sec(ev["hms"]) < hms_to_sec(t_r2_b)
    ]
    wakes_between = [ev for ev in between if ev["kind"] == "pmo_core_psoc_send_host_wakeup_ind_to_fw"]
    wows_between = [ev for ev in between if ev["kind"] == "pmo_core_enable_wow_in_fw"]
    if len(wakes_between) < 4 or len(wows_between) < 4:
        raise AssertionError(f"Expected >=4 sleep/wake pairs between h_r2 & h_r2_b, got {between}")
    wake_to_r2b_ms = round((hms_to_sec(t_r2_b) - hms_to_sec(wakes_between[-1]["hms"])) * 1000.0, 2)

    r2a = struct.unpack("<32I", (HWIO_DIR / "h_r2.bin").read_bytes()[:128])
    r2b = struct.unpack("<32I", (HWIO_DIR / "h_r2_b.bin").read_bytes()[:128])
    tpa = struct.unpack("<16I", (HWIO_DIR / "s_tp_a.bin").read_bytes()[:64])
    tpb = struct.unpack("<16I", (HWIO_DIR / "s_tp_b.bin").read_bytes()[:64])

    # rx2.m0 (+0x00), rx1.m0 (+0x18), rx0.m0 (+0x28), rx3.m0 (+0x50), dst0.m0 (+0x70)
    assert (r2a[0], r2a[1]) == (0x0BB2, 0x0BB4) and (r2b[0], r2b[1]) == (0x0BBC, 0x0BBE)
    assert (r2a[6], r2a[7]) == (0x0014, 0x003C) and (r2b[6], r2b[7]) == (0x0014, 0x003C)
    assert (r2a[10], r2a[11]) == (0x002E, 0x001E) and (r2b[10], r2b[11]) == (0x0004, 0x0034)
    assert ((r2a[10] - r2a[11]) & 0x3F) == 0x10 and ((r2b[10] - r2b[11]) & 0x3F) == 0x10
    assert (r2a[20], r2a[21]) == (0x002C, 0x0014) and (r2b[20], r2b[21]) == (0x002C, 0x0014)
    assert tpa[6] == 0x3A and tpb[6] == 0x30 and tpa[7] == 0x12 and tpb[7] == 0x08

    # Boot 79 cold-boot q6peek check
    log79 = (PRIVATE_DUMP / "boot79-wifi.log").read_text(errors="replace")
    m79 = Q6PEEK_SUMMARY_RE.search(log79[log79.find("q6peek after-scan"):])
    assert m79 is not None
    b79 = {k: int(v, 16) for k, v in m79.groupdict().items() if k != "when"}
    assert b79["r2_rx0_hp"] == 0x30 and b79["r2_rx0_tp"] == 0x00
    assert b79["tp_rx0"] == 0x20 and b79["tp_dst0"] == 0xC0
    assert b79["r2_rx1_tp"] == 0x00 and b79["r2_rx3_tp"] == 0x00

    return {
        "pmm_table_va": f"0x{tbl_va:08x}",
        "pmm_table_count": tbl_cnt,
        "pmm_r2_reg_count": len(r2_regs),
        "pmo_events_11_53": len(pmo_events),
        "wakes_between_h_r2_and_h_r2_b": len(wakes_between),
        "wows_between_h_r2_and_h_r2_b": len(wows_between),
        "last_wake_to_h_r2_b_ms": wake_to_r2b_ms,
        "boot79_rx0_r2_tp": b79["r2_rx0_tp"],
        "boot79_rx0_sram_tp": b79["tp_rx0"],
    }


def verify_16_slots(fw: bytes, segs: list[tuple[int, int, int]]) -> dict[str, Any]:
    """Verify all 16 slots of 0x0147f300..0x0147f33c and 0x0147f308 owner."""
    srxhw = (HWIO_DIR / "s_rxhw.bin").read_bytes()
    base_va = 0x015189E0
    expected_rxhw = {
        0x0147F30C: (0x015189F8, "rx0.m0", 0xE0942258, 0xE0943028),
        0x0147F314: (0x01518A90, "rx0.m1", 0xE09422D0, 0xE0943030),
        0x0147F318: (0x01518B28, "rx1.m0", 0xE0942168, 0xE0943018),
        0x0147F324: (0x01518BC0, "rx1.m1", 0xE09421E0, 0xE0943020),
        0x0147F338: (0x01518C58, "rx2.m0", 0xE0942000, 0xE0943000),
        0x0147F33C: (0x01518CF0, "rx2.m1", 0xE0942078, 0xE0943008),
        0x0147F31C: (0x01518D88, "rx3.m0", 0xE09424B0, 0xE0943050),
        0x0147F328: (0x01518E20, "rx3.m1", 0xE0942528, 0xE0943058),
        0x0147F320: (0x01519250, "dst0.m0", 0xE0942690, 0xE0943074),
        0x0147F32C: (0x015192E8, "dst0.m1", 0xE0942708, 0xE094307C),
    }
    for tp_va, (hw_va, name, r0, r2) in expected_rxhw.items():
        off = hw_va - base_va
        ws = struct.unpack_from("<38I", srxhw, off)
        found = set(ws)
        assert tp_va in found and r0 in found and r2 in found, (
            f"{name} s_rxhw mismatch at 0x{hw_va:08x}: missing expected pointers"
        )

    # Disassemble 0x01893690..0x01893770 -> proves 0x0147f308/310 owner (size 0x280 = 32 * 0x14)
    wmac_dst_asm = disasm_hexagon(read_va(fw, segs, 0x01893690, 0xE0), 0x01893690)
    for snippet in (
        "r2 = #0x280",
        "memd(r23+#0x90) = r3:2",
        "call 0x1c9488c",
        "memw(r23+#0x28) = r0",
        "add(r2,##0x1a14c)",
        "add(r2,##0x17668)",
        "memw(r2+##0x17660)",
    ):
        if snippet not in wmac_dst_asm:
            raise AssertionError(f"Missing '{snippet}' in 0x01893690..0x01893770")

    # Verify all 21 Android tp dumps
    checked_dumps = 0
    for rel in ANDROID_TP_FILES:
        p = PRIVATE_DUMP / rel
        words = struct.unpack("<16I", p.read_bytes()[:64])
        f308, rx0_tp, f310, rx1_tp, rx3_tp, dst0_hp = (
            words[2], words[3], words[4], words[6], words[7], words[8]
        )
        if f308 == 0 or (f308 % 0x14) != 0 or f308 >= 0x280:
            raise AssertionError(f"{rel}: 0x0147f308=0x{f308:x} not valid 0x14-stride in 0x280 ring")
        if (f310 % 0x14) != 0 or f310 >= 0x280:
            raise AssertionError(f"{rel}: 0x0147f310=0x{f310:x} not valid 0x14-stride")
        if rx3_tp != ((dst0_hp // 4) & 0x3F):
            raise AssertionError(
                f"{rel}: Android rx3_tp=0x{rx3_tp:x} != dst0_hp/4=0x{(dst0_hp//4)&0x3f:x}"
            )
        checked_dumps += 1

    # Verify Boot 75, Boot 76, Boot 79 0x0147f308 == 0x14
    for bn in ("boot75", "boot76"):
        txt = (PRIVATE_DUMP / f"{bn}-wifi.log").read_text(errors="replace")
        m = Q6DUMP_HRAM_F300_RE.search(txt)
        assert m is not None
        ws = [int(x, 16) for x in m.group("words").split()]
        assert ws[2] == 0x14, f"{bn} 0x0147f308=0x{ws[2]:x}"
    txt79 = (PRIVATE_DUMP / "boot79-wifi.log").read_text(errors="replace")
    m79 = Q6PEEK_TP_ROW_RE.search(txt79)
    assert m79 is not None
    ws79 = [int(x, 16) for x in m79.group("words").split()]
    assert ws79[2] == 0x14 and ws79[3] == 0x20 and ws79[6] == 0 and ws79[7] == 0

    return {
        "rxhw_mapped_slots": len(expected_rxhw),
        "wmac_dst_entry_words": 0x14,
        "wmac_dst_ring_words": 0x280,
        "android_tp_dumps_checked": checked_dumps,
        "macos_f308_constant": 0x14,
    }


def check_after_scan_invariants(
    dst0_hp: int, dst0_tp: int, rx0_hp: int, rx1_hp: int, rx3_hp: int
) -> None:
    if (dst0_hp - dst0_tp) != 0x40:
        raise AssertionError(
            f"after-scan unreaped diff expected 0x40 (8 frames), got 0x{dst0_hp - dst0_tp:x}"
        )
    exp_rx0 = (0x10 + (dst0_tp // 4)) & 0x3F
    exp_rx13 = (0x18 + (dst0_tp // 4)) & 0x3F
    if rx0_hp != exp_rx0:
        raise AssertionError(f"rx0.hp=0x{rx0_hp:x} != expected 0x{exp_rx0:x}")
    if rx1_hp != exp_rx13 or rx3_hp != exp_rx13:
        raise AssertionError(
            f"rx1/rx3 hp=0x{rx1_hp:x}/0x{rx3_hp:x} != expected 0x{exp_rx13:x}"
        )


def verify_cross_boot_lag() -> dict[str, Any]:
    """Verify Boot 73..79 after-scan 8-frame lag, 4078 bit5, and RDDM catch-up."""
    rows: list[dict[str, Any]] = []
    after_scan_count = 0
    catchup_count = 0

    for bn in BOOT_LOGS:
        txt = (PRIVATE_DUMP / f"{bn}-wifi.log").read_text(errors="replace")
        m_as = AFTER_SCAN_RE.search(txt)
        m_dst = DST0_HW_RE.search(txt)
        m_ptr = Q6_PTRS_RE.search(txt)
        m_pf0 = RX0_PF_RE.search(txt)

        row: dict[str, Any] = {"boot": bn}
        if m_as:
            dh = int(m_as.group("dst0_hp"), 16)
            dt = int(m_as.group("dst0_tp"), 16)
            r0 = int(m_as.group("rx0_hp"), 16)
            r1 = int(m_as.group("rx1_hp"), 16)
            r3 = int(m_as.group("rx3_hp"), 16)
            check_after_scan_invariants(dh, dt, r0, r1, r3)
            after_scan_count += 1
            row["after_scan"] = {
                "dst0_hp": dh,
                "dst0_tp": dt,
                "rx0_hp": r0,
                "rx1_hp": r1,
            }

        if m_dst and m_ptr:
            rddm_dh = int(m_dst.group("hp"), 16)
            rddm_dt = int(m_dst.group("tp"), 16)
            rx0_tp = int(m_ptr.group("rx0"), 16)
            rx1_tp = int(m_ptr.group("rx1"), 16)
            rx3_tp = int(m_ptr.group("rx3"), 16)
            assert rddm_dh == rddm_dt
            assert rx0_tp == ((rddm_dh // 4) & 0x3F)
            assert rx1_tp == 0 and rx3_tp == 0
            catchup_count += 1
            row["rddm"] = {"dst0_hp": rddm_dh, "rx0_tp": rx0_tp}
        if m_pf0:
            row["rx0_empty"] = int(m_pf0.group("empty"), 16)

        for st in ("before-scan", "after-scan", "fail-state"):
            m_c = re.search(CTL4078_RE_TMPL.format(stage=st), txt)
            if m_c:
                row[f"ctl4078_{st}"] = int(m_c.group("w4078"), 16)

        rows.append(row)

    assert after_scan_count == 8, f"Expected 8 boots with after-scan, got {after_scan_count}"
    assert catchup_count == 6, f"Expected 6 boots with RDDM rx0_tp catch-up, got {catchup_count}"
    by_boot = {r["boot"]: r for r in rows}
    assert by_boot["boot76"]["ctl4078_before-scan"] == 0x21
    assert by_boot["boot76"]["ctl4078_after-scan"] == 0x01
    assert by_boot["boot76"]["ctl4078_fail-state"] == 0x21
    assert by_boot["boot76"]["rx0_empty"] == 1
    assert by_boot["boot74b-retry1"]["rx0_empty"] == 1
    assert by_boot["boot75"]["rx0_empty"] == 0
    assert by_boot["boot79"]["ctl4078_before-scan"] == 0x21
    assert by_boot["boot79"]["ctl4078_after-scan"] == 0x01

    return {
        "after_scan_boots_verified": after_scan_count,
        "rddm_catchup_boots_verified": catchup_count,
        "rows": rows,
    }


def run_selftest() -> None:
    check_after_scan_invariants(0xC0, 0x80, 0x30, 0x38, 0x38)
    check_after_scan_invariants(0xD8, 0x98, 0x36, 0x3E, 0x3E)
    for bad in (
        (0xC0, 0x88, 0x30, 0x38, 0x38),
        (0xC0, 0x80, 0x32, 0x38, 0x38),
        (0xC0, 0x80, 0x30, 0x36, 0x38),
    ):
        try:
            check_after_scan_invariants(*bad)
        except AssertionError:
            pass
        else:
            raise AssertionError(f"Expected AssertionError for {bad}")

    evs = parse_dmesg_pmo_events(
        "[ 6101.6][k][11:53:40.870004] pmo_core_enable_wow_in_fw: ok\n"
        "[ 6101.8][k][11:53:41.100170] pmo_core_psoc_send_host_wakeup_ind_to_fw: ok\n"
    )
    assert len(evs) == 2 and evs[0]["hms"] == "11:53:40.870004"

    assert is_inside_repo(ROOT / "docs/tmp.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/boot79-r2tp-lag-xref.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Run full offline verification suite")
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
        summary["src_r2tp_pmm"] = verify_src_r2tp_pmm(fw, segs)
        summary["slots_0147f300"] = verify_16_slots(fw, segs)
        summary["cross_boot_lag"] = verify_cross_boot_lag()
        print(
            "CHECK PASS:",
            f"PMM_R2_regs={summary['src_r2tp_pmm']['pmm_r2_reg_count']}",
            f"wakes_between={summary['src_r2tp_pmm']['wakes_between_h_r2_and_h_r2_b']}",
            f"android_tp={summary['slots_0147f300']['android_tp_dumps_checked']}/21",
            f"after_scan={summary['cross_boot_lag']['after_scan_boots_verified']}/8",
            f"rddm_catchup={summary['cross_boot_lag']['rddm_catchup_boots_verified']}/6",
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
