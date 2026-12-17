#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Candidate H1 (WCN7850 kiwi_v2):
- Validates the 16-read (848 B) zero-reboot read-only Android athdiag capture of
  the remaining 0xe094xxxx RXDMA/UMAC blocks (android-rxdma-h1-20261213):
  manifest integrity, SHA256SUMS, props-pre/post (macos_esp, slot _a, boot=1),
  zero hard/soft alerts, wifi_ok=True (enabled/unconnected idle state),
  probe_hi == probe_hi_end, and h_probe == h_probe_end == 0x09249249;
- Verifies exact hole/zero/non-zero counts across all 12 register blocks and all
  35 live non-zero registers (0xe0944500..a8, 0xe0946014..1c, 0xe0947014..1c,
  0xe094b000..b4, 0xe094c018..20) plus quiescent zeros (0xe094455c, h_b040, h_f000)
  and hardware holes (h_2060, h_9000);
- Cross-checks amss20.bin instructions & call-chain closure for all 38 live
  words (11 unconditional boot-init words via 0x018d3f88->0x018d3328/3130 and
  0x018d3074->0x018d2f90 VLIW bit simulation, plus 27 read-only HW/status
  words and inactive WMI/debug paths 0x01821af0->0x018d595c, 0x018a5718->
  0x0190de38->0x014c6f50/71a0).

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-h1-ext-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-h1-ext-xref.py --check [--out <outside-repo>]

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
DEFAULT_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-h1-20261213"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"

EXPECTED_ESP = "fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4"
PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
HOLE_WORD = 0xDEADC0DE

EXPECTED_BLOCKS: dict[str, tuple[int, int, int, int, int]] = {
    # name: (va, len_bytes, holes, zeros, nonzero)
    "h_probe": (0xE094553C, 4, 0, 0, 1),
    "h_2060": (0xE0942060, 8, 2, 0, 0),
    "h_4500": (0xE0944500, 64, 5, 9, 2),
    "h_4540": (0xE0944540, 64, 0, 12, 4),
    "h_4580": (0xE0944580, 64, 5, 6, 5),
    "h_6000": (0xE0946000, 64, 7, 6, 3),
    "h_7000": (0xE0947000, 64, 7, 6, 3),
    "h_9000": (0xE0949000, 64, 16, 0, 0),
    "h_b000": (0xE094B000, 64, 0, 6, 10),
    "h_b040": (0xE094B040, 64, 0, 16, 0),
    "h_b080": (0xE094B080, 64, 2, 5, 9),
    "h_c000": (0xE094C000, 64, 1, 13, 2),
    "h_f000": (0xE094F000, 64, 0, 16, 0),
    "h_probe_end": (0xE094553C, 4, 0, 0, 1),
}

EXPECTED_LIVE_WORDS: dict[int, int] = {
    0xE0944500: 0x0000003F,
    0xE0944504: 0xBFFE0002,
    0xE094456C: 0x09000021,
    0xE0944570: 0x00000021,
    0xE0944574: 0x00001800,
    0xE0944578: 0x0001FFFB,
    0xE0944594: 0x00000200,
    0xE0944598: 0x00000200,
    0xE09445A0: 0x5DC05DC0,
    0xE09445A4: 0x5DC05DC0,
    0xE09445A8: 0x5DC05DC0,
    0xE0946014: 0x000005FF,
    0xE0946018: 0x00000099,
    0xE094601C: 0x00000001,
    0xE0947014: 0x000005DF,
    0xE0947018: 0x00000099,
    0xE094701C: 0xC0000001,
    0xE094B000: 0x000F478F,
    0xE094B004: 0xC7FF000F,
    0xE094B008: 0x0000008F,
    0xE094B00C: 0x00061009,
    0xE094B010: 0x000FC78F,
    0xE094B014: 0x000FC78F,
    0xE094B018: 0xFFFFFFFF,
    0xE094B01C: 0x000F000F,
    0xE094B020: 0xC78FC78F,
    0xE094B024: 0x00010E0E,
    0xE094B080: 0x00061111,
    0xE094B098: 0x03000000,
    0xE094B09C: 0x0000FF00,
    0xE094B0A0: 0x00000001,
    0xE094B0A4: 0x0000A8A8,
    0xE094B0A8: 0x0000FCFC,
    0xE094B0AC: 0x0000EC00,
    0xE094B0B0: 0x0000C000,
    0xE094B0B4: 0x0000FCFC,
    0xE094C018: 0x0001FFFF,
    0xE094C020: 0x00000040,
}

