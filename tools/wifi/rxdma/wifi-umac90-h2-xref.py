#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Candidate H2 (WCN7850 kiwi_v2):
- Validates the 14-read (928 B) zero-reboot read-only Android athdiag capture of
  0xe090xxxx UMAC registers, [0x014052a0], live 0x0147f300..3c (tp_area), and
  live rx_ring[0/1/3].hw (android-umac90-h2-20261213):
  manifest integrity, SHA256SUMS, props-pre/post (slot=_a, boot=1, macos_esp
  unchanged before/after H2 at 412e9bad4598...), zero hard/soft alerts,
  wifi_ok=True, probe_hi == probe_hi_end == 40e9ebcc1ebd3380..., and
  h_probe == h_probe_end == 0x09249249;
- Verifies u_3080 (0xe0903080..bc: 0xe09030a4=0x0000003f, bit 0=1), u_0000
  (0xe0900000..5c: +0x1c/+0x30/+0x44/+0x58 bit25=1), u_c000 (0xe090c000..1c),
  and u_f000 (0xe090f000..1c: 3 0xdeadc0de holes + 4 non-zero + 1 zero);
- Verifies [0x014052a0]=0x01569568 and [0x01569568 + 0xc]=0x00000000 (bit 2=0),
  evaluating the exact 0x014c609c Hexagon branch semantics;
- Compares live s_tp_area (rx0_tp=rx1_tp=rx3_tp=0x12, dst0_hp=0x48) and
  s_rx{0,1,3}_hw (38 words each) against Boot 76 (boot76-wifi.log): 100% static
  field match, differing only in runtime hp/reap/+0x38/+0x40/+0x94.

Usage:
    python3 tools/wifi/rxdma/wifi-umac90-h2-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-umac90-h2-xref.py --check [--out <outside-repo>]

Pure offline verification. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DUMP_ROOT = ROOT.parent / "muyu-private-dump"
DEFAULT_H2_DIR = DUMP_ROOT / "android-umac90-h2-20261213"

EXPECTED_ESP = "412e9bad4598214b78bfe3271d71d691b9680f7bc3db6f379313203099864a3f"
PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
HOLE_WORD = 0xDEADC0DE

EXPECTED_BLOCKS: dict[str, tuple[int, int, int, int, int]] = {
    # name: (va, len_bytes, holes, zeros, nonzero)
    "probe_hi": (0x01C01D00, 0x40, 0, 0, 16),
    "h_probe": (0xE094553C, 0x04, 0, 0, 1),
    "u_3080": (0xE0903080, 0x40, 0, 8, 8),
    "u_0000": (0xE0900000, 0x60, 0, 20, 4),
    "u_c000": (0xE090C000, 0x20, 0, 5, 3),
    "u_f000": (0xE090F000, 0x20, 3, 1, 4),
    "s_14052a0": (0x014052A0, 0x10, 0, 2, 2),
    "s_14052a0_obj": (0x01569568, 0x20, 0, 7, 1),
    "s_tp_area": (0x0147F300, 0x40, 0, 6, 10),
    "s_rx0_hw": (0x015189F8, 0x98, 0, 21, 17),
    "s_rx1_hw": (0x01518B28, 0x98, 0, 20, 18),
    "s_rx3_hw": (0x01518D88, 0x98, 0, 20, 18),
    "h_probe_end": (0xE094553C, 0x04, 0, 0, 1),
    "probe_hi_end": (0x01C01D00, 0x40, 0, 0, 16),
}

EXPECTED_U90_WORDS: dict[int, int] = {
    0xE0903084: 0x00007FFF,
    0xE0903088: 0x0002ED54,
    0xE090309C: 0x01000000,
    0xE09030A4: 0x0000003F,
    0xE09030AC: 0x0000004A,
    0xE09030B0: 0x20020000,
    0xE09030B8: 0x00000043,
    0xE09030BC: 0x00000008,
    0xE090001C: 0x22000001,
    0xE0900030: 0x22000004,
    0xE0900044: 0x22000002,
    0xE0900058: 0x1A000004,
    0xE090C000: 0x00044380,
    0xE090C010: 0x00000001,
    0xE090C014: 0x00000002,
    0xE090F000: 0x00001020,
    0xE090F004: 0x00000020,
    0xE090F00C: 0x0000FFFF,
    0xE090F010: 0x0000FFFF,
}

# Dynamic indices inside 38-word rx_ring[i].hw that change during runtime:
# +0x38 (word 14), +0x3c (word 15), +0x40 (word 16), +0x94 (word 37).
RX_HW_DYNAMIC_WORDS = {14, 15, 16, 37}


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    resolved = path.expanduser().resolve()
    root_resolved = repo_root.resolve()
    return resolved == root_resolved or root_resolved in resolved.parents


