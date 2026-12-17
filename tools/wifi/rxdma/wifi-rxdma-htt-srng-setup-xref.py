#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for §57: whal_rxdma_ring_setup (0x0189be7c),
HTT 0x0b/0x0c 1:1 audit, hal_srng_advance_tp (0x01e5582c), and 11-boot
rx0_tp vs rx1/rx3_tp decoupling analysis.

Supports `--selftest`, `--check`, `--dump-dir`, and `--out` (refuses paths
inside the git repository with exit code 2). Zero adb, zero flashing.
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
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
LLVM_NM = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-nm")
LLVM_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def decode_hexagon_call(va: int, word: int) -> int | None:
    """Decode Hexagon PC-relative direct `call #r22:2`; return target VA or None."""
    if (word & 0xFE000001) == 0x5A000000:
        r22 = ((word & 0x01FF0000) >> 3) | ((word & 0x00003FFE) >> 1)
        if r22 & (1 << 21):
            r22 -= 1 << 22
        return (va + (r22 << 2)) & 0xFFFFFFFF
    return None


def parse_elf32_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit little-endian ELF."""
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[dict[str, int]] = []
    for idx in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + idx * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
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


def read_va(fw: bytes, segs: list[dict[str, int]], va: int, size: int) -> bytes:
    """Read bytes from the last matching PT_LOAD segment (selects WLAN SEG[16] over root overlap)."""
    matches = [s for s in segs if s["va"] <= va and va + size <= s["va"] + s["filesz"]]
    if not matches:
        raise KeyError(f"Unmapped VA {va:#x} ({size} B)")
    s = matches[-1]
    off = s["off"] + (va - s["va"])
    return fw[off : off + size]


def wrap_diff_0x40(hp: int, tp: int) -> int:
    """Compute modulo-0x40 word gap (hp - tp) & 0x3f."""
    return (hp - tp) & 0x3F


def expected_rx0_tp(dst0_tp: int) -> int:
    """Compute expected rx0_tp = (dst0_tp // 4) & 0x3f."""
    return (dst0_tp // 4) & 0x3F


def parse_q6dump_words(text: str, tag: str) -> dict[int, int]:
    """Parse `q6dump <tag> @addr: w0 w1 ...` lines into {addr: u32}."""
    pat = re.compile(rf"q6dump {re.escape(tag)} @([0-9a-fA-F]+):\s+((?:[0-9a-fA-F]{{8}}\s*)+)")
    words: dict[int, int] = {}
    for line in text.splitlines():
        m = pat.search(line)
        if not m:
            continue
        base = int(m.group(1), 16)
        for idx, tok in enumerate(m.group(2).split()):
            words[base + idx * 4] = int(tok, 16)
    return words


def verify_amss_rxdma_setup(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify RXDMA ring setup call graph, descriptor formatter, and hal_srng_advance_tp."""
    amss_path = dump_dir / "os4040/firmware/kiwi/amss20.bin"
    fw = amss_path.read_bytes()
    segs = parse_elf32_segments(fw)

    expected_calls = {
        0x0189BCEC: (0x0189BE7C, "rx0_setup -> whal_rxdma_ring_setup"),
        0x0189C734: (0x0189BE7C, "rx3_setup -> whal_rxdma_ring_setup"),
        0x0189CB74: (0x0189BE7C, "rx1_rx3_dst0_setup -> whal_rxdma_ring_setup"),
        0x0189CBC0: (0x0189C6F4, "rx1_rx3_dst0_setup -> rx3_setup"),
        0x0189CBCC: (0x0189CBE4, "rx1_rx3_dst0_setup -> dst0_setup"),
        0x0189C8A4: (0x0189CB50, "wal_rx_ring_setup_msg_handler -> rx1_rx3_dst0_setup"),
        0x0189C904: (0x0189CBE4, "wal_rx_ring_setup_msg_handler -> dst0_setup"),
        0x018B6D70: (0x0189CB50, "wmi_or_init -> rx1_rx3_dst0_setup"),
        0x0191A6BC: (0x0189BC40, "rx0_caller_0191a6bc -> rx0_setup"),
        0x0191AD88: (0x0189BC40, "rx0_rx3_caller_0191ad88 -> rx0_setup"),
        0x0191AD8C: (0x0189C6F4, "rx0_rx3_caller_0191ad8c -> rx3_setup"),
    }
    verified_calls: dict[str, dict[str, str]] = {}
    for pc, (exp_target, label) in expected_calls.items():
        (insn,) = struct.unpack_from("<I", read_va(fw, segs, pc, 4), 0)
        got = decode_hexagon_call(pc, insn)
        assert got == exp_target, f"Call at {pc:#x} ({label}): got {got}, expected {exp_target:#x}"
        verified_calls[f"{pc:#010x}"] = {"target": f"{got:#010x}", "edge": label}

    # Shared descriptor formatter 0x01e54b40 calls from rx0_setup, rx3_setup, and w_c00c00 rx1 refill.
    for pc in (0x0189BDB0, 0x0189C77C):
        (insn,) = struct.unpack_from("<I", read_va(fw, segs, pc, 4), 0)
        assert decode_hexagon_call(pc, insn) == 0x01E54B40, f"{pc:#x} not calling 0x01e54b40"

    wc00 = (dump_dir / "android-q6rom-20261213/w_c00c00.bin").read_bytes()
    (wc00_insn,) = struct.unpack_from("<I", wc00, 0x01C01A34 - 0x01C00C00)
    assert decode_hexagon_call(0x01C01A34, wc00_insn) == 0x01E54B40

    # Descriptor formatter 0x01e54b4c..0x01e54be4 and hal_srng_advance_tp/rewind_tp in w_e54800.bin.
    we54 = (dump_dir / "android-q6rom-20261213/w_e54800.bin").read_bytes()
    we54_base = 0x01E54800
    assert struct.unpack_from("<I", we54, 0x01E558E8 - we54_base)[0] == 0xA1A0D200  # memw(r0+#0x0) = r2.new (*tp_addr)
    assert struct.unpack_from("<I", we54, 0x01E558F8 - we54_base)[0] == 0x4482C308  # if (!p0) memw(r2+#0x4) = r3 (R2_TP)

    # Confirm 0 direct calls to 0x01e55820 or 0x01e5582c across amss20 PF_X and all captured w_*.bin windows.
    adv_callers: list[str] = []
    for s in segs:
        if not (s["flags"] & 1):
            continue
        blob = fw[s["off"] : s["off"] + s["filesz"]]
        for off in range(0, len(blob), 4):
            (w,) = struct.unpack_from("<I", blob, off)
            tgt = decode_hexagon_call(s["va"] + off, w)
            if tgt in (0x01E55820, 0x01E5582C):
                adv_callers.append(f"amss20:{s['va'] + off:#010x}")

    rom_bins = sorted(dump_dir.glob("android-*/w_*.bin"))
    assert len(rom_bins) >= 28, f"Expected >=28 captured w_*.bin windows, found {len(rom_bins)}"
    for rp in rom_bins:
        rbase = int(rp.stem.split("_")[1], 16)
        if rbase < 0x1000000:
            rbase += 0x01000000
        rb = rp.read_bytes()
        for off in range(0, len(rb), 4):
            (w,) = struct.unpack_from("<I", rb, off)
            tgt = decode_hexagon_call(rbase + off, w)
            if tgt in (0x01E55820, 0x01E5582C):
                adv_callers.append(f"{rp.parent.name}/{rp.name}:{rbase + off:#010x}")
    assert not adv_callers, f"Unexpected direct callers to hal_srng_advance_tp: {adv_callers}"

    return {
        "verified_setup_calls": len(verified_calls),
        "descriptor_fmt_callers": ["0x0189bdb0", "0x0189c77c", "0x01c01a34"],
        "advance_tp_tp_addr_store": "0xa1a0d200@0x01e558e8",
        "advance_tp_r2tp_cond_store": "0x4482c308@0x01e558f8",
        "advance_tp_direct_callers": 0,
        "scanned_rom_windows": len(rom_bins),
    }


def verify_htt_cld3_vs_pianowifi(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify qca_cld3_kiwi_v2.ko HTT wire sizes/symbols vs s_rxhw, CTL88, and RDDM rings."""
    ko = dump_dir / "os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko"
    nm_out = subprocess.check_output([str(LLVM_NM), "-n", str(ko)], text=True)
    sym_counts: dict[str, int] = {}
    for line in nm_out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in ("T", "t"):
            sym_counts[parts[2]] = sym_counts.get(parts[2], 0) + 1

    expected_syms = {
        "htt_srng_setup": 1,
        "htt_h2t_rx_ring_cfg": 1,
        "dp_soc_attach_target_wifi3": 1,
        "dp_rxdma_ring_sel_cfg_be": 1,
        "dp_htt_setup_rxdma_err_dst_ring": 1,
        "dp_reo_frag_dst_set": 1,
        "hal_reo_setup_generic_be": 1,
        "dp_mon_htt_srng_setup_1_0": 1,
        "dp_mon_soc_htt_srng_setup_2_0": 1,
        "dp_mon_pdev_htt_srng_setup_2_0": 1,
        "dp_tx_mon_soc_htt_srng_setup_2_0": 1,
        "dp_tx_mon_pdev_htt_srng_setup_2_0": 1,
        "dp_htt_h2t_send_complete": 1,
        "dp_htt_h2t_send_complete_free_netbuf": 2,
    }
    for name, exp_n in expected_syms.items():
        got_n = sym_counts.get(name, 0)
        assert got_n == exp_n, f"Symbol {name} count {got_n} != {exp_n}"
    assert sum(expected_syms.values()) == 15

    obj_srng = subprocess.check_output(
        [str(LLVM_OBJDUMP), "-d", "-r", "--disassemble-symbols=htt_srng_setup", str(ko)], text=True
    )
    assert re.search(r"mov\s+w1,\s+#0x38.*?\n.*?\bskb_put\b", obj_srng, re.DOTALL)
    assert re.search(r"mov\s+w8,\s+#0xb\b(?:[^\n]*\n){1,4}.*?\bstr\s+w8,\s+\[x25\]", obj_srng)

    obj_rxsel = subprocess.check_output(
        [str(LLVM_OBJDUMP), "-d", "-r", "--disassemble-symbols=htt_h2t_rx_ring_cfg", str(ko)], text=True
    )
    assert re.search(r"mov\s+w1,\s+#0x70.*?\n.*?\bskb_put\b", obj_rxsel, re.DOTALL)
    assert re.search(r"mov\s+w8,\s+#0xc\b(?:[^\n]*\n){1,4}.*?\bstr\s+w8,\s+\[x24\]", obj_rxsel)

    hwio = dump_dir / "android-rxdma-hwio-20261213"
    s_rxhw = (hwio / "s_rxhw.bin").read_bytes()
    off0 = s_rxhw.find(struct.pack("<I", 0x01482910)) - 8
    assert off0 >= 0

    boot80_txt = (dump_dir / "boot80-wifi.log").read_text(errors="replace")
    b80_rxhw = parse_q6dump_words(boot80_txt, "rxhw")
    src_static_offs = (0x10, 0x14, 0x18, 0x1C, 0x68, 0x70, 0x74, 0x88, 0x90)
    dst_static_offs = (0x18, 0x1C, 0x20, 0x40, 0x48, 0x4C, 0x60)
    active_slots = (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 14, 15)
    for slot in active_slots:
        offs = src_static_offs if slot <= 9 else dst_static_offs
        for o in offs:
            av = struct.unpack_from("<I", s_rxhw, off0 + slot * 0x98 + o)[0]
            mv = b80_rxhw[0x015189F8 + slot * 0x98 + o]
            assert av == mv, f"s_rxhw slot[{slot}]+{o:#x}: Android {av:#x} != boot80 {mv:#x}"

    # 88-word RXDMA CTL compare (fail-state).
    b80_ctl: dict[int, int] = {}
    for line in boot80_txt.splitlines():
        m = re.search(r"rxdma ctl88 \(fail-state\) @([0-9a-fA-F]+):\s+((?:[0-9a-fA-F]{8}\s*)+)", line)
        if m:
            addr = int(m.group(1), 16)
            for idx, tok in enumerate(m.group(2).split()):
                b80_ctl[addr + idx * 4] = int(tok, 16)

    ctl_diffs: dict[str, dict[str, str]] = {}
    ctl_total = 0
    for fname, base in (
        ("h_ctl4000.bin", 0x944000),
        ("h_ctl4040.bin", 0x944040),
        ("h_ctl5500.bin", 0x945500),
        ("h_ctl6700.bin", 0x946700),
    ):
        blob = (hwio / fname).read_bytes()
        for idx, (av,) in enumerate(struct.iter_unpack("<I", blob)):
            ctl_total += 1
            a = base + idx * 4
            mv = b80_ctl[a]
            if av != mv:
                ctl_diffs[f"{a:#08x}"] = {"android": f"{av:#010x}", "boot80": f"{mv:#010x}"}
    assert ctl_total == 88
    assert ctl_diffs == {"0x944090": {"android": "0x00070a3f", "boot80": "0x00060a3f"}}, ctl_diffs

    # Boot 80 RDDM ring descriptors vs Android s_rx0ring.bin / s_rx13ring.bin.
    hram = parse_q6dump_words(boot80_txt, "hram")
    a_rx0 = (hwio / "s_rx0ring.bin").read_bytes()
    assert len(a_rx0) == 256
    for i in range(32):
        aw0, aw1 = struct.unpack_from("<2I", a_rx0, i * 8)
        mw0, mw1 = hram[0x01482910 + i * 8], hram[0x01482910 + i * 8 + 4]
        assert (aw0, aw1) == (mw0, mw1), f"rx0[{i}]: Android ({aw0:#x},{aw1:#x}) != boot80 ({mw0:#x},{mw1:#x})"

    for rname, base in (("rx1", 0x01484AA8), ("rx3", 0x01484BB0)):
        for i in range(31):
            assert hram[base + i * 8] != 0 and hram[base + i * 8 + 4] != 0, f"{rname}[{i}] unexpectedly zero"
        assert (hram[base + 31 * 8], hram[base + 31 * 8 + 4]) == (0, 0), f"{rname}[31] not empty"

    return {
        "cld3_symbols_verified": 15,
        "htt_srng_setup_bytes": 56,
        "htt_h2t_rx_ring_cfg_bytes": 112,
        "s_rxhw_active_slots_static_diffs": 0,
        "s_rxhw_active_slots_checked": len(active_slots),
        "ctl88_identical_words": ctl_total - len(ctl_diffs),
        "ctl88_diffs": ctl_diffs,
        "boot80_rx0_entries_identical": 32,
        "boot80_rx1_rx3_populated_entries": 31,
    }


def verify_11boot_rx0_vs_rx1_rx3_and_android(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify rx0_tp == (dst0_tp//4)&0x3f and rx1/rx3_tp==0 across 11 boots + Android."""
    boots = [
        "boot73-wifi.log",
        "boot73b-wifi.log",
        "boot74a-wifi.log",
        "boot74b-wifi.log",
        "boot75-wifi.log",
        "boot76-wifi.log",
        "boot77-wifi.log",
        "boot78-wifi.log",
        "boot79-wifi.log",
        "boot79b-wifi.log",
        "boot80-wifi.log",
    ]

    snap_points_checked = 0
    unflushed_points_checked = 0
    rddm_points_checked = 0
    boot_table: dict[str, Any] = {}

    for fn in boots:
        txt = (dump_dir / fn).read_text(errors="replace")
        snaps: dict[str, dict[str, int]] = {}
        q6tp: dict[str, dict[str, int]] = {}
        q6r2: dict[str, list[int]] = {}
        rddm: dict[str, int] | None = None

        for line in txt.splitlines():
            m_snap = re.search(
                r"rxdma snap (\S+): rx1=\(hp=([0-9a-f]+) tp=([0-9a-f]+) st=([0-9a-f]+) misc=([0-9a-f]+)\) "
                r"rx3=\(hp=([0-9a-f]+) tp=([0-9a-f]+)\) rx0=\(hp=([0-9a-f]+) tp=([0-9a-f]+)\) "
                r"dst0=\(hp=([0-9a-f]+) tp=([0-9a-f]+)",
                line,
            )
            if m_snap:
                st = m_snap.group(1)
                snaps[st] = {
                    "rx1_hp": int(m_snap.group(2), 16),
                    "rx1_tp_r2": int(m_snap.group(3), 16),
                    "rx1_st": int(m_snap.group(4), 16),
                    "rx1_misc": int(m_snap.group(5), 16),
                    "rx3_hp": int(m_snap.group(6), 16),
                    "rx3_tp_r2": int(m_snap.group(7), 16),
                    "rx0_hp": int(m_snap.group(8), 16),
                    "rx0_tp_r2": int(m_snap.group(9), 16),
                    "dst0_hp": int(m_snap.group(10), 16),
                    "dst0_tp": int(m_snap.group(11), 16),
                }
                assert snaps[st]["rx0_tp_r2"] == 0 and snaps[st]["rx1_tp_r2"] == 0 and snaps[st]["rx3_tp_r2"] == 0
                snap_points_checked += 1
                continue

            m_tp = re.search(r"q6peek (\S+) tp @0147f300:\s+((?:[0-9a-f]{8}\s*)+)", line)
            if m_tp:
                ws = [int(tok, 16) for tok in m_tp.group(2).split()]
                q6tp[m_tp.group(1)] = {
                    "f308": ws[2],
                    "rx0_tp": ws[3],
                    "rx1_tp": ws[6],
                    "rx3_tp": ws[7],
                }
                continue

            m_r2 = re.search(r"q6peek (\S+) r2 @e0943020:\s+((?:[0-9a-f]{8}\s*)+)", line)
            if m_r2:
                q6r2[m_r2.group(1)] = [int(tok, 16) for tok in m_r2.group(2).split()]
                continue

            if "crash: q6 rxdma ptrs:" in line:
                m_rx1 = re.search(r"rx1_tp\[@0147f318\]=([0-9a-f]+)", line)
                m_dst = re.search(r"dst0_hp\[@0147f320\]=([0-9a-f]+)", line)
                m_rx0 = re.search(r"rx0_tp\[@0147f30c\]=([0-9a-f]+)", line)
                m_rx3 = re.search(r"rx3_tp\[@0147f31c\]=([0-9a-f]+)", line)
                assert m_rx1 and m_dst and m_rx0 and m_rx3
                rddm = {
                    "rx0_tp": int(m_rx0.group(1), 16),
                    "rx1_tp": int(m_rx1.group(1), 16),
                    "rx3_tp": int(m_rx3.group(1), 16),
                    "dst0_hp": int(m_dst.group(1), 16),
                }
                assert rddm["rx1_tp"] == 0 and rddm["rx3_tp"] == 0
                assert rddm["rx0_tp"] == expected_rx0_tp(rddm["dst0_hp"])
                rddm_points_checked += 1

        # Cross-check q6peek tp vs snap dst0_tp where dst0_hp > dst0_tp!
        for stage, tp_vals in q6tp.items():
            assert tp_vals["rx1_tp"] == 0 and tp_vals["rx3_tp"] == 0
            s = snaps[stage]
            assert tp_vals["rx0_tp"] == expected_rx0_tp(s["dst0_tp"]), (
                f"{fn} {stage}: rx0_tp={tp_vals['rx0_tp']:#x} != dst0_tp/4={(s['dst0_tp']//4):#x}"
            )
            if s["dst0_hp"] > s["dst0_tp"]:
                unflushed_points_checked += 1
        for stage, r2_words in q6r2.items():
            # e094302c is word[3] of @e0943020 (rx0_m0 R2_TP)
            assert r2_words[3] == 0, f"{fn} {stage}: expected rx0 R2_TP == 0, got {r2_words[3]:#x}"

        # Boot 73 specific outlier assertion.
        if fn == "boot73-wifi.log":
            assert re.search(
                r"rxdma rx1 hw: r2 hp=00000020 tp=00000000 .*? st=00360008 misc=000080c0", txt
            )
            assert re.search(r"r2000 base=99860000/00200000 st=00201fde misc=00008082", txt)
            assert rddm == {"rx0_tp": 0x08, "rx1_tp": 0, "rx3_tp": 0, "dst0_hp": 0x20}

        boot_table[fn] = {"snaps": snaps, "q6tp": q6tp, "rddm": rddm}

    assert unflushed_points_checked == 4, f"Expected 4 dst0_hp > dst0_tp q6peek points, got {unflushed_points_checked}"
    assert rddm_points_checked == 6, f"Expected 6 RDDM drained points, got {rddm_points_checked}"

    # Verify Android zero-WoW h_r2 invariant and s_tp_b -> h_r2_b wrap delta.
    hwio = dump_dir / "android-rxdma-hwio-20261213"
    h_r2 = struct.unpack("<32I", (hwio / "h_r2.bin").read_bytes()[:128])
    rx0_hp, rx0_tp = h_r2[10], h_r2[11]
    rx1_hp, rx1_tp = h_r2[6], h_r2[7]
    rx3_hp, rx3_tp = h_r2[20], h_r2[21]
    assert wrap_diff_0x40(rx0_hp, rx0_tp) == 0x10
    assert wrap_diff_0x40(rx1_hp, rx1_tp) == 0x18
    assert wrap_diff_0x40(rx3_hp, rx3_tp) == 0x18

    s_tp_b = struct.unpack("<16I", (hwio / "s_tp_b.bin").read_bytes())
    h_r2_b = struct.unpack("<32I", (hwio / "h_r2_b.bin").read_bytes()[:128])
    assert (s_tp_b[3], h_r2_b[11]) == (0x26, 0x34)  # +0x0e = +7 rx0 buffers
    assert (s_tp_b[6], h_r2_b[7]) == (0x30, 0x3C)   # +0x0c = +6 rx1 buffers
    assert (s_tp_b[7], h_r2_b[21]) == (0x08, 0x14)  # +0x0c = +6 rx3 buffers
    assert (s_tp_b[8], h_r2_b[28]) == (0x20, 0x50)  # +0x30 = +6 dst0 frames

    return {
        "boots_verified": len(boots),
        "snap_points_checked": snap_points_checked,
        "unflushed_dst0_q6peek_points": unflushed_points_checked,
        "rddm_points_checked": rddm_points_checked,
        "android_steady_gaps": {"rx0": "0x10", "rx1": "0x18", "rx3": "0x18"},
        "android_tp_b_to_r2_b_deltas": {"rx0_tp": 14, "rx1_tp": 12, "rx3_tp": 12, "dst0_hp": 48},
    }


def run_selftest() -> None:
    """Run pure unit tests for path guard, decoder, and modulo arithmetic."""
    assert is_inside_repo(ROOT / "docs/_illegal.json")
    assert is_inside_repo(pathlib.Path("tools/wifi/rxdma/wifi-rxdma-htt-srng-setup-xref.py"))
    assert not is_inside_repo(pathlib.Path("/tmp/rxdma-htt-srng-setup-closure.json"))

    # Synthetic Hexagon call: pc=0x0189bcec -> target=0x0189be7c (imm words = +0x64 => +0x190).
    assert decode_hexagon_call(0x0189BCEC, 0x5A0040C8) == 0x0189BE7C
    assert decode_hexagon_call(0x0189BCEC, 0x7F00C000) is None

    assert wrap_diff_0x40(0x14, 0x3C) == 0x18
    assert wrap_diff_0x40(0x2E, 0x1E) == 0x10
    assert expected_rx0_tp(0x90) == 0x24
    assert expected_rx0_tp(0xD0) == 0x34


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Pure-offline §57 RXDMA/HTT closure audit.")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests.")
    parser.add_argument("--check", action="store_true", help="Run full offline verification checks.")
    parser.add_argument("--dump-dir", type=pathlib.Path, default=DEFAULT_DUMP, help="Path to muyu-private-dump.")
    parser.add_argument("--out", type=pathlib.Path, help="Optional JSON report path (must be outside repo).")
    args = parser.parse_args(argv)

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write report inside git repo: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        parser.print_help()
        return 1

    if args.selftest:
        run_selftest()
        print("[selftest] PASS")

    report: dict[str, Any] = {
        "generated_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "selftest": bool(args.selftest),
    }

    if args.check:
        dump_dir = args.dump_dir.resolve()
        s1 = verify_amss_rxdma_setup(dump_dir)
        s2 = verify_htt_cld3_vs_pianowifi(dump_dir)
        s3 = verify_11boot_rx0_vs_rx1_rx3_and_android(dump_dir)
        report["checks"] = {
            "amss_rxdma_setup": s1,
            "htt_cld3_vs_pianowifi": s2,
            "boots_11_and_android": s3,
        }
        print(
            "[check] PASS: "
            f"amss_calls={s1['verified_setup_calls']}, "
            f"adv_tp_callers={s1['advance_tp_direct_callers']}, "
            f"cld3_syms={s2['cld3_symbols_verified']}, "
            f"s_rxhw_static_diffs={s2['s_rxhw_active_slots_static_diffs']}, "
            f"ctl88_id={s2['ctl88_identical_words']}/88, "
            f"boots={s3['boots_verified']}, "
            f"unflushed_q6peek={s3['unflushed_dst0_q6peek_points']}, "
            f"rddm={s3['rddm_points_checked']}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
        print(f"[out] wrote {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
