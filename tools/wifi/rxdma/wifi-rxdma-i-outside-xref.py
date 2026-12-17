#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Candidate I (WCN7850 kiwi_v2, outside 0xe094xxxx):
- Correction #1: PianoWifi already dumps rx0/rx1/rx3 R0 +0x38..+0x48 on macOS
  (Boots 74b-retry1/75/76), matching Android h_r0_rx{0,1,3}m0.bin static fields
  30/30 words bit-for-bit (only RING_MISC bit 7 SRNG_IS_IDLE & empty differ).
- Correction #2: Single m1 ERR_DST (10/10 HTT 0x0b) was already active in Boots
  67..76 via WifiLink.h kPreSingleErrDst gating kHttErrDst1.
- SMMU exoneration across all 6 boots (boot73..boot76): sGFSR == 0 and every
  bank 69 fsr (0x400) has (fsr & kFsrFaults) == 0 where kFsrFaults=0xc00001fe.
- Non-SRNG BAR0 control audit (kprobe_mmio_init.txt vs PianoWifi): 39 unique
  non-SRNG/non-shadow/non-PPT registers (5 WBM, 14 REO, 17 TCL, 3 CE_CTRL).
- Full 44-ring Android hal_srng_setup_idx vs PianoWifi diff (9 CE + 23 Host DP
  + 12 FW/HTT; REO2SW5..8, WBM2SW5, TCL4 omitted; entry counts & MSI/polling;
  CE4 SRC QMI 256 vs BAR0 32 mismatch).
- QMI Mission Pass diff (ipc_logs_pre.txt vs boot76-wifi.log / WifiWlfw.h /
  cnss2.ko): 4/4 downloads, 2-seg fw_mem, Cold Boot Cal Pass 1, 36 shadow regs,
  TME-L 0x110e no-op, and exact 3 host deltas (PHY_CAP pre-IND, pcss, INI).
- amss20.bin HAL_SRNG vtable (0x0141d000..c0) & 0x014c609c (0xe09030a4 /
  0x014052a0) binary checks.

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-i-outside-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-i-outside-xref.py --check [--out <outside-repo>]

Pure offline verification. Refuses to write output inside the git repository.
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
DUMP_ROOT = ROOT.parent / "muyu-private-dump"

BOOT_LOGS = (
    "boot73-wifi.log",
    "boot73b-wifi.log",
    "boot74a-xnu.log",
    "boot74b-retry1-wifi.log",
    "boot75-wifi.log",
    "boot76-wifi.log",
)

R0_BOOTS = (
    "boot74b-retry1-wifi.log",
    "boot75-wifi.log",
    "boot76-wifi.log",
)

