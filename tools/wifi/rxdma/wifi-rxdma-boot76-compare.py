#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and comparator for Boot 76 macOS WCN7850 (kiwi_v2) RXDMA diagnostics:
88-word RXDMA control block vs stock Android (android-rxdma-hwio-20261213),
7-stage RING_MISC bit 7 (SRNG_IS_IDLE) & SRNG_STATUS timeline,
rx3.m0 vs rx3.m1 hardware consumption control group, dst0.m0 27-frame ring,
rx0/rx1/rx3 repost/writeback parity, hal_srng (rxhw) lock state at line#845,
halmac0/1 byte_06 bits[2:1], and amss20.bin 0xe0944090 bit 16 writer instructions.

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-boot76-compare.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-boot76-compare.py --check [--out <outside-repo>]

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
DEFAULT_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"
DEFAULT_HWIO_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"

HOLE_SENTINEL = 0xDEADC0DE
HOLE_ADDRS = frozenset(
    {
        0x00944040,
        0x00944044,
        0x00944048,
        0x0094404C,
        0x00944050,
        0x00944070,
        0x00944074,
    }
)

# 11 rows x 8 words = 88 words covering 0x00944000..40a0, 0x00945500..5580, 0x00946700..6760
CTL88_ROW_BASES: tuple[int, ...] = (
    0x00944000,
    0x00944040,
    0x00944060,
    0x00944080,
    0x00945500,
    0x00945520,
    0x00945540,
    0x00945560,
    0x00946700,
    0x00946720,
    0x00946740,
)

# Note: 0x00944020..403c is NOT part of ctl88 (h_ctl4000.bin is 8 words @00944000,
# h_ctl4040.bin is 24 words @00944040..409c, h_ctl5500.bin is 32 words @00945500..557c,
# h_ctl6700.bin is 24 words @00946700..675c; 8+24+32+24 = 88 words).
ANDROID_CTL_FILES: tuple[tuple[str, int, int], ...] = (
    ("h_ctl4000.bin", 0x00944000, 8),
    ("h_ctl4040.bin", 0x00944040, 24),
    ("h_ctl5500.bin", 0x00945500, 32),
    ("h_ctl6700.bin", 0x00946700, 24),
)

PRE_HTT_EXPECTED_DIFF_ADDRS = frozenset(
    {
        0x00944000,
        0x00944008,
        0x0094400C,
        0x0094401C,
        0x00944064,
        0x0094406C,
        0x00944078,
        0x00944090,
        0x00945528,
        0x00945538,
        0x00946728,
        0x00946738,
    }
)

EXPECTED_Q6DUMP_TAGS: dict[str, int] = {
    "hram": 368,
    "rxhw": 115,
    "rx3buf": 132,
    "halmac": 2,
    "halmac0": 1,
    "halmac1": 1,
}

EXPECTED_STAGE_ORDER: tuple[str, ...] = (
    "post-wmi-ready",
    "post-htt-srng",
    "post-htt-rxsel",
    "before-scan",
    "first-non-idle",
    "after-scan",
    "fail-state",
)

EXPECTED_CTL88_STAGES: tuple[str, ...] = (
    "post-wmi-ready",
    "post-htt-rxsel",
    "before-scan",
    "after-scan",
    "fail-state",
)

# Hexagon machine words in amss20.bin WLAN User-PD:
# 0x8cc35003 = { r3 = setbit(r3,#0x10) }
# 0x8cc35023 = { r3 = clrbit(r3,#0x10) }
EXPECTED_FW_WORDS: dict[int, int] = {
    0x017A48EC: 0x8CC35003,
    0x017A4908: 0x8CC35023,
    0x01369BE4: 0x8CC35003,
    0x01369C08: 0x8CC35023,
    0x01422BC8: 0x01A2A288,
}

RE_STAGE = re.compile(
    r"rxdma stage (?P<stage>[a-z0-9-]+) \(step=(?P<step>\d+)\): "
    r"misc\(rx0=(?P<rx0>[0-9a-f]{8}) rx1=(?P<rx1>[0-9a-f]{8}) "
    r"rx3=(?P<rx3>[0-9a-f]{8}) dst0=(?P<dst0>[0-9a-f]{8}) "
    r"rx2=(?P<rx2>[0-9a-f]{8}) rx4=(?P<rx4>[0-9a-f]{8}) "
    r"m1_rx1=(?P<m1_rx1>[0-9a-f]{8})\) "
    r"st\(rx0=(?P<st_rx0>[0-9a-f]{8}) rx1=(?P<st_rx1>[0-9a-f]{8}) "
    r"rx3=(?P<st_rx3>[0-9a-f]{8}) dst0_hp=(?P<dst0_hp>[0-9a-f]{8})\) "
    r"ctl\(4054=(?P<c4054>[0-9a-f]{8}) 4078=(?P<c4078>[0-9a-f]{8})"
)

