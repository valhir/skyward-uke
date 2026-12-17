#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Candidate H4: zero-reboot Android read-only capture of
WBM/REO (0xe0a3xxxx) and WMAC/RXPCU (0xe0a8c000..d234, 0xe0acc000..d234) baselines,
cross-checked against Boot 76 logs and amss20.bin RXPCU/WBM findings.

Usage:
    python3 tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository.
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
DEFAULT_H4_DIR = ROOT.parent / "muyu-private-dump/android-rxpcu-wbm-h4-20261214"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"

EXPECTED_PROBE_HI_SHA = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
EXPECTED_H_PROBE_VAL = 0x09249249

# Static WBM (0xe0a34040) register expectations matching Boot 76 HWCC
EXPECTED_A3_4040_STATIC: dict[int, int] = {
    0x00: 0x00113000,  # wbm0: WBM_SW_COOKIE_CFG0
    0x04: 0x00051310,  # wbm1: WBM_SW_COOKIE_CFG1
    0x18: 0x00000001,
    0x1C: 0x0007FFFF,
    0x3C: 0x000201D4,  # wbm3: WBM_SW_COOKIE_CFG3
    0x50: 0x0000004B,  # wbm2: WBM_SW_COOKIE_CFG2
    0x54: 0x000001BA,  # conv: WBM_COOKIE_CONVERT
    0x58: 0x00800100,
    0x5C: 0x00240000,
}

# Static REO (0xe0a38000) register expectations matching Boot 76 dpStockMmio/PostWmiReo/HWCC
EXPECTED_A3_8000_STATIC: dict[int, int] = {
    0x00: 0x807BFF0D,  # REO1_GEN_ENABLE
    0x04: 0x66543211,  # REO_DEST_IX0
    0x0C: 0x21987321,  # REO_DEST_IX2
    0x10: 0x73219873,  # REO_DEST_IX3
    0x28: 0x00000000,  # REO_ERR_DST_REMAP0
    0x2C: 0x00000000,  # REO_ERR_DST_REMAP1
    0x4C: 0x00000001,  # REO_PN_IN_DEST
    0x50: 0x00113000,  # reo0: REO_SW_COOKIE_CFG0
    0x54: 0x001D1310,  # reo1: REO_SW_COOKIE_CFG1
}

# Static RXPCU anchors shared symmetrically across MAC0 (0xe0a8) & MAC1 (0xe0ac)
EXPECTED_RXPCU_SHARED_STATIC: dict[str, dict[int, int]] = {
    "c380": {
        0x04: 0x00003200,  # +0xc384 bufsize = 12800 (matching 0x01369108)
        0x0C: 0x00000200,
        0x10: 0x00001000,
        0x14: 0x00001000,
        0x18: 0x00000200,
    },
    "cdc0": {
        0x10: 0x0703402D,  # +0xcdd0 (bit 8 = 0)
        0x14: 0x00000000,  # +0xcdd4 = 0 (non-WoW active)
        0x1C: 0x071FF1FF,  # +0xcddc
    },
}

