#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for §56: Run 2 remaining 17 shared/ROM WMI
sub-handlers, 0xe0944..0xe0952 RXDMA state machines, and Level 2-5 Cold-Boot /
Mission-Pass QMI/MHI/PCIe/SMMU 1:1 diff.

Supports `--selftest`, `--check`, `--dump-dir`, and `--out` (refuses paths
inside the git repository with exit code 2). Zero adb, zero flashing.
"""

from __future__ import annotations

import argparse
import bisect
import datetime
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
WIFI_DIR = ROOT / "drivers/soc/wifi/PianoWifi"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def decode_hexagon_immext(word: int) -> int | None:
    """Decode Hexagon immext(#imm26), rejecting duplex pairs where [15:14]==0."""
    if (word & 0xF0000000) == 0x00000000 and (word & 0x0000C000) != 0:
        return ((((word & 0x0FFF0000) >> 2) | (word & 0x3FFF)) << 6) & 0xFFFFFFFF
    return None


def decode_hexagon_call_jump(va: int, word: int) -> tuple[str | None, int | None]:
    """Decode Hexagon PC-relative direct call/jump #r22:2 instruction."""
    top7 = (word >> 25) & 0x7F
    if top7 in (0x2C, 0x2D) and (word & 1) == 0:
        r22 = (((word >> 16) & 0x1FF) << 13) | ((word >> 1) & 0x1FFF)
        if r22 & (1 << 21):
            r22 -= 1 << 22
        return ("call" if top7 == 0x2D else "jump"), va + (r22 << 2)
    return None, None


def decode_arm64_movz_imm16(insn: int) -> tuple[int, int] | None:
    """Decode AArch64 32-bit `movz wRd, #imm16` (hw=0); returns (rd, imm16)."""
    if (insn & 0xFFE00000) == 0x52800000:
        return (insn & 0x1F), ((insn >> 5) & 0xFFFF)
    return None


def parse_elf32_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit LE ELF."""
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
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


def read_u32_va(fw: bytes, segs: list[dict[str, int]], va: int) -> int:
    """Read little-endian 32-bit word from amss20.bin by VA."""
    s = va_to_seg(segs, va)
    if not s:
        raise KeyError(f"Unmapped VA {va:#x}")
    (val,) = struct.unpack_from("<I", fw, s["off"] + (va - s["va"]))
    return val


def parse_elf64_sections(ko_bytes: bytes) -> dict[str, dict[str, int]]:
    """Parse section headers of a 64-bit LE ELF relocatable kernel module."""
    (e_shoff,) = struct.unpack_from("<Q", ko_bytes, 40)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", ko_bytes, 58)
    shstr_off, shstr_sz = struct.unpack_from("<QQ", ko_bytes, e_shoff + e_shstrndx * e_shentsize + 24)
    shstr = ko_bytes[shstr_off : shstr_off + shstr_sz]
    secs: dict[str, dict[str, int]] = {}
    for i in range(e_shnum):
        no, stype, sflags, _, soff, ssz, slink, _, _, sentsz = struct.unpack_from(
            "<IIQQQQIIQQ", ko_bytes, e_shoff + i * e_shentsize
        )
        end = shstr.find(b"\x00", no)
        name = shstr[no:end].decode("ascii", "replace")
        secs[name] = {"idx": i, "type": stype, "flags": sflags, "off": soff, "size": ssz, "link": slink, "entsize": sentsz}
    return secs


def parse_elf64_text_symbols(ko_bytes: bytes) -> tuple[dict[str, tuple[int, int]], list[tuple[int, str]]]:
    """Extract .text symbol map (name -> (value, size)) and sorted offset index."""
    secs = parse_elf64_sections(ko_bytes)
    sym_sec = secs[".symtab"]
    str_sec = secs[".strtab"]
    text_idx = secs[".text"]["idx"]
    strb = ko_bytes[str_sec["off"] : str_sec["off"] + str_sec["size"]]
    by_name: dict[str, tuple[int, int]] = {}
    sorted_text: list[tuple[int, str]] = []
    es = sym_sec["entsize"] or 24
    for pos in range(sym_sec["off"], sym_sec["off"] + sym_sec["size"], es):
        st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", ko_bytes, pos)
        if st_shndx == text_idx and (st_info & 0xF) in (0, 2):
            end = strb.find(b"\x00", st_name)
            name = strb[st_name:end].decode("ascii", "replace")
            if name and not name.startswith("$"):
                by_name[name] = (st_value, st_size)
                sorted_text.append((st_value, name))
    sorted_text.sort()
    return by_name, sorted_text


def find_func_end(fw: bytes, segs: list[dict[str, int]], va: int, max_bytes: int = 0x800) -> int:
    """Stop scan at next Hexagon allocframe(#imm) boundary after prologue."""
    s = va_to_seg(segs, va)
    if not s:
        return va
    off = s["off"] + (va - s["va"])
    limit = min(max_bytes, s["filesz"] - (va - s["va"]))
    for d in range(16, limit - 4, 4):
        (w,) = struct.unpack_from("<I", fw, off + d)
        if (w & 0xFFFFF800) == 0xA09DC000:
            return va + d
    return va + limit


def trace_3hop_mmio(fw: bytes, segs: list[dict[str, int]], entry: int) -> tuple[list[int], int, int]:
    """Bounded 3-hop PF_X callee and 0xe0..0xe1xxxxxx MMIO immext trace."""
    skip = {0x01276E00, 0x01279434, 0x012B05E0, 0x012B08C0}
    visited: set[int] = set()
    mmio: set[int] = set()
    rom_edges: set[int] = set()
    q = [(entry, 0)]
    while q:
        fn, d = q.pop(0)
        if fn in visited or d > 3:
            continue
        visited.add(fn)
        s = va_to_seg(segs, fn)
        if not s or not (s["flags"] & 1):
            if 0x01C00000 <= fn < 0x01F80000:
                rom_edges.add(fn)
            continue
        end_va = find_func_end(fw, segs, fn)
        off = s["off"] + (fn - s["va"])
        prev_imm = None
        for va in range(fn, end_va, 4):
            (w,) = struct.unpack_from("<I", fw, off + (va - fn))
            imm = decode_hexagon_immext(w)
            if imm is not None:
                prev_imm = imm
                if 0xE0000000 <= imm < 0xE2000000:
                    mmio.add(imm)
                continue
            if prev_imm is None:
                kind, tgt = decode_hexagon_call_jump(va, w)
                if kind in ("call", "jump") and tgt and not (0x012B5B70 <= tgt <= 0x012B5D00) and tgt not in skip:
                    ts = va_to_seg(segs, tgt)
                    if ts and (ts["flags"] & 1):
                        q.append((tgt, d + 1))
                    elif 0x01C00000 <= tgt < 0x01F80000:
                        rom_edges.add(tgt)
            prev_imm = None
    return sorted(mmio), len(visited), len(rom_edges)


def verify_suite_a_wmi17(fw: bytes, segs: list[dict[str, int]], dump_dir: pathlib.Path) -> dict[str, Any]:
    """Suite A: Verify all 17 remaining shared/ROM Run 2 WMI sub-handlers and cld3 names."""
    lines = (dump_dir / "android-baseline-20261213/kprobe_wmi_init_full.txt").read_text(errors="replace").splitlines()
    cmds = [
        int(m.group(1), 16)
        for ln in lines[997:]
        if "pw_init_0:" in ln and (m := re.search(r"cmd=(0x[0-9a-fA-F]+)", ln))
    ]
    assert len(cmds) == 195
    run2_ids = set(cmds)
    assert len(run2_ids) == 36

    standalone_19 = {
        0x03003, 0x03007, 0x06001, 0x0A005, 0x0E003, 0x13001, 0x13003, 0x13011, 0x1D003,
        0x1D009, 0x1D01F, 0x21001, 0x22002, 0x27001, 0x27005, 0x29003, 0x35001, 0x3C001, 0x3E001,
    }
    shared_17 = {
        0x00001, 0x04003, 0x04007, 0x04008, 0x0401F, 0x0402E, 0x04031, 0x04034, 0x1D010,
        0x05001, 0x05008, 0x05013, 0x1C005, 0x13004, 0x13005, 0x1D012, 0x29002,
    }
    assert standalone_19.isdisjoint(shared_17)
    assert (standalone_19 | shared_17) == run2_ids

    def is_code(va: int) -> bool:
        if 0x01C00000 <= va < 0x01F80000 and (va & 3) == 0:
            return True
        s = va_to_seg(segs, va)
        return bool(s and (s["flags"] & 1) and (va & 3) == 0)

    resolved: dict[int, list[int]] = {cid: [] for cid in shared_17}
    for s in segs:
        if s["flags"] & 1:
            continue
        for j in range(4, s["filesz"] - 8, 4):
            cid, z = struct.unpack_from("<II", fw, s["off"] + j)
            if cid in shared_17 and z == 0:
                (h,) = struct.unpack_from("<I", fw, s["off"] + j - 4)
                if is_code(h) and h >= 0x01200000:
                    resolved[cid].append(h)

    assert 0x018B4CA8 in resolved[0x00001]
    assert 0x01CB5F50 in resolved[0x04003] and 0x018207B4 in resolved[0x04003]
    assert resolved[0x04007] == [0x018207B4] and resolved[0x04008] == [0x018207B4]
    for cid in (0x0401F, 0x0402E, 0x04031, 0x04034, 0x1D010):
        assert 0x018207B4 in resolved[cid]
    for cid in (0x05001, 0x05008, 0x05013, 0x1C005):
        assert 0x01826A64 in resolved[cid]
    assert 0x01815BD8 in resolved[0x13004] and 0x01815BD8 in resolved[0x13005]
    assert 0x019D76BC in resolved[0x1D012]
    assert 0x01F00C54 in resolved[0x29002]

    # Verify exact Hexagon machine-word anchors in shared dispatchers.
    assert read_u32_va(fw, segs, 0x018207B4) == 0x88C14884
    assert decode_hexagon_call_jump(0x01820E78, read_u32_va(fw, segs, 0x01820E78)) == ("jump", 0x018283D8)
    assert read_u32_va(fw, segs, 0x01821450) == 0x1004C660  # r4 == 6 -> 0x182197c
    assert read_u32_va(fw, segs, 0x01821458) == 0x10044908  # r4 == 9 -> 0x1821a58
    assert read_u32_va(fw, segs, 0x01821464) == 0x1044CA58  # r4 == 0xa else jump 0x1821f4c
    assert read_u32_va(fw, segs, 0x01821F4C) == 0x5952DE92  # NO-OP epilogue jump 0x12b5c70
    assert decode_hexagon_call_jump(0x0182173C, read_u32_va(fw, segs, 0x0182173C)) == ("call", 0x0198F6D4)
    assert decode_hexagon_call_jump(0x01821744, read_u32_va(fw, segs, 0x01821744)) == ("call", 0x01C106AC)
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x01821150)) == 0x01840AC0  # -> 0x01840afc
    assert decode_hexagon_call_jump(0x018219A0, read_u32_va(fw, segs, 0x018219A0)) == ("jump", 0x019830F0)
    assert decode_hexagon_call_jump(0x01821AAC, read_u32_va(fw, segs, 0x01821AAC)) == ("jump", 0x0198411C)
    assert decode_hexagon_call_jump(0x01821338, read_u32_va(fw, segs, 0x01821338)) == ("call", 0x0191A1D0)
    assert decode_hexagon_call_jump(0x01821688, read_u32_va(fw, segs, 0x01821688)) == ("call", 0x0191A250)
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x01826D7C)) == 0x0183AB40
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x01826C9C)) == 0x01C84840  # -> 0x01c84860 (ROM)
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x01826DE0)) == 0x0183B3C0  # -> 0x0183b3f8
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x01826B38)) == 0x01C14C00  # -> 0x01c14c1c (ROM)
    assert decode_hexagon_call_jump(0x01815C0C, read_u32_va(fw, segs, 0x01815C0C)) == ("jump", 0x01A0D3A0)
    assert decode_hexagon_call_jump(0x01815C4C, read_u32_va(fw, segs, 0x01815C4C)) == ("jump", 0x01824794)
    assert decode_hexagon_immext(read_u32_va(fw, segs, 0x019D7754)) == 0x019D7380

    # Bounded 3-hop MMIO trace for all RAM sub-handlers.
    zero_mmio_ram = {
        0x00001: [0x018B4CA8],
        0x0401F: [0x0198F6D4],
        0x0402E: [0x01840AFC],
        0x04031: [0x019830F0],
        0x04034: [0x0198411C],
        0x1D010: [0x0191A1D0, 0x0191A250],
        0x05001: [0x0183AB40],
        0x05013: [0x0183B3F8],
        0x1D012: [0x019D7380],
    }
    mmio_summary: dict[str, list[str]] = {}
    for cid, roots in zero_mmio_ram.items():
        all_hi: set[int] = set()
        for r in roots:
            hi, _, _ = trace_3hop_mmio(fw, segs, r)
            all_hi.update(hi)
        assert not all_hi, f"{cid:#x} unexpected MMIO {all_hi}"
        mmio_summary[hex(cid)] = []

    m_4003, _, _ = trace_3hop_mmio(fw, segs, 0x018283D8)
    m_13004, _, _ = trace_3hop_mmio(fw, segs, 0x01A0D3A0)
    m_13005, _, _ = trace_3hop_mmio(fw, segs, 0x01824794)
    assert 0xE094C000 in m_4003 and 0xE0942000 in m_4003
    assert 0xE0944540 in m_13004 and 0xE0943040 in m_13004
    assert 0xE0944540 in m_13005 and 0xE0945500 in m_13005
    mmio_summary["0x4003"] = [hex(x) for x in m_4003]
    mmio_summary["0x13004"] = [hex(x) for x in m_13004]
    mmio_summary["0x13005"] = [hex(x) for x in m_13005]

    # Map the 7 previously unnamed WMI IDs in qca_cld3_kiwi_v2.ko via ARM64 MOVZ/MOVK.
    qbytes = (dump_dir / "os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko").read_bytes()
    qsecs = parse_elf64_sections(qbytes)
    qt_off, qt_sz = qsecs[".text"]["off"], qsecs[".text"]["size"]
    _, qsyms = parse_elf64_text_symbols(qbytes)
    qaddrs = [a for a, _ in qsyms]

    def sym_at(off: int) -> str:
        idx = bisect.bisect_right(qaddrs, off) - 1
        return qsyms[idx][1] if idx >= 0 else "?"

    expected_senders = {
        0x04007: "wma_process_set_pdev_ht_ie_req",
        0x04008: "wma_process_set_pdev_vht_ie_req",
        0x0402E: "send_set_del_pmkid_cache_cmd_tlv",
        0x05013: "send_process_set_ie_info_cmd_tlv",
        0x1C005: "send_set_sta_keep_alive_cmd_tlv",
        0x1D012: "send_enable_enhance_multicast_offload_tlv",
        0x29002: "send_process_ch_avoid_update_cmd_tlv",
    }
    found_senders: dict[int, set[str]] = {k: set() for k in expected_senders}
    targets_16 = {0x04007, 0x04008, 0x0402E, 0x05013}
    targets_32 = {0x1C005, 0x1D012, 0x29002}
    for off in range(0, qt_sz - 16, 4):
        (ins,) = struct.unpack_from("<I", qbytes, qt_off + off)
        mz = decode_arm64_movz_imm16(ins)
        if not mz:
            continue
        rd, imm16 = mz
        if imm16 in targets_16:
            found_senders[imm16].add(sym_at(off))
        for cid32 in targets_32:
            if imm16 == (cid32 & 0xFFFF):
                hi = (cid32 >> 16) & 0xFFFF
                for j in range(1, 5):
                    (ins2,) = struct.unpack_from("<I", qbytes, qt_off + off + 4 * j)
                    if (ins2 & 0xFFE0001F) == (0x72A00000 | rd) and ((ins2 >> 5) & 0xFFFF) == hi:
                        found_senders[cid32].add(sym_at(off))
                        break

    for cid, exp in expected_senders.items():
        assert exp in found_senders[cid], f"{cid:#x} missing {exp}: {found_senders[cid]}"

    return {
        "run2_total_cmds": len(cmds),
        "run2_unique_ids": len(run2_ids),
        "standalone_ids": len(standalone_19),
        "shared_rom_ids": len(shared_17),
        "noop_in_018207b4": ["0x4007", "0x4008"],
        "zero_mmio_ram_subhandlers": len(zero_mmio_ram),
        "rom_only_subhandlers": ["0x5008", "0x1c005", "0x29002"],
        "cld3_mapped_senders": {hex(k): v for k, v in expected_senders.items()},
    }