RE_CTL88 = re.compile(
    r"rxdma ctl88 \((?P<stage>[a-z0-9-]+)\) @(?P<addr>[0-9a-f]{8}):"
    r"(?P<words>(?: [0-9a-f]{8}){8})"
)

RE_Q6ROW = re.compile(
    r"q6dump (?P<tag>[a-z0-9]+) @(?P<addr>[0-9a-f]{8}):"
    r"(?P<words>(?: [0-9a-f]{8}){8})"
)

RE_Q6SUM = re.compile(
    r"q6dump (?P<tag>[a-z0-9]+): (?P<rows>\d+) rows, "
    r"(?P<skipped>\d+) zero rows skipped, dropped (?P<dropped>\d+)"
)

RE_Q6PTRS = re.compile(
    r"q6 rxdma ptrs: rx1_tp\[@0147f318\]=(?P<rx1_tp>[0-9a-f]{8}) "
    r"dst0_hp\[@0147f320\]=(?P<dst0_hp>[0-9a-f]{8}) "
    r"rx0_tp\[@0147f30c\]=(?P<rx0_tp>[0-9a-f]{8}) "
    r"rx3_tp\[@0147f31c\]=(?P<rx3_tp>[0-9a-f]{8})"
)


def _check_out_path_outside_repo(out_path: pathlib.Path) -> pathlib.Path:
    resolved = out_path.expanduser().resolve()
    try:
        resolved.relative_to(ROOT)
    except ValueError:
        return resolved
    raise ValueError(f"Refusing to write output inside git repository: {resolved}")


def parse_android_ctl88(hwio_dir: pathlib.Path) -> dict[int, int]:
    """Load the 88-word stock Android RXDMA control block from h_ctl*.bin."""
    words: dict[int, int] = {}
    for fname, base, count in ANDROID_CTL_FILES:
        raw = (hwio_dir / fname).read_bytes()
        if len(raw) != count * 4:
            raise ValueError(f"{fname}: expected {count * 4} B, got {len(raw)} B")
        unpacked = struct.unpack(f"<{count}I", raw)
        for i, val in enumerate(unpacked):
            words[base + i * 4] = val
    if len(words) != 88:
        raise ValueError(f"expected 88 Android ctl words, got {len(words)}")
    return words


def parse_boot76_log(text: str) -> dict[str, Any]:
    """Parse Boot 76 stages, ctl88 snapshots, q6dump summaries/rows, and crash ptrs."""
    stages: list[dict[str, Any]] = []
    ctl88: dict[str, dict[int, int]] = {}
    q6rows: dict[str, dict[int, tuple[int, ...]]] = {}
    q6sum: dict[str, dict[str, int]] = {}
    q6ptrs: dict[str, int] | None = None
    rxdmadiag_opt: int | None = None

    for line in text.splitlines():
        if "options: rxdmadiag " in line:
            m_opt = re.search(r"options: rxdmadiag 0x([0-9a-fA-F]+)", line)
            if m_opt:
                rxdmadiag_opt = int(m_opt.group(1), 16)
            continue

        m = RE_STAGE.search(line)
        if m:
            stages.append(
                {
                    "stage": m.group("stage"),
                    "step": int(m.group("step")),
                    "misc": {
                        k: int(m.group(k), 16)
                        for k in ("rx0", "rx1", "rx3", "dst0", "rx2", "rx4", "m1_rx1")
                    },
                    "st": {
                        "rx0": int(m.group("st_rx0"), 16),
                        "rx1": int(m.group("st_rx1"), 16),
                        "rx3": int(m.group("st_rx3"), 16),
                        "dst0_hp": int(m.group("dst0_hp"), 16),
                    },
                    "ctl": {
                        "4054": int(m.group("c4054"), 16),
                        "4078": int(m.group("c4078"), 16),
                    },
                }
            )
            continue

        m = RE_CTL88.search(line)
        if m:
            st = m.group("stage")
            base = int(m.group("addr"), 16)
            ws = [int(x, 16) for x in m.group("words").split()]
            dest = ctl88.setdefault(st, {})
            for i, val in enumerate(ws):
                dest[base + i * 4] = val
            continue

        m = RE_Q6ROW.search(line)
        if m:
            tag = m.group("tag")
            addr = int(m.group("addr"), 16)
            ws = tuple(int(x, 16) for x in m.group("words").split())
            q6rows.setdefault(tag, {})[addr] = ws
            continue

        m = RE_Q6SUM.search(line)
        if m:
            q6sum[m.group("tag")] = {
                "rows": int(m.group("rows")),
                "skipped": int(m.group("skipped")),
                "dropped": int(m.group("dropped")),
            }
            continue

        m = RE_Q6PTRS.search(line)
        if m:
            q6ptrs = {k: int(m.group(k), 16) for k in ("rx1_tp", "dst0_hp", "rx0_tp", "rx3_tp")}

    return {
        "rxdmadiag_opt": rxdmadiag_opt,
        "stages": stages,
        "ctl88": ctl88,
        "q6rows": q6rows,
        "q6sum": q6sum,
        "q6ptrs": q6ptrs,
    }