EXPECTED_C5A0_WORDS: tuple[int, ...] = (
    0xFFFFFFFF,
    0xFFFFFFFF,
    0xFFFFFFFF,
    0xFFFFFFFF,
    0x00000001,
    0x00000000,
    0x00000000,
    0xDEADC0DE,
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def read_u32_words(raw: bytes) -> list[int]:
    """Unpack little-endian u32 words from 4-byte aligned bytes."""
    if len(raw) % 4 != 0:
        raise ValueError(f"Expected 4-byte aligned buffer, got {len(raw)} bytes")
    return list(struct.unpack(f"<{len(raw) // 4}I", raw))


def parse_kv_file(text: str) -> dict[str, str]:
    """Parse key=value lines from props-pre/post files."""
    out: dict[str, str] = {}
    for ln in text.splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def verify_sha256sums(dump_dir: pathlib.Path) -> int:
    """Verify every SHA256SUMS line in dump_dir against actual .bin files."""
    lines = [
        ln.strip()
        for ln in (dump_dir / "SHA256SUMS").read_text(encoding="utf-8").splitlines()
        if ln.strip()
    ]
    for ln in lines:
        digest, fname = ln.split(None, 1)
        got = hashlib.sha256((dump_dir / fname).read_bytes()).hexdigest()
        if got != digest:
            raise AssertionError(f"SHA256 mismatch for {fname}: {got} != {digest}")
    return len(lines)


def classify_words(words: list[int]) -> dict[str, int]:
    """Return counts of HWIO holes (0xdeadc0de), zeros, and active non-zero words."""
    holes = sum(1 for w in words if w == 0xDEADC0DE)
    zeros = sum(1 for w in words if w == 0)
    return {"total": len(words), "holes": holes, "zeros": zeros, "nonzero": len(words) - holes - zeros}


def check_h4_baseline(
    h4_dir: pathlib.Path = DEFAULT_H4_DIR,
    boot76_log: pathlib.Path = DEFAULT_BOOT76_LOG,
) -> dict[str, Any]:
    """Run all offline checks against Candidate H4 capture and Boot 76."""
    manifest = json.loads((h4_dir / "manifest.json").read_text(encoding="utf-8"))
    if len(manifest) != 20:
        raise AssertionError(f"Expected 20 manifest entries, got {len(manifest)}")
    total_bytes = sum(int(e["got_len"]) for e in manifest)
    if total_bytes != 1268:
        raise AssertionError(f"Expected 1268 captured bytes, got {total_bytes}")
    for e in manifest:
        if e["rc"] != 0 or e["got_len"] != e["len"] or e["hard_alerts"] or e["soft_alerts"] or not e["wifi_ok"]:
            raise AssertionError(f"Manifest safety check failed on {e['name']}: {e}")

    sha_count = verify_sha256sums(h4_dir)
    if sha_count != 20:
        raise AssertionError(f"Expected 20 SHA256SUMS entries, got {sha_count}")

    pre = parse_kv_file((h4_dir / "props-pre.txt").read_text(encoding="utf-8"))
    post = parse_kv_file((h4_dir / "props-post.txt").read_text(encoding="utf-8"))
    if pre["macos_esp"] != post["macos_esp"] or post["slot"] != "_a" or post["boot_completed"] != "1":
        raise AssertionError("Device state / macos_esp invariant failed pre vs post")

    for p in ("probe_hi.bin", "probe_hi_end.bin"):
        if hashlib.sha256((h4_dir / p).read_bytes()).hexdigest() != EXPECTED_PROBE_HI_SHA:
            raise AssertionError(f"Probe SHA mismatch: {p}")
    for p in ("h_probe.bin", "h_probe_end.bin"):
        (val,) = struct.unpack("<I", (h4_dir / p).read_bytes())
        if val != EXPECTED_H_PROBE_VAL:
            raise AssertionError(f"{p} value mismatch: 0x{val:08x}")

    def load_w(stem: str) -> list[int]:
        return read_u32_words((h4_dir / f"{stem}.bin").read_bytes())

    a3_00c0 = load_w("a3_00c0")
    a3_4040 = load_w("a3_4040")
    a3_70b0 = load_w("a3_70b0")
    a3_8000 = load_w("a3_8000")
    a3_b000 = load_w("a3_b000")

    for off, exp in EXPECTED_A3_4040_STATIC.items():
        if a3_4040[off // 4] != exp:
            raise AssertionError(f"a3_4040 +0x{off:02x}: expected 0x{exp:08x}, got 0x{a3_4040[off // 4]:08x}")
    if a3_70b0[0x08 // 4] != 0x0000FFFE:  # WBM_IDLE_LINK R2 HP
        raise AssertionError(f"a3_70b0 +0x08 IDLE_LINK HP mismatch: 0x{a3_70b0[2]:08x}")
    for off, exp in EXPECTED_A3_8000_STATIC.items():
        if a3_8000[off // 4] != exp:
            raise AssertionError(f"a3_8000 +0x{off:02x}: expected 0x{exp:08x}, got 0x{a3_8000[off // 4]:08x}")

    # Cross-check Boot 76 log exact HWCC & REO parity
    b76_txt = boot76_log.read_text(encoding="utf-8", errors="replace")
    b76_hwcc = "reo0=0x113000 reo1=0x1d1310 wbm0=0x113000 wbm1=0x51310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba"
    if b76_hwcc not in b76_txt:
        raise AssertionError("boot76-wifi.log missing expected HWCC line")

    m0_probe = load_w("m0_c384_probe")
    m0_c060 = load_w("m0_c060")
    m0_c380 = load_w("m0_c380")
    m0_c4e0 = load_w("m0_c4e0")
    m0_c5a0 = load_w("m0_c5a0")
    m0_ca50 = load_w("m0_ca50")
    m0_cdc0 = load_w("m0_cdc0")

    m1_c060 = load_w("m1_c060")
    m1_c380 = load_w("m1_c380")
    m1_ca50 = load_w("m1_ca50")
    m1_cdc0 = load_w("m1_cdc0")

    if m0_probe[0] != m0_c380[1] or m0_probe[0] != 0x00003200:
        raise AssertionError(f"m0 +0xc384 mismatch: probe=0x{m0_probe[0]:x} vs block=0x{m0_c380[1]:x}")
    if tuple(m0_c5a0) != EXPECTED_C5A0_WORDS:
        raise AssertionError(f"m0_c5a0 mismatch: {[hex(x) for x in m0_c5a0]}")

    for stem, m0_w, m1_w in (("c380", m0_c380, m1_c380), ("cdc0", m0_cdc0, m1_cdc0)):
        for off, exp in EXPECTED_RXPCU_SHARED_STATIC[stem].items():
            if m0_w[off // 4] != exp or m1_w[off // 4] != exp:
                raise AssertionError(
                    f"RXPCU {stem}+0x{off:02x} mismatch: m0=0x{m0_w[off//4]:x} m1=0x{m1_w[off//4]:x} exp=0x{exp:x}"
                )

    # Check +0xca5c bit31 == 0 and +0xca50/+0xca74/+0xca7c symmetry on both MACs
    if (m0_ca50[3] & 0x80000000) != 0 or m0_ca50[3] != m1_ca50[3]:
        raise AssertionError(f"+0xca5c mismatch: m0=0x{m0_ca50[3]:08x} m1=0x{m1_ca50[3]:08x}")
    for idx in (0, 3, 9, 11):  # +0xca50, +0xca5c, +0xca74, +0xca7c
        if m0_ca50[idx] != m1_ca50[idx]:
            raise AssertionError(f"m0/m1 ca50[{idx}] asymmetry: 0x{m0_ca50[idx]:08x} vs 0x{m1_ca50[idx]:08x}")

    # m0_c060 vs m1_c060 differ only at +0xc084 (idx 9: 0x5ac vs 0x5ae)
    diff_idx = [i for i, (a, b) in enumerate(zip(m0_c060, m1_c060)) if a != b]
    if diff_idx != [9] or m0_c060[9] != 0x000005AC or m1_c060[9] != 0x000005AE:
        raise AssertionError(f"Unexpected m0/m1 c060 diffs at {diff_idx}")

    stats = {
        k: classify_words(v)
        for k, v in (
            ("a3_00c0", a3_00c0),
            ("a3_4040", a3_4040),
            ("a3_70b0", a3_70b0),
            ("a3_8000", a3_8000),
            ("a3_b000", a3_b000),
            ("m0_c060", m0_c060),
            ("m0_c380", m0_c380),
            ("m0_c4e0", m0_c4e0),
            ("m0_c5a0", m0_c5a0),
            ("m0_ca50", m0_ca50),
            ("m0_cdc0", m0_cdc0),
            ("m1_c060", m1_c060),
            ("m1_c380", m1_c380),
            ("m1_ca50", m1_ca50),
            ("m1_cdc0", m1_cdc0),
        )
    }

    return {
        "manifest_reads": len(manifest),
        "total_bytes": total_bytes,
        "sha256_verified": sha_count,
        "boot76_wbm_reo_hwcc_match": True,
        "wbm_idle_hp": f"0x{a3_70b0[2]:08x}",
        "reo_gen_enable": f"0x{a3_8000[0]:08x}",
        "rxpcu_c384_bufsz": f"0x{m0_c380[1]:08x}",
        "rxpcu_ca5c": f"0x{m0_ca50[3]:08x}",
        "rxpcu_ca74": f"0x{m0_ca50[9]:08x}",
        "rxpcu_cdd0": f"0x{m0_cdc0[4]:08x}",
        "rxpcu_cdd4": f"0x{m0_cdc0[5]:08x}",
        "block_stats": stats,
    }


def run_selftest() -> None:
    """Synthetic unit tests requiring no private dump files."""
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "h4.json") is False
    assert read_u32_words(struct.pack("<2I", 0x00003200, 0xDEADC0DE)) == [0x00003200, 0xDEADC0DE]
    assert classify_words([0xDEADC0DE, 0, 0x1, 0x2]) == {"total": 4, "holes": 1, "zeros": 1, "nonzero": 2}
    assert parse_kv_file("slot=_a\nboot_completed=1\n") == {"slot": "_a", "boot_completed": "1"}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument("--check", action="store_true", help="Verify H4 Android WBM/REO & RXPCU baseline")
    parser.add_argument("--h4-dir", type=pathlib.Path, default=DEFAULT_H4_DIR)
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
        report = check_h4_baseline(h4_dir=args.h4_dir, boot76_log=args.boot76_log)
        print(
            f"check: PASS ({report['manifest_reads']} reads/{report['total_bytes']} B, "
            f"hwcc_reo_gen={report['reo_gen_enable']}, "
            f"rxpcu c384={report['rxpcu_c384_bufsz']} ca5c={report['rxpcu_ca5c']} cdd0={report['rxpcu_cdd0']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