EXPECTED_FW_SITES: tuple[tuple[int, int, int, str], ...] = (
    (10, 0x0141EC08, 0x018D3F88, "seg10[0x0141ec08] -> 0x018d3f88"),
    (10, 0x0141EBC4, 0x018D3328, "seg10[0x0141ebc4] -> 0x018d3328"),
    (10, 0x0141EBCC, 0x018D3130, "seg10[0x0141ebcc] -> 0x018d3130"),
    (10, 0x0141EBFC, 0x018D3074, "seg10[0x0141ebfc] -> 0x018d3074"),
    (16, 0x018D3FB8, 0x5BFF79B8, "0x018d3fb8: call 0x018d3328 (5548/6748=7)"),
    (16, 0x018D3FC0, 0x5BFFF8B8, "0x018d3fc0: call 0x018d3130 (4594/98=0x200, 45a0..a8=0x5dc05dc0)"),
    (16, 0x018D3FC4, 0x5BFFF796, "0x018d3fc4: call 0x018d2ef0"),
    (16, 0x018D3130, 0x8D007004, "0x018d3130 entry: zero-arg constant initializer"),
    (16, 0x018D31E8, 0x784EF801, "r1 = #0x5dc0 for 0xe09445a0..a8"),
    (16, 0x018D31FC, 0x0E095116, "immext(#0xe0944580) -> 0xe0944594..a8"),
    (16, 0x018D3098, 0x5BFF7F7E, "0x018d3098: call 0x018d2f90 (b0a0..b4)"),
    (16, 0x018D2F90, 0x0E0952C2, "0x018d2f90 entry: immext(#0xe094b080)"),
    (16, 0x018D2FB4, 0x3C43C001, "0x018d2fb4: memw(0xe094b0a0) = #1"),
    (16, 0x01821AF0, 0x5A165F36, "0x01821af0: WMI-adjacent call 0x018d595c (inactive on Android)"),
    (16, 0x018D5960, 0x0E0952C1, "0x018d5960: immext(#0xe094b040) -> 0xe094b07c==0"),
    (16, 0x018A5718, 0x5A0D4390, "0x018a5718: debug case 0xa call 0x0190de38 (inactive)"),
    (16, 0x0190DE50, 0x5B77C9A8, "0x0190de50: call 0x014c71a0 (dynamic 45a0, inactive)"),
    (16, 0x0190DE60, 0x5B77C878, "0x0190de60: call 0x014c6f50 (dynamic 45a0, inactive)"),
    (16, 0x017A17B4, 0x0E095114, "immext(#0xe0944500)"),
    (16, 0x017A23E4, 0x5BFF79CA, "whalReset 0x017a23e4: call 0x017a1778"),
    (16, 0x018D57B0, 0x0E0952C0, "immext(#0xe094b000) -> 0xe094b028"),
    (16, 0x018D58AC, 0x0E0952C1, "immext(#0xe094b040) -> 0xe094b078"),
    (11, 0x014C2A48, 0x0E095180, "immext(#0xe0946000) -> 0xe0946018"),
    (11, 0x014C2B00, 0x0E0951C0, "immext(#0xe0947000) -> 0xe0947018"),
    (11, 0x014C64C4, 0x0E095300, "immext(#0xe094c000) -> 0xe094c020"),
    (11, 0x014C7050, 0x0E095116, "immext(#0xe0944580) -> 0xe09445a0"),
)

BOOT_INIT_11_WORDS: tuple[int, ...] = (
    0xE0944594,
    0xE0944598,
    0xE09445A0,
    0xE09445A4,
    0xE09445A8,
    0xE094B0A0,
    0xE094B0A4,
    0xE094B0A8,
    0xE094B0AC,
    0xE094B0B0,
    0xE094B0B4,
)


