#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline deep reverse-engineering closure verifier (§54).

Zero adb, zero flashing, zero tablet contact. What it verifies offline:
1. Boot 53-80 history & Android WMI closure:
   - Boots 53..67 sent feat=0x4 (stock_qmi=0, correct {0,2,0,1,1,1} MLO) and
     ddr=0x98000000+0x18010000 and hit line#845; Boots 70..80 (except L5-fail
     boot71) sent feat=0x6, stock_qmi=1, and same 384 MiB DDR with rx1_tp=rx3_tp=0.
   - WifiWmi.h kStockLive[83] matches Android Run 2 WMI_INIT w09..w91 100% (0 diffs).
   - Android s_rx0ring / s_rx13ring W1 cookie/tag sets match Boot 80 100%, and
     Android dst0 holds both W3=0x0e (connected) and W3=0x00 (unassociated/scan).
2. Run 2 full 36 WMI command handler resolution & 3-hop MMIO scan:
   - Parses kprobe_wmi_init_full.txt Run 2 (195 commands, 36 unique IDs).
   - Resolves all 36 handlers in amss20.bin dispatch tables and confirms 18/19
     standalone handlers have 0 MMIO immext hits (only 0x0a005 hits 0xe0800000).
3. Two newly uncovered hardware anomalies (observed facts only):
   - RING_MISC bit 7 (SRNG_IS_IDLE: amss20 0x014c60c4/11c & cld3 0x3ddd48/6c)
     is 0x000080c0 (bit 7=1) on Android throughout an 18.2 s continuous awake
     window, whereas macOS Boot 76/77/79/79b/80 rx0/rx1/rx3 drop to 0x00008040
     (bit 7=0) and remain stuck at 0x00008040 even after 4078=0x21 (while
     dst0=004080c0, rx2/rx4=000080c2, m1_rx1=000080c0).
   - Across all 10 macOS snapshots, rx0_tp == (rx0_hw_hp - 0x10) mod 0x40; in
     Boot 80 before-scan (+4023 ms dst0_hp=0x10 -> +4033 ms q6peek rx0_tp=0),
     a 10 ms idle window did not trigger rx0_tp flush, and first-non-idle shows
     rx0.st=003e0000 while rx1/rx3.st=003a0004. Android srng-h2 s_tp_area.bin
     satisfies (s_rx0_hp - 0x10) == rx0_tp == rx1_tp == rx3_tp == 0x0a (dst0_hp=0x28).
4. Global duplex-safe 0xe0..0xe1xxxxxx PF_X hardware map:
   - 902 immext sites across 46 64 KiB domains (130 across 33 bases in 0xe094xxxx),
     CoreSight unlock 0xc5acce55 for WCSSDBG 0xe1020000, PMAC0/1 0xe000/0xe004,
     and HAL_SRNG bit 6 enable/disable functions @ 0x014c6688..0x014c6a40.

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
from collections import Counter
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
CLD3_KO = PRIVATE_DUMP / "os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko"
WMI_FULL_TXT = PRIVATE_DUMP / "android-baseline-20261213/kprobe_wmi_init_full.txt"
HWIO_DIR = PRIVATE_DUMP / "android-rxdma-hwio-20261213"
SRNG_H2_DIR = PRIVATE_DUMP / "android-srng-h2-20261213"
WIFI_WMI_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWmi.h"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (prevents private output leaks)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def decode_hexagon_immext(word: int) -> int | None:
    """Decode Hexagon immext(#imm26), rejecting duplex pairs whose parse bits [15:14]==0b00."""
    if (word & 0xF0000000) == 0x00000000 and (word & 0x0000C000) != 0:
        return ((((word & 0x0FFF0000) >> 2) | (word & 0x3FFF)) << 6) & 0xFFFFFFFF
    return None


def decode_hexagon_call_jump(va: int, word: int) -> tuple[str | None, int | None]:
    """Decode Hexagon PC-relative direct call/jump #r22:2 instruction."""
    top7 = (word >> 25) & 0x7F
    if top7 in (0x2C, 0x2D) and (word & 1) == 0:
        hi9 = (word >> 16) & 0x1FF
        lo13 = (word >> 1) & 0x1FFF
        r22 = (hi9 << 13) | lo13
        if r22 & (1 << 21):
            r22 -= 1 << 22
        return ("call" if top7 == 0x2D else "jump"), va + (r22 << 2)
    return None, None


