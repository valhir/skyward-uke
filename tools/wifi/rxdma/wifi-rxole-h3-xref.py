#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Candidate H3 (WCN7850 kiwi_v2):
- Validates the 18-read (1,416 B) zero-reboot read-only Android athdiag capture
  of RXOLE (0xe091/0xe092), 0xe093, and 0xe095 UMAC register baselines
  (android-rxole-h3-20261213):
  manifest integrity, SHA256SUMS, props-pre/post (slot=_a, boot=1, macos_esp
  unchanged pre/post at 412e9bad4598...), rc=0, zero hard/soft alerts,
  wifi_ok=True, probe_hi == probe_hi_end == 40e9ebcc1ebd3380..., and
  h_probe == h_probe_end == 0x09249249;
- Verifies exact (holes, zeros, nonzero) counts across all 18 blocks and key
  live register baselines (r91_0000/3000/e000/f000, r92_1000/1080/1200/4000,
  r93_9000/a000/b000, r95_4000/a500/c000);
- Verifies structural symmetry: r91_0000 == r91_3000, r93_a000 == r93_b000,
  r95_a500[0..15] == r95_c000[0..15], and r92_1000 vs r92_4000 differing in
  exactly the 14 per-MAC routing words (+0x10..+0x60: MAC0 0xd9 vs MAC1 0xdd).

Usage:
    python3 tools/wifi/rxdma/wifi-rxole-h3-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxole-h3-xref.py --check [--out <outside-repo>]

Pure offline verification. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_H3_DIR = ROOT.parent / "muyu-private-dump/android-rxole-h3-20261213"

EXPECTED_ESP = "412e9bad4598214b78bfe3271d71d691b9680f7bc3db6f379313203099864a3f"
PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
HOLE_WORD = 0xDEADC0DE

EXPECTED_BLOCKS: dict[str, tuple[int, int, int, int, int]] = {
    # name: (va, len_bytes, holes, zeros, nonzero)
    "probe_hi": (0x01C01D00, 0x40, 0, 0, 16),
    "h_probe": (0xE094553C, 0x04, 0, 0, 1),
    "r91_0000": (0xE0910000, 0x40, 9, 3, 4),
    "r91_3000": (0xE0913000, 0x40, 9, 3, 4),
    "r91_e000": (0xE091E000, 0x40, 8, 1, 7),
    "r91_f000": (0xE091F000, 0x40, 0, 10, 6),
    "r92_1000": (0xE0921000, 0x80, 13, 1, 18),
    "r92_1080": (0xE0921080, 0x80, 11, 1, 20),
    "r92_1200": (0xE0921200, 0x80, 17, 7, 8),
    "r92_4000": (0xE0924000, 0x80, 13, 1, 18),
    "r93_9000": (0xE0939000, 0x40, 0, 3, 13),
    "r93_a000": (0xE093A000, 0x40, 0, 8, 8),
    "r93_b000": (0xE093B000, 0x40, 0, 8, 8),
    "r95_4000": (0xE0954000, 0x80, 0, 20, 12),
    "r95_a500": (0xE095A500, 0x80, 14, 6, 12),
    "r95_c000": (0xE095C000, 0x40, 4, 5, 7),
    "h_probe_end": (0xE094553C, 0x04, 0, 0, 1),
    "probe_hi_end": (0x01C01D00, 0x40, 0, 0, 16),
}

EXPECTED_KEY_WORDS: dict[int, int] = {
    0xE0910000: 0x781F0734,
    0xE0910008: 0x7FFE0002,
    0xE091E000: 0x00005555,
    0xE091E008: 0x001EE103,
    0xE091F000: 0x7FFE0002,
    0xE091F038: 0x00000001,
    0xE091F03C: 0x00000001,
    0xE0921000: 0x00231080,
    0xE0921010: 0x0365B0D9,
    0xE092107C: 0x0001B6DB,
    0xE09210F4: 0x09249249,
    0xE0921238: 0x81000024,
    0xE0924010: 0x0375B4DD,
    0xE092407C: 0x0001B6DB,
    0xE0939000: 0x00000005,
    0xE093A000: 0x00000A30,
    0xE093A008: 0x00006590,
    0xE0954000: 0x00000020,
    0xE095A500: 0x000003D1,
    0xE095A528: 0x04000015,
}

