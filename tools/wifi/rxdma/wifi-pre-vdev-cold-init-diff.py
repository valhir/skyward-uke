#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline 1:1 diff verifier for Android Mission (con_mode=0) pre-VDEV_CREATE
cold initialization across all 4 wire layers (QMI, host BAR0 DP/CE MMIO, HTT H2T,
and WMI + amss20.bin handler audit) vs PianoWifi and boot76-wifi.log.

Usage:
    python3 tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py --selftest
    python3 tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository.
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_BASELINE_DIR = ROOT.parent / "muyu-private-dump/android-baseline-20261213"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"
PIANOWIFI_DIR = ROOT / "drivers/soc/wifi/PianoWifi"

# Layer 1: QMI parity markers
IPC_QMI_MARKERS: tuple[str, ...] = (
    "Calibration done is 1",
    "Sending iova starting 0x98000000 with size 0x18010000",
    "Sending feature list 0x6",
    "Downloading QDSS: kiwi/qdss_trace_config_v2.cfg, size: 4939",
    "fw_log_mode: 1",
    "Shadow reg v3 len: 36",
)

BOOT76_QMI_MARKERS: tuple[str, ...] = (
    "starting cold-boot calibration pass (pass 1 of 2: mode=7 cal=1)",
    "step 520: calibration",
    "iova: window 0x98000000 + 128 MiB",
    "regdb_xiaomi.bin, 24278 bytes",
    "bd_o81.elf",
    "88800",
    "phy_ucode20.elf",
    "qdss_trace_config_v2.cfg",
    "4939",
    "shadow 36",
)

# Layer 2: BAR0 MMIO 64 KiB block totals
EXPECTED_MMIO_BLOCKS: dict[int, int] = {
    0x00000000: 2605,
    0x00110000: 224,
    0x00A30000: 280,
    0x00A40000: 64,
    0x01B80000: 132,
}

EXPECTED_IDLE_LINK_WRITES: tuple[tuple[int, int], ...] = (
    (0x00A34D4C, 0x00000080),
    (0x00A34D40, 0x01000000),
    (0x00A34D44, 0x00000002),
    (0x00A34D4C, 0x00000043),
    (0x00000940, 0x0000FFFE),
)

# Layer 3: HTT 0x0b expected sequence (w0, w3, w11, w12, role)
EXPECTED_HTT_0B: tuple[tuple[int, int, int, int, str], ...] = (
    (0x0205000B, 0x00028000, 0x00400000, 0x00000400, "SW_TO_SW"),  # rid=5 refill0
    (0x0206000B, 0x00028000, 0x00400000, 0x00000400, "SW_TO_SW"),  # rid=6 refill1
    (0x0109010B, 0x02044000, 0x00010000, 0x00001000, "SW_TO_HW"),  # rid=9 tx_mon_buf m1
    (0x0100010B, 0x02022000, 0x00400000, 0x00000400, "SW_TO_HW"),  # rid=0 mac_buf m1
    (0x0007010B, 0x00082000, 0x00010008, 0x00000000, "HW_TO_SW"),  # rid=7 err_dst m1
    (0x0101010B, 0x02020800, 0x00400002, 0x00000100, "SW_TO_HW"),  # rid=1 mon_status m1
    (0x000A010B, 0x00042000, 0x00000000, 0x00000000, "HW_TO_SW"),  # rid=10 tx_mon_dst m1
    (0x0100020B, 0x02022000, 0x00400000, 0x00000400, "SW_TO_HW"),  # rid=0 mac_buf m2
    (0x0101020B, 0x02020800, 0x00400002, 0x00000100, "SW_TO_HW"),  # rid=1 mon_status m2
    (0x000A020B, 0x00042000, 0x00000000, 0x00000000, "HW_TO_SW"),  # rid=10 tx_mon_dst m2
)

# Layer 4: Mission pre-VDEV_CREATE WMI counts & params
EXPECTED_MISSION_PRE_VDEV_WMI_COUNTS: dict[int, int] = {
    0x00001: 1,
    0x0A005: 1,
    0x04034: 2,
    0x1D01F: 5,
    0x04003: 5,
    0x04031: 14,
    0x03003: 1,
    0x03007: 1,
    0x3E001: 1,
    0x0E003: 1,
}

EXPECTED_PRE_HTT_PDEV_PARAMS: tuple[tuple[int, int, int], ...] = (
    (0x1D01F, 0x94, 0x1),
    (0x1D01F, 0x8B, 0x1),
    (0x1D01F, 0x96, 0x0),
    (0x1D01F, 0x4D, 0x0),
    (0x1D01F, 0x6D, 0xF),
    (0x1D01F, 0xD5, 0x0),
    (0x1D01F, 0x90, 0x0),
    (0x1D01F, 0x91, 0x0),
    (0x1D01F, 0x25, 0x1),
    (0x1D01F, 0xE5, 0x0),
    (0x04003, 0xCA, 0x1),
    (0x04003, 0xCF, 0x0),
)

