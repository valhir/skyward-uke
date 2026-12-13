#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline spec verifier and Boot 79 Q6-peek / DP-full23 comparator.

What it verifies 100% offline:
1. amss20.bin QMI 0x0030 handler (0x018c6e68) raw-VA bypass (mem_type=0x25) and
   mem_type=0x0c HWIO offset convention (0x00943000 -> e0943000), cross-checked
   against android-rxdma-hwio-20261213/manifest.json, h_r2*.bin, s_tp_*.bin,
   WifiWlfw.h, and PianoWifi.cpp.
2. Android kprobe_mmio_init.txt ring geometry (R0, R2, entry words, ring_id,
   RING_MISC, CE4_SRC=256, TCL4=1024, WBM2SW5 rid=133, REO2SW5..8 rid=5..8)
   against WifiHw.h, WifiCe.h, and WifiDp.h.
3. Optional `--log <boot79-wifi.log>` parser decoding `level 6: q6peek` snapshots
   and classifying rx1/rx3 R2.tp vs tp_area into Branch A (pure TP_ADDR writeback
   block) vs Branch B (prefetch-only, R2.tp never retired).

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_HWIO_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_KPROBE = ROOT.parent / "muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt"
DEFAULT_AMSS20 = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"

WIFI_WLFW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiWlfw.h"
WIFI_CE_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiCe.h"
WIFI_DP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"
WIFI_HW_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h"
PIANO_WIFI_CPP = ROOT / "drivers/soc/wifi/PianoWifi/PianoWifi.cpp"

STATUS_RE = re.compile(
    r"level 6: q6peek (?P<when>[a-z0-9-]+) (?P<tag>r2|tp) "
    r"\(mt=0x(?P<mt>[0-9a-fA-F]+) off=(?P<off>[0-9a-fA-F]+) len=(?P<len>\d+)\): "
    r"rc=(?P<rc>-?\d+) got=(?P<got>\d+) elapsed=(?P<ms>\d+) ms"
)
ROW_RE = re.compile(
    r"level 6: q6peek (?P<when>[a-z0-9-]+) (?P<tag>r2|tp) @(?P<addr>[0-9a-fA-F]{8}): "
    r"(?P<words>(?:[0-9a-fA-F]{8}\s+){7}[0-9a-fA-F]{8})"
)
FULL23_LINE_RE = re.compile(
    r"level 6: DP phase 1 planned .*?\bfull23 (?P<full23>[01])\b"
)
CE4_LINE_RE = re.compile(
    r"level 6: \d+ pipes: .*?\bce4=(?P<ce4>\d+)\b"
)