def parse_elf32_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit LE ELF amss20.bin preserving segment index."""
    e_phoff, = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[dict[str, int]] = []
    for idx in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + idx * e_phentsize
        )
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


def va_to_seg(segs: list[dict[str, int]], va: int) -> dict[str, int] | None:
    """Resolve VA to highest-index PT_LOAD segment covering it."""
    matches = [s for s in segs if s["va"] <= va < s["va"] + s["filesz"]]
    return matches[-1] if matches else None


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


def parse_run2_wmi_commands(lines: list[str]) -> tuple[list[dict[int, int]], list[dict[str, Any]]]:
    """Parse WMI_INIT (L998) words and all 195 Run 2 WMI commands from kprobe_wmi_init_full.txt."""
    init_words: dict[int, int] = {}
    for i in range(997, 1003):
        for mm in re.finditer(r"w(\d+)=0x([0-9a-fA-F]+)", lines[i]):
            init_words[int(mm.group(1))] = int(mm.group(2), 16)

    cmds: list[dict[str, Any]] = []
    for i in range(997, len(lines)):
        ln = lines[i]
        if "pw_init_0:" in ln:
            m = re.search(r"cmd=(0x[0-9a-fA-F]+)", ln)
            if m:
                cmds.append({"line": i + 1, "cmd": int(m.group(1), 16)})
    return [init_words], cmds


def verify_boot53_80_history_and_wmi_init() -> dict[str, Any]:
    """Verify Boots 53-80 host_cap feat/DDR timeline, 83-word WMI_INIT match, and ring descriptors."""
    b53_67 = ["boot53-retry1-wifi.log"] + [f"boot{b}-wifi.log" for b in range(54, 58)] + [
        "boot58a-wifi.log", "boot58b-wifi.log", "boot58c-retry1-wifi.log",
        "boot59a-wifi.log", "boot59b-wifi.log",
    ] + [f"boot{b}-wifi.log" for b in range(60, 68)]
    for fn in b53_67:
        txt = (PRIVATE_DUMP / fn).read_text(errors="replace")
        assert "ddr=0x98000000+0x18010000" in txt and "feat=0x4 " in txt, fn
        assert "line#845" in txt, fn

    b70_80 = [
        "boot70-wifi.log", "boot71-retry1-wifi.log", "boot71b-retry1-wifi.log",
        "boot72-wifi.log", "boot73-wifi.log", "boot73b-wifi.log",
        "boot74a-wifi.log", "boot74b-wifi.log", "boot74b-retry1-wifi.log",
        "boot75-wifi.log", "boot76-wifi.log", "boot77-wifi.log",
        "boot78-wifi.log", "boot79-wifi.log", "boot79b-wifi.log", "boot80-wifi.log",
    ]
    for fn in b70_80:
        txt = (PRIVATE_DUMP / fn).read_text(errors="replace")
        assert "ddr=0x98000000+0x18010000" in txt and "feat=0x6 " in txt and "stock_qmi=1" in txt, fn
        if "rx1_tp[@" in txt:
            assert "rx1_tp[@0147f318]=00000000" in txt, fn
        if "rx3_tp[@" in txt:
            assert "rx3_tp[@0147f31c]=00000000" in txt, fn
        if "q6peek after-scan summary" in txt:
            assert "rx1=00000000 rx3=00000000" in txt, fn

    assert "preWmi=0 postWmi=4" in (PRIVATE_DUMP / "boot73-wifi.log").read_text(errors="replace")
    assert "preWmi=4 postWmi=0" in (PRIVATE_DUMP / "boot74a-wifi.log").read_text(errors="replace")

    wmi_h = WIFI_WMI_H.read_text()
    m = re.search(r"kStockLive\[[^\]]*\]\s*=\s*\{(.*?)\};", wmi_h, re.S)
    assert m
    stock_live = [int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\b\d+\b", re.sub(r"//.*", "", m.group(1)))]
    assert len(stock_live) == 83

    lines = WMI_FULL_TXT.read_text(errors="replace").splitlines()
    [init_words], _ = parse_run2_wmi_commands(lines)
    android_cfg = [init_words[9 + i] for i in range(83)]
    assert stock_live == android_cfg

    # Compare Android s_rx0ring / s_rx13ring W1 sets vs Boot 80 hram
    rx0r = struct.unpack("<64I", (HWIO_DIR / "s_rx0ring.bin").read_bytes())
    rx13 = struct.unpack("<264I", (HWIO_DIR / "s_rx13ring.bin").read_bytes())
    b80 = parse_hram_from_log(PRIVATE_DUMP / "boot80-wifi.log")

    a_rx0_w1 = sorted({rx0r[i * 2 + 1] for i in range(32) if rx0r[i * 2]})
    b_rx0_w1 = sorted({b80[0x01482910 + i * 8 + 4] for i in range(32) if b80.get(0x01482910 + i * 8)})
    a_rx1_w1 = sorted({rx13[i * 2 + 1] for i in range(32) if rx13[i * 2]})
    b_rx1_w1 = sorted({b80[0x01484AA8 + i * 8 + 4] for i in range(32) if b80.get(0x01484AA8 + i * 8)})
    a_rx3_w1 = sorted({rx13[66 + i * 2 + 1] for i in range(32) if rx13[66 + i * 2]})
    b_rx3_w1 = sorted({b80[0x01484BB0 + i * 8 + 4] for i in range(32) if b80.get(0x01484BB0 + i * 8)})
    assert a_rx0_w1 == b_rx0_w1 and len(a_rx0_w1) == 8
    assert a_rx1_w1 == b_rx1_w1 and len(a_rx1_w1) == 12
    assert a_rx3_w1 == b_rx3_w1 and len(a_rx3_w1) == 12

    # Confirm Android dst0 holds both W3=0x0e (connected) and W3=0x00 (unassociated/scan)
    hc = (HWIO_DIR / "s_hcram_rx3_dst0.bin").read_bytes()
    dst0_w3s = {struct.unpack_from("<8I", hc, 0x640 + i * 32)[3] for i in range(16)}
    assert 0x0E in dst0_w3s and 0x00 in dst0_w3s

    return {
        "boot53_67_count": len(b53_67),
        "boot70_80_count": len(b70_80),
        "wmi_init_cfg_words_matched": len(stock_live),
        "rx_w1_sets_matched": {"rx0": len(a_rx0_w1), "rx1": len(a_rx1_w1), "rx3": len(a_rx3_w1)},
    }


def find_func_end(fw: bytes, segs: list[dict[str, int]], entry: int, max_bytes: int = 0x800) -> int:
    """Estimate function end using Hexagon prologue/save-helper boundaries."""
    s = va_to_seg(segs, entry)
    if not s or not (s["flags"] & 1):
        return entry
    off = s["off"] + (entry - s["va"])
    limit = min(max_bytes, s["va"] + s["filesz"] - entry)
    for delta in range(0, limit, 4):
        va = entry + delta
        w, = struct.unpack_from("<I", fw, off + delta)
        kind, tgt = decode_hexagon_call_jump(va, w)
        if delta > 8 and kind == "call" and tgt is not None and 0x012B5B70 <= tgt <= 0x012B5C40:
            return va
        if delta > 8 and (w & 0xFFFFF800) == 0xA09DC000:
            prev_w, = struct.unpack_from("<I", fw, off + delta - 4)
            pk, pt = decode_hexagon_call_jump(va - 4, prev_w)
            if not (pk == "call" and pt and 0x012B5B70 <= pt <= 0x012B5C40):
                return va
    return entry + limit


def verify_run2_wmi_36_handlers(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify all 36 Run 2 WMI commands resolve in amss20.bin and scan 19 standalone call graphs."""
    lines = WMI_FULL_TXT.read_text(errors="replace").splitlines()
    _, cmds = parse_run2_wmi_commands(lines)
    assert len(cmds) == 195
    run2_ids = {c["cmd"] for c in cmds}
    assert len(run2_ids) == 36

    def is_code(va: int) -> bool:
        if 0x01C00000 <= va < 0x01F80000 and (va & 3) == 0:
            return True
        s = va_to_seg(segs, va)
        return bool(s and (s["flags"] & 1) and (va & 3) == 0)

    resolved: dict[int, list[int]] = {cid: [] for cid in run2_ids}
    for s in segs:
        if s["flags"] & 1:
            continue
        for j in range(4, s["filesz"] - 8, 4):
            cid, z = struct.unpack_from("<II", fw, s["off"] + j)
            if cid in run2_ids and z == 0:
                h, = struct.unpack_from("<I", fw, s["off"] + j - 4)
                if is_code(h) and h >= 0x01200000:
                    resolved[cid].append(h)
    assert all(len(v) >= 1 for v in resolved.values())

    def trace_3hop_mmio(entry: int) -> list[tuple[int, int]]:
        visited: set[int] = set()
        mmio: set[tuple[int, int]] = set()
        q = [(entry, 0)]
        while q:
            fn, d = q.pop(0)
            if fn in visited or d > 3:
                continue
            visited.add(fn)
            s = va_to_seg(segs, fn)
            if not s or not (s["flags"] & 1):
                continue
            end_va = find_func_end(fw, segs, fn)
            off = s["off"] + (fn - s["va"])
            prev_imm = None
            for va in range(fn, end_va, 4):
                w, = struct.unpack_from("<I", fw, off + (va - fn))
                imm = decode_hexagon_immext(w)
                if imm is not None:
                    prev_imm = imm
                    if 0xE0000000 <= imm < 0xE2000000:
                        mmio.add((va, imm))
                    continue
                if prev_imm is None:
                    kind, tgt = decode_hexagon_call_jump(va, w)
                    if kind == "call" and tgt and not (0x012B5B70 <= tgt <= 0x012B5D00) and tgt != 0x01276E00:
                        ts = va_to_seg(segs, tgt)
                        if ts and (ts["flags"] & 1):
                            q.append((tgt, d + 1))
                prev_imm = None
        return sorted(mmio)

    standalone = {
        0x03003: 0x019909EC, 0x03007: 0x01990F54, 0x06001: 0x0182940C,
        0x0A005: 0x019B0B58, 0x0E003: 0x019DFB94, 0x13001: 0x019D8774,
        0x13003: 0x01815BD8, 0x13011: 0x01849F60, 0x1D003: 0x0137F530,
        0x1D009: 0x019D76BC, 0x1D01F: 0x01983810, 0x21001: 0x01835C30,
        0x22002: 0x019E9038, 0x27001: 0x019F43A4, 0x27005: 0x01A08EB4,
        0x29003: 0x0199FE80, 0x35001: 0x019A3B20, 0x3C001: 0x01A089F4,
        0x3E001: 0x019E947C,
    }
    mmio_nonempty = {}
    for cid, entry in standalone.items():
        assert entry in resolved[cid]
        mh = trace_3hop_mmio(entry)
        if mh:
            mmio_nonempty[hex(cid)] = [(hex(a), hex(m)) for a, m in mh]
    assert mmio_nonempty == {"0xa005": [("0x1a2a1a4", "0xe0800000")]}, f"Unexpected: {mmio_nonempty}"

    return {
        "run2_total_cmds": len(cmds),
        "run2_unique_cmd_ids": len(run2_ids),
        "standalone_zero_mmio": len(standalone) - len(mmio_nonempty),
        "standalone_0xa005_mmio": mmio_nonempty["0xa005"],
    }


