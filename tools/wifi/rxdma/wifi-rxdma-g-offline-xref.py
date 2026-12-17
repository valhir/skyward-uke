#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Candidate G (WCN7850 kiwi_v2):
Pure offline forensics and full cold-init stack comparison across macOS
Boots 73/73b/74a/74b-r1/75/76 vs Android captures, amss20.bin, and PianoWifi:
1. Cross-boot RXDMA pointer lockstep (dst0_hp / 8 == rx0_tp / 2; rx1_tp=rx3_tp=0),
   Boot 73 pre-VDEV/IDLE occurrence and host SOC_RESET_REQ line#456 clarification,
   PCIe BAR0 R2_TP read-as-zero artifact on healthy rx0, Android s_tp_a->s_tp_b,
   and full 30-word h_r0 (+0x38..+0x74 unread on macOS Boot 76).
2. WMI_INIT 93-word bit-for-bit parity (wmiBuildResourceConfigStockLive vs Android).
3. Complete 30-command Android Run 1 cold-init WMI audit (pre-VDEV vs post-VDEV,
   Boot 73 postWmi=4 pre-VDEV 0x4003(0,0x2c,1) placement vs Android L968, and
   0xe0xxxxxx zero-hit immext scan in seg7 wal_pdev_set_param 0x0136cc00..e800).
4. Android cold-init HTT (0x0b x10, 0x0c x2, 0x12, 0x15), 20 UMAC DP control MMIO
   writes, 44-ring DP SRNG setup count, and QMI HOST_CAP parity.
5. Unchecked 0xe094xxxx RXDMA/UMAC register sites in amss20.bin.

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py --check [--out <outside-repo>]

Pure offline analysis. Refuses to write output inside the git repository.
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
DUMP = ROOT.parent / "muyu-private-dump"
BASELINE_DIR = DUMP / "android-baseline-20261213"
HWIO_DIR = DUMP / "android-rxdma-hwio-20261213"
FW_ELF = DUMP / "os4040/firmware/kiwi/amss20.bin"

WIFILINK_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiLink.h"
WIFIWMI_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWmi.h"
WIFIHW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h"
WIFIHTT_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiHtt.h"
WIFIDP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"

EXPECTED_BOOT_METRICS: dict[str, dict[str, Any]] = {
    "boot73-wifi.log": {
        "dst0_hp": 0x20,
        "rx0_tp": 0x08,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0x3ef3bf",
        "postWmi": 4,
        "macConfig": 0,
        "htt25": 0,
        "rx1_misc": 0x000080C0,
        "rx1_st": 0x00360008,
        "assert_line": 456,
        "pre_vdev": True,
        "has_rx0_bar0": False,
    },
    "boot73b-wifi.log": {
        "dst0_hp": 0xC0,
        "rx0_tp": 0x30,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0x36f3bf",
        "postWmi": 0,
        "macConfig": 1,
        "htt25": 1,
        "rx1_misc": 0x00008040,
        "rx1_st": 0x003E0000,
        "assert_line": 845,
        "pre_vdev": False,
        "has_rx0_bar0": False,
    },
    "boot74a-xnu.log": {
        "dst0_hp": 0xC0,
        "rx0_tp": 0x30,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0x37f3bf",
        "postWmi": 0,
        "macConfig": 1,
        "htt25": 1,
        "rx1_misc": 0x00008040,
        "rx1_st": 0x003E0000,
        "assert_line": 845,
        "pre_vdev": False,
        "has_rx0_bar0": False,
    },
    "boot74b-retry1-wifi.log": {
        "dst0_hp": 0xC0,
        "rx0_tp": 0x30,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0xf6f3bf",
        "postWmi": 0,
        "macConfig": 1,
        "htt25": 1,
        "rx1_misc": 0x00008040,
        "rx1_st": 0x003E0000,
        "assert_line": 845,
        "pre_vdev": False,
        "has_rx0_bar0": True,
        "rx0_r2_hp": 0x00000000,
        "rx0_r2_tp": 0x00000000,
    },
    "boot75-wifi.log": {
        "dst0_hp": 0xA8,
        "rx0_tp": 0x2A,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0xf6f3bf",
        "postWmi": 0,
        "macConfig": 1,
        "htt25": 1,
        "rx1_misc": 0x00008040,
        "rx1_st": 0x003C0002,
        "assert_line": 845,
        "pre_vdev": False,
        "has_rx0_bar0": True,
        "rx0_r2_hp": 0x0000003A,
        "rx0_r2_tp": 0x00000000,
    },
    "boot76-wifi.log": {
        "dst0_hp": 0xD8,
        "rx0_tp": 0x36,
        "rx1_tp": 0x00,
        "rx3_tp": 0x00,
        "l6pre": "0xf6f3bf",
        "postWmi": 0,
        "macConfig": 1,
        "htt25": 1,
        "rx1_misc": 0x00008040,
        "rx1_st": 0x003E0000,
        "assert_line": 845,
        "pre_vdev": False,
        "has_rx0_bar0": True,
        "rx0_r2_hp": 0x00000006,
        "rx0_r2_tp": 0x00000000,
    },
}

