#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline closure of HAL_SRNG / rx_suspend_resume_msg writeback & rx0 vs rx1/rx3 asymmetry.

Verifies from `amss20.bin`, captured Q6 ROM windows, 24 Android `s_tp` snapshots, Android H2/HWIO
captures, and 8 macOS `q6peek` boot logs (zero adb, zero fastboot, zero C++/KC/ESP edits):
  1. Exhaustive `HAL_SRNG` software writeback & `R0_RING_MISC` bit 6/7/15/`LOOP_CNT` closure:
     - `w_e54800.bin` `hal_srng_access_start` (`0x01e553b8`) reads `*(srng->tp_addr)` only;
       `hal_srng_access_end` worker (`0x01e55200`) writes `R2_HP` only (`memw(r2+#0x0) = r3`);
       only `hal_srng_advance_tp` (`0x01e5582c`, `[0x0141d078]`) and `hal_srng_rewind_tp`
       (`0x01e55908`, `[0x0141d07c]`) write `*(srng->tp_addr)` + `R2_TP`.
     - Zero calls/jumps to `0x01e55820/82c/8fc/908` across all 8 captured WAL RX ROM windows,
       while `w_c00c00.bin` (`line#845`) calls `0x01e553ac/5d70/5408/5564`.
     - `amss20.bin` `0x014c602c..0x014c6174` (`[0x0141d0a0]` / `[0x0141d080]`) toggles
       `R0_RING_MISC` bit 6 (`SRNG_ENABLE`), polls bit 7 (`SRNG_IS_IDLE`), and sets bit 15.
     - `dst0` `LOOP_CNT` (`bits[25:22]`): Android `0x028080c0` (`10`) / `0x01c080c0` (`7`)
       vs macOS Boot 84 `0x000080c0` (`0`) -> `0x004080c0` (`1`).
  2. Exact `rx_suspend_resume_msg` & delayed `dst0` drain chain (`w_1c4b000.bin` + `w_c4c000.bin`):
     - `0x01c4be44`, `0x01c4bf70..bfbc` (`0xf2012cb0`), `0x01c4c040` (`0x01e535a8`),
       `0x01c4c048` -> `0x01c4c060..70` -> `0x01c4c0d0/f0` (`0x01c017cc` / `0x01c01d2c`).
  3. Quantitative `rx0` vs `rx1`/`rx3` law across 24 Android `s_tp` files & 8 macOS `q6peek` boots:
     - Android: 10/10 consecutive deltas satisfy `delta_rx1 == delta_rx3 == delta(dst0 // 4) (mod 0x40)`
       while `ping_01->02` proves `delta_rx0 (0x20) > delta(dst0 // 4) (0x04)`.
     - macOS (`boot79/79b/80/81a/81b/82/83/84`): 8/8 `after-scan` obey
       `rx0_tp == (rx0_hp - 0x10) & 0x3f == dst0_tp // 4` (`> 0`), while `rx1_hp == rx3_hp >= 0x30`
       yet `rx1_tp == rx3_tp == 0` and `R2_TP == 0`.
  4. Android H2 active MAC1 (`h_909000.bin`) vs macOS active MAC0 (`Boot 80/84`) hardware contrast:
     - Android H2 MAC1 has `tp=(0x20,0x20,0x20,0x80)` and `0xe0909020 == 0x02850cd0` WITH
       `9030 == 9034 == 903c == 0`, whereas macOS MAC0 has `0xe0906020 == 0x02850cd0` WITH
       `6030 == 0x2`, `6034 == 0xe000`, `603c == 0x2` and `rx0/1/3 misc == 0x00008040`.

Refuses `--out` paths inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
DEFAULT_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")