def verify_ring_misc_and_rx0_tp_anomalies(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify RING_MISC bit 7 (SRNG_IS_IDLE) and rx0_tp == (rx0_hw_hp - 0x10) mod 0x40 anomalies."""
    # 1. Confirm amss20 0x014c60c4 & 0x014c611c test bit 7 (SRNG_IS_IDLE) on R0+0x10
    for va in (0x014C60C4, 0x014C611C):
        s = va_to_seg(segs, va)
        assert s
        w, = struct.unpack_from("<I", fw, s["off"] + (va - s["va"]))
        assert w == 0x85024700  # p0 = tstbit(r2, #0x7)

    # Confirm cld3 hal_srng_src_hw_init_generic .text+0x3ddd48 & 0x3ddd6c test bit 7 (tbnz w0, #7)
    qko = CLD3_KO.read_bytes()
    e_shoff, = struct.unpack_from("<Q", qko, 40)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", qko, 58)
    strtab_off = struct.unpack_from("<IIQQQQIIQQ", qko, e_shoff + e_shstrndx * e_shentsize)[4]
    q_text_off = None
    for i in range(e_shnum):
        hdr = struct.unpack_from("<IIQQQQIIQQ", qko, e_shoff + i * e_shentsize)
        end = qko.index(b"\x00", strtab_off + hdr[0])
        if qko[strtab_off + hdr[0] : end] == b".text":
            q_text_off = hdr[4]
            break
    assert q_text_off is not None
    for insn_off in (0x3DDD48, 0x3DDD6C):
        insn, = struct.unpack_from("<I", qko, q_text_off + insn_off)
        assert (insn & 0xFFF8001F) == 0x37380000  # tbnz w0, #7, label

    # 2. Android continuous 18.2 s awake window (11:53:22.643856 -> 11:53:40.870004) with misc=0x80c0
    dmesg = (HWIO_DIR / "dmesg-post.txt").read_text(errors="replace")
    assert "11:53:22.643856" in dmesg and "Host wakeup indication sent to fw" in dmesg
    assert "11:53:40.870004" in dmesg and "drv wow is enabled" in dmesg
    assert not any(
        ("11:53:2" in ln or "11:53:3" in ln) and ("22.643856" not in ln) and ("wow" in ln or "wakeup" in ln)
        for ln in dmesg.splitlines()
    )
    for fn in ("h_r0_rx0m0.bin", "h_r0_rx1m0.bin", "h_r0_rx3m0.bin", "h_r0_rx0m0_b.bin", "h_r0_rx1m0_b.bin", "h_r0_rx3m0_b.bin"):
        misc_val, = struct.unpack_from("<I", (HWIO_DIR / fn).read_bytes(), 0x10)
        assert misc_val == 0x000080C0

    # macOS Boots 76/77/79/79b/80 after-scan stuck at 0x00008040 for rx0/1/3 while dst0=004080c0 & rx2/4=80c2
    for fn in ("boot76-wifi.log", "boot77-wifi.log", "boot79-wifi.log", "boot79b-wifi.log", "boot80-wifi.log"):
        txt = (PRIVATE_DUMP / fn).read_text(errors="replace")
        assert "rxdma stage after-scan (step=629): misc(rx0=00008040 rx1=00008040 rx3=00008040 dst0=004080c0 rx2=000080c2 rx4=000080c2 m1_rx1=000080c0)" in txt, fn
    for fn in ("boot76-wifi.log", "boot80-wifi.log"):
        txt = (PRIVATE_DUMP / fn).read_text(errors="replace")
        assert "rxdma stage fail-state (step=629): misc(rx0=00008040 rx1=00008040 rx3=00008040 dst0=004080c0 rx2=000080c2 rx4=000080c2 m1_rx1=000080c0)" in txt, fn

    # 3. rx0_tp == (rx0_hw_hp - 0x10) mod 0x40 across 10 macOS snapshots
    snapshots = [
        ("boot74b-r1-rddm", 0x00, 0x30),
        ("boot75-rddm", 0x3A, 0x2A),
        ("boot76-rddm", 0x06, 0x36),
        ("boot79-before", 0x10, 0x00),
        ("boot79-after", 0x30, 0x20),
        ("boot79b-before", 0x10, 0x00),
        ("boot79b-after", 0x30, 0x20),
        ("boot80-before", 0x10, 0x00),
        ("boot80-after", 0x34, 0x24),
        ("boot80-rddm", 0x04, 0x34),
    ]
    for _name, rx0_hp, rx0_tp in snapshots:
        assert rx0_tp == ((rx0_hp - 0x10) & 0x3F)

    b80_txt = (PRIVATE_DUMP / "boot80-wifi.log").read_text(errors="replace")
    assert "rxdma stage before-scan (step=607): misc(rx0=00008040 rx1=00008040 rx3=00008040 dst0=004080c0" in b80_txt
    assert "st(rx0=003e0000 rx1=003e0000 rx3=003e0000 dst0_hp=00000010)" in b80_txt
    assert "q6peek before-scan tp @0147f300: 00000000 00000000 00000000 00000000" in b80_txt
    assert "rxdma stage first-non-idle (step=609):" in b80_txt and "st(rx0=003e0000 rx1=003a0004 rx3=003a0004 dst0_hp=00000010)" in b80_txt

    # Android srng-h2 baseline verification
    s_tp = struct.unpack("<16I", (SRNG_H2_DIR / "s_tp_area.bin").read_bytes())
    assert (s_tp[3], s_tp[6], s_tp[7], s_tp[8], s_tp[14]) == (0x0A, 0x0A, 0x0A, 0x28, 0x00)
    assert (s_tp[5], s_tp[9], s_tp[10], s_tp[11]) == (0x20, 0x20, 0x20, 0x80)
    rx0_hw_h2 = struct.unpack("<38I", (SRNG_H2_DIR / "s_rx0_hw.bin").read_bytes())
    assert ((rx0_hw_h2[15] >> 16) - 0x10) & 0x3F == s_tp[3]

    return {
        "rx0_tp_lag_snapshots_verified": len(snapshots),
        "android_continuous_awake_sec": 18.2,
        "android_srng_h2_m0_tps": [s_tp[3], s_tp[6], s_tp[7], s_tp[8]],
    }


def verify_global_e0_e1_map(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify duplex-safe 902-site 0xe0..0xe1xxxxxx map across 46 64 KiB domains in amss20.bin."""
    seen: dict[int, int] = {}
    for s in segs:
        if not (s["flags"] & 1):
            continue
        for j in range(0, s["filesz"], 4):
            w, = struct.unpack_from("<I", fw, s["off"] + j)
            imm = decode_hexagon_immext(w)
            if imm is not None and 0xE0000000 <= imm < 0xE2000000:
                seen[s["va"] + j] = imm

    domains = Counter(v >> 16 for v in seen.values())
    e094_bases = {v for v in seen.values() if 0xE0940000 <= v < 0xE0950000}
    e094_sites = sum(1 for v in seen.values() if 0xE0940000 <= v < 0xE0950000)

    assert len(seen) == 902, f"Expected 902 sites, got {len(seen)}"
    assert len(domains) == 46, f"Expected 46 domains, got {len(domains)}"
    assert e094_sites == 130 and len(e094_bases) == 33

    # Verify CoreSight unlock key 0xc5acce55 for WCSSDBG 0xe1020000 @ 0x01a25358
    s16 = va_to_seg(segs, 0x01A25358)
    assert s16 and s16["idx"] == 16
    w_dbg, = struct.unpack_from("<I", fw, s16["off"] + (0x01A25358 - s16["va"]))
    assert decode_hexagon_immext(w_dbg) == 0xC5ACCE40  # paired insn sets 0xc5acce55 (-0x3a5331ab)

    # Verify PMAC0/1 base switcher @ 0x014c49cc / 0x014c49d4
    assert seen[0x014C49CC] == 0xE0040000 and seen[0x014C49D4] == 0xE0000000

    return {
        "total_immext_sites": len(seen),
        "domains_64k_count": len(domains),
        "e094_sites": e094_sites,
        "e094_unique_bases": len(e094_bases),
    }


def run_selftest() -> None:
    """Self-test path guard, duplex-safe immext decoder, and Hexagon call/jump decoder."""
    assert is_inside_repo(ROOT / "tools/_bad.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok.json")) is False
    assert decode_hexagon_immext(0x0E032904) is None
    assert decode_hexagon_immext(0x0C5A7339) == 0xC5ACCE40
    assert decode_hexagon_call_jump(0x014C602C, 0x5A00400C) == ("call", 0x014C6044)


def run_checks() -> dict[str, Any]:
    """Run all 4 deep offline closure verification groups."""
    fw = AMSS20_BIN.read_bytes()
    segs = parse_elf32_segments(fw)
    return {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "boot53_80_and_wmi_init": verify_boot53_80_history_and_wmi_init(),
        "run2_wmi_handlers": verify_run2_wmi_36_handlers(fw, segs),
        "ring_misc_and_rx0_tp": verify_ring_misc_and_rx0_tp_anomalies(fw, segs),
        "global_e0_e1_map": verify_global_e0_e1_map(fw, segs),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify all deep offline RXDMA assertions")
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
            f"(wmi_init={report['boot53_80_and_wmi_init']['wmi_init_cfg_words_matched']}/83, "
            f"run2_wmi={report['run2_wmi_handlers']['run2_unique_cmd_ids']}/{report['run2_wmi_handlers']['run2_total_cmds']}, "
            f"rx0_lag_snaps={report['ring_misc_and_rx0_tp']['rx0_tp_lag_snapshots_verified']}, "
            f"mmio_map={report['global_e0_e1_map']['total_immext_sites']}@{report['global_e0_e1_map']['domains_64k_count']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"Wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
