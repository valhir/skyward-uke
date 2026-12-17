#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline spec verifier and Boot 78 comparator for remaining H2 UMAC_CMN,
WBM/REO (0xe0a3xxxx), and dual-MAC WMAC/RXPCU (0xe0a8/0xe0ac) diagnostics.

What it verifies 100% offline:
1. Matches the 17-block table in WifiDp.h (`kBoot78H4Blocks`: 296 total words =
   287 safe BAR0 reads + 9 HWIO decode holes filled with 0xdeadc0de) bit-for-bit
   against raw Android H2 (android-srng-h2-20261213) and H4
   (android-rxpcu-wbm-h4-20261214) captures.
2. When given an offline Boot 78 log (`--log <boot78.log>`), parses all
   `level 6: h4 diag (<when>)` rows (37 rows / 296 words per phase), verifies hole
   sentinels, and diffs every safe word against the Android baseline.

Usage:
    python3 tools/wifi/boot/wifi-boot78-h4-compare.py --selftest
    python3 tools/wifi/boot/wifi-boot78-h4-compare.py --check [--out <outside-repo>]
    python3 tools/wifi/boot/wifi-boot78-h4-compare.py --selftest --check [--log <boot78.log>] [--out <outside-repo>]

Refuses to write `--out` inside the git repository (exits with code 2).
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
DEFAULT_H2_DIR = ROOT.parent / "muyu-private-dump/android-srng-h2-20261213"
DEFAULT_H4_DIR = ROOT.parent / "muyu-private-dump/android-rxpcu-wbm-h4-20261214"
WIFIDP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"

HOLE_SENTINEL = 0xDEADC0DE
EXPECTED_BLOCK_COUNT = 17
EXPECTED_TOTAL_WORDS = 296
EXPECTED_SAFE_READS = 287
EXPECTED_HOLE_COUNT = 9
EXPECTED_ROWS_PER_PHASE = EXPECTED_TOTAL_WORDS // 8  # 37

# (name, cohort, filename, bar0, word_count, hole_mask)
BOOT78_H4_BLOCKS: tuple[tuple[str, str, str, int, int, int], ...] = (
    ("h2_903000", "h2", "h_903000.bin", 0x00903000, 16, 0x00008000),
    ("h2_9030c0", "h2", "h_9030c0.bin", 0x009030C0, 16, 0x00000000),
    ("h2_906000", "h2", "h_906000.bin", 0x00906000, 16, 0x00000000),
    ("h2_909000", "h2", "h_909000.bin", 0x00909000, 16, 0x00000000),
    ("a3_00c0", "h4", "a3_00c0.bin", 0x00A300C0, 24, 0x00000000),
    ("a3_4040", "h4", "a3_4040.bin", 0x00A34040, 24, 0x00080F00),
    ("a3_8000", "h4", "a3_8000.bin", 0x00A38000, 24, 0x00C00000),
    ("m0_c060", "h4", "m0_c060.bin", 0x00A8C060, 32, 0x00000000),
    ("m0_c380", "h4", "m0_c380.bin", 0x00A8C380, 16, 0x00000000),
    ("m0_c4e0", "h4", "m0_c4e0.bin", 0x00A8C4E0, 8, 0x00000000),
    ("m0_c5a0", "h4", "m0_c5a0.bin", 0x00A8C5A0, 8, 0x00000080),
    ("m0_ca50", "h4", "m0_ca50.bin", 0x00A8CA50, 16, 0x00000000),
    ("m0_cdc0", "h4", "m0_cdc0.bin", 0x00A8CDC0, 16, 0x00000000),
    ("m1_c060", "h4", "m1_c060.bin", 0x00ACC060, 32, 0x00000000),
    ("m1_c380", "h4", "m1_c380.bin", 0x00ACC380, 8, 0x00000000),
    ("m1_ca50", "h4", "m1_ca50.bin", 0x00ACCA50, 16, 0x00000000),
    ("m1_cdc0", "h4", "m1_cdc0.bin", 0x00ACCDC0, 8, 0x00000000),
)

BLOCK_BY_NAME = {b[0]: b for b in BOOT78_H4_BLOCKS}