# Expected Android kprobe ring invariants: (name, r0, r2, entry_words, rid, misc)
ANDROID_FULL23_SPECS: tuple[tuple[str, int, int, int, int, int], ...] = (
    ("CE4_SRC", 0x01B88000, 0x01B88400, 4, 0, 0x42),
    ("TCL4", 0x00A44A68, 0x00A46018, 8, 0, 0x42),
    ("WBM2SW5", 0x00A35060, 0x00A370F0, 8, 133, 0x40),
    ("REO2SW5", 0x00A386C4, 0x00A3B068, 8, 5, 0x40),
    ("REO2SW6", 0x00A3873C, 0x00A3B070, 8, 6, 0x40),
    ("REO2SW7", 0x00A387B4, 0x00A3B078, 8, 7, 0x40),
    ("REO2SW8", 0x00A3882C, 0x00A3B080, 8, 8, 0x40),
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def unpack_words(raw: bytes) -> tuple[int, ...]:
    if len(raw) % 4 != 0:
        raise ValueError(f"Unaligned capture byte length {len(raw)}")
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def decode_r2_pair(words: tuple[int, ...]) -> dict[str, dict[str, int]]:
    if len(words) != 32:
        raise ValueError(f"Expected 32 R2 words (128 B), got {len(words)}")
    return {
        "rx1": {"hp": words[6], "tp": words[7]},
        "rx0": {"hp": words[10], "tp": words[11]},
        "rx3": {"hp": words[20], "tp": words[21]},
        "dst0": {"hp": words[28], "tp": words[29]},
    }


def decode_tp_area(words: tuple[int, ...]) -> dict[str, int]:
    if len(words) != 16:
        raise ValueError(f"Expected 16 tp_area words (64 B), got {len(words)}")
    return {
        "rx0_tp": words[3],
        "rx1_tp": words[6],
        "rx3_tp": words[7],
        "dst0_hp": words[8],
    }


def classify_rx1_rx3(r2: dict[str, dict[str, int]], tp: dict[str, int]) -> str:
    rx1_r2_tp, rx3_r2_tp = r2["rx1"]["tp"], r2["rx3"]["tp"]
    rx1_sram_tp, rx3_sram_tp = tp["rx1_tp"], tp["rx3_tp"]
    if rx1_r2_tp != 0 and rx3_r2_tp != 0 and rx1_sram_tp != 0 and rx3_sram_tp != 0:
        return "retired_and_written_back"
    if (rx1_r2_tp != 0 or rx3_r2_tp != 0) and (rx1_sram_tp == 0 or rx3_sram_tp == 0):
        return "branch_a_r2_retired_tp_addr_blocked"
    if rx1_r2_tp == 0 and rx3_r2_tp == 0 and rx1_sram_tp == 0 and rx3_sram_tp == 0:
        return "branch_b_r2_tp_never_retired_prefetch_only"
    return "mixed_partial"


def verify_amss20_athdiag_helper(amss20_path: pathlib.Path) -> dict[str, Any]:
    if not amss20_path.is_file():
        raise FileNotFoundError(f"Missing amss20.bin: {amss20_path}")
    raw = amss20_path.read_bytes()
    e_phoff, = struct.unpack_from("<I", raw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", raw, 42)
    helper_va = 0x018C6E68
    words: tuple[int, ...] | None = None
    for i in range(e_phnum):
        p_type, p_off, p_vaddr, _, p_filesz, _, _, _ = struct.unpack_from("<8I", raw, e_phoff + i * e_phentsize)
        if p_type == 1 and p_vaddr <= helper_va < p_vaddr + p_filesz:
            off = p_off + (helper_va - p_vaddr)
            words = struct.unpack_from("<16I", raw, off)
            break
    if words is None:
        raise ValueError("Failed to locate 0x018c6e68 in amss20.bin")
    # First instruction: p0 = cmp.gtu(r0,#0x25) -> 0x758044a0
    # Index 4: p0 = cmp.eq(r2,#0x25) -> 0x750244a0 (raw-VA bypass for mem_type=0x25)
    # Table pointer immext(0x01561800) + add offset 0x20 -> 0x01561820 at indices 6..7 / 10..11
    if words[0] != 0x758044A0 or words[4] != 0x750244A0:
        raise ValueError(f"Unexpected opcodes at 0x018c6e68: {[hex(x) for x in words[:6]]}")
    return {
        "helper_va": hex(helper_va),
        "raw_va_mem_type": "0x25",
        "max_mem_type": "0x25",
        "opcode_w0": hex(words[0]),
        "opcode_w4": hex(words[4]),
    }


def verify_android_hwio(hwio_dir: pathlib.Path) -> dict[str, Any]:
    manifest_path = hwio_dir / "manifest.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Missing manifest.json: {manifest_path}")
    manifest = json.loads(manifest_path.read_text())
    by_name = {entry["name"]: entry for entry in manifest}
    for name, mt, va, length, pos in (
        ("h_r2", "0x0c", "0xe0943000", 128, "0x10c0000000943000"),
        ("s_tp_a", "0x25", "0x0147f300", 64, "0x125000000147f300"),
    ):
        e = by_name.get(name)
        if not e:
            raise ValueError(f"Missing {name} in manifest.json")
        if (e["mem_type"], e["va"], e["len"], e["pos"], e["rc"]) != (mt, va, length, pos, 0):
            raise ValueError(f"Unexpected manifest entry for {name}: {e}")

    h_r2_a = decode_r2_pair(unpack_words((hwio_dir / "h_r2.bin").read_bytes()))
    h_r2_b = decode_r2_pair(unpack_words((hwio_dir / "h_r2_b.bin").read_bytes()))
    s_tp_a = decode_tp_area(unpack_words((hwio_dir / "s_tp_a.bin").read_bytes()))
    s_tp_b = decode_tp_area(unpack_words((hwio_dir / "s_tp_b.bin").read_bytes()))
    if classify_rx1_rx3(h_r2_b, s_tp_b) != "retired_and_written_back":
        raise ValueError(f"Android post-scan capture failed classification: {h_r2_b}, {s_tp_b}")
    return {"r2_a": h_r2_a, "r2_b": h_r2_b, "tp_a": s_tp_a, "tp_b": s_tp_b}


def parse_kprobe_rings(kprobe_path: pathlib.Path) -> dict[str, dict[str, int]]:
    if not kprobe_path.is_file():
        raise FileNotFoundError(f"Missing kprobe file: {kprobe_path}")
    writes: list[tuple[int, int]] = []
    for line in kprobe_path.read_text(errors="replace").splitlines():
        m = re.search(r"reg=0x([0-9a-fA-F]+)\s+val=0x([0-9a-fA-F]+)", line)
        if m:
            writes.append((int(m.group(1), 16), int(m.group(2), 16)))
    parsed: dict[str, dict[str, int]] = {}
    for name, r0, r2, exp_words, exp_rid, exp_misc in ANDROID_FULL23_SPECS:
        d = {reg - r0: val for reg, val in writes if r0 <= reg < r0 + 0x70}
        if not d:
            raise ValueError(f"Android kprobe missing writes for {name} (R0={r0:#x})")
        r2_seen = any(r2 <= reg < r2 + 8 for reg, _ in writes)
        if not r2_seen:
            raise ValueError(f"Android kprobe missing R2 writes for {name} (R2={r2:#x})")
        base_msb = d.get(0x04, 0)
        ring_id = d.get(0x08, 0)
        misc = d.get(0x10, 0)
        size_words = (base_msb >> 8) & 0xFFFFF
        words = ring_id & 0xFF
        rid = (ring_id >> 8) & 0xFF
        entries = size_words // words if words else 0
        if (words, rid, misc) != (exp_words, exp_rid, exp_misc):
            raise ValueError(f"Android {name} mismatch: words={words} rid={rid} misc={misc:#x}")
        parsed[name] = {
            "r0": r0,
            "r2": r2,
            "entries": entries,
            "words": words,
            "rid": rid,
            "misc": misc,
            "base_msb": base_msb,
        }
    if parsed["CE4_SRC"]["entries"] != 256 or parsed["TCL4"]["entries"] != 1024:
        raise ValueError(f"Unexpected CE4_SRC/TCL4 depth in Android kprobe: {parsed}")
    return parsed


def verify_source_parity() -> dict[str, Any]:
    wlfw = WIFI_WLFW_H.read_text()
    ce = WIFI_CE_H.read_text()
    dp = WIFI_DP_H.read_text()
    hw = WIFI_HW_H.read_text()
    cpp = PIANO_WIFI_CPP.read_text()

    required = [
        (wlfw, "kWlfwAthdiagMemHwio = 0x0cu", "WifiWlfw.h mem_type 0x0c constant"),
        (wlfw, "kWlfwAthdiagMemRawVa = 0x25u", "WifiWlfw.h mem_type 0x25 constant"),
        (wlfw, "wlfwStartAthdiagRead(", "WifiWlfw.h wlfwStartAthdiagRead"),
        (wlfw, "wlfwCancelAthdiagRead(", "WifiWlfw.h wlfwCancelAthdiagRead"),
        (ce, "kCe4FullSrcEntries = 256", "WifiCe.h CE4_SRC=256 constant"),
        (ce, "bool ce4Full256 = false", "WifiCe.h default-off cePlan param"),
        (dp, "kDpTcl4Entries = 1024", "WifiDp.h TCL4=1024 constant"),
        (dp, "kDpFullReoExtraRings = 4", "WifiDp.h REO2SW5..8 count"),
        (dp, "bool full23 = false", "WifiDp.h default-off dpPlan param"),
        (hw, "kDpTclMaxRings = 3", "WifiHw.h kDpTclMaxRings default preserved"),
        (hw, "kDpReoDstRings = 4", "WifiHw.h kDpReoDstRings default preserved"),
        (cpp, 'bootArg("piano-wifi-q6peek", 0)', "PianoWifi.cpp default-off q6peek boot-arg"),
        (cpp, 'bootArg("piano-wifi-dp-full23", 0)', "PianoWifi.cpp default-off dp-full23 boot-arg"),
        (cpp, 'readAndDump("r2", kWlfwAthdiagMemHwio, 0x00943000u, 0xe0943000u', "PianoWifi.cpp q6peek r2 0x00943000"),
        (cpp, 'readAndDump("tp", kWlfwAthdiagMemRawVa, 0x0147f300u, 0x0147f300u', "PianoWifi.cpp q6peek tp 0x0147f300"),
    ]
    for text, needle, label in required:
        if needle not in text:
            raise ValueError(f"Missing expected source pattern ({label}): {needle}")
    return {"checked_patterns": len(required)}


def parse_q6peek_log(text: str) -> dict[str, Any]:
    clean = text.replace("\r", "")
    phases: dict[str, dict[str, Any]] = {}
    for m in STATUS_RE.finditer(clean):
        when = m.group("when")
        tag = m.group("tag")
        ph = phases.setdefault(when, {"r2_rows": {}, "tp_rows": {}})
        ph[f"{tag}_status"] = {
            "mt": int(m.group("mt"), 16),
            "off": int(m.group("off"), 16),
            "len": int(m.group("len")),
            "rc": int(m.group("rc")),
            "got": int(m.group("got")),
            "elapsed_ms": int(m.group("ms")),
        }
    for m in ROW_RE.finditer(clean):
        when = m.group("when")
        tag = m.group("tag")
        addr = int(m.group("addr"), 16)
        words = [int(w, 16) for w in m.group("words").split()]
        ph = phases.setdefault(when, {"r2_rows": {}, "tp_rows": {}})
        ph[f"{tag}_rows"][addr] = words

    decoded_phases: dict[str, Any] = {}
    for when, ph in phases.items():
        item: dict[str, Any] = {}
        if "r2_status" in ph:
            item["r2_status"] = ph["r2_status"]
        if "tp_status" in ph:
            item["tp_status"] = ph["tp_status"]
        if all(0xE0943000 + off in ph["r2_rows"] for off in (0, 32, 64, 96)):
            r2_words = tuple(w for off in (0, 32, 64, 96) for w in ph["r2_rows"][0xE0943000 + off])
            item["r2"] = decode_r2_pair(r2_words)
        if all(0x0147F300 + off in ph["tp_rows"] for off in (0, 32)):
            tp_words = tuple(w for off in (0, 32) for w in ph["tp_rows"][0x0147F300 + off])
            item["tp"] = decode_tp_area(tp_words)
        if "r2" in item and "tp" in item:
            item["classification"] = classify_rx1_rx3(item["r2"], item["tp"])
        decoded_phases[when] = item

    m_f23 = FULL23_LINE_RE.search(clean)
    m_ce4 = CE4_LINE_RE.search(clean)
    return {
        "full23": int(m_f23.group("full23")) if m_f23 else None,
        "ce4": int(m_ce4.group("ce4")) if m_ce4 else None,
        "phases": decoded_phases,
    }


def format_synthetic_log(when: str, r2_words: tuple[int, ...], tp_words: tuple[int, ...], full23: int = 0, ce4: int = 32) -> str:
    lines = [
        f"PianoWifi: level 6: 6 pipes: 0, 1, 2, 3, 4, and 7; ce4={ce4}, 60 receive buffers posted, 64 register writes (shadow 36)",
        f"PianoWifi: level 6: DP phase 1 planned (1000 bytes of the window; 2000 of 134217728 used); full23 {full23} shadow 36 cmem valid 1 (0x103000, 131072 B) hwcc 1 spt 128; blocks 0-10",
        f"PianoWifi: level 6: q6peek {when} r2 (mt=0x0c off=00943000 len=128): rc=0 got=128 elapsed=4 ms",
    ]
    for p in range(0, 32, 8):
        w = " ".join(f"{r2_words[p + k]:08x}" for k in range(8))
        lines.append(f"PianoWifi: level 6: q6peek {when} r2 @{0xe0943000 + p * 4:08x}: {w}")
    lines.append(f"PianoWifi: level 6: q6peek {when} tp (mt=0x25 off=0147f300 len=64): rc=0 got=64 elapsed=3 ms")
    for p in range(0, 16, 8):
        w = " ".join(f"{tp_words[p + k]:08x}" for k in range(8))
        lines.append(f"PianoWifi: level 6: q6peek {when} tp @{0x0147f300 + p * 4:08x}: {w}")
    return "\n".join(lines) + "\n"


def run_selftest() -> dict[str, Any]:
    r2_zero = [0] * 32
    tp_zero = [0] * 16
    # Branch A: R2.tp != 0 but SRAM tp_area == 0 (TP_ADDR writeback blocked)
    r2_a = list(r2_zero)
    r2_a[6], r2_a[7] = 0x3E, 0x3C
    r2_a[10], r2_a[11] = 0x36, 0x36
    r2_a[20], r2_a[21] = 0x3E, 0x16
    r2_a[28], r2_a[29] = 0xD8, 0xD8
    tp_a = list(tp_zero)
    tp_a[3], tp_a[6], tp_a[7], tp_a[8] = 0x36, 0x0, 0x0, 0xD8
    log_a = format_synthetic_log("fail-state", tuple(r2_a), tuple(tp_a), full23=1, ce4=256)
    res_a = parse_q6peek_log(log_a)
    if res_a["full23"] != 1 or res_a["ce4"] != 256:
        raise AssertionError(f"Expected full23=1 ce4=256: {res_a}")
    if res_a["phases"]["fail-state"]["classification"] != "branch_a_r2_retired_tp_addr_blocked":
        raise AssertionError(f"Expected Branch A: {res_a}")

    # Branch B: R2.tp == 0 and SRAM tp_area == 0 (prefetch-only)
    r2_b = list(r2_a)
    r2_b[7], r2_b[21] = 0, 0
    log_b = format_synthetic_log("after-scan", tuple(r2_b), tuple(tp_a), full23=0, ce4=32)
    res_b = parse_q6peek_log(log_b)
    if res_b["full23"] != 0 or res_b["ce4"] != 32:
        raise AssertionError(f"Expected full23=0 ce4=32: {res_b}")
    if res_b["phases"]["after-scan"]["classification"] != "branch_b_r2_tp_never_retired_prefetch_only":
        raise AssertionError(f"Expected Branch B: {res_b}")

    # Repo-out guard test
    with tempfile.NamedTemporaryFile(dir=ROOT, prefix=".selftest_", suffix=".json", delete=False) as tf:
        inside = pathlib.Path(tf.name)
    try:
        if not is_inside_repo(inside):
            raise AssertionError("Expected inside path detection")
    finally:
        os.unlink(inside)

    return {"selftest": "passed", "branches": ["branch_a_r2_retired_tp_addr_blocked", "branch_b_r2_tp_never_retired_prefetch_only"]}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="run parser and guard self-tests")
    parser.add_argument("--check", action="store_true", help="verify amss20, Android HWIO/kprobe, and C++ source parity")
    parser.add_argument("--log", type=pathlib.Path, help="optional Boot 79 PianoWifi log to decode")
    parser.add_argument("--out", type=pathlib.Path, help="optional JSON report path (must be outside git repo)")
    args = parser.parse_args()

    if args.out and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2
    if not (args.selftest or args.check or args.log):
        parser.print_help()
        return 1

    report: dict[str, Any] = {}
    if args.selftest:
        report["selftest"] = run_selftest()
        print("selftest: PASS")
    if args.check:
        report["amss20"] = verify_amss20_athdiag_helper(DEFAULT_AMSS20)
        report["android_hwio"] = verify_android_hwio(DEFAULT_HWIO_DIR)
        report["android_kprobe"] = parse_kprobe_rings(DEFAULT_KPROBE)
        report["source_parity"] = verify_source_parity()
        print(
            "check: PASS "
            f"(amss20 helper={report['amss20']['helper_va']}, "
            f"android h_r2_b rx1.tp={report['android_hwio']['r2_b']['rx1']['tp']:#x} "
            f"rx3.tp={report['android_hwio']['r2_b']['rx3']['tp']:#x}, "
            f"full23_specs={len(report['android_kprobe'])}, "
            f"source_patterns={report['source_parity']['checked_patterns']})"
        )
    if args.log:
        if not args.log.is_file():
            print(f"ERROR: log not found: {args.log}", file=sys.stderr)
            return 1
        parsed = parse_q6peek_log(args.log.read_text(errors="replace"))
        report["log"] = parsed
        print(f"log: phases={list(parsed['phases'].keys())} full23={parsed['full23']} ce4={parsed['ce4']}")
        for when, pdata in parsed["phases"].items():
            cls = pdata.get("classification", "incomplete")
            print(f"  {when}: {cls}")

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
        print(f"wrote report: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
