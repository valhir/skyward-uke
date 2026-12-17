#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Option E WCN7850 (kiwi_v2):
- amss20.bin static call-graph closure of 0xe0944090 bit 16, wmac+0xca5c bit 31,
  halmac->byte_06 (all 5 RAM writers), and TLMM GPIO 0x39 correction (0x01a2a288);
- 14-read read-only Android athdiag capture integrity (android-halmac-4090-20261213);
- Live Android vs macOS Boot 76 comparison of halmac0/1 byte_06, [0x01534928/2c]
  0x01369bd8 clear/set counters, and 0xe0944080..9c (0xe0944090 bit 16);
- Binary inspection of whalReset ROM callees w_1c21100 and w_1e50e80.

Usage:
    python3 tools/wifi/rxdma/wifi-halmac-4090-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-halmac-4090-xref.py --check [--out <outside-repo>]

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
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DIR = ROOT.parent / "muyu-private-dump/android-halmac-4090-20261213"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"

PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
EXPECTED_H_PROBE = 0x09249249
EXPECTED_ANDROID_CTL4080: tuple[int, ...] = (
    0xC2000019,
    0x00007007,
    0x00000400,
    0x00000000,
    0x00070A3F,
    0x1030C003,
    0x00000000,
    0x55555545,
)
EXPECTED_BOOT76_4090 = 0x00060A3F

EXPECTED_READS: tuple[tuple[str, str, int | None, int], ...] = (
    ("probe_hi", "0x25", 0x01C01D00, 0x40),
    ("s_halmac_tbl", "0x25", 0x015345E0, 0x40),
    ("s_4090_cnt", "0x25", 0x01534900, 0x40),
    ("s_pdev_tbl", "0x25", 0x014055E0, 0x40),
    ("s_soc_tbl", "0x25", 0x015423A0, 0x40),
    ("s_halmac0", "0x25", None, 0x100),
    ("s_halmac1", "0x25", None, 0x100),
    ("s_pdev0", "0x25", None, 0x200),
    ("s_pdev1", "0x25", None, 0x200),
    ("w_1c21100", "0x25", 0x01C21100, 0x800),
    ("w_1e50e80", "0x25", 0x01E50E80, 0x780),
    ("h_probe", "0x0c", 0xE094553C, 0x04),
    ("h_ctl4080", "0x0c", 0xE0944080, 0x20),
    ("probe_hi_end", "0x25", 0x01C01D00, 0x40),
)

