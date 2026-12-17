#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline spec verifier and Boot 77 comparator for WCN7850 (kiwi_v2) UMAC H2+H3
and Q6 clock-vote (0x014052a0 / byte[+0xc]) diagnostics.

What it verifies 100% offline:
1. Matches the 18-block H2+H3 hole table in WifiDp.h (`kUmacH2H3Blocks`: 376 total
   words = 275 safe BAR0 reads + 101 HWIO decode holes filled with 0xdeadc0de) bit-for-bit
   against the raw Android H2 (android-umac90-h2-20261213) and H3
   (android-rxole-h3-20261213) register captures.
2. When given an offline Boot 77 serial/dmesg log (`--log <boot77.log>`), parses all
   `level 6: umac h2h3 (<when>)` rows (47 rows / 376 words per phase) and `crash: q6dump
   clkvote` / `clkobj` rows, verifies hole sentinels, and diffs every safe word against
   the Android H2+H3 baseline.

Usage:
    python3 tools/wifi/boot/wifi-boot77-umac-compare.py --selftest
    python3 tools/wifi/boot/wifi-boot77-umac-compare.py --check [--out <outside-repo>]
    python3 tools/wifi/boot/wifi-boot77-umac-compare.py --check --log <boot77.log> [--out <outside-repo>]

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
DEFAULT_H2_DIR = ROOT.parent / "muyu-private-dump/android-umac90-h2-20261213"
DEFAULT_H3_DIR = ROOT.parent / "muyu-private-dump/android-rxole-h3-20261213"
WIFIDP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"

HOLE_SENTINEL = 0xDEADC0DE
EXPECTED_BLOCK_COUNT = 18
EXPECTED_TOTAL_WORDS = 376
EXPECTED_SAFE_READS = 275
EXPECTED_HOLE_COUNT = 101
EXPECTED_ROWS_PER_PHASE = EXPECTED_TOTAL_WORDS // 8  # 47

# (name, cohort, filename, bar0, word_count, hole_mask)
H2H3_BLOCKS: tuple[tuple[str, str, str, int, int, int], ...] = (
    ("u_3080", "h2", "u_3080.bin", 0x00903080, 16, 0x00000000),
    ("u_0000", "h2", "u_0000.bin", 0x00900000, 24, 0x00000000),
    ("u_c000", "h2", "u_c000.bin", 0x0090C000, 8, 0x00000000),
    ("u_f000", "h2", "u_f000.bin", 0x0090F000, 8, 0x000000E0),
    ("r91_0000", "h3", "r91_0000.bin", 0x00910000, 16, 0x0000FF80),
    ("r91_3000", "h3", "r91_3000.bin", 0x00913000, 16, 0x0000FF80),
    ("r91_e000", "h3", "r91_e000.bin", 0x0091E000, 16, 0x0000FF00),
    ("r91_f000", "h3", "r91_f000.bin", 0x0091F000, 16, 0x00000000),
    ("r92_1000", "h3", "r92_1000.bin", 0x00921000, 32, 0x7E07E040),
    ("r92_1080", "h3", "r92_1080.bin", 0x00921080, 32, 0x002F0F09),
    ("r92_1200", "h3", "r92_1200.bin", 0x00921200, 32, 0xFF002F0F),
    ("r92_4000", "h3", "r92_4000.bin", 0x00924000, 32, 0x7E07E040),
    ("r93_9000", "h3", "r93_9000.bin", 0x00939000, 16, 0x00000000),
    ("r93_a000", "h3", "r93_a000.bin", 0x0093A000, 16, 0x00000000),
    ("r93_b000", "h3", "r93_b000.bin", 0x0093B000, 16, 0x00000000),
    ("r95_4000", "h3", "r95_4000.bin", 0x00954000, 32, 0x00000000),
    ("r95_a500", "h3", "r95_a500.bin", 0x0095A500, 32, 0xFD0D802A),
    ("r95_c000", "h3", "r95_c000.bin", 0x0095C000, 16, 0x0000802A),
)

BLOCK_BY_NAME = {b[0]: b for b in H2H3_BLOCKS}