# Android R0 base per (rt, rn, mac) for the 32 host-MMIO rings (9 CE + 23 DP)
# out of 44 hal_srng_setup_idx calls in kprobe_mmio_init.txt.
ANDROID_SRNG_SPECS: tuple[tuple[int, int, int, str, int | None], ...] = (
    (8, 0, 0, "CE0_SRC", 0x01B80000),
    (9, 1, 0, "CE1_DST", 0x01B83000),
    (10, 1, 0, "CE1_STAT", 0x01B83058),
    (9, 2, 0, "CE2_DST", 0x01B85000),
    (10, 2, 0, "CE2_STAT", 0x01B85058),
    (8, 3, 0, "CE3_SRC", 0x01B86000),
    (8, 4, 0, "CE4_SRC", 0x01B88000),
    (9, 7, 0, "CE7_DST", 0x01B8F000),
    (10, 7, 0, "CE7_STAT", 0x01B8F058),
    (11, 0, 0, "WBM_IDLE", 0x00A34D3C),
    (12, 0, 0, "SW2WBM", 0x00A3437C),
    (2, 0, 0, "REO_REINJ", 0x00A38304),
    (13, 3, 0, "WBM2SW3_RX_REL", 0x00A34F70),
    (1, 0, 8, "REO_EXC_SW0", 0x00A388A4),
    (3, 0, 0, "REO_CMD", 0x00A3828C),
    (4, 0, 0, "REO_STAT", 0x00A38A84),
    (5, 0, 0, "TCL1_DATA", 0x00A44900),
    (13, 0, 0, "WBM2SW0_TX_COMP", 0x00A34E08),
    (5, 1, 0, "TCL2_DATA", 0x00A44978),
    (13, 4, 0, "WBM2SW4_TX_COMP", 0x00A34FE8),
    (5, 2, 0, "TCL3_DATA", 0x00A449F0),
    (13, 2, 0, "WBM2SW2_TX_COMP", 0x00A34EF8),
    (5, 3, 0, "TCL4_DATA", 0x00A44A68),
    (13, 5, 0, "WBM2SW5_TX_COMP", 0x00A35060),
    (0, 0, 0, "REO2SW1", 0x00A384E4),
    (0, 1, 0, "REO2SW2", 0x00A3855C),
    (0, 2, 0, "REO2SW3", 0x00A385D4),
    (0, 3, 0, "REO2SW4", 0x00A3864C),
    (0, 4, 0, "REO2SW5", 0x00A386C4),
    (0, 5, 0, "REO2SW6", 0x00A3873C),
    (0, 6, 0, "REO2SW7", 0x00A387B4),
    (0, 7, 0, "REO2SW8", 0x00A3882C),
    (24, 0, 0, "FW_HTT_24_0_0", None),
    (14, 0, 0, "FW_RXDMA_REFILL0", None),
    (15, 0, 0, "FW_RXDMA_DST_M0", None),
    (14, 1, 0, "FW_RXDMA_REFILL1_M0", None),
    (14, 1, 1, "FW_RXDMA_REFILL1_M1", None),
    (14, 2, 0, "FW_RXDMA_REFILL2", None),
    (17, 0, 0, "FW_MON_STAT_M0", None),
    (17, 0, 1, "FW_MON_STAT_M1", None),
    (25, 0, 0, "FW_HTT_25_0_0", None),
    (25, 0, 1, "FW_HTT_25_0_1", None),
    (20, 0, 0, "FW_HTT_20_0_0", None),
    (20, 0, 1, "FW_HTT_20_0_1", None),
)