# Exact WLAN User-PD (seg7 / seg10 / seg16) machine words in amss20.bin.
# Explicitly keyed by ELF segment index to avoid Root-PD seg2 overlap on seg16.
EXPECTED_FW_WORDS: dict[tuple[int, int], tuple[int, str]] = {
    # 0x017a48c8: halmac->byte_06 bits[2:1] + 0xe0944090 bit 16 + wmac+0xca5c bit 31
    (16, 0x017A48C8): (0x59101002, "0x017a48c8 entry: p0=cmp.eq(r1,#0); r2=memub(r0+#0)"),
    (16, 0x017A48D4): (0x9122C0C3, "0x017a48d4: r3=memub(r2+#0x6)"),
    (16, 0x017A48D8): (0x8F014223, "0x017a48d8: r3=insert(r1,#2,#1)"),
    (16, 0x017A48DC): (0xA1A2C206, "0x017a48dc: memb(r2+#0x6)=r3.new"),
    (16, 0x017A48E4): (0x0E095102, "0x017a48e4: immext(#0xe0944080)"),
    (16, 0x017A48E8): (0x9B82D403, "0x017a48e8: r3=memw(r2=##0xe0944090)"),
    (16, 0x017A48EC): (0x8CC35003, "0x017a48ec: r3=setbit(r3,#0x10)"),
    (16, 0x017A4904): (0x3F42C05F, "0x017a4904: memw(wmac+0xca5c)=clrbit(#0x1f)"),
    (16, 0x017A4908): (0x8CC35023, "0x017a4908: r3=clrbit(r3,#0x10)"),
    (16, 0x017A4920): (0x3F42C07F, "0x017a4920: memw(wmac+0xca5c)=setbit(#0x1f)"),
    # 0x01369bd8: paired 0xe0944090 bit 16 / wmac+0xca5c bit 31 + [0x01534928/2c] counters
    (7, 0x01369BD8): (0x10014018, "0x01369bd8 entry: p0=cmp.eq(r1,#0); jump 0x1369c08"),
    (7, 0x01369BDC): (0x0E095102, "0x01369bdc: immext(#0xe0944080)"),
    (7, 0x01369BE0): (0x9B82D403, "0x01369be0: r3=memw(r2=##0xe0944090)"),
    (7, 0x01369BE4): (0x8CC35003, "0x01369be4: r3=setbit(r3,#0x10)"),
    (7, 0x01369BFC): (0x7800C582, "0x01369bfc: r2=##0x0153492c (cnt_set)"),
    (7, 0x01369C04): (0x3F43C05F, "0x01369c04: memw(wmac+0xca5c)=clrbit(#0x1f)"),
    (7, 0x01369C08): (0x8CC35023, "0x01369c08: r3=clrbit(r3,#0x10)"),
    (7, 0x01369C20): (0x7800C502, "0x01369c20: r2=##0x01534928 (cnt_clr)"),
    (7, 0x01369C24): (0x3F43C07F, "0x01369c24: memw(wmac+0xca5c)=setbit(#0x1f)"),
    (7, 0x01369C2C): (0x3F42C001, "0x01369c2c: memw(r2+#0)+=#1"),
    # whalReset & WoW callers of 0x01369bd8
    (16, 0x017A2488): (0x50801692, "whalReset: r0=r16; r2=memub(r17+#0x6)"),
    (16, 0x017A248C): (0x8D024221, "whalReset: r1=extractu(r2,#2,#1)"),
    (16, 0x017A2490): (0x5B78FBA6, "whalReset: call 0x01369bd8"),
    (7, 0x0136F770): (0x5BFF5234, "wow_enter: call 0x01369bd8"),
    (7, 0x0136F774): (0x7331E000, "wow_enter: r1:0=combine(#0,r17)"),
    (7, 0x0136F9EC): (0x9122C0C2, "wow_resume: r2=memub(r2+#0x6)"),
    (7, 0x0136F9F0): (0x8D024221, "wow_resume: r1=extractu(r2,#2,#1)"),
    (7, 0x0136F9F4): (0x5BFFD0F4, "wow_resume: call 0x01369bd8"),
    # Remaining 4 RAM writers of halmac->byte_06 (bits 3, 4, 5, 6)
    (16, 0x017A1F5C): (0x8F024164, "byte_06 bit 3: r4=insert(r2,#1,#3)"),
    (16, 0x017A1F64): (0xA1A3C406, "byte_06 bit 3: memb(r3+#0x6)=r4.new"),
    (16, 0x017A1F78): (0x8F014183, "byte_06 bit 4: r3=insert(r1,#1,#4)"),
    (16, 0x017A1F80): (0xA1A2C406, "byte_06 bit 4: memb(r2+#0x6)=r3.new"),
    (16, 0x017A24F0): (0x8F0241A4, "byte_06 bit 5: r4=insert(r2,#1,#5)"),
    (16, 0x017A24F8): (0xA1A3C406, "byte_06 bit 5: memb(r3+#0x6)=r4.new"),
    (16, 0x01895F48): (0x3F04C366, "byte_06 bit 6: memb(r4+#0x6)=setbit(#6)"),
    # Only 3 RAM callers of 0x017a48c8 (all unit-test paths)
    (16, 0x017A15F8): (0x5800D968, "0x017a13d0 tail: jump 0x017a48c8 (r1=0)"),
    (16, 0x017A16A8): (0x5A005912, "0x017a15fc: call 0x017a48c8"),
    (16, 0x0189D600): (0x59E0F964, "swevt case 0x2b: jump 0x017a48c8"),
    # Correction: [0x01422bc8] = 0x01a2a288 is TLMM GPIO 0x39 (0xe2139000), NOT wal_pdev+0xe8
    (10, 0x01422BC8): (0x01A2A288, "seg10[0x01422bc8] -> 0x01a2a288"),
    (16, 0x01A2A2A0): (0x0E214E40, "0x01a2a2a0: immext(#0xe2139000) TLMM GPIO 0x39"),
    (16, 0x01A2A2DC): (0x3C5DC1B9, "0x01a2a2dc: memw(r29+#0xc)=#0x39 (GPIO 0x39)"),
}