H4_ROW_RE = re.compile(
    r"level 6: h4 diag \((?P<when>[a-z0-9-]+)\) (?P<name>[a-z0-9_]+) "
    r"@(?P<addr>[0-9a-fA-F]{8}): (?P<words>(?:[0-9a-fA-F]{8}\s+){7}[0-9a-fA-F]{8})"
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
    h4_dir: pathlib.Path = DEFAULT_H4_DIR,
) -> dict[str, Any]:
    """Load and cross-check all 17 Android H2+H4 raw captures."""
    if not h2_dir.is_dir():
        raise FileNotFoundError(f"Missing H2 baseline dir: {h2_dir}")
    if not h4_dir.is_dir():
        raise FileNotFoundError(f"Missing H4 baseline dir: {h4_dir}")

    blocks: dict[str, dict[str, Any]] = {}
    total_words = 0
    total_holes = 0
    for name, cohort, fname, bar0, wc, exp_mask in BOOT78_H4_BLOCKS:
        src_dir = h2_dir if cohort == "h2" else h4_dir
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

    if len(blocks) != EXPECTED_BLOCK_COUNT or total_words != EXPECTED_TOTAL_WORDS or total_holes != EXPECTED_HOLE_COUNT:
        raise AssertionError(f"Unexpected totals: blocks={len(blocks)} words={total_words} holes={total_holes}")

    return {
        "blocks": blocks,
        "total_words": total_words,
        "total_holes": total_holes,
        "safe_reads": total_words - total_holes,
    }


def verify_cpp_table(wifidp_path: pathlib.Path = WIFIDP_H) -> dict[str, Any]:
    """Verify WifiDp.h::kBoot78H4Blocks[17] exactly matches BOOT78_H4_BLOCKS."""
    text = wifidp_path.read_text(encoding="utf-8")
    anchor = "kBoot78H4Blocks[17]"
    pos = text.find(anchor)
    if pos < 0:
        raise ValueError(f"{wifidp_path} missing {anchor}")
    end = text.find("};", pos)
    if end < 0:
        raise ValueError(f"{wifidp_path} unterminated kBoot78H4Blocks initializer")
    snippet = text[pos:end]
    parsed = [
        (m.group("name"), int(m.group("bar0"), 16), int(m.group("words")), int(m.group("mask"), 16))
        for m in CPP_BLOCK_RE.finditer(snippet)
    ]
    expected = [(name, bar0, wc, mask) for name, _, _, bar0, wc, mask in BOOT78_H4_BLOCKS]
    if parsed != expected:
        raise ValueError(f"WifiDp.h kBoot78H4Blocks mismatch:\n  got={parsed}\n  exp={expected}")
    return {
        "cpp_block_count": len(parsed),
        "cpp_total_words": sum(x[2] for x in parsed),
        "cpp_total_holes": sum(x[3].bit_count() for x in parsed),
    }


def parse_boot78_log(text: str) -> dict[str, Any]:
    """Parse `level 6: h4 diag (<when>)` rows from a Boot 78 log."""
    phases: dict[str, dict[str, dict[int, tuple[int, ...]]]] = {}
    phase_rows: dict[str, int] = {}
    for line in text.splitlines():
        m = H4_ROW_RE.search(line)
        if not m:
            continue
        when = m.group("when")
        name = m.group("name")
        addr = int(m.group("addr"), 16)
        words = tuple(int(w, 16) for w in m.group("words").split())
        phases.setdefault(when, {}).setdefault(name, {})[addr] = words
        phase_rows[when] = phase_rows.get(when, 0) + 1
    return {"phases": phases, "phase_rows": phase_rows}


def compare_phase(
    phase_blocks: dict[str, dict[int, tuple[int, ...]]],
    baseline_blocks: dict[str, dict[str, Any]],
) -> dict[str, Any]:
    """Verify hole sentinels and diff every safe word in a parsed Boot 78 phase."""
    matches = 0
    hole_ok = 0
    hole_bad: list[str] = []
    diffs: list[dict[str, Any]] = []
    for name, _, _, bar0, wc, hole_mask in BOOT78_H4_BLOCKS:
        if name not in phase_blocks:
            raise ValueError(f"phase missing block {name}")
        chunks = phase_blocks[name]
        reassembled: list[int] = []
        for off_words in range(0, wc, 8):
            row_addr = bar0 + off_words * 4
            if row_addr not in chunks:
                raise ValueError(f"{name} missing row @{row_addr:08x}")
            reassembled.extend(chunks[row_addr])
        and_words = baseline_blocks[name]["words"]
        for idx, got in enumerate(reassembled):
            is_hole = ((hole_mask >> idx) & 1) != 0
            if is_hole:
                if got == HOLE_SENTINEL:
                    hole_ok += 1
                else:
                    hole_bad.append(f"{name}+0x{idx * 4:02x}={got:#010x}")
            else:
                exp = and_words[idx]
                if got == exp:
                    matches += 1
                else:
                    diffs.append(
                        {
                            "block": name,
                            "bar0": f"0x{bar0 + idx * 4:08x}",
                            "offset": f"0x{idx * 4:02x}",
                            "macos": f"0x{got:08x}",
                            "android": f"0x{exp:08x}",
                        }
                    )
    return {
        "safe_matches": matches,
        "hole_ok": hole_ok,
        "hole_bad": hole_bad,
        "diffs": diffs,
    }