EXPECTED_RUN1_WMI_COUNTS: dict[int, int] = {
    0x00001: 1,
    0x03003: 1,
    0x03007: 1,
    0x04003: 7,
    0x04007: 2,
    0x04008: 2,
    0x0401F: 1,
    0x04031: 14,
    0x04034: 2,
    0x05001: 1,
    0x05008: 3,
    0x05013: 7,
    0x06001: 1,
    0x06004: 1,
    0x0A005: 1,
    0x0E003: 1,
    0x13001: 1,
    0x13002: 1,
    0x13003: 1,
    0x1D003: 36,
    0x1D009: 1,
    0x1D012: 1,
    0x1D01F: 7,
    0x21001: 1,
    0x27001: 1,
    0x27005: 1,
    0x29002: 1,
    0x29003: 8,
    0x3C001: 1,
    0x3E001: 1,
}

EXPECTED_UMAC_DP_WRITES: tuple[tuple[int, int], ...] = (
    (0xA440A4, 0x00000C04),
    (0xA446C0, 0x00FAC688),
    (0xA38050, 0x00113000),
    (0xA38054, 0x001D1310),
    (0xA34040, 0x00113000),
    (0xA34044, 0x00051310),
    (0xA34094, 0x000001BA),
    (0xA34090, 0x0000004B),
    (0xA3407C, 0x000201D4),
    (0xA38004, 0x66543211),
    (0xA38000, 0x807BFF0D),
    (0xA38B7C, 0x0C000008),
    (0xA38B08, 0x000186A0),
    (0xA38B0C, 0x000186A0),
    (0xA38B10, 0x000186A0),
    (0xA38B14, 0x00009C40),
    (0xA3800C, 0x21987321),
    (0xA38010, 0x73219873),
    (0xA38028, 0x00000000),
    (0xA3802C, 0x00000000),
    (0xA3804C, 0x00000001),
)

UNCHECKED_RXDMA_SITES: tuple[tuple[int, int, int, str], ...] = (
    (7, 0x013694C4, 0xE0942040, "0xe0942060/64 (seg7)"),
    (7, 0x013688B4, 0xE0944540, "0xe094455c (seg7)"),
    (11, 0x014C7050, 0xE0944580, "0xe09445a0 (seg11)"),
    (7, 0x013694D8, 0xE0946000, "0xe0946000 (seg7)"),
    (11, 0x014C2A48, 0xE0946000, "0xe0946018 (seg11)"),
    (11, 0x014C2B00, 0xE0947000, "0xe0947018 (seg11)"),
    (7, 0x013694E0, 0xE0949000, "0xe0949000 (seg7)"),
    (11, 0x014C7098, 0xE094C000, "0xe094c008 (seg11)"),
)


def ensure_safe_out_path(out_path: pathlib.Path) -> None:
    resolved = out_path.resolve()
    if resolved == ROOT or ROOT in resolved.parents:
        raise ValueError(f"refusing to write output inside git repository: {resolved}")


def parse_elf_segments(fw: bytes) -> dict[int, tuple[int, int, int, int]]:
    if fw[:4] != b"\x7fELF":
        raise ValueError("not an ELF binary")
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: dict[int, tuple[int, int, int, int]] = {}
    for i in range(e_phnum):
        _, p_off, p_va, _, p_filesz, _, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + i * e_phentsize
        )
        segs[i] = (p_off, p_va, p_filesz, p_flags)
    return segs