def parse_kv(text: str) -> dict[str, str]:
    """Parse key=value property files from props-pre/post."""
    out: dict[str, str] = {}
    for line in text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def unpack_words(data: bytes) -> tuple[int, ...]:
    """Unpack little-endian 32-bit words from binary block."""
    if len(data) % 4 != 0:
        raise ValueError(f"Unaligned binary block length {len(data)}")
    return struct.unpack(f"<{len(data) // 4}I", data)


def classify_words(words: tuple[int, ...]) -> tuple[int, int, int]:
    """Return (holes, zeros, nonzero) counts for unpacked u32 words."""
    holes = sum(1 for w in words if w == HOLE_WORD)
    zeros = sum(1 for w in words if w == 0)
    nz = len(words) - holes - zeros
    return holes, zeros, nz


def parse_boot76_rx_hw_structs(text: str) -> dict[str, list[int]]:
    """Parse 38-word q6 rx_ring[0/1/3].hw arrays from boot76-wifi.log."""
    rings: dict[str, dict[int, list[int]]] = {}
    pat = re.compile(r"crash: q6 (rx_ring\[[013]\]\.hw) @0x?[0-9a-f]+ \[\+([0-9a-f]{3})\]: ([0-9a-f ]+)")
    for line in text.splitlines():
        m = pat.search(line)
        if not m:
            continue
        name = m.group(1)
        off = int(m.group(2), 16)
        vals = [int(x, 16) for x in m.group(3).split()]
        rings.setdefault(name, {})[off] = vals
    out: dict[str, list[int]] = {}
    for name, chunks in rings.items():
        all_words: list[int] = []
        for off in sorted(chunks):
            all_words.extend(chunks[off])
        out[name] = all_words[:38]
    return out


def eval_014c609c_branch(obj_byte_c: int, reg_e09030a4: int) -> dict[str, Any]:
    """Evaluate 0x014c609c gate: bitsclr(memub([0x014052a0]+#0xc), #4) and memw(0xe09030a4) & 1."""
    bit2 = (obj_byte_c >> 2) & 1
    p0_bitsclr = (obj_byte_c & 0x4) == 0
    reg_bit0 = reg_e09030a4 & 1
    return {
        "byte_c": f"0x{obj_byte_c:02x}",
        "byte_c_bit2": bit2,
        "p0_bitsclr_taken_014c60bc": p0_bitsclr,
        "reg_e09030a4": f"0x{reg_e09030a4:08x}",
        "reg_e09030a4_bit0": reg_bit0,
    }