UMAC_ROW_RE = re.compile(
    r"level 6: umac h2h3 \((?P<when>[a-z0-9-]+)\) (?P<name>[a-z0-9_]+) "
    r"@(?P<addr>[0-9a-fA-F]{8}): (?P<words>(?:[0-9a-fA-F]{8}\s+){7}[0-9a-fA-F]{8})"
)
Q6DUMP_ROW_RE = re.compile(
    r"crash: q6dump (?P<tag>clkvote|clkobj) @(?P<addr>[0-9a-fA-F]{8}): "
    r"(?P<words>(?:[0-9a-fA-F]{8}\s+){7}[0-9a-fA-F]{8})"
)
CPP_BLOCK_RE = re.compile(
    r'\{\s*"(?P<name>[a-z0-9_]+)"\s*,\s*0x(?P<bar0>[0-9a-fA-F]+)u\s*,'
    r'\s*(?P<words>\d+)u\s*,\s*0x(?P<mask>[0-9a-fA-F]+)u\s*\}'
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def unpack_words(raw: bytes) -> tuple[int, ...]:
    """Unpack little-endian 32-bit unsigned words from raw capture bytes."""
    if len(raw) % 4 != 0:
        raise ValueError(f"Unaligned byte length {len(raw)}")
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def compute_hole_mask(words: tuple[int, ...]) -> int:
    """Build bitmask of 0xDEADC0DE word indices in a capture block."""
    mask = 0
    for idx, val in enumerate(words):
        if val == HOLE_SENTINEL:
            mask |= 1 << idx
    return mask


def load_android_baseline(
    h2_dir: pathlib.Path = DEFAULT_H2_DIR,
    h3_dir: pathlib.Path = DEFAULT_H3_DIR,
) -> dict[str, Any]:
    """Load and cross-check all 18 Android H2+H3 raw captures + clk_ptr/clk_obj."""
    if not h2_dir.is_dir():
        raise FileNotFoundError(f"Missing H2 baseline dir: {h2_dir}")
    if not h3_dir.is_dir():
        raise FileNotFoundError(f"Missing H3 baseline dir: {h3_dir}")

    blocks: dict[str, dict[str, Any]] = {}
    total_words = 0
    total_holes = 0
    for name, cohort, fname, bar0, wc, exp_mask in H2H3_BLOCKS:
        src_dir = h2_dir if cohort == "h2" else h3_dir
        raw = (src_dir / fname).read_bytes()
        words = unpack_words(raw)
        if len(words) != wc:
            raise ValueError(f"{fname}: expected {wc} words, got {len(words)}")
        actual_mask = compute_hole_mask(words)
        if actual_mask != exp_mask:
            raise ValueError(
                f"{name}: hole_mask mismatch: expected 0x{exp_mask:08x}, android has 0x{actual_mask:08x}"
            )
        holes = actual_mask.bit_count()
        total_words += wc
        total_holes += holes
        blocks[name] = {
            "bar0": bar0,
            "va": bar0 + 0xE0000000,
            "word_count": wc,
            "hole_mask": exp_mask,
            "holes": holes,
            "safe_reads": wc - holes,
            "words": words,
        }

    clk_ptr_words = unpack_words((h2_dir / "s_14052a0.bin").read_bytes())
    clk_obj_words = unpack_words((h2_dir / "s_14052a0_obj.bin").read_bytes())
    return {
        "blocks": blocks,
        "total_words": total_words,
        "total_holes": total_holes,
        "safe_reads": total_words - total_holes,
        "clk_ptr": clk_ptr_words[0],
        "clk_obj_words": clk_obj_words,
        "clk_obj_byte_c": clk_obj_words[3] & 0xFF,
    }


def verify_cpp_table(wifidp_path: pathlib.Path = WIFIDP_H) -> dict[str, Any]:
    """Verify WifiDp.h::kUmacH2H3Blocks exactly matches H2H3_BLOCKS."""
    text = wifidp_path.read_text(encoding="utf-8")
    anchor = "kUmacH2H3Blocks[18]"
    pos = text.find(anchor)
    if pos < 0:
        raise ValueError(f"{wifidp_path} missing {anchor}")
    end = text.find("};", pos)
    if end < 0:
        raise ValueError(f"{wifidp_path} unterminated kUmacH2H3Blocks initializer")
    snippet = text[pos:end]
    parsed = [
        (m.group("name"), int(m.group("bar0"), 16), int(m.group("words")), int(m.group("mask"), 16))
        for m in CPP_BLOCK_RE.finditer(snippet)
    ]
    expected = [(name, bar0, wc, mask) for name, _, _, bar0, wc, mask in H2H3_BLOCKS]
    if parsed != expected:
        raise ValueError(f"WifiDp.h kUmacH2H3Blocks mismatch:\n  got={parsed}\n  exp={expected}")
    return {
        "cpp_block_count": len(parsed),
        "cpp_total_words": sum(x[2] for x in parsed),
        "cpp_total_holes": sum(x[3].bit_count() for x in parsed),
    }


def parse_boot77_log(text: str) -> dict[str, Any]:
    """Parse umac h2h3 rows and clkvote/clkobj q6dump rows from a Boot 77 log."""
    phases: dict[str, dict[str, dict[int, tuple[int, ...]]]] = {}
    phase_rows: dict[str, int] = {}
    q6dump: dict[str, dict[int, tuple[int, ...]]] = {}

    for line in text.splitlines():
        m = UMAC_ROW_RE.search(line)
        if m:
            when = m.group("when")
            name = m.group("name")
            addr = int(m.group("addr"), 16)
            words = tuple(int(w, 16) for w in m.group("words").split())
            phases.setdefault(when, {}).setdefault(name, {})[addr] = words
            phase_rows[when] = phase_rows.get(when, 0) + 1
            continue
        q = Q6DUMP_ROW_RE.search(line)
        if q:
            tag = q.group("tag")
            addr = int(q.group("addr"), 16)
            words = tuple(int(w, 16) for w in q.group("words").split())
            q6dump.setdefault(tag, {})[addr] = words

    return {"phases": phases, "phase_rows": phase_rows, "q6dump": q6dump}


def reconstruct_phase_words(
    phase_blocks: dict[str, dict[int, tuple[int, ...]]],
) -> dict[str, tuple[int, ...]]:
    """Reassemble contiguous block word arrays from parsed 8-word rows."""
    out: dict[str, tuple[int, ...]] = {}
    for name, _, _, bar0, wc, _ in H2H3_BLOCKS:
        if name not in phase_blocks:
            raise ValueError(f"Missing block {name} in phase dump")
        rows = phase_blocks[name]
        words: list[int] = []
        for off in range(0, wc, 8):
            row_addr = bar0 + off * 4
            if row_addr not in rows:
                raise ValueError(f"Missing row {name} @0x{row_addr:08x}")
            words.extend(rows[row_addr])
        out[name] = tuple(words)
    return out


def compare_boot77_vs_android(log_text: str, android: dict[str, Any]) -> dict[str, Any]:
    """Compare all parsed phases and clkvote/clkobj from Boot 77 against Android."""
    parsed = parse_boot77_log(log_text)
    if not parsed["phases"]:
        raise ValueError("No `level 6: umac h2h3 (...)` rows found in log")

    phase_reports: dict[str, Any] = {}
    for when, pblocks in parsed["phases"].items():
        if parsed["phase_rows"][when] != EXPECTED_ROWS_PER_PHASE:
            raise ValueError(
                f"Phase {when}: expected {EXPECTED_ROWS_PER_PHASE} rows, got {parsed['phase_rows'][when]}"
            )
        boot_words = reconstruct_phase_words(pblocks)
        block_diffs: dict[str, list[dict[str, str]]] = {}
        hole_violations: list[str] = []
        safe_matches = 0
        safe_diffs = 0
        key_regs: dict[str, str] = {}

        for name, _, _, bar0, wc, hole_mask in H2H3_BLOCKS:
            bwords = boot_words[name]
            awords = android["blocks"][name]["words"]
            diffs_here: list[dict[str, str]] = []
            for idx in range(wc):
                reg_bar0 = bar0 + idx * 4
                reg_va = reg_bar0 + 0xE0000000
                bval = bwords[idx]
                aval = awords[idx]
                if (hole_mask >> idx) & 1:
                    if bval != HOLE_SENTINEL:
                        hole_violations.append(
                            f"{name}@0x{reg_bar0:08x}: expected sentinel 0x{HOLE_SENTINEL:08x}, got 0x{bval:08x}"
                        )
                    continue
                if bval == aval:
                    safe_matches += 1
                else:
                    safe_diffs += 1
                    diffs_here.append(
                        {
                            "bar0": f"0x{reg_bar0:08x}",
                            "va": f"0x{reg_va:08x}",
                            "android": f"0x{aval:08x}",
                            "macos": f"0x{bval:08x}",
                        }
                    )
                if reg_bar0 in (0x009030A4, 0x0091F038, 0x0091F03C, 0x00921010, 0x00924010, 0x00954000):
                    key_regs[f"0x{reg_bar0:08x}"] = f"0x{bval:08x}"
            if diffs_here:
                block_diffs[name] = diffs_here

        if hole_violations:
            raise ValueError(f"Phase {when} hole sentinel violation(s): {hole_violations[:3]}")
        phase_reports[when] = {
            "rows": parsed["phase_rows"][when],
            "words": EXPECTED_TOTAL_WORDS,
            "holes_verified": EXPECTED_HOLE_COUNT,
            "safe_matches": safe_matches,
            "safe_diffs": safe_diffs,
            "key_regs": key_regs,
            "block_diffs": block_diffs,
        }

    clk_report: dict[str, Any] = {}
    q6d = parsed["q6dump"]
    if "clkvote" in q6d:
        vote_rows = q6d["clkvote"]
        if 0x014052A0 not in vote_rows:
            raise ValueError("clkvote tag present but @014052a0 row missing")
        clk_ptr = vote_rows[0x014052A0][0]
        clk_report["clk_ptr"] = f"0x{clk_ptr:08x}"
        clk_report["android_clk_ptr"] = f"0x{android['clk_ptr']:08x}"
    if "clkobj" in q6d:
        obj_rows = q6d["clkobj"]
        base_addr = sorted(obj_rows)[0]
        obj_words = obj_rows[base_addr]
        byte_c = obj_words[3] & 0xFF
        clk_report["clkobj_addr"] = f"0x{base_addr:08x}"
        clk_report["byte_c"] = f"0x{byte_c:02x}"
        clk_report["android_byte_c"] = f"0x{android['clk_obj_byte_c']:02x}"
        clk_report["branch_hypothesis"] = (
            "alt_branch_halt_risk (byte[+0xc]!=0)" if byte_c != 0 else "normal_branch_parity (byte[+0xc]==0)"
        )

    return {"phases": phase_reports, "clk": clk_report}


def run_checks(log_path: pathlib.Path | None = None) -> dict[str, Any]:
    """Execute full offline spec check and optional Boot 77 log diff."""
    android = load_android_baseline()
    if len(android["blocks"]) != EXPECTED_BLOCK_COUNT:
        raise AssertionError(f"Unexpected block count {len(android['blocks'])}")
    if android["total_words"] != EXPECTED_TOTAL_WORDS:
        raise AssertionError(f"Unexpected word total {android['total_words']}")
    if android["total_holes"] != EXPECTED_HOLE_COUNT:
        raise AssertionError(f"Unexpected hole count {android['total_holes']}")
    if android["safe_reads"] != EXPECTED_SAFE_READS:
        raise AssertionError(f"Unexpected safe read count {android['safe_reads']}")

    cpp_info = verify_cpp_table()
    report: dict[str, Any] = {
        "blocks": len(android["blocks"]),
        "total_words": android["total_words"],
        "safe_reads": android["safe_reads"],
        "holes": android["total_holes"],
        "android_clk_ptr": f"0x{android['clk_ptr']:08x}",
        "android_clk_obj_byte_c": f"0x{android['clk_obj_byte_c']:02x}",
        **cpp_info,
    }

    if log_path is not None:
        if not log_path.is_file():
            raise FileNotFoundError(f"Boot 77 log not found: {log_path}")
        report["boot77_compare"] = compare_boot77_vs_android(log_path.read_text(errors="replace"), android)

    return report


def run_selftest() -> None:
    """Self-test block spec, repo-path refusal, and synthetic Boot 77 log comparison."""
    assert is_inside_repo(ROOT / "tools/deny_boot77.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "boot77_ok.json") is False

    assert len(H2H3_BLOCKS) == EXPECTED_BLOCK_COUNT
    tot_words = sum(b[4] for b in H2H3_BLOCKS)
    tot_holes = sum(b[5].bit_count() for b in H2H3_BLOCKS)
    assert tot_words == EXPECTED_TOTAL_WORDS
    assert tot_holes == EXPECTED_HOLE_COUNT
    assert tot_words - tot_holes == EXPECTED_SAFE_READS

    # Synthetic Android dict + synthetic Boot 77 log exercising every parser path.
    synth_blocks: dict[str, dict[str, Any]] = {}
    lines: list[str] = []
    for name, _, _, bar0, wc, mask in H2H3_BLOCKS:
        awords = [
            HOLE_SENTINEL if ((mask >> i) & 1) else ((bar0 & 0x00FFFFFF) ^ (i * 0x11))
            for i in range(wc)
        ]
        # Set Android u_3080 +0x24 (idx 9 -> 0x009030a4) = 0x3f
        if name == "u_3080":
            awords[9] = 0x0000003F
        synth_blocks[name] = {"words": tuple(awords)}

        bwords = list(awords)
        # Simulate macOS missing bit0 on 0x009030a4 (idx 9 -> 0x3e)
        if name == "u_3080":
            bwords[9] = 0x0000003E
        for off in range(0, wc, 8):
            chunk = " ".join(f"{w:08x}" for w in bwords[off : off + 8])
            lines.append(f"PianoWifi: level 6: umac h2h3 (fail-state) {name} @{bar0 + off * 4:08x}: {chunk}")

    lines.append("PianoWifi: crash: q6dump clkvote @014052a0: 01569568 00000000 00000000 00000000 00000000 00000000 00000000 00000000")
    lines.append("PianoWifi: crash: q6dump clkobj @01569568: 00000001 00000002 00000003 00000001 00000000 00000000 00000000 00000000")

    synth_android = {"blocks": synth_blocks, "clk_ptr": 0x01569568, "clk_obj_byte_c": 0x00}
    cmp_rep = compare_boot77_vs_android("\n".join(lines), synth_android)
    fs = cmp_rep["phases"]["fail-state"]
    assert fs["rows"] == 47
    assert fs["words"] == 376
    assert fs["holes_verified"] == 101
    assert fs["safe_diffs"] == 1
    assert fs["safe_matches"] == 274
    assert fs["block_diffs"]["u_3080"][0]["bar0"] == "0x009030a4"
    assert fs["block_diffs"]["u_3080"][0]["macos"] == "0x0000003e"
    assert cmp_rep["clk"]["byte_c"] == "0x01"
    assert cmp_rep["clk"]["branch_hypothesis"].startswith("alt_branch_halt_risk")


def main() -> int:
    ap = argparse.ArgumentParser(description="Boot 77 H2+H3 UMAC & clkvote offline verifier/comparator.")
    ap.add_argument("--selftest", action="store_true", help="Run built-in synthetic tests.")
    ap.add_argument("--check", action="store_true", help="Verify WifiDp.h table vs Android H2+H3 captures.")
    ap.add_argument("--log", type=pathlib.Path, help="Optional Boot 77 log file to diff against Android H2+H3.")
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
        rep = run_checks(args.log)
        msg = (
            "check: PASS ("
            f"blocks={rep['blocks']}, words={rep['total_words']}, "
            f"safe={rep['safe_reads']}, holes={rep['holes']}, "
            f"cpp_match=True, clk_ptr={rep['android_clk_ptr']}, byte_c={rep['android_clk_obj_byte_c']}"
        )
        if "boot77_compare" in rep:
            msg += f", log_phases={list(rep['boot77_compare']['phases'].keys())}"
        msg += ")"
        print(msg)
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(rep, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