def read_seg(fw: bytes, segs: dict[int, tuple[int, int, int, int]], seg_idx: int, va: int, size: int) -> bytes:
    off, sva, fsz, _ = segs[seg_idx]
    rel = va - sva
    if rel < 0 or rel + size > fsz:
        raise ValueError(f"seg{seg_idx} 0x{va:08x}+{size:#x} out of range [0x{sva:08x}..0x{sva + fsz:08x}]")
    return fw[off + rel : off + rel + size]


def decode_hexagon_immext(word: int) -> int | None:
    if (word & 0xF0000000) != 0x00000000:
        return None
    return (((word >> 16) & 0xFFF) << 20) | ((word & 0x3FFF) << 6)


def parse_word_kvs(text: str) -> dict[int, int]:
    return {int(k): int(v, 16) for k, v in re.findall(r"\bw(\d+)=(0x[0-9a-fA-F]+)", text)}


def verify_cross_boot_and_hwio(dump_dir: pathlib.Path, hwio_dir: pathlib.Path) -> dict[str, Any]:
    boots: dict[str, Any] = {}
    for name, exp in EXPECTED_BOOT_METRICS.items():
        path = dump_dir / name
        txt = path.read_text(errors="replace")
        ptrs = re.findall(
            r"q6 rxdma ptrs:\s*rx1_tp\[@0147f318\]=([0-9a-fA-F]+)\s+dst0_hp\[@0147f320\]=([0-9a-fA-F]+)\s+"
            r"rx0_tp\[@0147f30c\]=([0-9a-fA-F]+)\s+rx3_tp\[@0147f31c\]=([0-9a-fA-F]+)",
            txt,
        )
        assert ptrs, f"{name}: missing q6 rxdma ptrs"
        rx1_tp, dst0_hp, rx0_tp, rx3_tp = [int(x, 16) for x in ptrs[-1]]
        assert dst0_hp == exp["dst0_hp"], f"{name}: dst0_hp 0x{dst0_hp:x} != 0x{exp['dst0_hp']:x}"
        assert rx0_tp == exp["rx0_tp"], f"{name}: rx0_tp 0x{rx0_tp:x} != 0x{exp['rx0_tp']:x}"
        assert rx1_tp == exp["rx1_tp"], f"{name}: rx1_tp 0x{rx1_tp:x} != 0x{exp['rx1_tp']:x}"
        assert rx3_tp == exp["rx3_tp"], f"{name}: rx3_tp 0x{rx3_tp:x} != 0x{exp['rx3_tp']:x}"
        assert (dst0_hp // 8) * 2 == rx0_tp, f"{name}: broken lockstep dst0_hp=0x{dst0_hp:x} rx0_tp=0x{rx0_tp:x}"

        m_l6 = re.search(r"piano-wifi-l6pre=(0x[0-9a-fA-F]+)", txt)
        m_st = re.search(r"stock init:\s*preWmi=(\d+)\s+postWmi=(\d+)\s+httExtra=(\d+)\s+htt56Msi=(\d+)\s+htt25=(\d+)\s+macConfig=(\d+)", txt)
        assert m_l6 and m_l6.group(1).lower() == exp["l6pre"], f"{name}: l6pre mismatch"
        assert m_st, f"{name}: missing stock init line"
        assert int(m_st.group(2)) == exp["postWmi"], f"{name}: postWmi mismatch"
        assert int(m_st.group(5)) == exp["htt25"], f"{name}: htt25 mismatch"
        assert int(m_st.group(6)) == exp["macConfig"], f"{name}: macConfig mismatch"

        rx1_hws = re.findall(r"rxdma rx1 hw:[^\n]*r2 hp=([0-9a-fA-F]+) tp=([0-9a-fA-F]+)[^\n]*st=([0-9a-fA-F]+) misc=([0-9a-fA-F]+)", txt)
        assert rx1_hws, f"{name}: missing rxdma rx1 hw"
        _, _, rx1_st_s, rx1_misc_s = rx1_hws[-1]
        assert int(rx1_st_s, 16) == exp["rx1_st"], f"{name}: rx1 st {rx1_st_s}"
        assert int(rx1_misc_s, 16) == exp["rx1_misc"], f"{name}: rx1 misc {rx1_misc_s}"

        assert f'line#{exp["assert_line"]}"' in txt, f"{name}: missing line#{exp['assert_line']}"
        if exp["pre_vdev"]:
            assert "step 637: stock post-HTT radio parameters" in txt
            assert "VDEV_START" not in txt and "step 639" not in txt
            pos_soc = txt.find("SOC_RESET_REQ (level 6)")
            pos_456 = txt.find('line#456"')
            assert 0 <= pos_soc < pos_456, f"{name}: line#456 must follow SOC_RESET_REQ (level 6)"

        if exp["has_rx0_bar0"]:
            rx0_hws = re.findall(r"rxdma rx0 hw:[^\n]*r2 hp=([0-9a-fA-F]+) tp=([0-9a-fA-F]+)", txt)
            assert rx0_hws, f"{name}: missing rxdma rx0 hw"
            r2hp, r2tp = [int(x, 16) for x in rx0_hws[-1]]
            assert r2hp == exp["rx0_r2_hp"], f"{name}: rx0 r2 hp 0x{r2hp:x}"
            assert r2tp == exp["rx0_r2_tp"], f"{name}: rx0 r2 tp 0x{r2tp:x}"

        boots[name] = {
            "frames": dst0_hp // 8,
            "dst0_hp": hex(dst0_hp),
            "rx0_tp": hex(rx0_tp),
            "rx1_tp": hex(rx1_tp),
            "rx3_tp": hex(rx3_tp),
            "rx1_misc": hex(int(rx1_misc_s, 16)),
        }

    # Android s_tp_a vs s_tp_b and 30-word R0 verification
    a = struct.unpack("<16I", (hwio_dir / "s_tp_a.bin").read_bytes())
    b = struct.unpack("<16I", (hwio_dir / "s_tp_b.bin").read_bytes())
    assert (a[3], a[6], a[7], a[8]) == (0x1C, 0x3A, 0x12, 0x48), "unexpected s_tp_a"
    assert (b[3], b[6], b[7], b[8]) == (0x26, 0x30, 0x08, 0x20), "unexpected s_tp_b"

    r0_summary: dict[str, dict[str, str]] = {}
    for nm, exp_w40 in [("h_r0_rx0m0", 1), ("h_r0_rx1m0", 1), ("h_r0_rx3m0", 3)]:
        raw = (hwio_dir / f"{nm}.bin").read_bytes()
        assert len(raw) == 120, f"{nm}: expected 120 B (30 words)"
        ws = struct.unpack("<30I", raw)
        assert ws[0x38 // 4] == 0x00040000, f"{nm}: +0x38 mismatch"
        assert ws[0x40 // 4] == exp_w40, f"{nm}: +0x40 mismatch"
        r0_summary[nm] = {"+0x38": hex(ws[0x38 // 4]), "+0x40": hex(ws[0x40 // 4])}

    return {"boots": boots, "android_tp_a_vs_b": {"rx0": "0x1c->0x26", "rx1": "0x3a->0x30", "rx3": "0x12->0x08", "dst0": "0x48->0x20"}, "android_r0_tail": r0_summary}


def parse_cpp_stock_live_83(wmi_h: pathlib.Path) -> list[int]:
    txt = wmi_h.read_text()
    m = re.search(r"kStockLive\[kWmiResourceConfigWords\]\s*=\s*\{(.*?)\};", txt, re.S)
    assert m, "kStockLive array not found in WifiWmi.h"
    body = re.sub(r"//.*", "", m.group(1))
    vals = []
    for tok in body.split(","):
        t = tok.strip()
        if not t:
            continue
        t = re.sub(r"[uU]$", "", t)
        vals.append(int(t, 0))
    assert len(vals) == 83, f"expected 83 kStockLive words, got {len(vals)}"
    return vals


def verify_wmi_init_and_run1_audit(
    kprobe_wmi_path: pathlib.Path,
    wmi_h: pathlib.Path,
    link_h: pathlib.Path,
    fw_path: pathlib.Path,
) -> dict[str, Any]:
    lines = kprobe_wmi_path.read_text(errors="replace").splitlines()
    # Run 1 FTM WMI_INIT spans lines 331..336 (cfg[13]=0 RAW); Mission WMI_INIT #2 spans lines 998..1003 (cfg[13]=2 ETHERNET).
    init_words: dict[int, int] = {}
    for ln in lines[330:336]:
        assert "cmd=0x1 " in ln, f"expected cmd=0x1 on WMI_INIT line: {ln[:80]}"
        init_words.update(parse_word_kvs(ln))
    w93 = [init_words[i] for i in range(93)]
    init2_words: dict[int, int] = {}
    for ln in lines[997:1003]:
        assert "cmd=0x1 " in ln, f"expected cmd=0x1 on Mission WMI_INIT line: {ln[:80]}"
        init2_words.update(parse_word_kvs(ln))
    w93_mission = [init2_words[i] for i in range(93)]
    assert [i for i in range(93) if w93[i] != w93_mission[i]] == [22]
    assert w93[22] == 0 and w93_mission[22] == 2
    cpp83 = parse_cpp_stock_live_83(wmi_h)
    assert w93_mission[9:92] == cpp83, "Mission WMI_INIT #2 w9..w91 mismatch vs kStockLive"
    # Verify header/tail words w0, w1, w3..w8, w92 (w2 echoes firmware ABI minor)
    assert w93[0] == 0x004A001C
    assert w93[1] == 0x01000000
    assert w93[3:9] == [0x5F414351, 0x00004C4D, 0, 0, 0, 0x004B014C]
    assert w93[92] == 0x00120000

    # Collect all Run 1 WMI commands from L331..L975 (stops right after 0x4003 0x2c=1 and teardown)
    counts: dict[int, int] = {}
    first_vdev_line: int | None = None
    param_2c_lines: list[int] = []
    for i in range(330, 975):
        ln = lines[i]
        if "pw_init_0:" not in ln:
            continue
        m = re.search(r"cmd=(0x[0-9a-fA-F]+)\s+(w0=.*)", ln)
        assert m, f"unparsed pw_init_0 line {i + 1}"
        cmd = int(m.group(1), 16)
        counts[cmd] = counts.get(cmd, 0) + 1
        if cmd == 0x5001 and first_vdev_line is None:
            first_vdev_line = i + 1
        if cmd == 0x4003:
            kvs = parse_word_kvs(ln)
            if kvs.get(2) == 0x2C:
                param_2c_lines.append(i + 1)

    assert counts == EXPECTED_RUN1_WMI_COUNTS, f"Run 1 WMI cmd counts mismatch: {counts}"
    assert first_vdev_line == 518, f"expected first VDEV_CREATE at L518, got L{first_vdev_line}"
    assert param_2c_lines == [968], f"expected 0x4003(0,0x2c,1) only at L968 post-VDEV, got {param_2c_lines}"

    # Verify PianoWifi WifiLink.h buildStockPostHttPdevParam emits 0x2c pre-VDEV
    link_txt = link_h.read_text()
    assert re.search(r"case\s+1:\s+return\s+assocBuildPdevSetParam\(w,\s*at,\s*capacity,\s*0x2cu,\s*1u\)", link_txt), (
        "WifiLink.h missing case 1 0x2c=1 pre-VDEV"
    )

    # Verify seg7 wal_pdev_set_param (0x0136cc00..0x0136e800) has 0 0xe0xxxxxx immext refs
    fw = fw_path.read_bytes()
    segs = parse_elf_segments(fw)
    wal_blob = read_seg(fw, segs, 7, 0x0136CC00, 0x0136E800 - 0x0136CC00)
    e0_hits = []
    for off in range(0, len(wal_blob) - 3, 4):
        (w,) = struct.unpack_from("<I", wal_blob, off)
        d = decode_hexagon_immext(w)
        if d is not None and 0xE0000000 <= d <= 0xE0FFFFFF:
            e0_hits.append((0x0136CC00 + off, d))
    assert not e0_hits, f"unexpected 0xe0xxxxxx immext in wal_pdev_set_param: {e0_hits}"

    return {
        "wmi_init_matched_words": 92,
        "wmi_init_abi_w2_android": hex(w93[2]),
        "run1_total_cmds": sum(counts.values()),
        "run1_unique_cmd_ids": len(counts),
        "first_vdev_create_line": first_vdev_line,
        "param_0x2c_line": param_2c_lines[0],
        "wal_pdev_set_param_0xe0_immexts": 0,
    }


def verify_htt_mmio_qmi_and_unchecked_rxdma(
    cold_init_path: pathlib.Path,
    mmio_init_path: pathlib.Path,
    ipc_logs_path: pathlib.Path,
    boot76_path: pathlib.Path,
    hw_h: pathlib.Path,
    htt_h: pathlib.Path,
    fw_path: pathlib.Path,
) -> dict[str, Any]:
    cold_lines = cold_init_path.read_text(errors="replace").splitlines()
    # Mission-mode cold init starts at L78..L103
    srng_wires = [parse_word_kvs(l) for l in cold_lines[77:98] if "htt_srng_wire:" in l]
    rxsel_wires = [parse_word_kvs(l) for l in cold_lines[97:102] if "htt_rxsel_wire:" in l]
    htc_htt = [parse_word_kvs(l) for l in cold_lines[100:105] if "htc_htt:" in l]

    assert len(srng_wires) == 10, f"expected 10 htt_srng_wire in cold init, got {len(srng_wires)}"
    rids = [(w[0] >> 16) & 0xFF for w in srng_wires]
    assert rids == [5, 6, 9, 0, 7, 1, 10, 0, 1, 10], f"unexpected ring IDs: {rids}"
    # Verify ERR_DST (rid=7), RXDMA_HOST_BUF (rid=0), MON_STATUS (rid=1) w11/w12 vs WifiHw.h
    hw_txt = hw_h.read_text()
    htt_txt = htt_h.read_text()
    for sym, val in [
        ("kHttSrngW11RxdmaBuf", 0x00400000),
        ("kHttSrngW12RxdmaBuf", 0x00000400),
        ("kHttSrngW11RxdmaErr", 0x00010008),
        ("kHttSrngW11MonStatus", 0x00400002),
        ("kHttSrngW12MonStatus", 0x00000100),
    ]:
        assert re.search(rf"{sym}\s*=\s*0x{val:08x}u?", hw_txt, re.I), f"WifiHw.h mismatch {sym}"

    err_msg = srng_wires[4]
    assert (err_msg[0], err_msg[3], err_msg[11], err_msg[12]) == (0x0007010B, 0x00082000, 0x00010008, 0)
    assert len(rxsel_wires) == 2
    assert rxsel_wires[0][0] == 0x0C00010C and rxsel_wires[1][0] == 0x0C00020C
    for rx in rxsel_wires:
        assert (rx[1], rx[4], rx[5], rx[6], rx[7], rx[8], rx[11]) == (
            0x800, 0x1000000, 0x200000, 0xD, 0x110, 0x900000, 0x20
        )

    fst_msg = next(w for w in htc_htt if w[0] == 0x12)
    fisa_msg = next(w for w in htc_htt if w[0] == 0x15)
    assert (fst_msg[1], fst_msg[2], fst_msg[3]) == (0x21000100, 0x114000, 0x10)
    assert (fst_msg[4], fst_msg[5], fst_msg[6], fst_msg[7]) == (0xDA565A6D, 0xC20E5B25, 0x3D256741, 0xB08FA343)
    assert "0xda565a6du" in htt_txt and "0xb08fa343u" in htt_txt
    assert (fisa_msg[1], fisa_msg[2]) == (0x1F, 0xFFFFFFFF)

    # MMIO init: 44 pw_mmio_srng + 20 expected non-SRNG control writes
    mmio_lines = mmio_init_path.read_text(errors="replace").splitlines()
    srng_count = sum(1 for l in mmio_lines if "pw_mmio_srng:" in l)
    assert srng_count == 44, f"expected 44 pw_mmio_srng, got {srng_count}"
    writes: dict[int, list[int]] = {}
    for l in mmio_lines:
        m = re.search(r"reg=(0x[0-9a-fA-F]+)\s+val=(0x[0-9a-fA-F]+)", l)
        if m:
            writes.setdefault(int(m.group(1), 16), []).append(int(m.group(2), 16))
    for reg, val in EXPECTED_UMAC_DP_WRITES:
        assert val in writes.get(reg, []), f"kprobe_mmio_init missing 0x{reg:x}=0x{val:x}"

    # Verify Boot 76 read back exact matching DP state & QMI HOST_CAP
    b76 = boot76_path.read_text(errors="replace")
    assert "wbm0=0x113000 wbm1=0x51310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba" in b76
    assert "DP post-check: ix0=66543211 ix2=21987321 ix3=73219873 remap=00000000/00000000 pn=00000001 tclA4=00000c04 tcl6C0=00fac688" in b76
    assert "host_cap: nm_modem=0x2 ddr=0x98000000+0x18010000 build=2 mlo=1 feat=0x6 qdss=1 cal_done=1 cal_pass=0 stock_qmi=1" in b76
    assert "36 shadow registers" in b76

    ipc = ipc_logs_path.read_text(errors="replace")
    assert "Sending iova starting 0x98000000 with size 0x18010000" in ipc
    assert "Sending feature list 0x6" in ipc
    assert "Calibration done is 1" in ipc
    assert "Shadow reg v3 len: 36" in ipc

    # Unchecked 0xe094xxxx register sites in amss20.bin
    fw = fw_path.read_bytes()
    segs = parse_elf_segments(fw)
    verified_sites = []
    for seg_idx, va, exp_imm, desc in UNCHECKED_RXDMA_SITES:
        (w,) = struct.unpack_from("<I", read_seg(fw, segs, seg_idx, va, 4), 0)
        dec = decode_hexagon_immext(w)
        assert dec == exp_imm, f"site {desc} @0x{va:08x}: decoded 0x{dec or 0:08x} != 0x{exp_imm:08x}"
        verified_sites.append({"seg": seg_idx, "va": hex(va), "immext": hex(dec), "desc": desc})

    return {
        "htt_srng_wires": len(srng_wires),
        "htt_rids": rids,
        "mmio_srng_calls": srng_count,
        "umac_dp_controls_verified": len(EXPECTED_UMAC_DP_WRITES),
        "qmi_host_cap_matched": True,
        "unchecked_rxdma_sites": verified_sites,
    }


def run_selftest() -> None:
    # 1. Hexagon immext decoder
    assert decode_hexagon_immext(0x0E095081) == 0xE0942040
    assert decode_hexagon_immext(0x0E095115) == 0xE0944540
    assert decode_hexagon_immext(0x0E095300) == 0xE094C000
    assert decode_hexagon_immext(0x78004380) is None

    # 2. Safe --out rejection inside git repo
    try:
        ensure_safe_out_path(ROOT / "tools/forbidden.json")
        raise AssertionError("ensure_safe_out_path failed to reject repo path")
    except ValueError:
        pass

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td) / "ok.json"
        ensure_safe_out_path(tmp)

    # 3. Synthetic WMI_INIT word extraction
    assert parse_word_kvs("w0=0x4a001c w9=0x5 w92=0x120000") == {0: 0x4A001C, 9: 0x5, 92: 0x120000}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run hermetic self-tests")
    ap.add_argument("--check", action="store_true", help="Run full offline Candidate G verification")
    ap.add_argument("--out", type=pathlib.Path, help="Optional JSON report path (must be outside repo)")
    args = ap.parse_args(argv)

    if not args.selftest and not args.check:
        ap.error("specify --selftest and/or --check")

    report: dict[str, Any] = {}
    if args.selftest:
        run_selftest()
        report["selftest"] = "ok"
        print("selftest: PASS")

    if args.check:
        for req in [DUMP, BASELINE_DIR, HWIO_DIR, FW_ELF]:
            if not req.exists():
                raise FileNotFoundError(f"missing private dump path: {req}")
        s1 = verify_cross_boot_and_hwio(DUMP, HWIO_DIR)
        s2 = verify_wmi_init_and_run1_audit(
            BASELINE_DIR / "kprobe_wmi_init_full.txt", WIFIWMI_H, WIFILINK_H, FW_ELF
        )
        s3 = verify_htt_mmio_qmi_and_unchecked_rxdma(
            BASELINE_DIR / "kprobe_cold_init.txt",
            BASELINE_DIR / "kprobe_mmio_init.txt",
            BASELINE_DIR / "ipc_logs_pre.txt",
            DUMP / "boot76-wifi.log",
            WIFIHW_H,
            WIFIHTT_H,
            FW_ELF,
        )
        report["check"] = {"cross_boot_hwio": s1, "wmi_run1": s2, "htt_dp_qmi_rxdma": s3}
        print(
            "check: PASS (6 boots lockstep, WMI_INIT 92/92 + w2, "
            f"{s2['run1_total_cmds']} Run1 WMI / {s2['run1_unique_cmd_ids']} IDs, "
            "seg7 wal_pdev_set_param 0 0xe0xxxxxx, 10 HTT 0x0b + 2 0x0c + 0x12 + 0x15, "
            f"{s3['umac_dp_controls_verified']} UMAC DP regs + {s3['mmio_srng_calls']} SRNGs, "
            f"{len(s3['unchecked_rxdma_sites'])} unchecked 0xe094 sites)"
        )

    if args.out is not None:
        ensure_safe_out_path(args.out)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