# Key ROM instruction anchors in w_1c21100 (0x01c21100) and w_1e50e80 (0x01e50e80)
EXPECTED_ROM_WORDS: dict[tuple[str, int], tuple[int, str]] = {
    ("w_1c21100", 0x01C211B4): (0x00154D16, "0x01c211b4: immext(#0x1534580)"),
    ("w_1c21100", 0x01C211C4): (0x5800C000, "0x01c211c4: jump 0x01297340"),
    ("w_1c21100", 0x01C21234): (0x9D84FE11, "0x01c21234: r17=memw(r4<<2+##0x015345f8)"),
    ("w_1c21100", 0x01C213BC): (0x9D82FE11, "0x01c213bc: r17=memw(r2<<2+##0x015345f8)"),
    ("w_1c21100", 0x01C2165C): (0x9D827E02, "0x01c2165c: halmac+0x0 / wmac+0x9210 setter"),
    ("w_1c21100", 0x01C2167C): (0xA182C100, "0x01c2167c: memw(halmac+#0x0)=r1"),
    ("w_1c21100", 0x01C217E0): (0x9D90FE11, "0x01c217e0: ROM whalReset halmac load"),
    ("w_1c21100", 0x01C21824): (0x3F31CC01, "0x01c21824: memh(halmac+#0x30)+=#1"),
    ("w_1e50e80", 0x01E50FE0): (0x00144709, "0x01e50fe0: immext(#0x141c240)"),
    ("w_1e50e80", 0x01E50FE4): (0x4980C787, "0x01e50fe4: r7=memw(##0x141c27c)"),
    ("w_1e50e80", 0x01E50FE8): (0x5287C000, "0x01e50fe8: jumpr r7 (->0x01e50fec TSF read)"),
    ("w_1e50e80", 0x01E51508): (0x4980C487, "0x01e51508: r7=memw(##0x141c2a4)"),
    ("w_1e50e80", 0x01E51538): (0x4980C507, "0x01e51538: r7=memw(##0x141c2a8)"),
}

# Hexagon immext encodings forbidden in w_1c21100 / w_1e50e80 (prove no 0xe0944090 or 0xca5c touch)
FORBIDDEN_ROM_IMMEXTS: dict[int, str] = {
    0x0E095102: "immext(#0xe0944080) -> 0xe0944080..0xe09440bf",
    0x00004329: "immext(#0xca40) -> wmac+0xca40..0xca7f (incl. 0xca5c)",
}


def parse_elf_segments(fw: bytes) -> dict[int, tuple[int, int, int, int]]:
    if fw[:4] != b"\x7fELF":
        raise ValueError("not an ELF binary")
    e_phoff, = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: dict[int, tuple[int, int, int, int]] = {}
    for i in range(e_phnum):
        _, p_off, p_va, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + i * e_phentsize
        )
        segs[i] = (p_off, p_va, p_filesz, p_flags)
    return segs


def find_aligned_u32_ptrs(fw: bytes, segs: dict[int, tuple[int, int, int, int]], target: int) -> list[str]:
    pat = struct.pack("<I", target)
    hits: list[str] = []
    for idx, (off, va, filesz, _) in sorted(segs.items()):
        if filesz < 4:
            continue
        blob = fw[off : off + filesz]
        pos = 0
        while True:
            k = blob.find(pat, pos)
            if k < 0:
                break
            if k % 4 == 0:
                hits.append(f"seg{idx}@0x{va + k:08x}")
            pos = k + 1
    return hits


