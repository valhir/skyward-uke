#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline binary closure verifier following §52 ("继续纯离线核查").

Zero adb, zero flashing, zero tablet contact. What it verifies offline:
1. 1:1 QMI binary audit (cnss2.ko, qca_cld3_kiwi_v2.ko, amss20.bin vs WifiWlfw.h & WifiHw.h):
   - cnss2.ko (.text+0x2d818..0x2d834) emits mlo_chip_info[0] == {0, 2, 0, 1, 1, 1}, matching
     our fixed WifiWlfw.h (removed erroneous stockQmi byte-2 '1' that duplicated hw_link_id=1).
   - cnss2.ko documents feature_list BIT1 as "wlan pcss recovery" (paired with QMI 0x0055).
   - cnss2.ko cnss_wlfw_ini_send_sync (.text+0x2aaec: mov w2, #2) sends only a 2-byte enum
     struct over QMI 0x002f (WCNSS_qcom_cfg.ini 157 keys stay in host qca_cld3_kiwi_v2.ko).
   - qca_cld3_kiwi_v2.ko target_ce_config_wlan_kiwi[9] & target_service_to_ce_map_kiwi[15+1]
     match WifiHw.h kCePipes[9] & kCeServices[15] 100% bit-for-bit, and both hif_wlan_enable
     & pld_pcie_wlan_enable zero cfg+0x40 and cfg+0x58 (send_msi_ce=0).
   - amss20.bin has 0 exact "\\x00WIN\\x00" / "\\x00WIN[0-9_]" host_version literals.
2. PHYA0_REG (0xe0340000..0xe0450000) closure using duplex-safe Hexagon immext decoding
   ((w & 0xC000) != 0 rejects duplex pairs like 0x0e032904):
   - Exactly 3 immext hits in amss20.bin PF_X: 0x014c0e3c (0xe0348000 PMM sleep bit18),
     0x01889c3c (0xe03fffc0|0x3f bitmask r2=0xe03fffff), and 0x01a25b14 (0xe03c0e08 QDSS funnel).
   - 0 hits across all 26 captured android-q6rom*/w_*.bin Q6 ROM windows.
3. Missing 48 host SRNG INT_SETUP/MSI + 2 TCL bank BAR0 writes closure:
   - 0 CE (0xe1b8xxxx) INT_SETUP/MSI immext hits in amss20.bin PF_X; 0 hits in Q6 ROM windows;
     0 hits on TCL bank regs (0xe0a4408c/90); SEG[11]:0x014c077c (0xe0a38500) saves/restores
     REO2SW host MSI enable bit 8 in PMM sleep only.
4. HRAM C24..C37 (0x01480c10..0x01481ec8) closure vs Boot 76 / Boot 80 / Android s_hram.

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
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
CNSS2_KO = PRIVATE_DUMP / "os4040/modules/wifi-ref/cnss2.ko"
CLD3_KO = PRIVATE_DUMP / "os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
BOOT76_LOG = PRIVATE_DUMP / "boot76-wifi.log"
BOOT80_LOG = PRIVATE_DUMP / "boot80-wifi.log"
SCAN_DIR = PRIVATE_DUMP / "android-athdiag-scan-20261213"
Q6ROM_DIRS = (
    PRIVATE_DUMP / "android-q6rom-20261213",
    PRIVATE_DUMP / "android-q6rom-f1-20261213",
    PRIVATE_DUMP / "android-q6rom-rxdma-20261213",
)
WIFI_WLFW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWlfw.h"
WIFI_HW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h"
WIFI_QMI_TEST = ROOT / "drivers/soc/wifi/PianoWifi/tests/qmi_host.cpp"

HRAM_BASE = 0x0147F000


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


def parse_elf64_sections(blob: bytes) -> dict[str, tuple[int, int, int]]:
    """Return {section_name: (shndx, sh_offset, sh_size)} for an ELF64 relocatable object."""
    e_shoff, = struct.unpack_from("<Q", blob, 40)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", blob, 58)

    def sh(i: int) -> tuple[int, ...]:
        return struct.unpack_from("<IIQQQQIIQQ", blob, e_shoff + i * e_shentsize)

    strtab_off = sh(e_shstrndx)[4]
    out: dict[str, tuple[int, int, int]] = {}
    for i in range(e_shnum):
        hdr = sh(i)
        end = blob.index(b"\x00", strtab_off + hdr[0])
        name = blob[strtab_off + hdr[0] : end].decode("ascii", "replace")
        if name and name not in out:
            out[name] = (i, hdr[4], hdr[5])
    return out


def find_elf64_symbols(blob: bytes, secs: dict[str, tuple[int, int, int]], names: set[str]) -> dict[str, tuple[int, int, int]]:
    """Return {sym_name: (st_shndx, st_value, st_size)} from ELF64 .symtab."""
    _, sym_off, sym_sz = secs[".symtab"]
    _, str_off, _ = secs[".strtab"]
    found: dict[str, tuple[int, int, int]] = {}
    for off in range(sym_off, sym_off + sym_sz, 24):
        st_name, _st_info, _st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", blob, off)
        end = blob.index(b"\x00", str_off + st_name)
        name = blob[str_off + st_name : end].decode("latin1")
        if name in names:
            found[name] = (st_shndx, st_value, st_size)
    return found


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


def scan_pf_x_immexts(fw: bytes, segs: list[dict[str, int]], lo: int, hi: int) -> list[tuple[int, int, int, int]]:
    """Scan PF_X segments in amss20.bin for immext targets in [lo, hi), resolved by highest seg idx."""
    seen_va: dict[int, tuple[int, int, int]] = {}
    for seg in segs:
        if not (seg["flags"] & 1):
            continue
        blob = fw[seg["off"] : seg["off"] + seg["filesz"]]
        for j in range(0, len(blob), 4):
            w, = struct.unpack_from("<I", blob, j)
            imm = decode_hexagon_immext(w)
            if imm is not None and lo <= imm < hi:
                va = seg["va"] + j
                # Overwrite with higher segment index if VAs overlap (e.g. SEG[2] vs SEG[16]).
                seen_va[va] = (seg["idx"], w, imm)
    return sorted((seg_idx, va, w, imm) for va, (seg_idx, w, imm) in seen_va.items())


def scan_q6rom_immexts(lo: int, hi: int) -> tuple[int, list[tuple[str, int, int, int]]]:
    """Scan all captured Q6 ROM w_*.bin windows for immext targets in [lo, hi)."""
    hits: list[tuple[str, int, int, int]] = []
    win_count = 0
    for d in Q6ROM_DIRS:
        for p in sorted(d.glob("w_*.bin")):
            win_count += 1
            base = int(p.stem.split("_", 1)[1], 16)
            blob = p.read_bytes()
            for j in range(0, len(blob) - (len(blob) % 4), 4):
                w, = struct.unpack_from("<I", blob, j)
                imm = decode_hexagon_immext(w)
                if imm is not None and lo <= imm < hi:
                    hits.append((p.name, base + j, w, imm))
    return win_count, hits


def parse_hw_ce_tables(hw_text: str) -> tuple[list[tuple[int, int, int, int, int]], list[tuple[int, int, int]]]:
    """Extract kCePipes and kCeServices arrays from WifiHw.h."""
    dir_map = {"kCeDirNone": 0, "kCeDirIn": 1, "kCeDirOut": 2, "kCeDirInOut": 3, "kCeDirHostToHost": 4}
    svc_map = {
        "kSvcCtrl": 0x0001,
        "kSvcWmiControl": 0x0100,
        "kSvcWmiDataBe": 0x0101,
        "kSvcWmiDataBk": 0x0102,
        "kSvcWmiDataVi": 0x0103,
        "kSvcWmiDataVo": 0x0104,
        "kSvcWmiControlDiag": 0x0107,
        "kSvcHttData": 0x0300,
    }
    pipes_m = re.search(r"kCePipes\[\]\s*=\s*\{(.*?)\};", hw_text, re.S)
    svcs_m = re.search(r"kCeServices\[\]\s*=\s*\{(.*?)\};", hw_text, re.S)
    assert pipes_m and svcs_m
    pipes: list[tuple[int, int, int, int, int]] = []
    for m in re.finditer(r"\{(\d+),\s*(\w+),\s*(\d+),\s*(\d+),\s*([^}]+)\}", pipes_m.group(1)):
        flags_expr = m.group(5).strip()
        flags = 8 if "kCeFlagNoInterrupt" in flags_expr else 0
        pipes.append((int(m.group(1)), dir_map[m.group(2)], int(m.group(3)), int(m.group(4)), flags))
    svcs: list[tuple[int, int, int]] = []
    for m in re.finditer(r"\{(\w+),\s*(\w+),\s*(\d+)\}", svcs_m.group(1)):
        svcs.append((svc_map[m.group(1)], dir_map[m.group(2)], int(m.group(3))))
    return pipes, svcs


def verify_qmi_audit(fw: bytes) -> dict[str, Any]:
    """1:1 binary audit of cnss2.ko, qca_cld3_kiwi_v2.ko, amss20.bin vs WifiWlfw.h / WifiHw.h."""
    cnss = CNSS2_KO.read_bytes()
    c_secs = parse_elf64_sections(cnss)
    c_text_off = c_secs[".text"][1]

    # 1. Verify cnss2.ko mlo_num_chips_valid..mlo_chip_info[0] @ .text+0x2d818..0x2d834
    insns = struct.unpack_from("<8I", cnss, c_text_off + 0x2D818)
    assert insns[0] == 0xB200C3E9  # orr x9, xzr, #0x0101010101010101
    assert (insns[1] & 0xFFE0001F) == 0xF2A00009  # movk x9, #imm16, lsl #16
    assert (insns[3] & 0xFFE0001F) == 0xF2C00009  # movk x9, #imm16, lsl #32
    imm_lsl16 = (insns[1] >> 5) & 0xFFFF
    imm_lsl32 = (insns[3] >> 5) & 0xFFFF
    assert insns[6] == 0x390532A8 and insns[7] == 0xF9000189  # strb w8(=1), [x21, #0x14c]; str x9, [x12(=x21+0x144)]
    x9_val = (0x0101010101010101 & ~(0xFFFF << 16) & ~(0xFFFF << 32)) | (imm_lsl16 << 16) | (imm_lsl32 << 32)
    mlo_9bytes = list(x9_val.to_bytes(8, "little") + b"\x01")
    assert mlo_9bytes == [1, 1, 1, 0, 2, 0, 1, 1, 1], f"Unexpected cnss2 MLO bytes: {mlo_9bytes}"

    wlfw_text = WIFI_WLFW_H.read_text()
    qmi_test_text = WIFI_QMI_TEST.read_text()
    assert "(i == 0 && c.stockQmi) ? 1 : 0" not in wlfw_text
    assert "expectedStockQmi ? uint8_t(1)" not in qmi_test_text
    assert "qmiLe(w, 0, 1);" in wlfw_text

    # 2. Verify BIT1 pcss recovery + QMI 0x002f INI 2-byte transfer
    assert b"BIT1 -- wlan pcss recovery\n" in cnss
    w2_mov, = struct.unpack_from("<I", cnss, c_text_off + 0x2AAEC)
    assert w2_mov == 0x52800042  # mov w2, #2 in cnss_wlfw_ini_send_sync

    # 3. Verify qca_cld3_kiwi_v2.ko CE pipe/service tables & zeroed cfg+0x40 / cfg+0x58
    qko = CLD3_KO.read_bytes()
    q_secs = parse_elf64_sections(qko)
    q_syms = find_elf64_symbols(
        qko,
        q_secs,
        {"target_ce_config_wlan_kiwi", "target_service_to_ce_map_kiwi", "hif_wlan_enable", "pld_pcie_wlan_enable"},
    )
    q_data_off = q_secs[".data"][1]
    q_text_off = q_secs[".text"][1]

    ce_sh, ce_val, ce_sz = q_syms["target_ce_config_wlan_kiwi"]
    sv_sh, sv_val, sv_sz = q_syms["target_service_to_ce_map_kiwi"]
    assert ce_sh == q_secs[".data"][0] and ce_sz == 9 * 24
    assert sv_sh == q_secs[".data"][0] and sv_sz == 16 * 12

    stock_pipes = []
    for i in range(9):
        p, d, ent, bmax, flg, rsv = struct.unpack_from("<6I", qko, q_data_off + ce_val + i * 24)
        assert rsv == 0
        stock_pipes.append((p, d, ent, bmax, flg))
    stock_svcs = [struct.unpack_from("<3I", qko, q_data_off + sv_val + i * 12) for i in range(16)]
    assert stock_svcs[-1] == (0, 0, 0)

    hw_pipes, hw_svcs = parse_hw_ce_tables(WIFI_HW_H.read_text())
    assert stock_pipes == hw_pipes
    assert stock_svcs[:-1] == hw_svcs

    hif_val = q_syms["hif_wlan_enable"][1]
    pld_val = q_syms["pld_pcie_wlan_enable"][1]
    hif_insns = struct.unpack_from("<12I", qko, q_text_off + hif_val + 0x1C)
    pld_insns = struct.unpack_from("<12I", qko, q_text_off + pld_val + 0x18)
    assert 0xA904FFFF in hif_insns  # stp xzr, xzr, [sp, #0x40] (zeroes cfg+0x40 slab in hif_wlan_enable)
    assert 0xA905FFFF in pld_insns and 0xF9002BFF in pld_insns  # zeroes cfg+0x50..+0x58 in pld_pcie_wlan_enable

    # 4. Verify amss20.bin does not match host_version "WIN"
    win_exact = fw.count(b"\x00WIN\x00")
    win_prefixed = len(re.findall(rb"\x00WIN[0-9_]", fw))
    assert win_exact == 0 and win_prefixed == 0

    return {
        "cnss2_mlo_9bytes": mlo_9bytes,
        "cnss2_ini_mov_w2_word": f"0x{w2_mov:08x}",
        "cnss2_bit1_pcss_string_present": True,
        "cld3_ce_pipes_matched": len(stock_pipes),
        "cld3_ce_services_matched": len(hw_svcs),
        "amss20_win_host_version_hits": win_exact + win_prefixed,
    }


def verify_phya0_closure(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify PHYA0_REG (0xe0340000..0xe0450000) closure after filtering Hexagon duplexes."""
    assert decode_hexagon_immext(0x0E032904) is None  # duplex pair @ 0x017b0720 / 0x0191113c
    hits = scan_pf_x_immexts(fw, segs, 0xE0340000, 0xE0450000)
    expected = [
        (11, 0x014C0E3C, 0x0E035200, 0xE0348000),  # PMM sleep telemetry (bit 18)
        (16, 0x01889C3C, 0x0E037FFF, 0xE03FFFC0),  # |= 0xe03fffff; &= 0xe03fffff bitmask (+0x3f)
        (16, 0x01A25B14, 0x0E037038, 0xE03C0E00),  # QDSS trace funnel disable 0xe03c0e08 (+0x8)
    ]
    assert hits == expected, f"Unexpected PHYA0 hits: {hits}"
    rom_count, rom_hits = scan_q6rom_immexts(0xE0340000, 0xE0450000)
    assert rom_count == 26 and not rom_hits
    return {
        "amss20_phya0_immext_hits": len(hits),
        "q6rom_windows_scanned": rom_count,
        "q6rom_phya0_hits": len(rom_hits),
    }


def verify_intsetup_and_tcl_closure(fw: bytes, segs: list[dict[str, int]]) -> dict[str, Any]:
    """Verify 48 missing SRNG INT_SETUP/MSI + 2 TCL bank BAR0 writes are never read by firmware."""
    ce_hits = scan_pf_x_immexts(fw, segs, 0xE1B80000, 0xE1BC0000)
    assert ce_hits == []

    # Check 0 hits in captured Q6 ROM windows across REO INT_SETUP/MSI (0xe0a38500..b40) & TCL (0xe0a44080..a0)
    rom_count, reo_rom_hits = scan_q6rom_immexts(0xE0A38500, 0xE0A38B40)
    _, tcl_rom_hits = scan_q6rom_immexts(0xE0A44080, 0xE0A440A0)
    assert rom_count == 26 and not reo_rom_hits and not tcl_rom_hits

    # Verify the exact 11 non-INT_SETUP/PMM neighbor immext hits in amss20.bin PF_X
    wbm_hits = scan_pf_x_immexts(fw, segs, 0xE0A34F80, 0xE0A35000)
    reo_hits = scan_pf_x_immexts(fw, segs, 0xE0A38500, 0xE0A38B40)
    tcl_hits = scan_pf_x_immexts(fw, segs, 0xE0A44080, 0xE0A440A0)
    all_neighbors = wbm_hits + reo_hits + tcl_hits
    assert len(all_neighbors) == 11, f"Expected 11 neighbor hits, got {len(all_neighbors)}"
    assert (11, 0x014C077C, 0x0E0A4E14, 0xE0A38500) in reo_hits  # PMM sleep REO2SW bit 8 save/restore
    assert (16, 0x0189F4B4, 0x0E0A5102, 0xE0A44080) in tcl_hits  # TCL base only; 0xe0a4408c/90 absent

    return {
        "amss20_ce_intsetup_hits": len(ce_hits),
        "amss20_reo_tcl_neighbor_hits": len(all_neighbors),
        "q6rom_reo_tcl_hits": len(reo_rom_hits) + len(tcl_rom_hits),
    }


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


def verify_hram_c24_c37() -> dict[str, Any]:
    """Verify HRAM C24..C37 (0x01480c10..0x01481ec8) contains live HTC/WMI message buffers."""
    b76 = parse_hram_from_log(BOOT76_LOG)
    b80 = parse_hram_from_log(BOOT80_LOG)
    s_hram = b"".join((SCAN_DIR / f"s_hram_{i:02d}.bin").read_bytes() for i in range(10))

    def s_word(va: int) -> int:
        return struct.unpack_from("<I", s_hram, va - HRAM_BASE)[0]

    # Shared static WMI/HTC CE2/CE3 buffer headers identical across Boot 76, Boot 80, Android
    for va, exp in ((0x01480D50, 0x00120000), (0x01480D80, 0x015C0002), (0x01480EE0, 0x00120000), (0x01480F00, 0x015C0002)):
        assert b76[va] == exp and b80[va] == exp and s_word(va) == exp

    # Transient WMI VDEV_START command & channel MHz differing vs Android s_hram
    assert b76[0x01481D48] == 0x00006002 and b80[0x01481D48] == 0x00006002 and s_word(0x01481D48) == 0x00013011
    assert b76[0x01481DD4] == 2462 and b76[0x01481DD8] == 2462
    assert b80[0x01481DD4] == 2412 and b80[0x01481DD8] == 2412
    assert s_word(0x01481DD4) == 0 and s_word(0x01481DD8) == 0

    return {
        "boot80_vdev_start_cmdid": "0x00006002",
        "boot76_freq_mhz": b76[0x01481DD4],
        "boot80_freq_mhz": b80[0x01481DD4],
        "htc_ep2_hdr_15c": "0x015c0002",
    }


def run_selftest() -> None:
    """Self-test repo-path guard, duplex-safe immext decoder, and ELF64 helper."""
    assert is_inside_repo(ROOT / "tools/_bad.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok.json")) is False
    assert decode_hexagon_immext(0x0E032904) is None  # Hexagon duplex [15:14]==0b00 must be rejected
    assert decode_hexagon_immext(0x0E035200) == 0xE0348000
    assert decode_hexagon_immext(0x0E037FFF) == 0xE03FFFC0
    assert decode_hexagon_immext(0x0E037038) == 0xE03C0E00
    assert decode_hexagon_immext(0x0E0A4E14) == 0xE0A38500


def run_checks() -> dict[str, Any]:
    """Run all 4 pure-offline closure checks."""
    fw = AMSS20_BIN.read_bytes()
    segs = parse_elf32_segments(fw)
    return {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "qmi_audit": verify_qmi_audit(fw),
        "phya0_closure": verify_phya0_closure(fw, segs),
        "intsetup_tcl_closure": verify_intsetup_and_tcl_closure(fw, segs),
        "hram_c24_c37_closure": verify_hram_c24_c37(),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Run all pure-offline QMI/PHYA0/INT_SETUP/HRAM checks")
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
            f"(mlo={report['qmi_audit']['cnss2_mlo_9bytes']}, "
            f"ce={report['qmi_audit']['cld3_ce_pipes_matched']}/{report['qmi_audit']['cld3_ce_services_matched']}, "
            f"phya0={report['phya0_closure']['amss20_phya0_immext_hits']}, "
            f"ce_int={report['intsetup_tcl_closure']['amss20_ce_intsetup_hits']}, "
            f"reo_tcl_neighbors={report['intsetup_tcl_closure']['amss20_reo_tcl_neighbor_hits']}, "
            f"hram_b80_mhz={report['hram_c24_c37_closure']['boot80_freq_mhz']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"Wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