EXPECTED_POST_HTT_PDEV_PARAMS: tuple[tuple[int, int, int], ...] = (
    (0x1D01F, 0xA4, 0x0),
    (0x1D01F, 0xA5, 0x0),
    (0x1D01F, 0xC1, 0x3C),
    (0x1D01F, 0xC2, 0x78),
    (0x04003, 0x2C, 0x1),
    (0x04003, 0x9A, 0x5),
    (0x04003, 0x9B, 0x1),
    (0x1D01F, 0x03, 0x11E),
    (0x1D01F, 0x04, 0x11E),
    (0x1D01F, 0x9C, 0x1),
    (0x1D01F, 0x99, 0x0),
)

# Section 5: amss20.bin ELF32 (phdr_idx, va, expected_u32) anchors
AMSS_HANDLER_ANCHORS: tuple[tuple[str, int, int, int], ...] = (
    ("wmi_pdev_dispatch", 16, 0x018207B4, 0x88C14884),
    ("pdev_set_param_master", 16, 0x018283D8, 0x5B516BE2),
    ("hal_reo_enable", 16, 0x01888AC4, 0x8D207005),
    ("multi_pdev_vdev_set_param", 16, 0x01983810, 0x5B2651E4),
    ("wmi_0x3007_adapt_dwell", 16, 0x01990F54, 0x73226020),
    ("wmi_0x3e001_twt_enable", 16, 0x019E947C, 0x5B1963AE),
    ("wmi_0x0e003_egap_conf", 16, 0x019DFB94, 0x5B1A7022),
    ("wal_pdev_set_param", 7, 0x0136CC1C, 0x5BE947D6),
    ("tbl_0x4002_pdev_dispatch", 13, 0x0151F6D8, 0x018207B4),
    ("tbl_0x4031_action_oui", 13, 0x0151F90C, 0x018207B4),
    ("tbl_0x0e003_egap", 17, 0x01A61078, 0x019DFB94),
    ("tbl_0x3003_scan_chan", 18, 0x01A6CE50, 0x019909EC),
    ("tbl_0x3007_adapt_dwell", 18, 0x01A6CE74, 0x01990F54),
    ("tbl_0x1d01f_multi_param", 18, 0x01A7BD98, 0x01983810),
    ("tbl_0x3e001_twt_enable", 18, 0x01A7C848, 0x019E947C),
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf_loads(elf: bytes) -> list[tuple[int, int, int, int, int]]:
    """Parse ELF32 PT_LOAD headers as (phdr_idx, vaddr, offset, filesz, flags)."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("Expected little-endian ELF32 image")
    (e_phoff,) = struct.unpack_from("<I", elf, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf, 42)
    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _paddr, p_filesz, _memsz, p_flags, _align = struct.unpack_from(
            "<8I", elf, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
            segs.append((i, p_vaddr, p_offset, p_filesz, p_flags))
    return segs


def read_elf_u32_seg(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], phdr_idx: int, va: int
) -> int:
    """Read little-endian u32 at va from explicit PT_LOAD phdr_idx."""
    for idx, vaddr, offset, filesz, _flags in segs:
        if idx == phdr_idx:
            if not (vaddr <= va <= vaddr + filesz - 4):
                raise ValueError(f"VA 0x{va:08x} out of range for seg{phdr_idx}")
            return struct.unpack_from("<I", elf, offset + (va - vaddr))[0]
    raise ValueError(f"PT_LOAD seg{phdr_idx} not found")


def decode_true_immext(word: int) -> int | None:
    """Decode genuine Hexagon immext upper-26-bit base if parse_bits != 0 duplex."""
    if (word >> 28) != 0:
        return None
    if ((word >> 14) & 3) not in (1, 2):
        return None
    imm26 = ((word & 0x0FFF0000) >> 2) | (word & 0x3FFF)
    return imm26 << 6


def scan_e0_immext_in_range(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], phdr_idx: int, start_va: int, end_va: int
) -> list[tuple[int, int]]:
    """Return [(va, base_val)] for 0xe0xxxxxx true Hexagon immext in [start_va, end_va)."""
    seg = next((s for s in segs if s[0] == phdr_idx), None)
    if seg is None:
        raise ValueError(f"PT_LOAD seg{phdr_idx} not found")
    _idx, vaddr, offset, filesz, _flags = seg
    if start_va < vaddr or end_va > vaddr + filesz:
        raise ValueError(f"Range [0x{start_va:08x}, 0x{end_va:08x}) exceeds seg{phdr_idx}")
    hits: list[tuple[int, int]] = []
    for va in range(start_va, end_va, 4):
        (ins,) = struct.unpack_from("<I", elf, offset + (va - vaddr))
        val = decode_true_immext(ins)
        if val is not None and 0xE0000000 <= val < 0xE1000000:
            hits.append((va, val))
    return hits


def parse_mmio_writes(text: str) -> dict[str, Any]:
    """Parse hal_write32_mb reg/val lines from kprobe_mmio_init.txt."""
    block_counts: Counter[int] = Counter()
    shadow_offs: dict[int, list[int]] = {}
    idle_writes: list[tuple[int, int]] = []
    total = 0
    for ln in text.splitlines():
        m = re.search(r"reg=(0x[0-9a-fA-F]+)\s+val=(0x[0-9a-fA-F]+)", ln)
        if not m:
            continue
        reg = int(m.group(1), 16)
        val = int(m.group(2), 16)
        total += 1
        block_counts[reg & 0xFFFF0000] += 1
        if 0x8FC <= reg <= 0x990:
            shadow_offs.setdefault(reg, []).append(val)
        if (0xA34D00 <= reg <= 0xA34E00) or reg == 0x940:
            idle_writes.append((reg, val))
    return {
        "total": total,
        "block_counts": dict(block_counts),
        "shadow_regs": sorted(shadow_offs.keys()),
        "idle_writes": idle_writes,
    }


def _parse_words(fragment: str) -> dict[int, int]:
    """Extract wN=0x... fields from one log fragment."""
    return {int(k): int(v, 16) for k, v in re.findall(r"w(\d+)=(0x[0-9a-fA-F]+)", fragment)}


def parse_cold_init_pre_vdev(text: str) -> dict[str, Any]:
    """Parse pre-VDEV_CREATE WMI and HTT messages from kprobe_cold_init.txt."""
    lines = text.splitlines()
    init_idx = next(i for i, ln in enumerate(lines) if "wmi_cmd:" in ln and re.search(r"cmd=0x1(?:\s|$)", ln))
    vdev_idx = next(
        i for i, ln in enumerate(lines) if i > init_idx and "wmi_cmd:" in ln and re.search(r"cmd=0x5001(?:\s|$)", ln)
    )
    wmi_cmds: list[tuple[int, int, int, dict[int, int]]] = []
    htt_srng: list[dict[int, int]] = []
    htt_rxsel: list[dict[int, int]] = []
    htc_htt: list[dict[int, int]] = []

    for off, ln in enumerate(lines[init_idx:vdev_idx], init_idx + 1):
        if "wmi_cmd:" in ln:
            m = re.search(r"len=(\d+)\s+cmd=(0x[0-9a-fA-F]+)", ln)
            assert m is not None
            wmi_cmds.append((off, int(m.group(2), 16), int(m.group(1)), _parse_words(ln)))
        elif "htt_srng_wire:" in ln:
            htt_srng.append(_parse_words(ln))
        elif "htt_rxsel_wire:" in ln:
            htt_rxsel.append(_parse_words(ln))
        elif "htc_htt:" in ln:
            htc_htt.append(_parse_words(ln))

    return {
        "init_line": init_idx + 1,
        "vdev_line": vdev_idx + 1,
        "wmi_cmds": wmi_cmds,
        "htt_srng": htt_srng,
        "htt_rxsel": htt_rxsel,
        "htc_htt": htc_htt,
    }


def parse_wmi_init_full_mission(text: str) -> dict[str, Any]:
    """Parse pw_init_0/pw_init_N records from kprobe_wmi_init_full.txt for Run 2 (Mission)."""
    lines = text.splitlines()
    c0: list[tuple[int, int, int, dict[int, int]]] = []
    for idx, ln in enumerate(lines):
        if "pw_init_0:" in ln:
            m = re.search(r"len=(\d+)\s+cmd=(0x[0-9a-fA-F]+)", ln)
            if m:
                c0.append((idx, int(m.group(2), 16), int(m.group(1)), _parse_words(ln)))

    init_positions = [i for i, rec in enumerate(c0) if rec[1] == 0x1]
    vdev_positions = [i for i, rec in enumerate(c0) if rec[1] == 0x5001]
    if len(init_positions) < 2:
        raise ValueError(f"Expected >= 2 WMI_INIT entries, got {len(init_positions)}")
    r2_start = init_positions[1]
    r2_end = next(v for v in vdev_positions if v > r2_start)
    run2 = c0[r2_start:r2_end]

    # Reconstruct WMI_INIT #2 w[22] (cfg[13]) and all 0x1d01f/0x4003 pdev param pairs
    def collect_cmd_words(start_line_idx: int, cmd_id: int, length: int) -> dict[int, int]:
        words: dict[int, int] = {}
        pat = f"cmd=0x{cmd_id:x}"
        for j in range(start_line_idx, min(len(lines), start_line_idx + 24)):
            ln = lines[j]
            if j > start_line_idx and "pw_init_0:" in ln:
                break
            if pat in ln and f"len={length}" in ln:
                words.update(_parse_words(ln))
        return words

    init2_words = collect_cmd_words(run2[0][0], 0x1, run2[0][2])
    pre_htt_params: list[tuple[int, int, int]] = []
    post_htt_params: list[tuple[int, int, int]] = []
    seen_oui = False

    for line_idx, cid, length, ws0 in run2:
        if cid == 0x04031:
            seen_oui = True
        elif cid == 0x04003:
            target = post_htt_params if seen_oui else pre_htt_params
            target.append((0x04003, ws0[2], ws0[3]))
        elif cid == 0x1D01F:
            words = collect_cmd_words(line_idx, 0x1D01F, length)
            arr_bytes = words[3] & 0xFFFF
            target = post_htt_params if seen_oui else pre_htt_params
            for k in range(arr_bytes // 12):
                hdr = words[4 + 3 * k]
                if hdr != 0x04300008:
                    raise ValueError(f"Unexpected WMI param TLV header 0x{hdr:08x}")
                target.append((0x1D01F, words[4 + 3 * k + 1], words[4 + 3 * k + 2]))

    return {
        "total_pw_init_0": len(c0),
        "init2_idx": r2_start,
        "init2_line": run2[0][0] + 1,
        "vdev_idx": r2_end,
        "vdev_line": c0[r2_end][0] + 1,
        "run2_cmd_counts": dict(Counter(rec[1] for rec in run2)),
        "init2_w22": init2_words[22],
        "pre_htt_params": pre_htt_params,
        "post_htt_params": post_htt_params,
    }


def _extract_brace_block(src: str, marker: str) -> str:
    """Extract C++ function body starting at marker up to matching closing brace."""
    pos = src.find(marker)
    if pos < 0:
        raise ValueError(f"Missing C++ marker: {marker}")
    start = src.find("{", pos)
    depth = 0
    for i in range(start, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start : i + 1]
    raise ValueError(f"Unbalanced braces for {marker}")


def parse_cpp_stock_pdev_params(link_h: str, fn_name: str) -> list[tuple[int, int, int]]:
    """Parse case N WmiParamPair / assocBuildPdevSetParam entries from WifiLink.h."""
    body = _extract_brace_block(link_h, f"uint32_t {fn_name}(")
    cases: dict[int, list[tuple[int, int, int]]] = {}
    for m in re.finditer(r"case\s+(\d+)\s*:(.*?)(?=\bcase\s+\d+\s*:|\bdefault\s*:)", body, re.S):
        case_idx = int(m.group(1))
        chunk = m.group(2)
        pairs: list[tuple[int, int, int]] = []
        if "wmiBuildMultiSetParam" in chunk:
            for pm in re.finditer(r"\{\s*(0x[0-9a-fA-F]+|\d+)u?\s*,\s*(0x[0-9a-fA-F]+|\d+)u?\s*\}", chunk):
                pairs.append((0x1D01F, int(pm.group(1), 0), int(pm.group(2), 0)))
        else:
            sm = re.search(
                r"assocBuildPdevSetParam\([^,]+,\s*[^,]+,\s*[^,]+,\s*(0x[0-9a-fA-F]+|\d+)u?\s*,\s*(0x[0-9a-fA-F]+|\d+)u?\s*\)",
                chunk,
            )
            if sm:
                pairs.append((0x04003, int(sm.group(1), 0), int(sm.group(2), 0)))
        cases[case_idx] = pairs

    out: list[tuple[int, int, int]] = []
    for idx in sorted(cases):
        out.extend(cases[idx])
    return out


def parse_kstocklive_cfg13(wmi_h: str) -> int:
    """Parse kStockLive[13] literal value from WifiWmi.h."""
    m = re.search(r"kStockLive\[[^\]]+\]\s*=\s*\{([^;]+)\};", wmi_h, re.S)
    if not m:
        raise ValueError("kStockLive array not found in WifiWmi.h")
    entries = []
    for ln in m.group(1).splitlines():
        clean = re.sub(r"//.*", "", ln).strip()
        if not clean:
            continue
        for tok in clean.split(","):
            tok = tok.strip()
            if tok:
                entries.append(tok)
    if len(entries) != 83:
        raise ValueError(f"Expected 83 entries in kStockLive, got {len(entries)}")
    val_tok = entries[13]
    if val_tok == "kWmiCfgDecapModeEthernet":
        return 2
    return int(val_tok.rstrip("uU"), 0)


def check_layer1_qmi(ipc_txt: str, wlfw_h: str, b76_txt: str) -> dict[str, Any]:
    """Verify QMI cold/mission markers across Android ipc_logs_pre, WifiWlfw.h, and boot76."""
    for marker in IPC_QMI_MARKERS:
        if marker not in ipc_txt:
            raise AssertionError(f"Missing ipc_logs_pre QMI marker: {marker}")
    if "kShadowRingsPlannedTotal = 36" not in wlfw_h:
        raise AssertionError("WifiWlfw.h missing kShadowRingsPlannedTotal = 36")
    for marker in BOOT76_QMI_MARKERS:
        if marker not in b76_txt:
            raise AssertionError(f"Missing boot76 QMI marker: {marker}")
    return {
        "ipc_markers_verified": len(IPC_QMI_MARKERS),
        "boot76_markers_verified": len(BOOT76_QMI_MARKERS),
        "shadow_regs_planned": 36,
        "residual_diffs": [
            "PHY_CAP 0x0057 sent before IND_REGISTER on macOS",
            "QMI 0x0055 SSR indication/level sent only on Android",
            "Boot 76 ran sendIni=false (0x002f omitted vs Android fw_log_mode=1)",
            "IOVA ddr_range 128 MiB on macOS vs 0x18010000 (384 MiB + 64 KiB) on Android",
        ],
    }


def check_layer2_mmio(mmio_txt: str, dp_h: str, b76_txt: str) -> dict[str, Any]:
    """Verify host BAR0 DP/CE MMIO writes and DP control parity."""
    mmio = parse_mmio_writes(mmio_txt)
    if mmio["total"] != sum(EXPECTED_MMIO_BLOCKS.values()):
        raise AssertionError(f"Expected {sum(EXPECTED_MMIO_BLOCKS.values())} MMIO writes, got {mmio['total']}")
    if mmio["block_counts"] != EXPECTED_MMIO_BLOCKS:
        raise AssertionError(f"Block mismatch: {mmio['block_counts']} vs {EXPECTED_MMIO_BLOCKS}")
    if len(mmio["shadow_regs"]) != 22:
        raise AssertionError(f"Expected 22 touched shadow regs, got {len(mmio['shadow_regs'])}")
    for reg, val in EXPECTED_IDLE_LINK_WRITES:
        if (reg, val) not in mmio["idle_writes"]:
            raise AssertionError(f"Missing WBM_IDLE_LINK write 0x{reg:08x}=0x{val:08x}")

    for marker in (
        "cmem valid 1 (0x113000, 20480 B) hwcc 1 spt 65536",
        "reo0=0x113000 reo1=0x1d1310 wbm0=0x113000 wbm1=0x51310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba",
    ):
        if marker not in b76_txt:
            raise AssertionError(f"Missing boot76 DP marker: {marker}")

    for const in ("0x807bff0du", "0x0c000008u", "0x21987321u", "0x73219873u", "0x00000c04u", "0x00fac688u", "0x66543211u"):
        if const not in dp_h:
            raise AssertionError(f"WifiDp.h missing stock DP constant {const}")

    return {
        "mmio_writes_total": mmio["total"],
        "mmio_blocks": {f"0x{k:08x}": v for k, v in sorted(mmio["block_counts"].items())},
        "unique_shadow_regs_touched": len(mmio["shadow_regs"]),
        "idle_link_writes_verified": len(EXPECTED_IDLE_LINK_WRITES),
        "residual_diffs": [
            "23 host DP SRNGs on Android vs 17 on PianoWifi (missing REO2SW5..8, WBM2SW5, TCL4)",
            "CE4_SRC depth mismatch: QMI=256 vs BAR0=32 on PianoWifi",
            "DSCP-TID tables: 2 on Android vs 32 on PianoWifi; polling vs MSI",
        ],
    }


def check_layer3_htt(cold: dict[str, Any], hw_h: str, b76_txt: str) -> dict[str, Any]:
    """Verify 1:1 HTT 0x0b / 0x0c / 0x12 / 0x15 parity vs WifiHw.h and boot76."""
    if len(cold["htt_srng"]) != 10 or len(cold["htt_rxsel"]) != 2 or len(cold["htc_htt"]) != 14:
        raise AssertionError(
            f"Unexpected HTT counts: srng={len(cold['htt_srng'])} rxsel={len(cold['htt_rxsel'])} htc={len(cold['htc_htt'])}"
        )

    for idx, (ew0, ew3, ew11, ew12, role) in enumerate(EXPECTED_HTT_0B):
        w = cold["htt_srng"][idx]
        got = (w[0], w[3], w[11], w[12])
        if got != (ew0, ew3, ew11, ew12):
            raise AssertionError(f"HTT 0x0b[{idx}] mismatch: {[hex(x) for x in got]}")
        if role in ("SW_TO_SW", "SW_TO_HW"):
            if not ((w[4] & 0xFFFFF000) == 0xAFCBA000 and (w[6] & 0xFFFFF000) == 0xAFCB9000):
                raise AssertionError(f"HTT 0x0b[{idx}] ({role}) unexpected w4/w6 role pointers")
        else:
            if not ((w[4] & 0xFFFFF000) == 0xAFCB9000 and (w[6] & 0xFFFFF000) == 0xAFCBA000):
                raise AssertionError(f"HTT 0x0b[{idx}] ({role}) unexpected w4/w6 role pointers")

    for idx, exp_w0 in enumerate((0x0C00010C, 0x0C00020C)):
        rx = cold["htt_rxsel"][idx]
        if (rx[0], rx[1], rx[4], rx[5], rx[6], rx[7], rx[8], rx[11]) != (
            exp_w0, 0x800, 0x1000000, 0x200000, 0xD, 0x110, 0x900000, 0x20
        ):
            raise AssertionError(f"HTT 0x0c[{idx}] mismatch")

    if (cold["htc_htt"][-2][0], cold["htc_htt"][-2][1], cold["htc_htt"][-2][2], cold["htc_htt"][-2][3]) != (
        0x12, 0x21000100, 0x114000, 0x10
    ):
        raise AssertionError("HTT 0x12 FST setup mismatch")
    if (cold["htc_htt"][-1][0], cold["htc_htt"][-1][1], cold["htc_htt"][-1][2]) != (0x15, 0x1F, 0xFFFFFFFF):
        raise AssertionError("HTT 0x15 FISA setup mismatch")

    for marker in ("0x00114000u", "kHttFisaEnableMask = 0x1fu", "kHttFisaTimeout = 0xffffffffu"):
        if marker not in hw_h:
            raise AssertionError(f"WifiHw.h missing HTT constant: {marker}")
    if "rings announced 10 of 10; refill: 16383 buffer(s) given, the firmware's tail at 8222" not in b76_txt:
        raise AssertionError("boot76 missing 10/10 HTT srng announcement")

    return {
        "htt_0b_count": len(cold["htt_srng"]),
        "htt_0c_count": len(cold["htt_rxsel"]),
        "htc_htt_total": len(cold["htc_htt"]),
        "htt_0x12_fst_verified": True,
        "htt_0x15_fisa_verified": True,
    }


def check_layer4_wmi(
    cold: dict[str, Any], wmi_full: dict[str, Any], link_h: str, wmi_h: str
) -> dict[str, Any]:
    """Verify Mission pre-VDEV WMI cmds, 23 pdev param pairs, and kStockLive[13]=2."""
    if sum(wmi_full["run2_cmd_counts"].values()) != 32:
        raise AssertionError(f"Expected 32 Run 2 pre-VDEV WMI cmds, got {wmi_full['run2_cmd_counts']}")
    if wmi_full["run2_cmd_counts"] != EXPECTED_MISSION_PRE_VDEV_WMI_COUNTS:
        raise AssertionError(f"Run 2 cmd count mismatch: {wmi_full['run2_cmd_counts']}")

    cold_counts = Counter(rec[1] for rec in cold["wmi_cmds"])
    if sum(cold_counts.values()) != 35:
        raise AssertionError(f"Expected 35 cold_init pre-VDEV WMI cmds, got {sum(cold_counts.values())}")
    expected_cold = Counter(EXPECTED_MISSION_PRE_VDEV_WMI_COUNTS)
    expected_cold[0x13004] = 2
    expected_cold[0x13005] = 1
    if cold_counts != expected_cold:
        raise AssertionError(f"cold_init pre-VDEV WMI count mismatch: {dict(cold_counts)}")

    if tuple(wmi_full["pre_htt_params"]) != EXPECTED_PRE_HTT_PDEV_PARAMS:
        raise AssertionError(f"Pre-HTT param mismatch: {wmi_full['pre_htt_params']}")
    if tuple(wmi_full["post_htt_params"]) != EXPECTED_POST_HTT_PDEV_PARAMS:
        raise AssertionError(f"Post-HTT param mismatch: {wmi_full['post_htt_params']}")

    cpp_pre = parse_cpp_stock_pdev_params(link_h, "buildStockPreScanPdevParam")
    cpp_post = parse_cpp_stock_pdev_params(link_h, "buildStockPostHttPdevParam")
    if tuple(cpp_pre) != EXPECTED_PRE_HTT_PDEV_PARAMS:
        raise AssertionError(f"WifiLink.h buildStockPreScanPdevParam mismatch: {cpp_pre}")
    if tuple(cpp_post) != EXPECTED_POST_HTT_PDEV_PARAMS:
        raise AssertionError(f"WifiLink.h buildStockPostHttPdevParam mismatch: {cpp_post}")

    stock_cfg13 = parse_kstocklive_cfg13(wmi_h)
    if wmi_full["init2_w22"] != 2 or stock_cfg13 != 2:
        raise AssertionError(f"WMI_INIT Mission cfg[13] mismatch: android={wmi_full['init2_w22']} cpp={stock_cfg13}")

    return {
        "run2_pre_vdev_wmi_total": 32,
        "cold_init_pre_vdev_wmi_total": 35,
        "wow_idle_suspend_resume_cmds": 3,
        "mission_wmi_init_cfg13": wmi_full["init2_w22"],
        "cpp_kstocklive_13": stock_cfg13,
        "pdev_params_pre_htt": len(cpp_pre),
        "pdev_params_post_htt": len(cpp_post),
        "pdev_params_matched_total": len(cpp_pre) + len(cpp_post),
        "never_sent_pre_vdev_wmi_ids": ["0x04031", "0x03007", "0x3e001", "0x0e003"],
    }


def check_section5_amss_handlers(elf: bytes) -> dict[str, Any]:
    """Verify amss20.bin handler anchors and zero 0xe0xxxxxx immext in never-sent handlers."""
    segs = parse_elf_loads(elf)
    for _name, phdr_idx, va, expected in AMSS_HANDLER_ANCHORS:
        got = read_elf_u32_seg(elf, segs, phdr_idx, va)
        if got != expected:
            raise AssertionError(f"amss20 anchor seg{phdr_idx} 0x{va:08x}: expected 0x{expected:08x}, got 0x{got:08x}")

    handler_ranges = (
        ("wmi_0x04031_dispatch", 16, 0x018207B4, 0x01822000),
        ("wmi_0x03007_adapt_dwell_body", 16, 0x01990DF8, 0x01990DF8 + 0x300),
        ("wmi_0x03007_adapt_dwell_entry", 16, 0x01990F54, 0x01990F54 + 0x300),
        ("wmi_0x3e001_twt_enable", 16, 0x019E947C, 0x019E947C + 0x300),
        ("wmi_0x0e003_egap_conf", 16, 0x019DFB94, 0x019DFB94 + 0x300),
        ("wal_pdev_set_param", 7, 0x0136CC00, 0x0136E800),
    )
    e0_counts: dict[str, int] = {}
    for label, phdr_idx, start_va, end_va in handler_ranges:
        hits = scan_e0_immext_in_range(elf, segs, phdr_idx, start_va, end_va)
        if hits:
            raise AssertionError(f"Unexpected 0xe0xxxxxx immext in {label}: {hits[:5]}")
        e0_counts[label] = len(hits)

    return {
        "anchors_verified": len(AMSS_HANDLER_ANCHORS),
        "handler_e0_immext_counts": e0_counts,
    }


def run_checks(
    amss_path: pathlib.Path = DEFAULT_AMSS,
    baseline_dir: pathlib.Path = DEFAULT_BASELINE_DIR,
    boot76_log: pathlib.Path = DEFAULT_BOOT76_LOG,
) -> dict[str, Any]:
    """Run all 5 offline pre-VDEV_CREATE 1:1 diff verification stages."""
    ipc_txt = (baseline_dir / "ipc_logs_pre.txt").read_text(encoding="utf-8", errors="replace")
    mmio_txt = (baseline_dir / "kprobe_mmio_init.txt").read_text(encoding="utf-8", errors="replace")
    cold_txt = (baseline_dir / "kprobe_cold_init.txt").read_text(encoding="utf-8", errors="replace")
    wmi_full_txt = (baseline_dir / "kprobe_wmi_init_full.txt").read_text(encoding="utf-8", errors="replace")
    b76_txt = boot76_log.read_text(encoding="utf-8", errors="replace")
    elf = amss_path.read_bytes()

    hw_h = (PIANOWIFI_DIR / "WifiHw.h").read_text(encoding="utf-8")
    wlfw_h = (PIANOWIFI_DIR / "WifiWlfw.h").read_text(encoding="utf-8")
    dp_h = (PIANOWIFI_DIR / "WifiDp.h").read_text(encoding="utf-8")
    link_h = (PIANOWIFI_DIR / "WifiLink.h").read_text(encoding="utf-8")
    wmi_h = (PIANOWIFI_DIR / "WifiWmi.h").read_text(encoding="utf-8")

    cold = parse_cold_init_pre_vdev(cold_txt)
    wmi_full = parse_wmi_init_full_mission(wmi_full_txt)

    return {
        "layer1_qmi": check_layer1_qmi(ipc_txt, wlfw_h, b76_txt),
        "layer2_mmio": check_layer2_mmio(mmio_txt, dp_h, b76_txt),
        "layer3_htt": check_layer3_htt(cold, hw_h, b76_txt),
        "layer4_wmi": check_layer4_wmi(cold, wmi_full, link_h, wmi_h),
        "section5_amss": check_section5_amss_handlers(elf),
    }


def _build_synthetic_elf(segs_spec: list[tuple[int, int, bytes]]) -> bytes:
    """Build minimal valid little-endian ELF32 from [(vaddr, flags, payload), ...]."""
    ehdr_sz, phdr_sz = 52, 32
    offset = ((ehdr_sz + phdr_sz * len(segs_spec)) + 15) & ~15
    phdrs = bytearray()
    chunks = [bytearray(offset)]
    for vaddr, flags, data in segs_spec:
        phdrs += struct.pack("<8I", 1, offset, vaddr, vaddr, len(data), len(data), flags, 4)
        chunks.append(data)
        offset += len(data)
    blob = bytearray(b"".join(chunks))
    blob[0:4] = b"\x7fELF"
    blob[4], blob[5] = 1, 1
    struct.pack_into("<I", blob, 28, ehdr_sz)
    struct.pack_into("<HH", blob, 42, phdr_sz, len(segs_spec))
    blob[ehdr_sz : ehdr_sz + len(phdrs)] = phdrs
    return bytes(blob)


def run_selftest() -> None:
    """Synthetic unit tests requiring no private dump files."""
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "pre_vdev.json") is False

    assert decode_true_immext(0x0E0A6000) == 0xE0A80000
    assert decode_true_immext(0x0E095102) == 0xE0944080
    assert decode_true_immext(0x0E090002 & ~0xC000) is None  # pb==0 duplex rejected
    assert decode_true_immext(0x1000430E) is None

    mmio = parse_mmio_writes(
        "pw_mmio_2: (hal_write32_mb+0x0) reg=0xa34d4c val=0x80\n"
        "pw_mmio_2: (hal_write32_mb+0x0) reg=0x940 val=0xfffe\n"
        "noise line ignored\n"
    )
    assert mmio["total"] == 2
    assert mmio["block_counts"] == {0x00A30000: 1, 0x00000000: 1}
    assert mmio["shadow_regs"] == [0x940]
    assert mmio["idle_writes"] == [(0xA34D4C, 0x80), (0x940, 0xFFFE)]

    cold = parse_cold_init_pre_vdev(
        "  wmi_cmd: len=372 cmd=0x1 w0=0x4a001c\n"
        "  htt_srng_wire: len=56 w0=0x205000b w3=0x28000 w4=0xafcba000 w6=0xafcb92e0 w11=0x400000 w12=0x400\n"
        "  htt_rxsel_wire: len=112 w0=0xc00010c w1=0x800\n"
        "  htc_htt: ep=1 len=12 w0=0x15 w1=0x1f w2=0xffffffff\n"
        "  wmi_cmd: len=100 cmd=0x5001 w0=0x56002c\n"
    )
    assert cold["init_line"] == 1 and cold["vdev_line"] == 5
    assert len(cold["wmi_cmds"]) == 1 and len(cold["htt_srng"]) == 1

    syn_wmi = (
        "  pw_init_0: len=372 cmd=0x1 w0=0x1 w22=0x0\n"
        "  pw_init_0: len=100 cmd=0x5001 w0=0x1\n"
        "  pw_init_0: len=372 cmd=0x1 w0=0x1 w1=0x2 w2=0x3 w3=0x4 w4=0x5 w5=0x6\n"
        "  pw_init_1: len=372 cmd=0x1 w22=0x2\n"
        "  pw_init_0: len=28 cmd=0x1d01f w0=0x1 w1=0x0 w2=0x0 w3=0x12000c w4=0x4300008 w5=0x94 w6=0x1\n"
        "  pw_init_0: len=16 cmd=0x4003 w0=0x52000c w1=0x0 w2=0xca w3=0x1\n"
        "  pw_init_0: len=24 cmd=0x4031 w0=0x1\n"
        "  pw_init_0: len=16 cmd=0x4003 w0=0x52000c w1=0x0 w2=0x2c w3=0x1\n"
        "  pw_init_0: len=100 cmd=0x5001 w0=0x1\n"
    )
    parsed_wmi = parse_wmi_init_full_mission(syn_wmi)
    assert parsed_wmi["init2_w22"] == 2
    assert parsed_wmi["pre_htt_params"] == [(0x1D01F, 0x94, 0x1), (0x04003, 0xCA, 0x1)]
    assert parsed_wmi["post_htt_params"] == [(0x04003, 0x2C, 0x1)]

    elf = _build_synthetic_elf(
        [
            (0x01795000, 5, struct.pack("<I", 0x11111111)),
            (0x01795000, 5, struct.pack("<2I", 0x0E0A6000, 0x0E0A2000)),
        ]
    )
    segs = parse_elf_loads(elf)
    assert read_elf_u32_seg(elf, segs, 0, 0x01795000) == 0x11111111
    assert scan_e0_immext_in_range(elf, segs, 1, 0x01795000, 0x01795008) == [(0x01795000, 0xE0A80000)]

    cpp_wmi = (
        "inline uint32_t buildFoo(uint32_t idx) {\n"
        "  switch (idx) {\n"
        "  case 0: { static constexpr WmiParamPair p[] = {{0x94u, 1u}}; return wmiBuildMultiSetParam(p); }\n"
        "  case 1: return assocBuildPdevSetParam(w, at, cap, 0xcau, 1u);\n"
        "  default: return 0;\n"
        "  }\n}\n"
    )
    assert parse_cpp_stock_pdev_params(cpp_wmi, "buildFoo") == [(0x1D01F, 0x94, 1), (0x04003, 0xCA, 1)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Run pure-offline 4-layer pre-VDEV_CREATE 1:1 diff verification",
    )
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--baseline-dir", type=pathlib.Path, default=DEFAULT_BASELINE_DIR)
    parser.add_argument("--boot76-log", type=pathlib.Path, default=DEFAULT_BOOT76_LOG)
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
            amss_path=args.amss,
            baseline_dir=args.baseline_dir,
            boot76_log=args.boot76_log,
        )
        l2 = report["layer2_mmio"]
        l3 = report["layer3_htt"]
        l4 = report["layer4_wmi"]
        s5 = report["section5_amss"]
        print(
            f"check: PASS (qmi_sha36={report['layer1_qmi']['shadow_regs_planned']}, "
            f"mmio={l2['mmio_writes_total']}/{len(l2['mmio_blocks'])}blk, "
            f"htt={l3['htt_0b_count']}+{l3['htt_0c_count']}+fst+fisa, "
            f"wmi_run2={l4['run2_pre_vdev_wmi_total']}[params={l4['pdev_params_matched_total']}/23,"
            f"cfg13={l4['cpp_kstocklive_13']}], "
            f"amss_anchors={s5['anchors_verified']}[e0=0])"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