def scan_hexagon_immext(blob: bytes, base_va: int) -> dict[int, list[int]]:
    """Return map of immext_word -> [va, ...] for all 4-byte words matching FORBIDDEN_ROM_IMMEXTS."""
    found: dict[int, list[int]] = {k: [] for k in FORBIDDEN_ROM_IMMEXTS}
    for off in range(0, len(blob) - 3, 4):
        w, = struct.unpack_from("<I", blob, off)
        if w in found:
            found[w].append(base_va + off)
    return found


def parse_boot76_halmac_and_4090(log_text: str) -> dict[str, Any]:
    halmac_tbl: list[int] = []
    halmac0: list[int] = []
    halmac1: list[int] = []
    ctl4090_by_stage: dict[str, int] = {}

    rx_tbl = re.compile(r"q6dump halmac @015345e0:\s+([0-9a-f ]+)")
    rx_hm0 = re.compile(r"q6dump halmac0 @([0-9a-f]{8}):\s+([0-9a-f ]+)")
    rx_hm1 = re.compile(r"q6dump halmac1 @([0-9a-f]{8}):\s+([0-9a-f ]+)")
    rx_ctl = re.compile(r"rxdma ctl88 \(([^)]+)\) @00944080:\s+([0-9a-f ]+)")

    hm0_va = 0
    hm1_va = 0
    for ln in log_text.splitlines():
        m = rx_tbl.search(ln)
        if m:
            halmac_tbl = [int(x, 16) for x in m.group(1).strip().split()]
        m = rx_hm0.search(ln)
        if m:
            hm0_va = int(m.group(1), 16)
            halmac0 = [int(x, 16) for x in m.group(2).strip().split()]
        m = rx_hm1.search(ln)
        if m:
            hm1_va = int(m.group(1), 16)
            halmac1 = [int(x, 16) for x in m.group(2).strip().split()]
        m = rx_ctl.search(ln)
        if m:
            ws = [int(x, 16) for x in m.group(2).strip().split()]
            if len(ws) >= 5:
                ctl4090_by_stage[m.group(1)] = ws[4]

    return {
        "halmac_tbl": halmac_tbl,
        "halmac0_va": hm0_va,
        "halmac1_va": hm1_va,
        "halmac0": halmac0,
        "halmac1": halmac1,
        "ctl4090_by_stage": ctl4090_by_stage,
    }