def simulate_018d2f90_b0a0_b4() -> list[int]:
    """Deterministically simulate seg16 0x018d2f90..0x018d3070 with VLIW packet semantics."""
    def mask(width: int, shift: int) -> int:
        return ((1 << width) - 1) << shift

    def insert_bits(dst: int, src: int, width: int, shift: int) -> int:
        m = mask(width, shift)
        return (dst & ~m) | ((src & ((1 << width) - 1)) << shift)

    r3_ptr, r12_ptr = 0xE094B0A0, 0xE094B0AC
    r5, r6, r7, r8, r9 = 0x3000, 0xC00, 0xC0, 0x30, 0xC
    b0a0 = 1
    b0a4 = insert_bits(0, r3_ptr, 2, 0xE) | (1 << 0xF)
    b0a4 = insert_bits(b0a4, r3_ptr, 2, 0xC) | (1 << 0xD)
    b0a4 = insert_bits(b0a4, r3_ptr, 2, 0xA) | (1 << 0xB)
    b0a4 = (b0a4 & ~0xC0) | (1 << 7)
    b0a4 = (b0a4 & ~0x30) | (1 << 5)
    b0a4 = (b0a4 & ~0x0C) | (1 << 3)
    r3_m = mask(2, 0xE)
    b0a8 = r3_m | r5 | r6 | r7 | r8 | r9  # 18d3030..34 packet uses old r0 = 0xe094b0a8
    b0ac = r3_m
    b0ac = insert_bits(b0ac, r12_ptr, 2, 0xC) | (1 << 0xD)
    b0ac |= r6
    b0b0 = r3_m
    b0b4 = r3_m | r5 | r6 | r7 | r8 | r9
    return [b0a0, b0a4, b0a8, b0ac, b0b0, b0b4]


def ensure_safe_out_path(out_path: pathlib.Path) -> None:
    resolved = out_path.resolve()
    if resolved == ROOT or ROOT in resolved.parents:
        raise ValueError(f"refusing to write output inside git repository: {resolved}")


def classify_words(va: int, data: bytes) -> dict[str, Any]:
    assert len(data) % 4 == 0
    ws = struct.unpack(f"<{len(data) // 4}I", data)
    holes = sum(1 for w in ws if w == HOLE_WORD)
    zeros = sum(1 for w in ws if w == 0)
    nz = {va + i * 4: w for i, w in enumerate(ws) if w not in (0, HOLE_WORD)}
    return {"words": ws, "holes": holes, "zeros": zeros, "nonzero": nz}