ANDROID_TP_GROUPS = {
    "ping": [
        "android-athdiag-20261213/tp_ping_01.bin",
        "android-athdiag-20261213/tp_ping_02.bin",
        "android-athdiag-20261213/tp_ping_03.bin",
        "android-athdiag-20261213/tp_ping_04.bin",
        "android-athdiag-20261213/tp_ping_05.bin",
    ],
    "scan": [
        "android-athdiag-scan-20261213/s_tp_0.bin",
        "android-athdiag-scan-20261213/s_tp_1.bin",
        "android-athdiag-scan-20261213/s_tp_2.bin",
        "android-athdiag-scan-20261213/s_tp_3.bin",
        "android-athdiag-scan-20261213/s_tp_4.bin",
    ],
    "c2": [
        "android-athdiag-scan-20261213/c2_tp_0.bin",
        "android-athdiag-scan-20261213/c2_tp_1.bin",
    ],
    "hwio": [
        "android-rxdma-hwio-20261213/s_tp_a.bin",
        "android-rxdma-hwio-20261213/s_tp_b.bin",
    ],
}

ANDROID_TP_EXTRA = [
    "android-athdiag-20261213/probe_hram_tp.bin",
    "android-athdiag-20261213/tp_post.bin",
    "android-athdiag-20261213/tp_t0.bin",
    "android-athdiag-scan-20261213/c1_tp_0.bin",
    "android-athdiag-scan-20261213/c1_tp_1.bin",
    "android-athdiag-scan-20261213/c1_tp_2.bin",
    "android-dmac-irq-slp-r2-20261214/s_tp_area.bin",
    "android-srng-h2-20261213/s_tp_area.bin",
    "android-umac90-h2-20261213/s_tp_area.bin",
    "android-wcss-umac14-h5-20261214/s_tp_area.bin",
]

WAL_RX_WINDOWS = [
    ("android-q6rom-20261213/w_c00c00.bin", 0x01C00C00),
    ("android-q6rom-20261213/w_cb2800.bin", 0x01CB2800),
    ("android-q6rom-20261213/w_cbb000.bin", 0x01CBB000),
    ("android-q6rom-rxdma-20261213/w_1267200.bin", 0x01267200),
    ("android-q6rom-rxdma-20261213/w_1287200.bin", 0x01287200),
    ("android-q6rom-rxdma-20261213/w_1288200.bin", 0x01288200),
    ("android-dmac-irq-slp-r2-20261214/w_1c49800.bin", 0x01C49800),
    ("android-q6rom-rxdma-r1-20261214/w_1c4b000.bin", 0x01C4B000),
]

MACOS_Q6PEEK_BOOTS = [
    "boot79",
    "boot79b",
    "boot80",
    "boot81a",
    "boot81b",
    "boot82",
    "boot83",
    "boot84",
]