def verify_capture(dump_dir: pathlib.Path, boot76_log: pathlib.Path, fw_path: pathlib.Path) -> dict[str, Any]:
    errors: list[str] = []

    manifest_path = dump_dir / "manifest.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"missing manifest: {manifest_path}")
    manifest: list[dict[str, Any]] = json.loads(manifest_path.read_text())

    if len(manifest) != len(EXPECTED_READS):
        errors.append(f"manifest count {len(manifest)} != {len(EXPECTED_READS)}")

    by_name: dict[str, dict[str, Any]] = {}
    bins: dict[str, bytes] = {}
    for idx, (exp_name, exp_mt, exp_va, exp_len) in enumerate(EXPECTED_READS):
        if idx >= len(manifest):
            break
        ent = manifest[idx]
        by_name[exp_name] = ent
        if ent.get("name") != exp_name:
            errors.append(f"read[{idx}] name {ent.get('name')} != {exp_name}")
        if ent.get("mem_type") != exp_mt:
            errors.append(f"{exp_name} mem_type {ent.get('mem_type')} != {exp_mt}")
        if exp_va is not None and int(ent["va"], 16) != exp_va:
            errors.append(f"{exp_name} va {ent['va']} != 0x{exp_va:08x}")
        if ent.get("len") != exp_len or ent.get("got_len") != exp_len:
            errors.append(f"{exp_name} len/got {ent.get('len')}/{ent.get('got_len')} != {exp_len}")
        if ent.get("rc") != 0:
            errors.append(f"{exp_name} rc={ent.get('rc')} != 0")
        if ent.get("hard_alerts") or ent.get("soft_alerts"):
            errors.append(f"{exp_name} alerts non-empty")
        if ent.get("wifi_ok") is not True:
            errors.append(f"{exp_name} wifi_ok != True")
        p = dump_dir / f"{exp_name}.bin"
        if not p.is_file():
            errors.append(f"missing binary {p.name}")
            continue
        raw = p.read_bytes()
        bins[exp_name] = raw
        sha = hashlib.sha256(raw).hexdigest()
        if len(raw) != exp_len or sha != ent.get("sha256"):
            errors.append(f"{exp_name} sha256/len mismatch")

    # Probe anchor checks
    for pname in ("probe_hi", "probe_hi_end"):
        if pname in bins:
            sha = hashlib.sha256(bins[pname]).hexdigest()
            if sha != PROBE_HI_SHA256:
                errors.append(f"{pname} sha {sha} != {PROBE_HI_SHA256}")

    # Pointer dereference integrity
    hm0_va, hm1_va = struct.unpack_from("<2I", bins["s_halmac_tbl"], 0x18)
    if int(by_name["s_halmac0"]["va"], 16) != hm0_va:
        errors.append(f"s_halmac0 va {by_name['s_halmac0']['va']} != [0x015345f8]=0x{hm0_va:08x}")
    if int(by_name["s_halmac1"]["va"], 16) != hm1_va:
        errors.append(f"s_halmac1 va {by_name['s_halmac1']['va']} != [0x015345fc]=0x{hm1_va:08x}")

    pd0_va, pd1_va = struct.unpack_from("<2I", bins["s_pdev_tbl"], 0x18)
    if int(by_name["s_pdev0"]["va"], 16) != pd0_va:
        errors.append(f"s_pdev0 va != [0x014055f8]=0x{pd0_va:08x}")
    if int(by_name["s_pdev1"]["va"], 16) != pd1_va:
        errors.append(f"s_pdev1 va != [0x014055fc]=0x{pd1_va:08x}")

    # HWIO probe & 0xe0944080..9c check
    h_probe_val, = struct.unpack("<I", bins["h_probe"])
    if h_probe_val != EXPECTED_H_PROBE:
        errors.append(f"h_probe 0x{h_probe_val:08x} != 0x{EXPECTED_H_PROBE:08x}")
    ctl4080 = struct.unpack("<8I", bins["h_ctl4080"])
    if ctl4080 != EXPECTED_ANDROID_CTL4080:
        errors.append(f"h_ctl4080 {[hex(x) for x in ctl4080]} != expected")
    android_4090 = ctl4080[4]

    # Live counters & halmac0/1 state
    cnt_clr, cnt_set = struct.unpack_from("<2I", bins["s_4090_cnt"], 0x28)
    if cnt_clr == 0 or cnt_set == 0:
        errors.append(f"expected non-zero 0x01369bd8 counters, got clr={cnt_clr} set={cnt_set}")

    hm0_w = struct.unpack_from("<8I", bins["s_halmac0"], 0)
    hm1_w = struct.unpack_from("<8I", bins["s_halmac1"], 0)
    hm0_b6 = bins["s_halmac0"][6]
    hm1_b6 = bins["s_halmac1"][6]
    hm0_rst = struct.unpack_from("<H", bins["s_halmac0"], 0x30)[0]
    hm1_rst = struct.unpack_from("<H", bins["s_halmac1"], 0x30)[0]
    if hm0_b6 != 0x4A or hm1_b6 != 0x4A:
        errors.append(f"Android halmac byte_06 expected 0x4a/0x4a, got 0x{hm0_b6:02x}/0x{hm1_b6:02x}")
    if ((hm0_b6 >> 1) & 3) != 1 or ((hm1_b6 >> 1) & 3) != 1:
        errors.append("Android halmac byte_06 bits[2:1] != 1")

    # Note: [0x014055f8/fc] is WHAL/RXDMA per-MAC context (hcram pointers at +0xa0), NOT wal_pdev
    pd0_a0 = struct.unpack_from("<I", bins["s_pdev0"], 0xA0)[0]
    pd1_a0 = struct.unpack_from("<I", bins["s_pdev1"], 0xA0)[0]
    pd0_e8 = struct.unpack_from("<I", bins["s_pdev0"], 0xE8)[0]
    pd1_e8 = struct.unpack_from("<I", bins["s_pdev1"], 0xE8)[0]
    pd0_1a8 = struct.unpack_from("<I", bins["s_pdev0"], 0x1A8)[0]
    pd1_1a8 = struct.unpack_from("<I", bins["s_pdev1"], 0x1A8)[0]
    if pd0_1a8 != 0 or pd1_1a8 != 0:
        errors.append(f"unexpected non-zero +0x1a8 in [0x014055f8/fc]: {pd0_1a8:#x}/{pd1_1a8:#x}")

    # Boot 76 comparison
    b76 = parse_boot76_halmac_and_4090(boot76_log.read_text(errors="replace"))
    if b76["halmac0_va"] != hm0_va or b76["halmac1_va"] != hm1_va:
        errors.append(
            f"Boot 76 halmac VA {b76['halmac0_va']:#x}/{b76['halmac1_va']:#x} != Android {hm0_va:#x}/{hm1_va:#x}"
        )
    b76_hm0_b6 = (b76["halmac0"][1] >> 16) & 0xFF
    b76_hm1_b6 = (b76["halmac1"][1] >> 16) & 0xFF
    if b76_hm0_b6 != 0x48 or b76_hm1_b6 != 0x48:
        errors.append(f"Boot 76 halmac byte_06 {b76_hm0_b6:#x}/{b76_hm1_b6:#x} != 0x48/0x48")
    for stg, val in b76["ctl4090_by_stage"].items():
        if val != EXPECTED_BOOT76_4090:
            errors.append(f"Boot 76 {stg} 0x00944090={val:#x} != {EXPECTED_BOOT76_4090:#x}")
    if len(b76["ctl4090_by_stage"]) < 5:
        errors.append(f"Boot 76 ctl4090 stages < 5: {list(b76['ctl4090_by_stage'])}")

    # ROM binary checks: anchors + absence of 0xe0944080 / 0xca40 immext
    rom_immext_hits: dict[str, dict[str, list[str]]] = {}
    for rname, base_va in (("w_1c21100", 0x01C21100), ("w_1e50e80", 0x01E50E80)):
        blob = bins[rname]
        hits = scan_hexagon_immext(blob, base_va)
        rom_immext_hits[rname] = {
            f"0x{k:08x}": [f"0x{a:08x}" for a in vas] for k, vas in hits.items()
        }
        for k, vas in hits.items():
            if vas:
                errors.append(f"{rname} unexpectedly contains {FORBIDDEN_ROM_IMMEXTS[k]} at {vas}")
    for (rname, va), (exp_word, desc) in EXPECTED_ROM_WORDS.items():
        base_va = 0x01C21100 if rname == "w_1c21100" else 0x01E50E80
        got, = struct.unpack_from("<I", bins[rname], va - base_va)
        if got != exp_word:
            errors.append(f"ROM {rname}@0x{va:08x} ({desc}): got 0x{got:08x} != 0x{exp_word:08x}")

    # amss20.bin static checks
    fw_bytes = fw_path.read_bytes()
    segs = parse_elf_segments(fw_bytes)
    for (seg_idx, va), (exp_word, desc) in EXPECTED_FW_WORDS.items():
        off, sva, filesz, _ = segs[seg_idx]
        if not (sva <= va <= sva + filesz - 4):
            errors.append(f"amss20 seg{seg_idx} out of bounds for 0x{va:08x}")
            continue
        got, = struct.unpack_from("<I", fw_bytes, off + (va - sva))
        if got != exp_word:
            errors.append(f"amss20 seg{seg_idx}@0x{va:08x} ({desc}): got 0x{got:08x} != 0x{exp_word:08x}")

    ptrs_17a48c8 = find_aligned_u32_ptrs(fw_bytes, segs, 0x017A48C8)
    ptrs_1369bd8 = find_aligned_u32_ptrs(fw_bytes, segs, 0x01369BD8)
    if ptrs_17a48c8:
        errors.append(f"unexpected pointers to 0x017a48c8: {ptrs_17a48c8}")
    if ptrs_1369bd8:
        errors.append(f"unexpected pointers to 0x01369bd8: {ptrs_1369bd8}")

    report = {
        "capture_dir": str(dump_dir),
        "reads_verified": len(manifest),
        "total_bytes": sum(e.get("got_len", 0) for e in manifest),
        "android": {
            "halmac0_va": f"0x{hm0_va:08x}",
            "halmac1_va": f"0x{hm1_va:08x}",
            "halmac0_w0_w7": [f"0x{w:08x}" for w in hm0_w],
            "halmac1_w0_w7": [f"0x{w:08x}" for w in hm1_w],
            "halmac0_byte_06": f"0x{hm0_b6:02x}",
            "halmac1_byte_06": f"0x{hm1_b6:02x}",
            "halmac0_bits_2_1": (hm0_b6 >> 1) & 3,
            "halmac1_bits_2_1": (hm1_b6 >> 1) & 3,
            "halmac0_reset_cnt": hm0_rst,
            "halmac1_reset_cnt": hm1_rst,
            "cnt_01534928_clr": cnt_clr,
            "cnt_0153492c_set": cnt_set,
            "ctl4090": f"0x{android_4090:08x}",
            "ctl4090_bit16": (android_4090 >> 16) & 1,
            "rxdma_mac_ctx0_va": f"0x{pd0_va:08x}",
            "rxdma_mac_ctx1_va": f"0x{pd1_va:08x}",
            "rxdma_mac_ctx_a0": [f"0x{pd0_a0:08x}", f"0x{pd1_a0:08x}"],
            "rxdma_mac_ctx_e8": [f"0x{pd0_e8:08x}", f"0x{pd1_e8:08x}"],
            "soc_ptr_015423b0": f"0x{struct.unpack_from('<I', bins['s_soc_tbl'], 0x10)[0]:08x}",
        },
        "boot76": {
            "halmac0_va": f"0x{b76['halmac0_va']:08x}",
            "halmac1_va": f"0x{b76['halmac1_va']:08x}",
            "halmac0_byte_06": f"0x{b76_hm0_b6:02x}",
            "halmac1_byte_06": f"0x{b76_hm1_b6:02x}",
            "halmac0_bits_2_1": (b76_hm0_b6 >> 1) & 3,
            "halmac1_bits_2_1": (b76_hm1_b6 >> 1) & 3,
            "ctl4090": f"0x{EXPECTED_BOOT76_4090:08x}",
            "ctl4090_bit16": 0,
            "ctl4090_stages": sorted(b76["ctl4090_by_stage"]),
        },
        "diff": {
            "byte_06_xor": f"0x{hm0_b6 ^ b76_hm0_b6:02x}",
            "ctl4090_xor": f"0x{android_4090 ^ EXPECTED_BOOT76_4090:08x}",
        },
        "fw_static": {
            "words_verified": len(EXPECTED_FW_WORDS),
            "ptrs_to_017a48c8_all_24_segs": ptrs_17a48c8,
            "ptrs_to_01369bd8_all_24_segs": ptrs_1369bd8,
            "rom_words_verified": len(EXPECTED_ROM_WORDS),
            "rom_forbidden_immext_hits": rom_immext_hits,
        },
        "errors": errors,
    }
    return report