EXPECTED_R92_DIFF_OFFSETS = (
    0x10, 0x14, 0x1C, 0x20, 0x24, 0x28, 0x2C,
    0x30, 0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60,
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    resolved = path.expanduser().resolve()
    root_resolved = repo_root.resolve()
    return resolved == root_resolved or root_resolved in resolved.parents


def parse_kv(text: str) -> dict[str, str]:
    """Parse key=value lines from props-pre/post."""
    out: dict[str, str] = {}
    for line in text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def unpack_words(data: bytes) -> tuple[int, ...]:
    """Unpack little-endian u32 words."""
    if len(data) % 4 != 0:
        raise ValueError(f"Unaligned length {len(data)}")
    return struct.unpack(f"<{len(data) // 4}I", data)


def classify_words(words: tuple[int, ...]) -> tuple[int, int, int]:
    """Return (holes, zeros, nonzero)."""
    holes = sum(1 for w in words if w == HOLE_WORD)
    zeros = sum(1 for w in words if w == 0)
    return holes, zeros, len(words) - holes - zeros


def diff_offsets(w_a: tuple[int, ...], w_b: tuple[int, ...]) -> tuple[int, ...]:
    """Return byte offsets where two equal-length word tuples differ."""
    if len(w_a) != len(w_b):
        raise ValueError("Length mismatch")
    return tuple(i * 4 for i in range(len(w_a)) if w_a[i] != w_b[i])


def run_checks(h3_dir: pathlib.Path = DEFAULT_H3_DIR) -> dict[str, Any]:
    """Verify H3 capture integrity, word classifications, and MAC0/MAC1 symmetry."""
    pre = parse_kv((h3_dir / "props-pre.txt").read_text())
    post = parse_kv((h3_dir / "props-post.txt").read_text())
    assert pre["device"] == "muyu" and post["device"] == "muyu"
    assert pre["slot"] == "_a" and post["slot"] == "_a"
    assert pre["boot_completed"] == "1" and post["boot_completed"] == "1"
    assert pre["macos_esp"] == EXPECTED_ESP and post["macos_esp"] == pre["macos_esp"]

    manifest = json.loads((h3_dir / "manifest.json").read_text())
    assert len(manifest) == 18

    sha_map = {}
    for ln in (h3_dir / "SHA256SUMS").read_text().splitlines():
        if ln.strip():
            dig, fname = ln.split()
            sha_map[fname] = dig
    assert len(sha_map) == 18

    reg_map: dict[int, int] = {}
    block_words: dict[str, tuple[int, ...]] = {}
    total_bytes = 0
    for entry in manifest:
        name = entry["name"]
        assert entry["rc"] == 0 and not entry["hard_alerts"] and not entry["soft_alerts"]
        assert entry["wifi_ok"] is True
        exp_va, exp_len, exp_h, exp_z, exp_nz = EXPECTED_BLOCKS[name]
        assert int(entry["va"], 16) == exp_va
        assert entry["len"] == exp_len and entry["got_len"] == exp_len
        raw = (h3_dir / f"{name}.bin").read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        assert sha == entry["sha256"] == sha_map[f"{name}.bin"]
        ws = unpack_words(raw)
        assert classify_words(ws) == (exp_h, exp_z, exp_nz), f"{name} counts mismatch"
        block_words[name] = ws
        total_bytes += len(raw)
        for i, val in enumerate(ws):
            if name not in ("probe_hi", "probe_hi_end", "h_probe", "h_probe_end"):
                reg_map[exp_va + i * 4] = val

    assert total_bytes == 1416
    assert hashlib.sha256((h3_dir / "probe_hi.bin").read_bytes()).hexdigest() == PROBE_HI_SHA256
    assert hashlib.sha256((h3_dir / "probe_hi_end.bin").read_bytes()).hexdigest() == PROBE_HI_SHA256
    assert block_words["h_probe"][0] == 0x09249249 and block_words["h_probe_end"][0] == 0x09249249

    for va, exp_val in EXPECTED_KEY_WORDS.items():
        assert reg_map[va] == exp_val, f"0x{va:08x}: 0x{reg_map[va]:08x} != 0x{exp_val:08x}"

    # Symmetry checks
    assert block_words["r91_0000"] == block_words["r91_3000"]
    assert block_words["r93_a000"] == block_words["r93_b000"]
    assert block_words["r95_a500"][:16] == block_words["r95_c000"]
    r92_diffs = diff_offsets(block_words["r92_1000"], block_words["r92_4000"])
    assert r92_diffs == EXPECTED_R92_DIFF_OFFSETS, r92_diffs

    return {
        "reads": len(manifest),
        "bytes": total_bytes,
        "esp_unchanged": pre["macos_esp"],
        "symmetry": {
            "r91_0000_eq_3000": True,
            "r93_a000_eq_b000": True,
            "r95_a500_head_eq_c000": True,
            "r92_1000_vs_4000_diff_count": len(r92_diffs),
        },
        "key_words": {f"0x{va:08x}": f"0x{val:08x}" for va, val in EXPECTED_KEY_WORDS.items()},
    }


def run_selftest() -> None:
    """Run built-in unit tests without external captures."""
    assert is_inside_repo(ROOT / "tools/deny_h3.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "h3_out.json") is False

    ws = unpack_words(struct.pack("<4I", HOLE_WORD, 0, 0x1234, 0x5678))
    assert classify_words(ws) == (1, 1, 2)
    assert diff_offsets((1, 2, 3), (1, 9, 3)) == (4,)


def main() -> int:
    ap = argparse.ArgumentParser(description="Candidate H3 offline verifier.")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit tests.")
    ap.add_argument("--check", action="store_true", help="Verify H3 capture.")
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
        rep = run_checks()
        print(
            "check: PASS ("
            f"reads={rep['reads']}, bytes={rep['bytes']}, "
            f"r92_mac0_vs_mac1_diffs={rep['symmetry']['r92_1000_vs_4000_diff_count']}, "
            "r91/r93/r95_sym=True)"
        )
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(rep, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