def run_checks(h2_dir: pathlib.Path = DEFAULT_H2_DIR) -> dict[str, Any]:
    """Verify Candidate H2 raw capture and cross-check with Boot 76."""
    pre = parse_kv((h2_dir / "props-pre.txt").read_text())
    post = parse_kv((h2_dir / "props-post.txt").read_text())
    assert pre["device"] == "muyu" and post["device"] == "muyu"
    assert pre["slot"] == "_a" and post["slot"] == "_a"
    assert pre["boot_completed"] == "1" and post["boot_completed"] == "1"
    assert pre["macos_esp"] == EXPECTED_ESP and post["macos_esp"] == pre["macos_esp"]

    manifest = json.loads((h2_dir / "manifest.json").read_text())
    assert len(manifest) == 14, f"Expected 14 reads, got {len(manifest)}"

    sha_lines = {}
    for line in (h2_dir / "SHA256SUMS").read_text().splitlines():
        if line.strip():
            digest, fname = line.split()
            sha_lines[fname] = digest
    assert len(sha_lines) == 14

    block_words: dict[str, tuple[int, ...]] = {}
    total_bytes = 0
    for entry in manifest:
        name = entry["name"]
        assert entry["rc"] == 0, f"{name} rc={entry['rc']}"
        assert not entry["hard_alerts"] and not entry["soft_alerts"]
        assert entry["wifi_ok"] is True
        exp_va, exp_len, exp_h, exp_z, exp_nz = EXPECTED_BLOCKS[name]
        assert int(entry["va"], 16) == exp_va
        assert entry["len"] == exp_len and entry["got_len"] == exp_len
        raw = (h2_dir / f"{name}.bin").read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        assert sha == entry["sha256"] == sha_lines[f"{name}.bin"]
        words = unpack_words(raw)
        assert classify_words(words) == (exp_h, exp_z, exp_nz), f"{name} word counts mismatch"
        block_words[name] = words
        total_bytes += len(raw)

    assert total_bytes == 928
    assert hashlib.sha256((h2_dir / "probe_hi.bin").read_bytes()).hexdigest() == PROBE_HI_SHA256
    assert hashlib.sha256((h2_dir / "probe_hi_end.bin").read_bytes()).hexdigest() == PROBE_HI_SHA256
    assert block_words["h_probe"][0] == 0x09249249 and block_words["h_probe_end"][0] == 0x09249249

    # Check exact UMAC 0xe090xxxx values
    u90_actual: dict[int, int] = {}
    for name in ("u_3080", "u_0000", "u_c000", "u_f000"):
        base = EXPECTED_BLOCKS[name][0]
        for idx, val in enumerate(block_words[name]):
            u90_actual[base + idx * 4] = val
    for va, exp_val in EXPECTED_U90_WORDS.items():
        assert u90_actual[va] == exp_val, f"0x{va:08x}: 0x{u90_actual[va]:08x} != 0x{exp_val:08x}"

    # Check [0x014052a0] and 0x014c609c branch
    ptr_14052a0 = block_words["s_14052a0"][0]
    assert ptr_14052a0 == 0x01569568 and block_words["s_14052a0"][3] == 0x00000800
    assert block_words["s_14052a0_obj"][0] == 0x00007FFF
    obj_word_c = block_words["s_14052a0_obj"][3]
    assert obj_word_c == 0x00000000
    gate_eval = eval_014c609c_branch(obj_word_c & 0xFF, u90_actual[0xE09030A4])
    assert gate_eval["p0_bitsclr_taken_014c60bc"] is True and gate_eval["reg_e09030a4_bit0"] == 1

    # Check live s_tp_area
    tp_w = block_words["s_tp_area"]
    tp_summary = {
        "rx0_tp": tp_w[3],
        "rx1_tp": tp_w[6],
        "rx3_tp": tp_w[7],
        "dst0_hp": tp_w[8],
        "rx2_tp": tp_w[14] if len(tp_w) > 14 else 0,
    }
    assert tp_summary["rx0_tp"] == tp_summary["rx1_tp"] == tp_summary["rx3_tp"] == 0x12
    assert tp_summary["dst0_hp"] == 0x48 and tp_summary["rx0_tp"] == 2 * (tp_summary["dst0_hp"] // 8)

    # Compare rx_ring[0,1,3].hw against Boot 76 (static words must be 34/34 bit-exact)
    b76_rings = parse_boot76_rx_hw_structs((DUMP_ROOT / "boot76-wifi.log").read_text(errors="replace"))
    hw_cmp = {}
    for idx, bname in ((0, "s_rx0_hw"), (1, "s_rx1_hw"), (3, "s_rx3_hw")):
        and_w = block_words[bname]
        mac_w = b76_rings[f"rx_ring[{idx}].hw"]
        assert len(and_w) == 38 and len(mac_w) == 38
        diffs = {}
        for w_i in range(38):
            if and_w[w_i] != mac_w[w_i]:
                assert w_i in RX_HW_DYNAMIC_WORDS, f"rx{idx}.hw static word +0x{w_i*4:02x} differs!"
                diffs[f"+0x{w_i * 4:02x}"] = {
                    "android": f"0x{and_w[w_i]:08x}",
                    "boot76": f"0x{mac_w[w_i]:08x}",
                }
        hw_cmp[f"rx{idx}"] = {"static_match_words": 34, "dynamic_diffs": diffs}

    return {
        "reads": len(manifest),
        "bytes": total_bytes,
        "esp_unchanged": pre["macos_esp"],
        "u90_30a4": f"0x{u90_actual[0xE09030A4]:08x}",
        "gate_014c609c": gate_eval,
        "tp_area": {k: f"0x{v:x}" for k, v in tp_summary.items()},
        "rx_hw_vs_boot76": hw_cmp,
    }


def run_selftest() -> None:
    """Run synthetic unit tests without accessing external captures."""
    assert is_inside_repo(ROOT / "tools/deny.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "h2_out.json") is False

    w = unpack_words(struct.pack("<4I", 0, HOLE_WORD, 1, 2))
    assert classify_words(w) == (1, 1, 2)

    g1 = eval_014c609c_branch(0x00, 0x0000003F)
    assert g1["p0_bitsclr_taken_014c60bc"] is True and g1["reg_e09030a4_bit0"] == 1
    g2 = eval_014c609c_branch(0x04, 0x00000000)
    assert g2["p0_bitsclr_taken_014c60bc"] is False and g2["reg_e09030a4_bit0"] == 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Candidate H2 offline verifier.")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit tests.")
    ap.add_argument("--check", action="store_true", help="Verify H2 capture & Boot 76 comparison.")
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
            f"0xe09030a4={rep['u90_30a4']}, byte_c={rep['gate_014c609c']['byte_c']}, "
            f"tp={rep['tp_area']['rx0_tp']}/{rep['tp_area']['rx1_tp']}/{rep['tp_area']['rx3_tp']}, "
            "rx0/1/3_static=34/34)"
        )
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(rep, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