def run_selftest() -> int:
    # 1. Synthetic Boot 76 log parser test
    sample_log = (
        "1420 PianoWifi: level 6: rxdma ctl88 (post-wmi-ready) @00944080: "
        "c2000019 00007007 00000400 00000000 00060a3f 1030c003 00000000 55555545\n"
        "2882 PianoWifi: crash: q6dump halmac @015345e0: "
        "0000001f 00000000 000000fe 00000000 0000001f 00000000 01569f50 0156a068\n"
        "2885 PianoWifi: crash: q6dump halmac0 @01569f50: "
        "00000001 00480001 00000011 00000011 0000000a 00000013 0000001c 00000156\n"
        "2887 PianoWifi: crash: q6dump halmac1 @0156a068: "
        "00000001 00480001 00000011 00000011 00000010 00000019 00000022 0000005c\n"
    )
    parsed = parse_boot76_halmac_and_4090(sample_log)
    assert parsed["halmac0_va"] == 0x01569F50
    assert parsed["halmac1_va"] == 0x0156A068
    assert ((parsed["halmac0"][1] >> 16) & 0xFF) == 0x48
    assert ((parsed["halmac1"][1] >> 16) & 0xFF) == 0x48
    assert parsed["ctl4090_by_stage"]["post-wmi-ready"] == 0x00060A3F

    # 2. Synthetic ROM immext scanner test
    clean_blob = struct.pack("<3I", 0x00154D16, 0x9D84FE11, 0x529FC000)
    assert all(not v for v in scan_hexagon_immext(clean_blob, 0x01C21100).values())
    dirty_blob = struct.pack("<3I", 0x0E095102, 0x00004329, 0x529FC000)
    dirty_hits = scan_hexagon_immext(dirty_blob, 0x01C21100)
    assert dirty_hits[0x0E095102] == [0x01C21100]
    assert dirty_hits[0x00004329] == [0x01C21104]

    # 3. Synthetic ELF pointer scanner test
    fake_elf = bytearray(256)
    fake_elf[0:4] = b"\x7fELF"
    struct.pack_into("<I", fake_elf, 28, 64)  # e_phoff
    struct.pack_into("<HH", fake_elf, 42, 32, 1)  # e_phentsize, e_phnum
    struct.pack_into("<8I", fake_elf, 64, 1, 128, 0x01400000, 0x01400000, 64, 64, 4, 4)
    struct.pack_into("<I", fake_elf, 128 + 12, 0x017A48C8)
    segs = parse_elf_segments(bytes(fake_elf))
    assert find_aligned_u32_ptrs(bytes(fake_elf), segs, 0x017A48C8) == ["seg0@0x0140000c"]
    assert find_aligned_u32_ptrs(bytes(fake_elf), segs, 0x01369BD8) == []

    print("SELFTEST PASS: parser, immext scanner, and ELF pointer scanner verified")
    return 0