def diff_ctl88(mac_words: dict[int, int], and_words: dict[int, int]) -> list[dict[str, Any]]:
    """Compute sorted per-register diffs across all 88 RXDMA control words."""
    if set(mac_words) != set(and_words):
        raise ValueError(
            f"ctl88 address set mismatch: mac={len(mac_words)} and={len(and_words)}"
        )
    diffs: list[dict[str, Any]] = []
    for addr in sorted(and_words):
        mv = mac_words[addr]
        av = and_words[addr]
        if mv != av:
            diffs.append(
                {
                    "addr": f"0x{addr:08x}",
                    "addr_int": addr,
                    "macos": f"0x{mv:08x}",
                    "android": f"0x{av:08x}",
                    "xor": f"0x{mv ^ av:08x}",
                }
            )
    return diffs


def _assemble_region(rows: dict[int, tuple[int, ...]], start: int, end: int) -> bytes:
    out = bytearray()
    for addr in range(start, end, 0x20):
        ws = rows.get(addr, (0,) * 8)
        out.extend(struct.pack("<8I", *ws))
    return bytes(out)


def verify_amss20_writers(fw_path: pathlib.Path) -> dict[str, str]:
    """Verify the 0xe0944090 bit 16 set/clear instructions & seg10 hook in amss20.bin."""
    raw = fw_path.read_bytes()
    (e_phoff,) = struct.unpack_from("<I", raw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", raw, 42)
    segs: list[tuple[int, int, int, int]] = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, _, p_filesz, _, _, _ = struct.unpack_from("<8I", raw, off)
        if p_type == 1 and p_filesz > 0 and i >= 7:
            segs.append((i, p_vaddr, p_offset, p_filesz))

    found: dict[str, str] = {}
    for va, expected in EXPECTED_FW_WORDS.items():
        val = None
        for _, p_vaddr, p_offset, p_filesz in segs:
            if p_vaddr <= va and va + 4 <= p_vaddr + p_filesz:
                (val,) = struct.unpack_from("<I", raw, p_offset + (va - p_vaddr))
                break
        if val != expected:
            raise AssertionError(
                f"amss20.bin @{va:#010x}: got {val}, expected {expected:#010x}"
            )
        found[f"0x{va:08x}"] = f"0x{val:08x}"
    return found


def verify_boot76(
    log_path: pathlib.Path,
    hwio_dir: pathlib.Path,
    fw_path: pathlib.Path,
) -> dict[str, Any]:
    """Run all Boot 76 offline parity & hardware-state assertions."""
    log_bytes = log_path.read_bytes()
    log_sha256 = hashlib.sha256(log_bytes).hexdigest()
    parsed = parse_boot76_log(log_bytes.decode("utf-8", errors="replace"))
    and_ctl = parse_android_ctl88(hwio_dir)

    if parsed["rxdmadiag_opt"] != 1:
        raise AssertionError(f"expected options: rxdmadiag 0x1, got {parsed['rxdmadiag_opt']}")

    # 1. Verify q6dump completeness (0 dropped across all 6 tags)
    q6sum = parsed["q6sum"]
    for tag, exp_rows in EXPECTED_Q6DUMP_TAGS.items():
        if tag not in q6sum:
            raise AssertionError(f"missing q6dump summary for tag={tag}")
        if q6sum[tag]["dropped"] != 0:
            raise AssertionError(f"q6dump {tag}: dropped={q6sum[tag]['dropped']} != 0")
        if q6sum[tag]["rows"] != exp_rows:
            raise AssertionError(
                f"q6dump {tag}: rows={q6sum[tag]['rows']} != expected {exp_rows}"
            )
        if len(parsed["q6rows"].get(tag, {})) != exp_rows:
            raise AssertionError(
                f"q6dump {tag}: parsed rows={len(parsed['q6rows'].get(tag, {}))} != {exp_rows}"
            )

    # 2. Verify all 5 ctl88 snapshots against Android 88-word baseline
    ctl88 = parsed["ctl88"]
    if tuple(ctl88.keys()) != EXPECTED_CTL88_STAGES:
        raise AssertionError(
            f"ctl88 stages={tuple(ctl88.keys())} != {EXPECTED_CTL88_STAGES}"
        )

    ctl88_report: dict[str, Any] = {}
    for st in EXPECTED_CTL88_STAGES:
        mac_words = ctl88[st]
        if len(mac_words) != 88:
            raise AssertionError(f"ctl88 ({st}): got {len(mac_words)} words, expected 88")
        for h_addr in HOLE_ADDRS:
            if mac_words[h_addr] != HOLE_SENTINEL or and_ctl[h_addr] != HOLE_SENTINEL:
                raise AssertionError(
                    f"ctl88 ({st}) hole {h_addr:#010x}: mac={mac_words[h_addr]:#x} "
                    f"and={and_ctl[h_addr]:#x}"
                )
        diffs = diff_ctl88(mac_words, and_ctl)
        diff_addrs = {d["addr_int"] for d in diffs}
        if st == "post-wmi-ready":
            if diff_addrs != PRE_HTT_EXPECTED_DIFF_ADDRS:
                raise AssertionError(
                    f"post-wmi-ready diff set mismatch: {[hex(x) for x in sorted(diff_addrs)]}"
                )
        elif st in ("post-htt-rxsel", "before-scan", "fail-state"):
            if diff_addrs != {0x00944090}:
                raise AssertionError(
                    f"{st}: expected sole diff 0x00944090, got {diffs}"
                )
            if mac_words[0x00944090] != 0x00060A3F or and_ctl[0x00944090] != 0x00070A3F:
                raise AssertionError(
                    f"{st} 0x00944090: mac={mac_words[0x00944090]:#010x} "
                    f"and={and_ctl[0x00944090]:#010x}"
                )
        elif st == "after-scan":
            if diff_addrs != {0x00944078, 0x00944090}:
                raise AssertionError(
                    f"after-scan: expected diffs {{0x00944078, 0x00944090}}, got {diffs}"
                )
            if mac_words[0x00944078] != 0x00000001 or and_ctl[0x00944078] != 0x00000021:
                raise AssertionError(
                    f"after-scan 0x00944078: mac={mac_words[0x00944078]:#010x}"
                )
        ctl88_report[st] = {
            "matched_words": 88 - len(diffs),
            "diff_count": len(diffs),
            "diffs": [{k: v for k, v in d.items() if k != "addr_int"} for d in diffs],
        }

    # 3. Verify 7-stage RING_MISC bit 7 (SRNG_IS_IDLE) & SRNG_STATUS timeline
    stages = parsed["stages"]
    stage_names = tuple(s["stage"] for s in stages)
    if stage_names != EXPECTED_STAGE_ORDER:
        raise AssertionError(f"stage order={stage_names} != {EXPECTED_STAGE_ORDER}")
    smap = {s["stage"]: s for s in stages}

    # Pre-RX stages: rx0/rx1/rx3 all IDLE (0x80c0)
    if smap["post-wmi-ready"]["st"] != {
        "rx0": 0x002E0010,
        "rx1": 0x00260018,
        "rx3": 0x00260018,
        "dst0_hp": 0,
    }:
        raise AssertionError(f"post-wmi-ready st mismatch: {smap['post-wmi-ready']['st']}")
    if smap["post-wmi-ready"]["ctl"]["4078"] != 0x00000020:
        raise AssertionError("post-wmi-ready 4078 != 0x20")
    if smap["post-wmi-ready"]["misc"]["rx2"] != 0x80 or smap["post-wmi-ready"]["misc"]["rx4"] != 0x80:
        raise AssertionError("post-wmi-ready rx2/rx4 should be 0x80")

    for st_name in ("post-wmi-ready", "post-htt-srng", "post-htt-rxsel"):
        for r in ("rx0", "rx1", "rx3", "m1_rx1"):
            if smap[st_name]["misc"][r] != 0x000080C0:
                raise AssertionError(
                    f"{st_name} {r} misc={smap[st_name]['misc'][r]:#010x} != 0x80c0"
                )
        if smap[st_name]["st"]["dst0_hp"] != 0:
            raise AssertionError(f"{st_name} dst0_hp != 0")

    for st_name in ("post-htt-srng", "post-htt-rxsel"):
        if smap[st_name]["st"] != {
            "rx0": 0x003E0000,
            "rx1": 0x003E0000,
            "rx3": 0x003E0000,
            "dst0_hp": 0,
        }:
            raise AssertionError(f"{st_name} st mismatch: {smap[st_name]['st']}")
        if smap[st_name]["ctl"]["4078"] != 0x00000021:
            raise AssertionError(f"{st_name} 4078 != 0x21")
        if smap[st_name]["misc"]["rx2"] != 0x80C2 or smap[st_name]["misc"]["rx4"] != 0x80C2:
            raise AssertionError(f"{st_name} rx2/rx4 != 0x80c2")

    # Post-first-frame stages: rx0/rx1/rx3 all !IDLE (0x8040), dst0/rx2/rx4/m1_rx1 remain IDLE (bit 7 = 1)
    expected_dst0_hp = {
        "before-scan": 0x10,
        "first-non-idle": 0x20,
        "after-scan": 0xD8,
        "fail-state": 0xD8,
    }
    for st_name, exp_hp in expected_dst0_hp.items():
        s = smap[st_name]
        if s["st"]["dst0_hp"] != exp_hp:
            raise AssertionError(f"{st_name} dst0_hp={s['st']['dst0_hp']:#x} != {exp_hp:#x}")
        for r in ("rx0", "rx1", "rx3"):
            if s["misc"][r] != 0x00008040:
                raise AssertionError(f"{st_name} {r} misc={s['misc'][r]:#010x} != 0x8040")
        if s["misc"]["dst0"] != 0x004080C0:
            raise AssertionError(f"{st_name} dst0 misc={s['misc']['dst0']:#010x} != 0x004080c0")
        if s["misc"]["m1_rx1"] != 0x000080C0:
            raise AssertionError(f"{st_name} m1_rx1 misc != 0x80c0")
        if s["misc"]["rx2"] != 0x80C2 or s["misc"]["rx4"] != 0x80C2:
            raise AssertionError(f"{st_name} rx2/rx4 misc != 0x80c2")

    # 4. Verify rx3buf (rx3.m0 vs rx3.m1 control group), dst0.m0 (27 frames), hram rings, rxhw, halmac
    hram = _assemble_region(parsed["q6rows"]["hram"], 0x0147F000, 0x01485000)
    rx3buf = _assemble_region(parsed["q6rows"]["rx3buf"], 0x014A9880, 0x014AA900)
    rxhw = _assemble_region(parsed["q6rows"]["rxhw"], 0x015189E0, 0x01519840)

    tp_words = struct.unpack_from("<12I", hram, 0x300)
    # 0x0147f308 = 0x14, 0x0147f30c (rx0_tp) = 0x36, 0x0147f318 (rx1_tp) = 0,
    # 0x0147f31c (rx3_tp) = 0, 0x0147f320 (dst0_hp) = 0xd8
    if tp_words[2] != 0x14 or tp_words[3] != 0x36 or tp_words[6] != 0 or tp_words[7] != 0 or tp_words[8] != 0xD8:
        raise AssertionError(f"unexpected @0147f300 writeback words: {[hex(x) for x in tp_words]}")
    if parsed["q6ptrs"] != {
        "rx1_tp": 0,
        "dst0_hp": 0xD8,
        "rx0_tp": 0x36,
        "rx3_tp": 0,
    }:
        raise AssertionError(f"q6 rxdma ptrs mismatch: {parsed['q6ptrs']}")

    frames_from_dst0 = 0xD8 // 8
    frames_from_rx0 = 0x36 // 2
    if frames_from_dst0 != 27 or frames_from_rx0 != 27:
        raise AssertionError("1:1 frame count identity failed")

    # Ring entries in HRAM
    rx0_ring = [struct.unpack_from("<2I", hram, (0x01482910 - 0x0147F000) + i * 8) for i in range(32)]
    rx1_ring = [struct.unpack_from("<2I", hram, (0x01484AA8 - 0x0147F000) + i * 8) for i in range(32)]
    rx3_ring = [struct.unpack_from("<2I", hram, (0x01484BB0 - 0x0147F000) + i * 8) for i in range(32)]

    # rx0.m0: 32/32 slots populated in period-8 round-robin
    for i in range(32):
        if rx0_ring[i] != rx0_ring[i % 8] or rx0_ring[i][0] == 0:
            raise AssertionError(f"rx0.m0 slot {i} round-robin mismatch")
    # rx1.m0 and rx3.m0: 31/32 slots populated in period-12 round-robin, slot 31 == (0, 0)
    for rname, ring in (("rx1.m0", rx1_ring), ("rx3.m0", rx3_ring)):
        for i in range(31):
            if ring[i] != ring[i % 12] or ring[i][0] == 0:
                raise AssertionError(f"{rname} slot {i} period-12 mismatch")
        if ring[31] != (0, 0):
            raise AssertionError(f"{rname} slot 31 expected (0,0), got {ring[31]}")

    # rx3.m0 12 buffers (0x014a9880..0x014a9e00): hardware-written rx1.m0 addrs + len_flags, then 0x1234 restamped
    rx3_m0_len_flags: list[str] = []
    for i in range(12):
        w = struct.unpack_from("<32I", rx3buf, i * 128)
        if w[0] != 0x00000061 or w[1] != 0 or w[2] != 0 or w[3] != 0x00010000:
            raise AssertionError(f"rx3.m0[{i}] unexpected hdr: {[hex(x) for x in w[:4]]}")
        if (w[8] >> 16) != 0x1234:
            raise AssertionError(f"rx3.m0[{i}] missing 0x1234 restamp: {w[8]:#010x}")
        # Low 16 bits of s0[0] + full s0[1] must match rx1.m0[i] hardware buffer address/cookie!
        rx1_lo, rx1_hi = rx1_ring[i]
        if (w[8] & 0xFFFF) != (rx1_lo & 0xFFFF) or w[9] != rx1_hi:
            raise AssertionError(
                f"rx3.m0[{i}] s0=({w[8]:#010x},{w[9]:#010x}) != rx1.m0[{i}]=({rx1_lo:#010x},{rx1_hi:#010x})"
            )
        if w[10] == 0 or w[12] != 0:
            raise AssertionError(
                f"rx3.m0[{i}] expected non-zero hw len/flags & cleared s1, got w[10]={w[10]:#x} w[12]={w[12]:#x}"
            )
        rx3_m0_len_flags.append(f"0x{w[10]:08x}")

    # rx3.m1 12 buffers (0x014aa300..0x014aa880): same-boot MAC1 control group (0 frames -> untouched 0x12340000)
    for i in range(12):
        w = struct.unpack_from("<32I", rx3buf, 0xA80 + i * 128)
        if w[0] != 0x00000061 or w[3] != 0:
            raise AssertionError(f"rx3.m1[{i}] expected untouched hdr, got {[hex(x) for x in w[:4]]}")
        if w[8] != 0x12340000 or w[9] != 0 or w[10] != 0 or w[12] != 0x12340000:
            raise AssertionError(
                f"rx3.m1[{i}] expected untouched 0x12340000 stamps, got {w[8]:#x} {w[9]:#x} {w[10]:#x} {w[12]:#x}"
            )

    # dst0.m0 32 x 32 B descriptors @ 0x014a9ec0: frames 0..26 cycle rx3.m0[i%12], frames 27..31 == 0
    dst0_off = 0x014A9EC0 - 0x014A9880
    for f in range(27):
        dw = struct.unpack_from("<8I", rx3buf, dst0_off + f * 32)
        exp_buf_lo, exp_buf_hi = rx3_ring[f % 12]
        if dw[0] != exp_buf_lo or dw[1] != exp_buf_hi:
            raise AssertionError(
                f"dst0.m0 frame[{f}] buf=({dw[0]:#x},{dw[1]:#x}) != rx3[{f%12}]=({exp_buf_lo:#x},{exp_buf_hi:#x})"
            )
    for f in range(27, 32):
        dw = struct.unpack_from("<8I", rx3buf, dst0_off + f * 32)
        if any(dw):
            raise AssertionError(f"dst0.m0 frame[{f}] expected zero, got {dw}")

    # rxhw (hal_srng array, 0x98 B stride starting at +0x18 = 0x015189f8)
    srng0 = struct.unpack_from("<38I", rxhw, 0x18 + 0 * 0x98)  # rx0.m0
    srng2 = struct.unpack_from("<38I", rxhw, 0x18 + 2 * 0x98)  # rx1.m0
    srng6 = struct.unpack_from("<38I", rxhw, 0x18 + 6 * 0x98)  # rx3.m0
    if srng0[14] != 1 or srng0[15] != 0x00060004 or srng0[16] != 0x36:
        raise AssertionError(f"hal_srng[0] rx0.m0 unexpected: en={srng0[14]} hp={srng0[15]:#x} tp={srng0[16]:#x}")
    if srng2[14] != 0 or srng2[15] != 0x003E003E or srng2[16] != 0:
        raise AssertionError(f"hal_srng[2] rx1.m0 unexpected: en={srng2[14]} hp={srng2[15]:#x} tp={srng2[16]:#x}")
    if srng6[14] != 1 or srng6[15] != 0x003E003E or srng6[16] != 0:
        raise AssertionError(f"hal_srng[6] rx3.m0 unexpected: en={srng6[14]} hp={srng6[15]:#x} tp={srng6[16]:#x}")

    # halmac table (@015345e0) and halmac0/1 structs (@01569f50, @0156a068)
    halmac_row0 = parsed["q6rows"]["halmac"][0x015345E0]
    if halmac_row0[6] != 0x01569F50 or halmac_row0[7] != 0x0156A068:
        raise AssertionError(
            f"halmac ptrs unexpected: {halmac_row0[6]:#010x} {halmac_row0[7]:#010x}"
        )
    hm0 = parsed["q6rows"]["halmac0"][0x01569F50]
    hm1 = parsed["q6rows"]["halmac1"][0x0156A068]
    if hm0[1] != 0x00480001 or hm1[1] != 0x00480001:
        raise AssertionError(f"halmac0/1 word[1] unexpected: {hm0[1]:#010x} {hm1[1]:#010x}")
    hm0_byte06 = (hm0[1] >> 16) & 0xFF
    hm1_byte06 = (hm1[1] >> 16) & 0xFF
    if ((hm0_byte06 >> 1) & 3) != 0 or ((hm1_byte06 >> 1) & 3) != 0:
        raise AssertionError("halmac0/1 byte_06 bits[2:1] expected 0")

    fw_words = verify_amss20_writers(fw_path)

    return {
        "log_sha256": log_sha256,
        "q6dump_summary": q6sum,
        "ctl88": ctl88_report,
        "stage_timeline": [
            {
                "stage": s["stage"],
                "step": s["step"],
                "rx0_misc": f"0x{s['misc']['rx0']:08x}",
                "rx1_misc": f"0x{s['misc']['rx1']:08x}",
                "rx3_misc": f"0x{s['misc']['rx3']:08x}",
                "m1_rx1_misc": f"0x{s['misc']['m1_rx1']:08x}",
                "dst0_hp": f"0x{s['st']['dst0_hp']:08x}",
                "ctl_4078": f"0x{s['ctl']['4078']:08x}",
            }
            for s in stages
        ],
        "rx3_control_group": {
            "frames_dst0": frames_from_dst0,
            "frames_rx0_tp": frames_from_rx0,
            "rx3_m0_restamped_hw_filled": 12,
            "rx3_m1_untouched_12340000": 12,
            "rx1_rx3_repost_slots_filled": 31,
            "rx3_m0_len_flags_sample": rx3_m0_len_flags[:4],
            "hal_srng_rx1_locked_at_crash": srng2[14] == 0,
        },
        "halmac": {
            "halmac0_va": "0x01569f50",
            "halmac1_va": "0x0156a068",
            "halmac0_word1": f"0x{hm0[1]:08x}",
            "halmac1_word1": f"0x{hm1[1]:08x}",
            "byte06_bits_2_1": 0,
        },
        "amss20_4090_writers": fw_words,
    }


def run_selftest() -> None:
    """In-memory self-test of parser, 88-word diff, stage checks, and repo-write guard."""
    # 1. Repo-write guard must reject paths inside ROOT
    try:
        _check_out_path_outside_repo(ROOT / "tools/should-not-write.json")
    except ValueError:
        pass
    else:
        raise AssertionError("repo-write guard failed to reject path inside ROOT")

    # 2. Synthetic ctl88 diff test (87/88 identical, sole diff 0x00944090 bit 16)
    base_addrs = [
        base + i * 4
        for base, cnt in (
            (0x00944000, 8),
            (0x00944040, 24),
            (0x00945500, 32),
            (0x00946700, 24),
        )
        for i in range(cnt)
    ]
    assert len(base_addrs) == 88
    and_w = {a: (HOLE_SENTINEL if a in HOLE_ADDRS else 0x11110000 | (a & 0xFFFF)) for a in base_addrs}
    and_w[0x00944090] = 0x00070A3F
    mac_w = dict(and_w)
    mac_w[0x00944090] = 0x00060A3F
    diffs = diff_ctl88(mac_w, and_w)
    assert len(diffs) == 1 and diffs[0]["addr"] == "0x00944090" and diffs[0]["xor"] == "0x00010000"

    # 3. Synthetic log parser test
    synth = "\n".join(
        [
            "9 PianoWifi: options: rxdmadiag 0x1",
            (
                "1415 PianoWifi: level 6: rxdma stage post-wmi-ready (step=633): "
                "misc(rx0=000080c0 rx1=000080c0 rx3=000080c0 dst0=000080c0 "
                "rx2=00000080 rx4=00000080 m1_rx1=000080c0) "
                "st(rx0=002e0010 rx1=00260018 rx3=00260018 dst0_hp=00000000) "
                "ctl(4054=00000000 4078=00000020 40"
            ),
            (
                "1420 PianoWifi: level 6: rxdma ctl88 (post-wmi-ready) @00944080: "
                "c2000019 00007007 00000400 00000000 00060a3f 1030c003 00000000 55555545 [+2462 ms]"
            ),
            (
                "2885 PianoWifi: crash: q6dump halmac0 @01569f50: "
                "00000001 00480001 00000011 00000011 0000000a 00000013 0000001c 00000156"
            ),
            "2886 PianoWifi: crash: q6dump halmac0: 1 rows, 0 zero rows skipped, dropped 0",
            (
                "2188 PianoWifi: crash: q6 rxdma ptrs: rx1_tp[@0147f318]=00000000 "
                "dst0_hp[@0147f320]=000000d8 rx0_tp[@0147f30c]=00000036 rx3_tp[@0147f31c]=00000000"
            ),
        ]
    )
    p = parse_boot76_log(synth)
    assert p["rxdmadiag_opt"] == 1
    assert len(p["stages"]) == 1 and p["stages"][0]["stage"] == "post-wmi-ready"
    assert p["ctl88"]["post-wmi-ready"][0x00944090] == 0x00060A3F
    assert p["q6rows"]["halmac0"][0x01569F50][1] == 0x00480001
    assert p["q6sum"]["halmac0"]["dropped"] == 0
    assert p["q6ptrs"]["dst0_hp"] == 0xD8 and p["q6ptrs"]["rx0_tp"] == 0x36
    print("wifi-rxdma-boot76-compare.py selftest: PASS")


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify Boot 76 log vs Android HWIO & amss20.bin")
    ap.add_argument("--log", type=pathlib.Path, default=DEFAULT_LOG, help="Path to boot76-wifi.log")
    ap.add_argument("--hwio-dir", type=pathlib.Path, default=DEFAULT_HWIO_DIR, help="Path to Android HWIO dir")
    ap.add_argument("--fw", type=pathlib.Path, default=DEFAULT_FW, help="Path to amss20.bin")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path (outside repo)")
    args = ap.parse_args(argv)

    if not args.selftest and not args.check:
        ap.error("Specify --selftest and/or --check")

    if args.selftest:
        run_selftest()

    if args.check:
        out_path = _check_out_path_outside_repo(args.out) if args.out else None
        report = verify_boot76(args.log, args.hwio_dir, args.fw)
        if out_path is not None:
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(
            "wifi-rxdma-boot76-compare.py check: PASS "
            f"(ctl88 post-htt-rxsel/before-scan/fail-state=87/88 sole-diff=0x00944090 "
            f"0x00060a3f!=0x00070a3f, stages=7/7, q6dump dropped=0, "
            f"frames=27/27, rx3.m0=12/12 hw-filled vs rx3.m1=12/12 untouched, "
            f"halmac0/1 byte_06=0x48)"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