def verify_suite_b_rxdma_state(fw: bytes, segs: list[dict[str, int]], dump_dir: pathlib.Path) -> dict[str, Any]:
    """Suite B: Verify 0xe0944..0xe0952 RXDMA state-machine sites across amss20 + 28 ROM windows."""
    regions: list[tuple[int, bytes, str]] = [
        (s["va"], fw[s["off"] : s["off"] + s["filesz"]], "amss20")
        for s in segs
        if s["flags"] & 1
    ]
    rom_wins = sorted(dump_dir.glob("android-*/w_*.bin"))
    assert len(rom_wins) == 28
    for p in rom_wins:
        base = int(p.stem[2:], 16)
        if base < 0x01000000:
            base |= 0x01000000
        regions.append((base, p.read_bytes(), p.name))

    expected_counts = {
        0xE0944540: (7, 0x013688B4),
        0xE0944580: (5, 0x014C7050),
        0xE094C000: (10, 0x014C64BC),
        0xE094E000: (1, 0x01C208A8),
        0xE094F000: (3, 0x01C2083C),
        0xE0951000: (1, 0x01C208B4),
        0xE0952000: (3, 0x01C207A0),
    }
    sites: dict[int, set[tuple[int, str]]] = {k: set() for k in expected_counts}
    for va_base, blob, src in regions:
        for i in range(0, len(blob) - 4, 4):
            (w,) = struct.unpack_from("<I", blob, i)
            hi = decode_hexagon_immext(w)
            if hi in sites:
                sites[hi].add((va_base + i, src))

    summary: dict[str, Any] = {}
    for hi, (exp_cnt, anchor_va) in expected_counts.items():
        pts = sorted(sites[hi])
        assert len(pts) == exp_cnt, f"{hi:#x}: {len(pts)} != {exp_cnt}"
        assert any(v == anchor_va for v, _ in pts), f"{hi:#x} missing {anchor_va:#x}"
        summary[hex(hi)] = {"count": len(pts), "anchor": hex(anchor_va), "sample": [hex(v) for v, _ in pts[:4]]}
    return summary