def run_selftest() -> None:
    """Self-test hole masks, synthetic Boot 78 log parsing, diffing, and --out guard."""
    assert is_inside_repo(ROOT / "tools/_forbidden.json")
    with tempfile.TemporaryDirectory() as td:
        assert not is_inside_repo(pathlib.Path(td) / "ok.json")
    assert compute_hole_mask((0x1, HOLE_SENTINEL, 0x2, HOLE_SENTINEL)) == 0b1010

    # Build a synthetic baseline & matching Boot 78 log with 1 hole violation test and 1 safe diff test
    synth_base: dict[str, dict[str, Any]] = {}
    lines: list[str] = []
    for name, _, _, bar0, wc, hole_mask in BOOT78_H4_BLOCKS:
        words = [
            HOLE_SENTINEL if ((hole_mask >> i) & 1) else ((bar0 & 0xFFFFFF) ^ (i * 0x11))
            for i in range(wc)
        ]
        synth_base[name] = {"words": tuple(words)}
        for off in range(0, wc, 8):
            row = list(words[off : off + 8])
            if name == "m0_c380" and off == 0:
                row[1] = 0xDEADBEEF  # inject 1 safe diff (+0x04)
            hex_words = " ".join(f"{w:08x}" for w in row)
            lines.append(f"level 6: h4 diag (before-scan) {name} @{bar0 + off * 4:08x}: {hex_words}")

    parsed = parse_boot78_log("\n".join(lines))
    assert parsed["phase_rows"]["before-scan"] == EXPECTED_ROWS_PER_PHASE
    cmp_res = compare_phase(parsed["phases"]["before-scan"], synth_base)
    assert cmp_res["hole_ok"] == EXPECTED_HOLE_COUNT
    assert not cmp_res["hole_bad"]
    assert cmp_res["safe_matches"] == EXPECTED_SAFE_READS - 1
    assert len(cmp_res["diffs"]) == 1 and cmp_res["diffs"][0]["bar0"] == "0x00a8c384"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify WifiDp.h table vs raw Android H2+H4 captures")
    ap.add_argument("--log", type=pathlib.Path, default=None, help="Optional Boot 78 log to diff against Android")
    ap.add_argument("--h2-dir", type=pathlib.Path, default=DEFAULT_H2_DIR)
    ap.add_argument("--h4-dir", type=pathlib.Path, default=DEFAULT_H4_DIR)
    ap.add_argument("--out", type=pathlib.Path, default=None)
    args = ap.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside git repo: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        ap.print_help()
        return 2

    report: dict[str, Any] = {}
    if args.selftest:
        run_selftest()
        report["selftest"] = "PASS"
        print("SELFTEST: PASS")

    if args.check:
        base = load_android_baseline(args.h2_dir, args.h4_dir)
        cpp = verify_cpp_table(WIFIDP_H)
        assert cpp["cpp_block_count"] == EXPECTED_BLOCK_COUNT
        assert cpp["cpp_total_words"] == base["total_words"] == EXPECTED_TOTAL_WORDS
        assert cpp["cpp_total_holes"] == base["total_holes"] == EXPECTED_HOLE_COUNT
        report["check"] = {
            "status": "PASS",
            "blocks": cpp["cpp_block_count"],
            "total_words": cpp["cpp_total_words"],
            "safe_reads": base["safe_reads"],
            "holes": cpp["cpp_total_holes"],
            "rows_per_phase": EXPECTED_ROWS_PER_PHASE,
        }
        print(
            "CHECK: PASS "
            f"(blocks={cpp['cpp_block_count']}, words={cpp['cpp_total_words']}, "
            f"safe={base['safe_reads']}, holes={cpp['cpp_total_holes']}, rows={EXPECTED_ROWS_PER_PHASE})"
        )
        if args.log is not None:
            parsed = parse_boot78_log(args.log.read_text(errors="ignore"))
            log_cmp: dict[str, Any] = {}
            for phase, pblocks in parsed["phases"].items():
                if parsed["phase_rows"][phase] != EXPECTED_ROWS_PER_PHASE:
                    raise AssertionError(
                        f"phase {phase}: row count {parsed['phase_rows'][phase]} != {EXPECTED_ROWS_PER_PHASE}"
                    )
                res = compare_phase(pblocks, base["blocks"])
                if res["hole_bad"]:
                    raise AssertionError(f"phase {phase}: corrupted holes {res['hole_bad']}")
                log_cmp[phase] = res
                print(
                    f"LOG[{phase}]: matches={res['safe_matches']}/{EXPECTED_SAFE_READS} "
                    f"diffs={len(res['diffs'])}"
                )
            report["log_compare"] = log_cmp

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