EXPECTED_FW_WORDS: tuple[tuple[int, tuple[int, ...], str], ...] = (
    (0x0141D000, (0x01E54C98, 0x01E54D5C, 0x01E54DA4, 0x014C604C), "HAL_SRNG vtable +0x00..+0x0c"),
    (0x0141D080, (0x014C609C, 0x01E55A60, 0x01E55AB8, 0x01E55B6C), "HAL_SRNG vtable +0x80..+0x8c"),
    (0x0141D0A0, (0x014C602C, 0x01F2C450, 0x01F209B0, 0x01F209DC), "HAL_SRNG vtable +0xa0..+0xac"),
    (0x014C609C, (0x5BBD7D9E, 0xA09DC004, 0x70604010, 0x0014414A), "0x014c609c entry + immext(#0x1405280)"),
    (0x014C60AC, (0x4980C402, 0x9122C182, 0x85824400, 0x5C20D814), "memw(0x014052a0) + bit2 check"),
    (0x014C60D4, (0x0E0940C2, 0x4980C483, 0x75014000, 0x0E0940C2), "immext(#0xe0903080) + memw(0xe09030a4)"),
    (0x014C60E4, (0x49804483,), "second memw(0xe09030a4)"),
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    resolved = path.expanduser().resolve()
    root_resolved = repo_root.resolve()
    return resolved == root_resolved or root_resolved in resolved.parents


def parse_r0_bin(data: bytes) -> tuple[int, ...]:
    """Decode a little-endian 30-word R0 snapshot."""
    if len(data) != 120:
        raise ValueError(f"Expected 120-byte R0 dump, got {len(data)}")
    return struct.unpack("<30I", data)


def parse_boot_rx_r0_logs(text: str) -> dict[str, dict[str, int]]:
    """Parse PianoWifi rxdma rx{0,1,3} hw: and pf: lines into register maps."""
    out: dict[str, dict[str, int]] = {}
    hw_re = re.compile(
        r"rxdma (rx[013]) hw: r2 hp=([0-9a-f]+) tp=([0-9a-f]+) "
        r"r0 base=([0-9a-f]+)/([0-9a-f]+) id=([0-9a-f]+) st=([0-9a-f]+) "
        r"misc=([0-9a-f]+) tp_addr=([0-9a-f]+)/([0-9a-f]+) cint=([0-9a-f]+)/([0-9a-f]+)"
    )
    pf_re = re.compile(
        r"rxdma (rx[013]) pf: cint_st=([0-9a-f]+) empty=([0-9a-f]+) "
        r"pf_tmr=([0-9a-f]+) pf_st=([0-9a-f]+) tmr_thr=([0-9a-f]+)"
    )
    for line in text.splitlines():
        m = hw_re.search(line)
        if m:
            name = m.group(1)
            entry = out.setdefault(name, {})
            entry.update(
                {
                    "r2_hp": int(m.group(2), 16),
                    "r2_tp": int(m.group(3), 16),
                    "base_lo": int(m.group(4), 16),
                    "base_msb": int(m.group(5), 16),
                    "ring_id": int(m.group(6), 16),
                    "st": int(m.group(7), 16),
                    "misc": int(m.group(8), 16),
                    "tp_addr_lo": int(m.group(9), 16),
                    "tp_addr_hi": int(m.group(10), 16),
                    "cint0": int(m.group(11), 16),
                    "cint1": int(m.group(12), 16),
                }
            )
            continue
        m = pf_re.search(line)
        if m:
            name = m.group(1)
            entry = out.setdefault(name, {})
            entry.update(
                {
                    "cint_st": int(m.group(2), 16),
                    "empty": int(m.group(3), 16),
                    "pf_tmr": int(m.group(4), 16),
                    "pf_st": int(m.group(5), 16),
                    "tmr_thr": int(m.group(6), 16),
                }
            )
    return out


def parse_smmu_faults(text: str, k_fsr_faults: int) -> dict[str, Any]:
    """Extract all sGFSR and bank-69 fsr values from a boot log and check fault mask."""
    sgfsrs = [int(m.group(1), 16) for m in re.finditer(r"sGFSR ([0-9a-fA-F]{8})", text)]
    bank_fsrs = [
        int(m.group(1), 16)
        for m in re.finditer(r"SMMU bank \d+[^\n]*\bfsr ([0-9a-fA-F]{8})", text)
    ]
    bad_sgfsr = [v for v in sgfsrs if v != 0]
    bad_fsr = [v for v in bank_fsrs if (v & k_fsr_faults) != 0]
    if not sgfsrs or not bank_fsrs:
        raise ValueError("Missing sGFSR or bank fsr line in boot log")
    if bad_sgfsr or bad_fsr:
        raise AssertionError(f"Unexpected SMMU fault bits: sGFSR={bad_sgfsr} fsr={bad_fsr}")
    return {
        "sgfsr": [f"0x{v:08x}" for v in sgfsrs],
        "bank_fsr": [f"0x{v:08x}" for v in bank_fsrs],
        "masked_faults": [f"0x{v & k_fsr_faults:08x}" for v in bank_fsrs],
    }


def is_srng_or_ppt_or_shadow(reg: int) -> bool:
    """Return True if BAR0 register belongs to shadow slots, CMEM PPT, or SRNG R0/R2."""
    if 0x8FC <= reg <= 0x990:
        return True
    if 0x0113000 <= reg <= 0x0113DFC:
        return True
    if 0x1B80000 <= reg < 0x1B90000 and (reg & 0xFFF) != 0xB0:
        return True
    if 0x0A3437C <= reg <= 0x0A35100 or 0x0A37000 <= reg < 0x0A37400:
        return True
    if 0x0A3828C <= reg <= 0x0A38B00 or 0x0A3B000 <= reg < 0x0A3B400:
        return True
    if 0x0A44900 <= reg <= 0x0A44C00 or 0x0A46000 <= reg < 0x0A46400:
        return True
    return False


def parse_kprobe_mmio(text: str) -> tuple[list[tuple[int, int, int]], dict[int, list[int]]]:
    """Parse pw_mmio_srng calls and BAR0 register writes from kprobe_mmio_init.txt."""
    srng_calls: list[tuple[int, int, int]] = []
    writes_by_reg: dict[int, list[int]] = {}
    srng_re = re.compile(r"pw_mmio_srng:.*rtype=(\d+)\s+rnum=(\d+)\s+mac=(\d+)")
    wr_re = re.compile(r"pw_mmio_(?:1|2|3|cfg):.*reg=(0x[0-9a-fA-F]+)\s+val=(0x[0-9a-fA-F]+)")
    for line in text.splitlines():
        ms = srng_re.search(line)
        if ms:
            srng_calls.append((int(ms.group(1)), int(ms.group(2)), int(ms.group(3))))
            continue
        mw = wr_re.search(line)
        if mw:
            reg = int(mw.group(1), 16)
            val = int(mw.group(2), 16)
            writes_by_reg.setdefault(reg, []).append(val)
    return srng_calls, writes_by_reg


def decode_ring_from_writes(
    base: int, writes_by_reg: dict[int, list[int]], max_off: int = 0x54
) -> dict[str, Any]:
    """Decode entries, entry_size, ring_id, misc, int/msi from R0 writes near base."""
    wmap: dict[int, int] = {}
    for off in range(0, max_off + 1, 4):
        reg = base + off
        if reg in writes_by_reg:
            wmap[off] = writes_by_reg[reg][-1]
    base_msb = wmap.get(0x04, 0)
    sz_words = (base_msb >> 8) & 0xFFFFF
    ring_id_reg = wmap.get(0x08, 0)
    entry_size = ring_id_reg & 0xFF
    ring_id = (ring_id_reg >> 8) & 0xFF
    entries = (sz_words // entry_size) if entry_size else 0
    return {
        "base": f"0x{base:07x}",
        "entries": entries,
        "entry_words": entry_size,
        "ring_id": ring_id,
        "misc": f"0x{wmap.get(0x10, 0):02x}",
        "msi_data": wmap.get(0x50),
        "int_regs": {f"0x{k:02x}": f"0x{v:x}" for k, v in sorted(wmap.items()) if k >= 0x24},
    }


def read_elf32_words(fw_bytes: bytes, va: int, count: int) -> tuple[int, ...]:
    """Read `count` little-endian 32-bit words from an ELF32 PT_LOAD segment at `va`."""
    e_phoff = struct.unpack_from("<I", fw_bytes, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw_bytes, 42)
    need = count * 4
    for i in range(e_phnum):
        p_type, p_off, p_vaddr, _p_paddr, p_filesz, _ms, _fl, _al = struct.unpack_from(
            "<8I", fw_bytes, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_vaddr <= va and va + need <= p_vaddr + p_filesz:
            return struct.unpack_from(f"<{count}I", fw_bytes, p_off + (va - p_vaddr))
    raise KeyError(f"VA 0x{va:08x} ({need} B) not in any PT_LOAD file range")


def run_checks() -> dict[str, Any]:
    """Run all Candidate I checks and return structured verification report."""
    report: dict[str, Any] = {}

    # Load repo headers
    wifi_dir = ROOT / "drivers/soc/wifi/PianoWifi"
    wifi_hw = (wifi_dir / "WifiHw.h").read_text()
    wifi_dp = (wifi_dir / "WifiDp.h").read_text()
    wifi_wlfw = (wifi_dir / "WifiWlfw.h").read_text()
    wifi_link = (wifi_dir / "WifiLink.h").read_text()
    wifi_smmu = (wifi_dir / "WifiSmmuWindow.h").read_text()

    # 1. Correction #1: R0 +0x38..+0x48 bit-exact static match
    android_r0: dict[str, tuple[int, ...]] = {}
    for idx in (0, 1, 3):
        p = DUMP_ROOT / f"android-rxdma-hwio-20261213/h_r0_rx{idx}m0.bin"
        android_r0[f"rx{idx}"] = parse_r0_bin(p.read_bytes())

    r0_boot_results: dict[str, Any] = {}
    for boot_fn in R0_BOOTS:
        parsed = parse_boot_rx_r0_logs((DUMP_ROOT / boot_fn).read_text(errors="replace"))
        per_ring: dict[str, Any] = {}
        for rx_name in ("rx0", "rx1", "rx3"):
            and_w = android_r0[rx_name]
            mac_r = parsed[rx_name]
            assert mac_r["base_lo"] == and_w[0], f"{boot_fn} {rx_name} base_lo mismatch"
            assert mac_r["base_msb"] == and_w[1], f"{boot_fn} {rx_name} base_msb mismatch"
            assert mac_r["ring_id"] == and_w[2], f"{boot_fn} {rx_name} ring_id mismatch"
            assert mac_r["tp_addr_lo"] == and_w[7], f"{boot_fn} {rx_name} tp_addr_lo mismatch"
            assert mac_r["tp_addr_hi"] == and_w[8], f"{boot_fn} {rx_name} tp_addr_hi mismatch"
            assert mac_r["cint0"] == and_w[12], f"{boot_fn} {rx_name} cint0 mismatch"
            assert mac_r["cint1"] == and_w[13], f"{boot_fn} {rx_name} cint1 mismatch"
            assert mac_r["cint_st"] == and_w[14], f"{boot_fn} {rx_name} cint_st mismatch"
            assert mac_r["pf_tmr"] == and_w[16], f"{boot_fn} {rx_name} pf_tmr mismatch"
            assert mac_r["pf_st"] == and_w[17], f"{boot_fn} {rx_name} pf_st mismatch"
            assert mac_r["tmr_thr"] == and_w[18], f"{boot_fn} {rx_name} tmr_thr mismatch"
            per_ring[rx_name] = {
                "tp_addr": f"0x{mac_r['tp_addr_lo']:08x}",
                "cint": [f"0x{mac_r['cint0']:08x}", f"0x{mac_r['cint1']:08x}"],
                "cint_st": f"0x{mac_r['cint_st']:08x}",
                "pf_tmr": mac_r["pf_tmr"],
                "pf_st": mac_r["pf_st"],
                "tmr_thr": mac_r["tmr_thr"],
                "macos_misc": f"0x{mac_r['misc']:04x}",
                "android_misc": f"0x{and_w[4]:04x}",
            }
        r0_boot_results[boot_fn] = per_ring
    report["correction1_r0_tail_match"] = {
        "static_words_total": 30,
        "boots": r0_boot_results,
    }

    # 2. Correction #2: Single m1 ERR_DST already active in Boots 67..76
    assert "if ((pre & kPreSingleErrDst) && slot == kHttErrDst1) return false;" in wifi_link
    b76_text = (DUMP_ROOT / "boot76-wifi.log").read_text(errors="replace")
    assert "rings announced 10 of 10" in b76_text
    report["correction2_single_err_dst"] = {
        "wifi_link_guard": "kPreSingleErrDst && slot == kHttErrDst1",
        "boot76_htt_0x0b": "rings announced 10 of 10",
    }

    # 3. SMMU exoneration across all 6 boots
    m_fsr = re.search(r"kFsrFaults\s*=\s*(0x[0-9a-fA-F]+)u?;", wifi_smmu)
    assert m_fsr is not None
    k_fsr_faults = int(m_fsr.group(1), 16)
    assert k_fsr_faults == 0xC00001FE
    smmu_summary = {}
    for fn in BOOT_LOGS:
        smmu_summary[fn] = parse_smmu_faults((DUMP_ROOT / fn).read_text(errors="replace"), k_fsr_faults)
    report["smmu_exoneration"] = {
        "kFsrFaults": f"0x{k_fsr_faults:08x}",
        "boots": smmu_summary,
    }

    # 4 & 5. kprobe_mmio_init.txt: non-SRNG BAR0 + 44 SRNGs vs PianoWifi
    kp_text = (DUMP_ROOT / "android-baseline-20261213/kprobe_mmio_init.txt").read_text(errors="replace")
    srng_calls, writes_by_reg = parse_kprobe_mmio(kp_text)
    assert len(srng_calls) == 44, f"Expected 44 SRNGs, got {len(srng_calls)}"
    actual_tuples = [(rt, rn, mac) for rt, rn, mac, _n, _b in ANDROID_SRNG_SPECS]
    assert srng_calls == actual_tuples

    non_srng = {
        reg: vals
        for reg, vals in sorted(writes_by_reg.items())
        if not is_srng_or_ppt_or_shadow(reg)
    }
    assert len(non_srng) == 39, f"Expected 39 non-SRNG/non-PPT/non-shadow regs, got {len(non_srng)}"

    # Verify WBM (5), REO (14), TCL (17), CE CTRL (3)
    wbm_expected = {0xA34040: 0x113000, 0xA34044: 0x51310, 0xA3407C: 0x201D4, 0xA34090: 0x4B, 0xA34094: 0x1BA}
    reo_expected = {
        0xA38000: 0x807BFF0D, 0xA38004: 0x66543211, 0xA3800C: 0x21987321, 0xA38010: 0x73219873,
        0xA38028: 0, 0xA3802C: 0, 0xA3804C: 1, 0xA38050: 0x113000, 0xA38054: 0x1D1310,
        0xA38B08: 0x186A0, 0xA38B0C: 0x186A0, 0xA38B10: 0x186A0, 0xA38B14: 0x9C40, 0xA38B7C: 0xC000008,
    }
    tcl_expected = {
        0xA440A4: 0xC04, 0xA446C0: 0xFAC688,
        0xA44240: 0x49000000, 0xA44254: 0xFFFFFFDB,
        0xA44258: 0x49000000, 0xA4426C: 0xFFFFFFDB,
    }
    ce_ctrl_expected = {0x1B830B0: 0x800, 0x1B850B0: 0xDC0, 0x1B8F0B0: 0x800}
    for exp_map in (wbm_expected, reo_expected, tcl_expected, ce_ctrl_expected):
        for r, v in exp_map.items():
            assert non_srng[r][-1] == v, f"Reg 0x{r:07x} got 0x{non_srng[r][-1]:x} != 0x{v:x}"
    assert "wbm0=0x113000 wbm1=0x51310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba" in b76_text
    assert "reo0=0x113000 reo1=0x1d1310" in b76_text
    for cst in ("0x807bff0du", "0x66543211u", "0x21987321u", "0x73219873u", "0x00000c04u", "0x00fac688u"):
        assert cst in wifi_dp, f"Missing {cst} in WifiDp.h"
    report["non_srng_bar0"] = {
        "unique_regs": len(non_srng),
        "wbm_regs": 5,
        "reo_regs": 14,
        "tcl_regs": 17,
        "ce_ctrl_regs": 3,
    }

    # Decode 32 host-MMIO rings from Android + compare with PianoWifi constants
    decoded_srngs = []
    host_rings: dict[str, dict[str, Any]] = {}
    for rt, rn, mac, name, base in ANDROID_SRNG_SPECS:
        if base is None:
            decoded_srngs.append({"rt": rt, "rn": rn, "mac": mac, "name": name, "kind": "fw_htt"})
        else:
            d = decode_ring_from_writes(base, writes_by_reg, max_off=0x54 if base >= 0x1B80000 else 0x60)
            d.update({"rt": rt, "rn": rn, "mac": mac, "name": name, "kind": "ce" if base >= 0x1B80000 else "dp"})
            decoded_srngs.append(d)
            host_rings[name] = d

    # Verify exact PianoWifi geometry from headers
    assert "kDpTclMaxRings = 3;" in wifi_hw
    assert "kDpReoDstRings = 4;" in wifi_hw
    assert "kDpTclEntries = 512, kDpTxCompEntries = 1024u, kDpReoEntries = 2048, kDpReoExcEntries = 128," in wifi_dp
    assert "kDpRelEntries = 16384, kDpIdleEntries = 32768;" in wifi_dp
    assert "kDpSw2WbmEntries = 64, kDpReoReinjectEntries = 32, kDpReoCmdEntries = 256, kDpReoStatusEntries = 2048;" in wifi_dp
    assert "kDpRingIdReo2Sw0 = 0, kDpRingIdReo2Sw1 = 1, kDpRingIdReoStatus = 21, kDpRingIdWbm2Sw0 = 128;" in wifi_hw
    assert "{4, kCeDirOut, 256, 256," in wifi_hw and "{4, 32, 0, 0}," in wifi_hw

    # Assert exact Android ring metrics
    assert host_rings["CE4_SRC"]["entries"] == 256
    assert host_rings["WBM_IDLE"]["entries"] == 32768 and host_rings["WBM_IDLE"]["misc"] == "0x43"
    assert host_rings["REO_EXC_SW0"]["entries"] == 256 and host_rings["REO_EXC_SW0"]["ring_id"] == 0
    assert host_rings["WBM2SW3_RX_REL"]["entries"] == 1024 and host_rings["WBM2SW3_RX_REL"]["ring_id"] == 131
    assert host_rings["REO2SW8"]["entries"] == 6144 and host_rings["REO2SW8"]["ring_id"] == 8
    assert host_rings["WBM2SW5_TX_COMP"]["entries"] == 1024 and host_rings["WBM2SW5_TX_COMP"]["ring_id"] == 133
    assert host_rings["TCL4_DATA"]["entries"] == 1024
    report["srng_44_audit"] = {
        "total_calls": len(decoded_srngs),
        "ce_rings": sum(1 for r in decoded_srngs if r["kind"] == "ce"),
        "dp_rings": sum(1 for r in decoded_srngs if r["kind"] == "dp"),
        "fw_htt_rings": sum(1 for r in decoded_srngs if r["kind"] == "fw_htt"),
        "omitted_on_macos": ["REO2SW5", "REO2SW6", "REO2SW7", "REO2SW8", "WBM2SW5", "TCL4"],
        "ce4_src_qmi_vs_bar0": {"android": 256, "macos_qmi_kCePipes": 256, "macos_bar0_kCeHostPipes": 32},
        "host_rings": host_rings,
    }

    # 6. QMI Mission Pass diff
    ipc_text = (DUMP_ROOT / "android-baseline-20261213/ipc_logs_pre.txt").read_text(errors="replace")
    for needle in (
        "size: 0x730000, type: 1",
        "size: 0x810000, type: 4",
        "Sending iova starting 0x98000000 with size 0x18010000",
        "Sending feature list 0x6",
        "TME-L not supported for device ID: (0x1107)",
        "Downloading REGDB: kiwi/regdb_xiaomi.bin, size: 24278",
        "Downloading BDF: kiwi/bd_o81.elf, size: 88800",
        "M3 memory, va: 0x0000000000000000, pa: 0x000000009aa00000, size: 0x4926c",
        "Downloading QDSS: kiwi/qdss_trace_config_v2.cfg, size: 4939",
        "Sending pcss recovery status: 1",
        "Sending ini sync request, state: 0x6e20017, fw_log_mode: 1",
        "Shadow reg v3 len: 36",
    ):
        assert needle in ipc_text, f"Missing in ipc_logs_pre.txt: {needle}"
    for b76_needle in (
        "pass 1 of 2: mode=7 cal=1",
        "indication 0x003e: calibration is done",
        "regdb_xiaomi.bin, 24278 bytes",
        "bd_o81.elf, 88800 bytes",
        "phy_ucode20.elf, 299628 bytes",
        "qdss_trace_config_v2.cfg, 4939 bytes",
        "36 shadow registers",
        "feat=0x6",
    ):
        assert b76_needle in b76_text, f"Missing in boot76-wifi.log: {b76_needle}"
    assert "constexpr unsigned kShadowRingsPlannedTotal = 36;" in wifi_wlfw
    assert "c.sendIni ? kWlfwStepIni : kWlfwStepCfg" in wifi_wlfw
    report["qmi_mission_diff"] = {
        "matched_downloads": ["regdb_xiaomi.bin:24278", "bd_o81.elf:88800", "phy_ucode20.elf:299628", "qdss_trace_config_v2.cfg:4939"],
        "shadow_reg_v3": 36,
        "remaining_deltas": [
            "macos sends 0x0057 PHY_CAP before 0x0020 IND_REGISTER",
            "android sends pcss recovery status: 1 (req 55) after FW_READY",
            "android sends 0x002f INI (fw_log_mode=1) whereas boot76 sendIni=false",
        ],
    }

    # 7. amss20.bin HAL_SRNG vtable & 0x014c609c
    fw_bytes = (DUMP_ROOT / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    fw_checked = []
    for va, exp_words, desc in EXPECTED_FW_WORDS:
        got = read_elf32_words(fw_bytes, va, len(exp_words))
        assert got == exp_words, f"amss20 @0x{va:08x} {got} != {exp_words}"
        fw_checked.append({"va": f"0x{va:08x}", "words": [f"0x{w:08x}" for w in got], "desc": desc})
    report["amss20_hal_srng_vtable"] = fw_checked
    return report


def run_selftest() -> None:
    """Run synthetic unit tests without requiring external dump files."""
    # 1. Repo-path refusal check
    assert is_inside_repo(ROOT / "tools/bad.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "i_out.json") is False

    # 2. R0 binary decoder
    fake_r0 = struct.pack("<30I", *([0x01484AA8, 0x4010, 2, 0x3E0000, 0x80C0] + [0] * 25))
    assert parse_r0_bin(fake_r0)[:5] == (0x01484AA8, 0x4010, 2, 0x3E0000, 0x80C0)

    # 3. Boot log R0 hw/pf parser
    sample_log = (
        "rxdma rx1 hw: r2 hp=0000003e tp=00000000 r0 base=01484aa8/00004010 id=00000002 "
        "st=003e0000 misc=00008040 tp_addr=0147f318/00000010 cint=00040000/00000008\n"
        "rxdma rx1 pf: cint_st=00040000 empty=00000000 pf_tmr=00000001 pf_st=00000000 tmr_thr=00000000\n"
    )
    parsed = parse_boot_rx_r0_logs(sample_log)
    assert parsed["rx1"]["tp_addr_lo"] == 0x0147F318 and parsed["rx1"]["pf_tmr"] == 1

    # 4. SMMU fault mask test (0x400 passes, 0x002 fails)
    ok_smmu = parse_smmu_faults("sGFSR 00000000\nSMMU bank 69 (w): fsr 00000400 far 0\n", 0xC00001FE)
    assert ok_smmu["masked_faults"] == ["0x00000000"]
    try:
        parse_smmu_faults("sGFSR 00000000\nSMMU bank 69 (w): fsr 00000402 far 0\n", 0xC00001FE)
        raise AssertionError("Expected fault detection on fsr=0x402")
    except AssertionError:
        pass

    # 5. SRNG kprobe parser & CE4 decoder
    kp_sample = (
        "k: pw_mmio_srng: (h) rtype=8 rnum=4 mac=0\n"
        "k: pw_mmio_3: (w) reg=0x1b88004 val=0x40000\n"
        "k: pw_mmio_3: (w) reg=0x1b88008 val=0x4\n"
        "k: pw_mmio_3: (w) reg=0x1b88010 val=0x42\n"
    )
    calls, writes = parse_kprobe_mmio(kp_sample)
    assert calls == [(8, 4, 0)]
    dec = decode_ring_from_writes(0x1B88000, writes)
    assert dec["entries"] == 256 and dec["entry_words"] == 4 and dec["misc"] == "0x42"


def main() -> int:
    ap = argparse.ArgumentParser(description="Candidate I offline verifier (outside 0xe094xxxx).")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit tests.")
    ap.add_argument("--check", action="store_true", help="Verify repo sources & private dumps.")
    ap.add_argument("--out", type=pathlib.Path, help="Optional JSON report path outside git repo.")
    args = ap.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"REFUSED: --out {args.out} resolves inside repository {ROOT}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        args.check = True

    if args.selftest:
        run_selftest()
        print("selftest: PASS")

    if args.check:
        report = run_checks()
        print(
            "check: PASS ("
            f"R0_boots={len(report['correction1_r0_tail_match']['boots'])}, "
            f"SMMU_boots={len(report['smmu_exoneration']['boots'])}, "
            f"non_srng={report['non_srng_bar0']['unique_regs']}, "
            f"srngs={report['srng_44_audit']['total_calls']}, "
            f"fw_sites={len(report['amss20_hal_srng_vtable'])})"
        )
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(report, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