def ensure_outside_repo(out_path: pathlib.Path) -> None:
    resolved = out_path.resolve()
    repo = ROOT.resolve()
    try:
        resolved.relative_to(repo)
    except ValueError:
        return
    raise SystemExit(f"ERROR: refusing to write output inside git repository: {resolved}")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    ap.add_argument("--check", action="store_true", help="Verify capture, Boot 76 log, and amss20.bin")
    ap.add_argument("--dir", type=pathlib.Path, default=DEFAULT_DIR, help="Option E capture directory")
    ap.add_argument("--boot76-log", type=pathlib.Path, default=DEFAULT_BOOT76_LOG, help="Boot 76 log path")
    ap.add_argument("--fw", type=pathlib.Path, default=DEFAULT_FW, help="amss20.bin firmware path")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path (must be outside repo)")
    args = ap.parse_args(argv)

    if not args.selftest and not args.check:
        ap.error("specify --selftest and/or --check")

    if args.selftest:
        rc = run_selftest()
        if rc != 0:
            return rc

    if args.check:
        if args.out is not None:
            ensure_outside_repo(args.out)
        report = verify_capture(args.dir, args.boot76_log, args.fw)
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(report, indent=2) + "\n")
        if report["errors"]:
            print("CHECK FAIL:", file=sys.stderr)
            for err in report["errors"]:
                print(f"  - {err}", file=sys.stderr)
            return 1
        a = report["android"]
        b = report["boot76"]
        f = report["fw_static"]
        print(
            f"CHECK PASS: reads={report['reads_verified']}/14 ({report['total_bytes']} B) "
            f"android(4090={a['ctl4090']}, byte_06={a['halmac0_byte_06']}/{a['halmac1_byte_06']}, "
            f"cnt_clr/set={a['cnt_01534928_clr']}/{a['cnt_0153492c_set']}) "
            f"vs boot76(4090={b['ctl4090']}, byte_06={b['halmac0_byte_06']}/{b['halmac1_byte_06']}) "
            f"fw_words={f['words_verified']} rom_words={f['rom_words_verified']} "
            f"ptrs(17a48c8/1369bd8)=0/0"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