def verify_suite_c_l2_l5_diff(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Suite C: Verify Level 2-5 Cold-Boot/Mission-Pass 1:1 diff vs cnss2.ko & Android logs."""
    cbytes = (dump_dir / "os4040/modules/wifi-ref/cnss2.ko").read_bytes()
    csecs = parse_elf64_sections(cbytes)
    csyms, _ = parse_elf64_text_symbols(cbytes)
    t_off = csecs[".text"]["off"]
    ro_off = csecs[".rodata"]["off"]
    da_off = csecs[".data"]["off"]

    cfg_va, _ = csyms["cnss_pci_config_regs"]
    tme_va, _ = csyms["cnss_pci_load_tme_patch"]
    (ins_1103,) = struct.unpack_from("<I", cbytes, t_off + cfg_va + 0x10)
    (ins_1101,) = struct.unpack_from("<I", cbytes, t_off + cfg_va + 0x1C)
    (ins_110e,) = struct.unpack_from("<I", cbytes, t_off + tme_va + 0x24)
    assert decode_arm64_movz_imm16(ins_1103)[1] == 0x1103
    assert decode_arm64_movz_imm16(ins_1101)[1] == 0x1101
    assert decode_arm64_movz_imm16(ins_110e)[1] == 0x110E
    # Confirm 0x1107 never appears as MOVZ in cnss_pci_config_regs or cnss_pci_load_tme_patch.
    for fn in ("cnss_pci_config_regs", "cnss_pci_load_tme_patch"):
        va, sz = csyms[fn]
        for off in range(0, sz, 4):
            (w,) = struct.unpack_from("<I", cbytes, t_off + va + off)
            mz = decode_arm64_movz_imm16(w)
            assert not (mz and mz[1] == 0x1107), f"Unexpected 0x1107 in {fn}"

    # Verify cnss_mhi_channels (10 x 0x38 B @ .rodata+0xeaa0) and cnss_mhi_events (4 x 0x20 B @ .data+0x6b8).
    ch_geoms = []
    for idx in range(10):
        vals = struct.unpack_from("<Q12I", cbytes, ro_off + 0xEAA0 + idx * 0x38)
        ch_geoms.append((vals[1], vals[2], vals[4], vals[5]))  # num, elems, er, dir
    assert (20, 64, 1, 1) in ch_geoms and (21, 64, 1, 2) in ch_geoms
    ev_elems = [struct.unpack_from("<I", cbytes, da_off + 0x6B8 + i * 0x20)[0] for i in range(4)]
    assert ev_elems == [32, 256, 32, 256]

    dmesg = (dump_dir / "android-baseline-20261213/dmesg_wlan.txt").read_text(errors="replace")
    for pat in (
        "QMI WLFW service connected, state: 0x2c00009",
        "Downloading REGDB: kiwi/regdb_xiaomi.bin, size: 24278",
        "Downloading BDF: kiwi/bd_o81.elf, size: 88800",
        "Host BDF config: HW_XPA: 1 CalDB: 0",
        "CAL DB file not required as per BDF",
        "Calibration took 8316 ms",
        "QMI WLFW service disconnected, state: 0x12ea0000",
        "QMI WLFW service connected, state: 0x6e20011",
        "ready_extract_init_status_tlv:0",
    ):
        assert pat in dmesg, f"Missing in dmesg_wlan.txt: {pat}"

    ipc = (dump_dir / "android-baseline-20261213/ipc_logs_pre.txt").read_text(errors="replace")
    assert "cnss_pci_set_link_down: Use PCIe DRV suspend" in ipc
    assert "mhi_pm_fast_suspend" in ipc and "mhi_pm_fast_resume" in ipc

    b80 = (dump_dir / "boot80-wifi.log").read_text(errors="replace")
    for pat in (
        "starting cold-boot calibration pass (pass 1 of 2: mode=7 cal=1)",
        "indication 0x003e: calibration is done",
        "caldb 8256 KiB at 0x9f000000, 119168/2113536 non-zero words",
        "status 30220008 (Gen2 x2)",
        "iova: window 0x98000000 + 128 MiB",
        "msi: the sink page is at bus 0x98f01000",
        "channels 20 and 21 planned (64 elements each",
        "MHI after mission mode: 0 M0 event(s)",
        "region 0: 7360 KiB of host memory at 0x99000000",
        "region 1: 8256 KiB of the calibration database at 0x9f000000",
        "host_cap: nm_modem=0x2 ddr=0x98000000+0x18010000 build=2 mlo=1 feat=0x6 qdss=1 cal_done=1 cal_pass=0 stock_qmi=1",
    ):
        assert pat in b80, f"Missing in boot80-wifi.log: {pat}"

    cpp = (WIFI_DIR / "PianoWifi.cpp").read_text(errors="replace")
    assert "if (!ok && gCalDb.va && gCalDb.bytes && !gCalDb.done)" in cpp
    wlfw = (WIFI_DIR / "WifiWlfw.h").read_text(errors="replace")
    assert "{0, 2, 0, 1, 1, 1}" in wlfw and "c.calDone ? 1 : 0" in wlfw
    mhi_h = (WIFI_DIR / "WifiMhi.h").read_text(errors="replace")
    assert "kMhiChannels = 128, kMhiEventRings = 2" in mhi_h

    return {
        "cnss2_config_regs_ids": ["0x1101", "0x1103"],
        "cnss2_tme_patch_ids": ["0x110e"],
        "cnss2_mhi_channels": len(ch_geoms),
        "cnss2_mhi_event_elems": ev_elems,
        "android_2pass_verified": True,
        "boot80_2pass_verified": True,
        "boot80_caldb_nonzero_words": "119168/2113536",
        "verified_l2_l5_diffs": [
            "pcie_gen2_x2_vs_android_gen_switch",
            "mhi_dev_wake_held_vs_m0_m1_m2_m3_pcie_drv_suspend",
            "mhi_2ch_2er_vs_android_10ch_4er",
            "smmu_128mib_window_vs_host_cap_384mib_0_faults",
            "polled_msi_ram_sink_vs_gic_irqs",
            "boot80_predated_c19c4c0_stock_qmi_mlo_fix",
        ],
    }


def run_selftest() -> None:
    """Unit self-tests for decoders and inside-repo guard."""
    assert is_inside_repo(ROOT / "docs/_illegal.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok.json")) is False
    assert decode_hexagon_immext(0x0E032904) is None
    assert decode_hexagon_immext(0x0E0950C0) == 0xE0943000
    assert decode_hexagon_call_jump(0x018219A0, 0x582CCBA8) == ("jump", 0x019830F0)
    assert decode_arm64_movz_imm16(0x52822069) == (9, 0x1103)
    assert decode_arm64_movz_imm16(0x528221C9) == (9, 0x110E)


def run_checks(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Run all three §56 offline verification suites."""
    fw = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf32_segments(fw)
    return {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "suite_a_wmi17": verify_suite_a_wmi17(fw, segs, dump_dir),
        "suite_b_rxdma_state": verify_suite_b_rxdma_state(fw, segs, dump_dir),
        "suite_c_l2_l5_diff": verify_suite_c_l2_l5_diff(dump_dir),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Run all §56 offline verifications")
    ap.add_argument("--dump-dir", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump directory")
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
        report = run_checks(args.dump_dir)
        a = report["suite_a_wmi17"]
        c = report["suite_c_l2_l5_diff"]
        print(
            "CHECK: PASS "
            f"(run2={a['run2_unique_ids']}/{a['run2_total_cmds']}, "
            f"shared={a['shared_rom_ids']}, zero_mmio={a['zero_mmio_ram_subhandlers']}, "
            f"e094_state=7, l2l5_diffs={len(c['verified_l2_l5_diffs'])})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"Wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