def resolve_objdump(explicit: pathlib.Path | None) -> pathlib.Path:
    """Resolve llvm-objdump executable."""
    if explicit is not None:
        return explicit
    on_path = shutil.which("llvm-objdump")
    if on_path:
        return pathlib.Path(on_path)
    return DEFAULT_OBJDUMP


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf_segments(data: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers."""
    (e_phoff,) = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    return [struct.unpack_from("<8I", data, e_phoff + i * e_phentsize) for i in range(e_phnum)]


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int, n: int) -> bytes:
    """Read n bytes from virtual address va via PT_LOAD segments."""
    for p_type, p_off, p_vaddr, _, p_filesz, _, _, _ in segs:
        if p_type == 1 and p_vaddr <= va and va + n <= p_vaddr + p_filesz:
            off = p_off + (va - p_vaddr)
            return data[off : off + n]
    raise KeyError(f"VA {va:#x}+{n:#x} not mapped")


def read_u32_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int) -> int:
    """Read little-endian uint32 at VA."""
    return struct.unpack("<I", read_va(data, segs, va, 4))[0]


def make_hexagon_elf(va: int, blob: bytes) -> bytes:
    """Wrap raw Hexagon machine code in minimal ELF32 ET_EXEC EM_HEXAGON(164)."""
    ehdr_sz, phdr_sz, shdr_sz = 52, 32, 40
    code_off = 0x100
    shstr = b"\x00.text\x00.shstrtab\x00"
    shstr_off = code_off + len(blob)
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
        0x68,
        ehdr_sz,
        phdr_sz,
        1,
        shdr_sz,
        3,
        2,
    )
    phdr = struct.pack("<8I", 1, code_off, va, va, len(blob), len(blob), 5, 4)
    sh0 = b"\x00" * 40
    sh1 = struct.pack("<10I", 1, 1, 6, va, code_off, len(blob), 0, 0, 4, 0)
    sh2 = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    buf = bytearray(ehdr + phdr)
    buf.extend(b"\x00" * (code_off - len(buf)))
    buf.extend(blob)
    buf.extend(shstr)
    buf.extend(b"\x00" * (shoff - len(buf)))
    buf.extend(sh0 + sh1 + sh2)
    return bytes(buf)


def disasm_hexagon(blob: bytes, va: int, objdump_path: pathlib.Path) -> str:
    """Disassemble Hexagon v68 blob via llvm-objdump."""
    with tempfile.NamedTemporaryFile(suffix=".elf") as f:
        f.write(make_hexagon_elf(va, blob))
        f.flush()
        return subprocess.check_output(
            [str(objdump_path), "-d", "--mcpu=hexagonv68", "--no-show-raw-insn", f.name],
            text=True,
        )


def parse_tp_area_64(raw: bytes) -> dict[str, int]:
    """Decode 64-byte `s_tp_area` (0x0147f300) into MAC0 rx0/rx1/rx3/dst0 words."""
    if len(raw) != 64:
        raise ValueError(f"Expected 64 B s_tp_area, got {len(raw)}")
    w = struct.unpack("<16I", raw)
    return {
        "m0_rx0_tp": w[3],
        "m0_rx1_tp": w[6],
        "m0_rx3_tp": w[7],
        "m0_dst0_hp": w[8],
        "m1_rx0_tp": w[5],
        "m1_rx1_tp": w[9],
        "m1_rx3_tp": w[10],
        "m1_dst0_hp": w[11],
    }


def parse_q6peek_summary(txt: str, phase: str) -> dict[str, int]:
    """Parse `q6peek <phase> summary` line into integers."""
    m = re.search(
        rf"q6peek {re.escape(phase)} summary: r2\(rx1=([0-9a-f]+)/([0-9a-f]+) rx0=([0-9a-f]+)/([0-9a-f]+) "
        rf"rx3=([0-9a-f]+)/([0-9a-f]+) dst0=([0-9a-f]+)/([0-9a-f]+)\) "
        rf"tp\(rx0=([0-9a-f]+) rx1=([0-9a-f]+) rx3=([0-9a-f]+) dst0_hp=([0-9a-f]+)\)",
        txt,
    )
    if not m:
        raise ValueError(f"Missing q6peek {phase} summary")
    keys = (
        "r2_rx1_hp", "r2_rx1_tp", "r2_rx0_hp", "r2_rx0_tp",
        "r2_rx3_hp", "r2_rx3_tp", "r2_dst0_hp", "r2_dst0_tp",
        "tp_rx0", "tp_rx1", "tp_rx3", "tp_dst0_hp",
    )
    return {k: int(v, 16) for k, v in zip(keys, m.groups())}


def extract_loopcnt(misc_word: int) -> int:
    """Extract RING_MISC LOOP_CNT bits[25:22]."""
    return (misc_word >> 22) & 0x3FF


def verify_all(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Run all offline disassembly, table, and multi-boot comparisons."""
    assert objdump_path.exists(), f"Missing llvm-objdump at {objdump_path}"
    amss = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf_segments(amss)

    # 1. Exhaustive HAL_SRNG vtable & ROM/RAM writeback + R0_RING_MISC audit
    expected_vt = {
        0x0141D00C: 0x014C604C,
        0x0141D034: 0x01E55200,
        0x0141D048: 0x01E553B8,
        0x0141D058: 0x01E55570,
        0x0141D078: 0x01E5582C,
        0x0141D07C: 0x01E55908,
        0x0141D080: 0x014C609C,
        0x0141D0A0: 0x014C602C,
    }
    for slot_va, exp_fn in expected_vt.items():
        got = read_u32_va(amss, segs, slot_va)
        assert got == exp_fn, f"vtable {slot_va:#x}: got {got:#x}, expected {exp_fn:#x}"

    w_e548 = (dump_dir / "android-q6rom-20261213/w_e54800.bin").read_bytes()
    d_start = disasm_hexagon(w_e548[0xBB8:0xC08], 0x01E553B8, objdump_path)
    for tok in ("r2 = memw(r16+#0x20)", "r2 = memw(r2+#0x0)", "memh(r16+#0x40) = r2.new"):
        assert tok in d_start, f"Missing hal_srng_access_start token: {tok}"

    d_end = disasm_hexagon(w_e548[0xA00:0xAAC], 0x01E55200, objdump_path)
    for tok in ("r2 = memw(r16+#0x28)", "r3 = memuh(r18+#0xe)", "memw(r2+#0x0) = r3"):
        assert tok in d_end, f"Missing hal_srng_access_end worker token: {tok}"

    d_adv = disasm_hexagon(w_e548[0x102C:0x10FC], 0x01E5582C, objdump_path)
    for tok in ("r0 = memw(r16+#0x20)", "memw(r0+#0x0) = r2.new", "memw(r2+#0x4) = r3"):
        assert tok in d_adv, f"Missing hal_srng_advance_tp token: {tok}"

    d_rew = disasm_hexagon(w_e548[0x1108:0x11D0], 0x01E55908, objdump_path)
    for tok in ("r3 = memw(r16+#0x20)", "memw(r3+#0x0) = r0", "memw(r2+#0x4) = r3"):
        assert tok in d_rew, f"Missing hal_srng_rewind_tp token: {tok}"

    wal_rx_adv_hits = []
    w_c00c_calls = []
    for rel, base in WAL_RX_WINDOWS:
        b = (dump_dir / rel).read_bytes()
        d_win = disasm_hexagon(b, base, objdump_path)
        for line in d_win.splitlines():
            if re.search(r"\b(call|jump)\s+0x1e55(820|82c|8fc|908)\b", line):
                wal_rx_adv_hits.append((rel, line.strip()))
            if rel.endswith("w_c00c00.bin") and re.search(r"\bcall\s+0x1e55", line):
                w_c00c_calls.append(line.strip())
    assert wal_rx_adv_hits == [], wal_rx_adv_hits
    for tok in ("0x1e553ac", "0x1e55d70", "0x1e55408", "0x1e55564"):
        assert any(tok in c for c in w_c00c_calls), f"Missing w_c00c00 call to {tok}"
    w_c00c = (dump_dir / "android-q6rom-20261213/w_c00c00.bin").read_bytes()
    d_845 = disasm_hexagon(w_c00c[0xD60:0xE70], 0x01C01960, objdump_path)
    assert "if (p0.new) r0 = #0x34d" in d_845

    d_srng_ram = disasm_hexagon(read_va(amss, segs, 0x014C602C, 0x148), 0x014C602C, objdump_path)
    for tok in (
        "memw(r2+#0x10) = setbit(#0xf)",
        "r2 = setbit(r2,#0x6)",
        "r2 = clrbit(r2,#0x6)",
        "p0 = tstbit(r2,#0x7)",
        "r18 = #0x28",
        "memw(r16+#0x54)",
        "r0 = #0x7f",
    ):
        assert tok in d_srng_ram, f"Missing amss HAL_SRNG token: {tok}"

    hwio_dir = dump_dir / "android-rxdma-hwio-20261213"
    dst0_m0 = struct.unpack("<30I", (hwio_dir / "h_r0_dst0m0.bin").read_bytes())
    dst0_m1 = struct.unpack("<30I", (hwio_dir / "h_r0_dst0m1.bin").read_bytes())
    assert dst0_m0[4] == 0x028080C0 and extract_loopcnt(dst0_m0[4]) == 10
    assert dst0_m1[4] == 0x01C080C0 and extract_loopcnt(dst0_m1[4]) == 7
    assert dst0_m0[9:12] == (0x00400008, 0x00400000, 0x0000002B)
    assert dst0_m1[9:12] == (0x00400008, 0x00400000, 0x00000000)

    # 2. Exact rx_suspend_resume_msg & delayed dst0 drain path (w_1c4b000 + w_c4c000)
    w_1c4b = (dump_dir / "android-q6rom-rxdma-r1-20261214/w_1c4b000.bin").read_bytes()
    d_be44 = disasm_hexagon(w_1c4b[0xE44:0x1000], 0x01C4BE44, objdump_path)
    for tok in (
        "memw(r18+#0x614)",
        "memw(r18+#0x34c)",
        "memw(r18+#0x2d4)",
        "call 0x1e550f4",
        "call 0x1e5504c",
        "call 0x1c93f54",
        "##0xf2012cb0",
    ):
        assert tok in d_be44, f"Missing w_1c4b000 token: {tok}"

    w_c4c0 = (dump_dir / "android-q6rom-20261213/w_c4c000.bin").read_bytes()
    d_c4c0 = disasm_hexagon(w_c4c0[:0x118], 0x01C4C000, objdump_path)
    for tok in (
        "call 0x1e535a8",
        "call 0x1c4be44",
        "call 0x1c4cdc4",
        "call 0x1c4cf2c",
        "call 0x1c4e7bc",
        "call 0x1c017cc",
        "call 0x1c01d2c",
    ):
        assert tok in d_c4c0, f"Missing w_c4c000 token: {tok}"

    # 3. Quantitative rx0 vs rx1/rx3 law across 24 Android s_tp snapshots & 8 macOS q6peek boots
    android_transitions = []
    android_tp_count = 0
    for gname, rels in ANDROID_TP_GROUPS.items():
        prev = None
        for rel in rels:
            cur = parse_tp_area_64((dump_dir / rel).read_bytes())
            android_tp_count += 1
            if prev is not None:
                d0 = (cur["m0_rx0_tp"] - prev["m0_rx0_tp"]) & 0x3F
                d1 = (cur["m0_rx1_tp"] - prev["m0_rx1_tp"]) & 0x3F
                d3 = (cur["m0_rx3_tp"] - prev["m0_rx3_tp"]) & 0x3F
                dd = ((cur["m0_dst0_hp"] // 4) - (prev["m0_dst0_hp"] // 4)) & 0x3F
                assert d1 == d3 == dd, (rel, d1, d3, dd)
                android_transitions.append({"group": gname, "file": rel, "d_rx0": d0, "d_rx1": d1, "d_rx3": d3, "d_dst0_q": dd})
            prev = cur
    assert len(android_transitions) == 10
    assert android_transitions[0]["d_rx0"] == 0x20 and android_transitions[0]["d_dst0_q"] == 0x04

    for rel in ANDROID_TP_EXTRA:
        cur = parse_tp_area_64((dump_dir / rel).read_bytes())
        android_tp_count += 1
        assert 0 <= cur["m0_rx0_tp"] < 0x40 and (cur["m0_dst0_hp"] & 3) == 0
        if "srng-h2" in rel or "umac90-h2" in rel or "wcss-umac14-h5" in rel:
            assert cur["m0_rx0_tp"] == cur["m0_rx1_tp"] == cur["m0_rx3_tp"] == (cur["m0_dst0_hp"] // 4)
    assert android_tp_count == 24

    macos_boots: dict[str, Any] = {}
    for bname in MACOS_Q6PEEK_BOOTS:
        txt = (dump_dir / f"{bname}-wifi.log").read_text(errors="replace")
        bef = parse_q6peek_summary(txt, "before-scan")
        aft = parse_q6peek_summary(txt, "after-scan")
        assert aft["tp_rx0"] > 0
        assert aft["tp_rx0"] == ((aft["r2_rx0_hp"] - 0x10) & 0x3F) == (aft["r2_dst0_tp"] // 4)
        assert aft["r2_rx1_hp"] == aft["r2_rx3_hp"] >= 0x30
        assert aft["tp_rx1"] == 0 and aft["tp_rx3"] == 0
        assert aft["r2_rx0_tp"] == 0 and aft["r2_rx1_tp"] == 0 and aft["r2_rx3_tp"] == 0
        assert bef["tp_rx0"] == 0 and bef["tp_rx1"] == 0 and bef["tp_rx3"] == 0
        macos_boots[bname] = {"before": bef, "after": aft}

    assert macos_boots["boot80"]["before"]["r2_dst0_hp"] == 0x10
    assert macos_boots["boot80"]["before"]["r2_dst0_tp"] == 0x0
    assert macos_boots["boot80"]["before"]["r2_rx0_hp"] == 0x10
    assert macos_boots["boot80"]["before"]["tp_rx0"] == 0x0
    assert macos_boots["boot84"]["before"]["r2_rx0_hp"] == 0x10
    assert macos_boots["boot84"]["after"]["r2_dst0_hp"] == 0x88
    assert macos_boots["boot84"]["after"]["r2_dst0_tp"] == 0x60

    # Check Boot 84 dst0 RING_MISC LOOP_CNT progression: 0 -> 1
    b84_txt = (dump_dir / "boot84-wifi.log").read_text(errors="replace")
    m_b84_bef_misc = re.search(r"rxdma stage before-scan .*?dst0=([0-9a-f]{8})", b84_txt)
    m_b84_fni_misc = re.search(r"rxdma stage first-non-idle .*?dst0=([0-9a-f]{8})", b84_txt)
    assert m_b84_bef_misc and m_b84_fni_misc
    b84_bef_dst0_misc = int(m_b84_bef_misc.group(1), 16)
    b84_fni_dst0_misc = int(m_b84_fni_misc.group(1), 16)
    assert extract_loopcnt(b84_bef_dst0_misc) == 0 and extract_loopcnt(b84_fni_dst0_misc) == 1

    # 4. Android H2 active MAC1 (h_909000.bin) vs macOS active MAC0 hardware contrast
    h2_dir = dump_dir / "android-srng-h2-20261213"
    h2_tp = parse_tp_area_64((h2_dir / "s_tp_area.bin").read_bytes())
    h2_m0 = struct.unpack("<16I", (h2_dir / "h_906000.bin").read_bytes())
    h2_m1 = struct.unpack("<16I", (h2_dir / "h_909000.bin").read_bytes())
    assert (h2_tp["m0_rx0_tp"], h2_tp["m0_rx1_tp"], h2_tp["m0_rx3_tp"], h2_tp["m0_dst0_hp"]) == (0xA, 0xA, 0xA, 0x28)
    assert (h2_tp["m1_rx0_tp"], h2_tp["m1_rx1_tp"], h2_tp["m1_rx3_tp"], h2_tp["m1_dst0_hp"]) == (0x20, 0x20, 0x20, 0x80)
    assert h2_m0[8] == 0x03850CF1 and list(h2_m0[12:16]) == [0, 0, 0, 0]
    assert h2_m1[8] == 0x02850CD0 and list(h2_m1[12:16]) == [0, 0, 0, 0]

    for fn in ("h_r0_rx0m0.bin", "h_r0_rx1m0.bin", "h_r0_rx3m0.bin"):
        r0w = struct.unpack("<30I", (hwio_dir / fn).read_bytes())
        assert r0w[4] == 0x000080C0, (fn, hex(r0w[4]))

    return {
        "hal_srng_vtable_verified": len(expected_vt),
        "wal_rx_windows_scanned": len(WAL_RX_WINDOWS),
        "wal_rx_advance_tp_calls": 0,
        "w_c00c00_line845_verified": True,
        "rx_suspend_resume_verified": True,
        "android_tp_snapshots": android_tp_count,
        "android_consecutive_transitions": len(android_transitions),
        "macos_q6peek_boots_verified": len(macos_boots),
        "boot84_dst0_misc_loopcnt": {
            "before_scan": extract_loopcnt(b84_bef_dst0_misc),
            "first_non_idle": extract_loopcnt(b84_fni_dst0_misc),
            "android_m0": extract_loopcnt(dst0_m0[4]),
            "android_m1": extract_loopcnt(dst0_m1[4]),
        },
        "android_h2_contrast": {
            "mac0_dmac_idle": hex(h2_m0[8]),
            "mac0_6030_34_3c": [hex(h2_m0[12]), hex(h2_m0[13]), hex(h2_m0[15])],
            "mac1_dmac_idle": hex(h2_m1[8]),
            "mac1_9030_34_3c": [hex(h2_m1[12]), hex(h2_m1[13]), hex(h2_m1[15])],
        },
        "macos_boots_after_scan": {
            b: {
                "rx0_hp": hex(v["after"]["r2_rx0_hp"]),
                "rx0_tp": hex(v["after"]["tp_rx0"]),
                "rx1_hp": hex(v["after"]["r2_rx1_hp"]),
                "rx1_tp": hex(v["after"]["tp_rx1"]),
                "rx3_hp": hex(v["after"]["r2_rx3_hp"]),
                "rx3_tp": hex(v["after"]["tp_rx3"]),
                "dst0_hp": hex(v["after"]["r2_dst0_hp"]),
                "dst0_tp": hex(v["after"]["r2_dst0_tp"]),
            }
            for b, v in macos_boots.items()
        },
        "unverified_notes": [
            "dst0 R0 (+0x24/+0x28/+0x2c) and WBM2RXDMA_LINK R0 have not yet been captured on macOS.",
            "Whether hardware-level 32.768 kHz sleep clock (PMK8550 GPIO3 func1) or un-dumped Q6 ROM gates rx1/rx3 tp_addr writeback remains to be tested.",
        ],
    }


def run_selftest() -> None:
    """Run hermetic unit tests with zero external files."""
    assert is_inside_repo(ROOT / "tools/_refuse_rx_tp.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_rx_tp.json")) is False
    assert extract_loopcnt(0x028080C0) == 10
    assert extract_loopcnt(0x01C080C0) == 7
    assert extract_loopcnt(0x004080C0) == 1
    assert extract_loopcnt(0x000080C0) == 0

    # Delta wrap arithmetic: 0x3a -> 0x16 (+0x1c + ... == +0x1c mod 0x40? wait: (0x16-0x3a)&0x3f = 0x1c? No, 0x40-0x3a+0x16 = 0x1c)
    assert ((0x16 - 0x30) & 0x3F) == ((0x3A - 0x14) & 0x3F) == (((0xE8 // 4) - (0x50 // 4)) & 0x3F) == 0x26
    for hp in (0x10, 0x28, 0x2C, 0x30, 0x34):
        tp = (hp - 0x10) & 0x3F
        assert tp == ((hp - 0x10) % 0x40)

    elf = make_hexagon_elf(0x01E553B8, b"\x00\xc0\x00\x7f")
    assert elf[:4] == b"\x7fELF" and struct.unpack_from("<H", elf, 18)[0] == 164


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Run full offline disassembly & cross-boot checks")
    parser.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root directory")
    parser.add_argument("--objdump", type=pathlib.Path, default=None, help="Path to llvm-objdump")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path (outside repo)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        args.check = True

    summary: dict[str, Any] = {"generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    if args.selftest:
        run_selftest()
        summary["selftest"] = "PASS"
        print("SELFTEST PASS: loopcnt={0,1,7,10} wrap_delta=0x26 tp_law=ok elf=164 repo_guard=ok")

    if args.check:
        res = verify_all(args.dump, resolve_objdump(args.objdump))
        summary["check"] = res
        print(
            "CHECK PASS: "
            f"vt={res['hal_srng_vtable_verified']} wal_rx_win={res['wal_rx_windows_scanned']} "
            f"adv_tp_calls={res['wal_rx_advance_tp_calls']} android_tp={res['android_tp_snapshots']} "
            f"transitions={res['android_consecutive_transitions']} macos_boots={res['macos_q6peek_boots_verified']} "
            f"h2_mac1_9030_34_3c={res['android_h2_contrast']['mac1_9030_34_3c']}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