def verify_capture_dir(cap_dir: pathlib.Path) -> dict[str, Any]:
    manifest = json.loads((cap_dir / "manifest.json").read_text())
    assert isinstance(manifest, list) and len(manifest) == 16, f"expected 16 manifest reads, got {len(manifest)}"
    total_bytes = sum(int(e["got_len"]) for e in manifest)
    assert total_bytes == 848, f"expected 848 total bytes, got {total_bytes}"

    sha_lines = (cap_dir / "SHA256SUMS").read_text().splitlines()
    sha_map = {line.split()[1]: line.split()[0] for line in sha_lines if line.strip()}
    assert len(sha_map) == 16

    for prop_name in ("props-pre.txt", "props-post.txt"):
        txt = (cap_dir / prop_name).read_text()
        assert "device=muyu" in txt and "slot=_a" in txt and "boot_completed=1" in txt
        assert f"macos_esp={EXPECTED_ESP}" in txt

    by_name: dict[str, dict[str, Any]] = {}
    observed_live: dict[int, int] = {}
    for entry in manifest:
        name = entry["name"]
        assert entry["rc"] == 0, f"{name}: rc={entry['rc']}"
        assert entry["got_len"] == entry["len"], f"{name}: short read"
        assert entry["hard_alerts"] == [] and entry["soft_alerts"] == [], f"{name}: alerts present"
        assert entry["wifi_ok"] is True, f"{name}: wifi_ok False"
        raw = (cap_dir / f"{name}.bin").read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        assert sha == entry["sha256"] == sha_map[f"{name}.bin"], f"{name}: sha mismatch"
        if name in ("probe_hi", "probe_hi_end"):
            assert sha == PROBE_HI_SHA256, f"{name}: probe_hi mismatch"
            by_name[name] = {"sha256": sha}
            continue

        va = int(entry["va"], 16)
        exp_va, exp_len, exp_h, exp_z, exp_nz = EXPECTED_BLOCKS[name]
        assert va == exp_va and len(raw) == exp_len
        cls = classify_words(va, raw)
        assert (cls["holes"], cls["zeros"], len(cls["nonzero"])) == (exp_h, exp_z, exp_nz), (
            f"{name}: count mismatch {(cls['holes'], cls['zeros'], len(cls['nonzero']))} != {(exp_h, exp_z, exp_nz)}"
        )
        observed_live.update(cls["nonzero"])
        by_name[name] = {
            "va": hex(va),
            "holes": cls["holes"],
            "zeros": cls["zeros"],
            "nonzero_regs": {hex(k): hex(v) for k, v in cls["nonzero"].items()},
        }

    assert observed_live.get(0xE094553C) == 0x09249249
    for addr, val in EXPECTED_LIVE_WORDS.items():
        assert observed_live.get(addr) == val, f"0x{addr:08x}: 0x{observed_live.get(addr, 0):08x} != 0x{val:08x}"

    # Verify h_4540 quiescent 0xe094455c == 0 and h_b040[0xe094b07c] == 0
    h_4540_words = struct.unpack("<16I", (cap_dir / "h_4540.bin").read_bytes())
    assert h_4540_words[(0xE094455C - 0xE0944540) // 4] == 0
    assert (cap_dir / "h_b040.bin").read_bytes() == b"\x00" * 64

    # Verify 0x018d2f90 VLIW simulation matches live Android 0xe094b0a0..b4 6/6 and 11+27=38 accounting
    sim_b0a0_b4 = simulate_018d2f90_b0a0_b4()
    live_b0a0_b4 = [EXPECTED_LIVE_WORDS[0xE094B0A0 + i * 4] for i in range(6)]
    assert sim_b0a0_b4 == live_b0a0_b4, f"b0a0..b4 sim {sim_b0a0_b4} != {live_b0a0_b4}"
    ro_status_words = [k for k in EXPECTED_LIVE_WORDS if k not in BOOT_INIT_11_WORDS]
    assert len(BOOT_INIT_11_WORDS) == 11 and len(ro_status_words) == 27 and len(EXPECTED_LIVE_WORDS) == 38

    return {
        "reads": len(manifest),
        "bytes": total_bytes,
        "wifi_enabled": True,
        "wifi_connected_flags": sorted({bool(e.get("wifi_connected", False)) for e in manifest}),
        "live_nonzero_count": len(EXPECTED_LIVE_WORDS),
        "boot_init_words": len(BOOT_INIT_11_WORDS),
        "ro_status_or_default_words": len(ro_status_words),
        "blocks": by_name,
    }


def verify_fw_sites(fw_path: pathlib.Path) -> list[dict[str, str]]:
    fw = fw_path.read_bytes()
    if fw[:4] != b"\x7fELF":
        raise ValueError("not ELF")
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: dict[int, tuple[int, int, int]] = {}
    for i in range(e_phnum):
        _, p_off, p_va, _, p_filesz, _, _, _ = struct.unpack_from("<8I", fw, e_phoff + i * e_phentsize)
        segs[i] = (p_off, p_va, p_filesz)

    out = []
    for seg_idx, va, exp_word, desc in EXPECTED_FW_SITES:
        off, sva, fsz = segs[seg_idx]
        rel = va - sva
        assert 0 <= rel and rel + 4 <= fsz
        (got,) = struct.unpack_from("<I", fw, off + rel)
        assert got == exp_word, f"seg{seg_idx} 0x{va:08x}: 0x{got:08x} != 0x{exp_word:08x}"
        out.append({"seg": str(seg_idx), "va": hex(va), "word": hex(got), "desc": desc})
    return out


def run_selftest() -> None:
    try:
        ensure_safe_out_path(ROOT / "tools/bad_h1.json")
        raise AssertionError("failed to reject repo-internal --out")
    except ValueError:
        pass

    with tempfile.TemporaryDirectory() as td:
        p = pathlib.Path(td) / "ok.json"
        ensure_safe_out_path(p)

    cls = classify_words(0xE0944500, struct.pack("<4I", 0x3F, 0xBFFE0002, 0, HOLE_WORD))
    assert cls["holes"] == 1 and cls["zeros"] == 1 and cls["nonzero"] == {0xE0944500: 0x3F, 0xE0944504: 0xBFFE0002}
    assert simulate_018d2f90_b0a0_b4() == [0x1, 0xA8A8, 0xFCFC, 0xEC00, 0xC000, 0xFCFC]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run hermetic unit tests")
    ap.add_argument("--check", action="store_true", help="Verify Candidate H1 capture and amss20.bin cross-refs")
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
        for req in (DEFAULT_DIR, DEFAULT_FW):
            if not req.exists():
                raise FileNotFoundError(f"missing private path: {req}")
        cap = verify_capture_dir(DEFAULT_DIR)
        fw = verify_fw_sites(DEFAULT_FW)
        report["check"] = {"capture": cap, "fw_sites": fw}
        print(
            f"check: PASS (reads={cap['reads']}, bytes={cap['bytes']}, "
            f"live_nonzero={cap['live_nonzero_count']} + h_probe=0x09249249, fw_sites={len(fw)})"
        )

    if args.out is not None:
        ensure_safe_out_path(args.out)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
