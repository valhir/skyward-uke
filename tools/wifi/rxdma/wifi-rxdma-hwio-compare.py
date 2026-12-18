#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline comparator for controlled read-only Android RXDMA HWIO/HCRAM captures vs macOS Boot 74b-r1/75 logs.

Usage:
    python3 tools/wifi/rxdma/wifi-rxdma-hwio-compare.py --selftest
    python3 tools/wifi/rxdma/wifi-rxdma-hwio-compare.py --dir ../muyu-private-dump/android-rxdma-hwio-20261213 \
        --logs ../muyu-private-dump [--out <outside-repo>] [--check]

Pure offline analysis. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DIR = ROOT.parent / "muyu-private-dump/android-rxdma-hwio-20261213"
DEFAULT_LOGS = ROOT.parent / "muyu-private-dump"

R0_LABELS = {
    0x00: "base_lo",
    0x04: "base_hi",
    0x08: "id",
    0x0C: "st",
    0x10: "misc",
    0x1C: "tp_lo",
    0x20: "tp_hi",
    0x30: "cint0",
    0x34: "cint1",
    0x38: "cint_st",
    0x3C: "empty",
    0x40: "pf_tmr",
    0x44: "pf_st",
    0x48: "tmr_thr",
    0x4C: "r4c",
    0x50: "r50",
    0x70: "r70",
}

R2_NAMES = [
    (0x00, "rx2.m0"),
    (0x08, "rx2.m1"),
    (0x10, "r10"),
    (0x18, "rx1.m0"),
    (0x20, "rx1.m1"),
    (0x28, "rx0.m0"),
    (0x30, "rx0.m1"),
    (0x38, "rx4.m0"),
    (0x40, "rx4.m1"),
    (0x48, "r48"),
    (0x50, "rx3.m0"),
    (0x58, "rx3.m1"),
    (0x60, "dst2.m0"),
    (0x68, "r68"),
    (0x70, "dst0.m0"),
    (0x78, "dst0.m1"),
]


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def check_out_outside_repo(out_path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> None:
    resolved_out = out_path.resolve()
    resolved_root = repo_root.resolve()
    try:
        resolved_out.relative_to(resolved_root)
    except ValueError:
        return
    raise SystemExit(f"REFUSED: --out {resolved_out} must be outside repo {resolved_root}")


def load_hwcfg_module():
    spec = importlib.util.spec_from_file_location("wifi_rxdma_hwcfg", ROOT / "tools/wifi/rxdma/wifi-rxdma-hwcfg.py")
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def u32_words(buf: bytes) -> tuple[int, ...]:
    return struct.unpack(f"<{len(buf) // 4}I", buf)


def pool_pairs_from_ring(buf: bytes, off: int, slots: int = 32) -> dict[int, int]:
    pairs: dict[int, int] = {}
    for i in range(slots):
        w0, w1 = struct.unpack_from("<II", buf, off + i * 8)
        if w0:
            pairs[w0] = w1
    return pairs


def classify_dst0_entries(hcram: bytes, off: int, p_rx3: set[int], p_rx1: set[int], p_rx0: set[int], count: int = 32) -> dict:
    counts = {"rx3": 0, "rx1": 0, "rx0": 0, "zero": 0, "other": 0}
    w3_vals: dict[int, int] = {}
    w5_vals: dict[int, int] = {}
    w7_top: dict[int, int] = {}
    for i in range(count):
        ws = struct.unpack_from("<8I", hcram, off + i * 32)
        w0 = ws[0]
        if w0 == 0:
            counts["zero"] += 1
        elif w0 in p_rx3:
            counts["rx3"] += 1
        elif w0 in p_rx1:
            counts["rx1"] += 1
        elif w0 in p_rx0:
            counts["rx0"] += 1
        else:
            counts["other"] += 1
        w3_vals[ws[3]] = w3_vals.get(ws[3], 0) + 1
        w5_vals[ws[5]] = w5_vals.get(ws[5], 0) + 1
        w7_top[ws[7] >> 16] = w7_top.get(ws[7] >> 16, 0) + 1
    return {"counts": counts, "w3": w3_vals, "w5": w5_vals, "w7_hi16": w7_top}


def find_rx3_to_rx1_refs(hcram: bytes, off: int, rx1_pairs: dict[int, int], count: int = 12, stride: int = 0x80) -> dict:
    """Scan rx3 buffers for direct rx1 pool addresses OR Q6 consumed-magic 0x1234xxxx + exact rx1 W1 cookie."""
    by_lo16 = {addr & 0xFFFF: (addr, w1) for addr, w1 in rx1_pairs.items()}
    exact_hits: list[tuple[int, int, int]] = []
    magic_hits: list[tuple[int, int, int, int]] = []
    for b in range(count):
        ws = struct.unpack_from(f"<{stride // 4}I", hcram, off + b * stride)
        for j, w in enumerate(ws):
            if w in rx1_pairs:
                exact_hits.append((b, j * 4, w))
        for j in range(len(ws) - 1):
            w0, w1 = ws[j], ws[j + 1]
            if (w0 >> 16) == 0x1234 and (w0 & 0xFFFF) in by_lo16:
                full_addr, exp_w1 = by_lo16[w0 & 0xFFFF]
                if w1 == exp_w1:
                    magic_hits.append((b, j * 4, full_addr, w1))
    return {
        "exact_buf_count": len({b for b, _, _ in exact_hits}),
        "magic_buf_count": len({b for b, _, _, _ in magic_hits}),
        "exact_offsets": sorted({o for _, o, _ in exact_hits}),
        "magic_offsets": sorted({o for _, o, _, _ in magic_hits}),
        "magic_hits": magic_hits,
    }


def classify_r0_vs_boot(android_r0: tuple[int, ...], boot_ring: dict, boot_pf: dict | None) -> dict:
    """Compare Android R0 30-word window against Boot 75 parsed ring + pf dicts."""
    static_map = [
        (0x00, "base_lo"),
        (0x04, "base_hi"),
        (0x08, "id"),
        (0x1C, "tp_lo"),
        (0x20, "tp_hi"),
        (0x30, "cint0"),
        (0x34, "cint1"),
    ]
    dyn_map = [
        (0x0C, "st", boot_ring.get("st")),
        (0x10, "misc", boot_ring.get("misc")),
        (0x38, "cint_st", boot_pf.get("cint_st") if boot_pf else None),
        (0x3C, "empty", boot_pf.get("empty") if boot_pf else None),
        (0x40, "pf_tmr", boot_pf.get("pf_tmr") if boot_pf else None),
        (0x44, "pf_st", boot_pf.get("pf_st") if boot_pf else None),
        (0x48, "tmr_thr", boot_pf.get("tmr_thr") if boot_pf else None),
    ]
    static_diffs = []
    for off, key in static_map:
        av = android_r0[off // 4]
        bv = boot_ring.get(key)
        if bv is not None and av != bv:
            static_diffs.append((off, key, av, bv))
    dyn_diffs = []
    for off, key, bv in dyn_map:
        av = android_r0[off // 4]
        if bv is not None and av != bv:
            dyn_diffs.append((off, key, av, bv))
    return {"static_diffs": static_diffs, "dyn_diffs": dyn_diffs}


def run_selftest() -> None:
    # 1. Synthetic dst0 + rx3->rx1 test
    rx1_pairs = {0x01495530 + i * 0x3C0: 0xE0000410 + i for i in range(12)}
    rx3_set = {0x014A9880 + i * 0x80 for i in range(12)}
    hcram = bytearray(0x1000)
    for i in range(12):
        addr = 0x01495530 + i * 0x3C0
        struct.pack_into("<II", hcram, i * 0x80 + 0x20, 0x12340000 | (addr & 0xFFFF), rx1_pairs[addr])
    for i in range(4):
        struct.pack_into("<8I", hcram, 0x800 + i * 32, 0x014A9880 + i * 0x80, 0xE1000410, 0x2001, 0xE, 0, 0x1900, 1, 0xA0000001)
    dst_res = classify_dst0_entries(bytes(hcram), 0x800, rx3_set, set(rx1_pairs), set(), count=4)
    require(dst_res["counts"]["rx3"] == 4, "selftest dst0 rx3 count failed")
    ref_res = find_rx3_to_rx1_refs(bytes(hcram), 0, rx1_pairs, count=12)
    require(ref_res["magic_buf_count"] == 12 and ref_res["magic_offsets"] == [0x20], "selftest rx3->rx1 ref failed")

    # 2. Synthetic R0 diff classifier
    r0 = [0] * 30
    r0[0] = 0x01484AA8
    r0[4] = 0x000080C0
    boot_r = {"base_lo": 0x01484AA8, "misc": 0x00008040}
    diff = classify_r0_vs_boot(tuple(r0), boot_r, None)
    require(len(diff["static_diffs"]) == 0 and len(diff["dyn_diffs"]) == 1, "selftest r0 diff failed")

    # 3. Repo output guard
    blocked = False
    try:
        check_out_outside_repo(ROOT / "bad-out.txt")
    except SystemExit:
        blocked = True
    require(blocked, "repo output guard did not trigger")

    print("wifi-rxdma-hwio-compare selftest: all passed")


def main() -> int:
    ap = argparse.ArgumentParser(description="Offline Android RXDMA HWIO/HCRAM vs Boot 75 comparator")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--dir", type=pathlib.Path, default=DEFAULT_DIR)
    ap.add_argument("--logs", type=pathlib.Path, default=DEFAULT_LOGS)
    ap.add_argument("--out", type=pathlib.Path)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        run_selftest()
        return 0

    if args.out is not None:
        check_out_outside_repo(args.out)

    hwcfg = load_hwcfg_module()
    cap_dir = args.dir
    manifest = json.loads((cap_dir / "manifest.json").read_text())

    out_lines: list[str] = []
    emit = out_lines.append

    # 1. Manifest check
    emit("=== (1) Capture Manifest Verification ===")
    total_bytes = 0
    for ent in manifest:
        p = cap_dir / f"{ent['name']}.bin"
        raw = p.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        total_bytes += len(raw)
        if args.check:
            require(ent["rc"] == 0, f"{ent['name']}: rc != 0")
            require(len(raw) == ent["len"] == ent["got_len"], f"{ent['name']}: len mismatch")
            require(sha == ent["sha256"], f"{ent['name']}: sha256 mismatch")
            require(not ent["hard_alerts"] and not ent["soft_alerts"], f"{ent['name']}: dmesg alerts present")
            require(ent["wifi_ok"] is True, f"{ent['name']}: wifi disconnected")
    probe_a = u32_words((cap_dir / "h_probe.bin").read_bytes())[0]
    probe_end = u32_words((cap_dir / "h_probe_end.bin").read_bytes())[0]
    ctl5500 = u32_words((cap_dir / "h_ctl5500.bin").read_bytes())
    ctl6700 = u32_words((cap_dir / "h_ctl6700.bin").read_bytes())
    emit(f"  reads={len(manifest)} total_bytes={total_bytes} h_probe=0x{probe_a:08x} h_probe_end=0x{probe_end:08x}")
    emit(
        f"  h_ctl5500: +34=0x{ctl5500[0x34//4]:x} +38=0x{ctl5500[0x38//4]:x} "
        f"+3c=0x{ctl5500[0x3c//4]:08x} +40=0x{ctl5500[0x40//4]:08x}"
    )
    emit(
        f"  h_ctl6700: +34=0x{ctl6700[0x34//4]:x} +38=0x{ctl6700[0x38//4]:x} "
        f"+3c=0x{ctl6700[0x3c//4]:08x} +40=0x{ctl6700[0x40//4]:08x}"
    )
    if args.check:
        require(probe_a == probe_end == 0x09249249, "probe mismatch")
        require(
            (ctl5500[0x34 // 4], ctl5500[0x38 // 4], ctl5500[0x3C // 4], ctl5500[0x40 // 4])
            == (0x80, 0x2, 0x09249249, 0x01249249),
            "h_ctl5500 invariant mismatch",
        )
        require(
            (ctl6700[0x34 // 4], ctl6700[0x38 // 4], ctl6700[0x3C // 4], ctl6700[0x40 // 4])
            == (0x80, 0x2, 0x24924924, 0x04924924),
            "h_ctl6700 invariant mismatch",
        )

    # Parse Boot 74b-r1 & Boot 75 logs
    b74b = hwcfg.parse_rxdma_log_lines((args.logs / "boot74b-retry1-wifi.log").read_bytes().decode("latin1").splitlines())
    b75 = hwcfg.parse_rxdma_log_lines((args.logs / "boot75-wifi.log").read_bytes().decode("latin1").splitlines())

    # 2 & 3. R0 word-by-word comparison and diff classification
    emit("\n=== (2) R0 Window Comparison (Android A/B vs Boot 74b-r1 & Boot 75) ===")
    r0_data = {}
    for nm in ("rx0m0", "rx1m0", "rx3m0", "rx0m1", "rx1m1", "rx3m1", "dst0m0", "dst0m1", "rx2m0", "rx4m0"):
        r0_data[nm] = u32_words((cap_dir / f"h_r0_{nm}.bin").read_bytes())
    for nm in ("rx0m0", "rx1m0", "rx3m0"):
        r0_data[f"{nm}_b"] = u32_words((cap_dir / f"h_r0_{nm}_b.bin").read_bytes())

    for nm in ("rx0m0", "rx1m0", "rx3m0", "rx0m1", "rx1m1", "rx3m1", "dst0m0", "dst0m1"):
        ws = r0_data[nm]
        if nm.startswith("dst0"):
            emit(
                f"  {nm:7s}: base={ws[0]:08x}/{ws[1]:08x} id={ws[2]:x} st={ws[3]:08x} misc={ws[4]:08x} "
                f"hp_addr={ws[5]:08x}/{ws[6]:08x} pint={ws[9]:08x}/{ws[10]:08x} r2c={ws[11]:08x}"
            )
        else:
            emit(
                f"  {nm:7s}: base={ws[0]:08x}/{ws[1]:08x} id={ws[2]:x} st={ws[3]:08x} misc={ws[4]:08x} "
                f"tp_addr={ws[7]:08x}/{ws[8]:08x} cint={ws[12]:08x}/{ws[13]:08x} cint_st={ws[14]:08x} "
                f"empty={ws[15]:x} pf_tmr={ws[16]:x} pf_st={ws[17]:x} tmr_thr={ws[18]:x}"
            )

    emit("\n=== (3) Diff Classification: (A) rx0 vs rx1/rx3 on Android; (B) Android vs Boot 75 ===")
    for target in ("rx1m0", "rx3m0"):
        diffs_vs_rx0 = [
            (o * 4, R0_LABELS.get(o * 4, "raw"), r0_data["rx0m0"][o], r0_data[target][o])
            for o in range(30)
            if r0_data["rx0m0"][o] != r0_data[target][o]
        ]
        emit(
            f"  Android rx0m0 vs {target}: "
            + ", ".join(f"+{off:02x}({lbl}): {v0:08x} vs {v1:08x}" for off, lbl, v0, v1 in diffs_vs_rx0)
        )

    for nm, bkey in (("rx0m0", "rx0"), ("rx1m0", "rx1"), ("rx3m0", "rx3")):
        c75 = classify_r0_vs_boot(r0_data[nm], b75["rings"][bkey], b75["pf"].get(bkey))
        c74 = classify_r0_vs_boot(r0_data[nm], b74b["rings"][bkey], b74b["pf"].get(bkey))
        emit(
            f"  Android {nm} vs Boot 75: static_diffs={len(c75['static_diffs'])} "
            f"dyn_diffs={[(hex(o), k, hex(a), hex(b)) for o, k, a, b in c75['dyn_diffs']]}"
        )
        emit(
            f"  Android {nm} vs Boot 74b: static_diffs={len(c74['static_diffs'])} "
            f"dyn_diffs={[(hex(o), k, hex(a), hex(b)) for o, k, a, b in c74['dyn_diffs']]}"
        )
        if args.check:
            require(len(c75["static_diffs"]) == 0, f"{nm}: unexpected static R0 diff vs Boot 75: {c75['static_diffs']}")
            require(len(c74["static_diffs"]) == 0, f"{nm}: unexpected static R0 diff vs Boot 74b: {c74['static_diffs']}")
            require(r0_data[nm] == r0_data[f"{nm}_b"], f"{nm}: R0 changed between A and B")

    if args.check:
        require(r0_data["rx1m0"][0] == 0x01484AA8 and r0_data["rx1m0"][7] == 0x0147F318 and r0_data["rx1m0"][8] == 0x10, "rx1m0 base/tp_addr mismatch")
        require(r0_data["rx3m0"][0] == 0x01484BB0 and r0_data["rx3m0"][7] == 0x0147F31C and r0_data["rx3m0"][8] == 0x10, "rx3m0 base/tp_addr mismatch")
        require(r0_data["rx0m0"][0] == 0x01482910 and r0_data["rx0m0"][7] == 0x0147F30C and r0_data["rx0m0"][8] == 0x10, "rx0m0 base/tp_addr mismatch")

    # 4. R2 HP/TP comparison
    emit("\n=== (4) R2 HP/TP Comparison (0xe0943000..0xe094307c) Android A vs B ===")
    r2a = u32_words((cap_dir / "h_r2.bin").read_bytes())
    r2b = u32_words((cap_dir / "h_r2_b.bin").read_bytes())
    for off, label in R2_NAMES:
        i = off // 4
        emit(
            f"  0xe09430{off:02x} ({label:7s}): A=(hp={r2a[i]:08x}, tp={r2a[i+1]:08x}) "
            f"B=(hp={r2b[i]:08x}, tp={r2b[i+1]:08x})"
        )
    if args.check:
        # Android Q6 HWIO R2 TP is real & non-zero on active rx0/rx1/rx3/rx2 rings!
        require(r2a[0x18 // 4 + 1] != 0 and r2a[0x28 // 4 + 1] != 0 and r2a[0x50 // 4 + 1] != 0, "expected non-zero Android Q6 R2 TP")

    # 5. Control registers
    emit("\n=== (5) RXDMA Control Registers (Android vs Boot 75 + Newly Read) ===")
    ctl4000 = u32_words((cap_dir / "h_ctl4000.bin").read_bytes())
    ctl4040 = u32_words((cap_dir / "h_ctl4040.bin").read_bytes())
    b75_ctl = b75["ctl"]
    shared_ctl = [
        ("4000", ctl4000[0]),
        ("401c", ctl4000[0x1C // 4]),
        ("4058", ctl4040[0x18 // 4]),
        ("5500", ctl5500[0]),
        ("5534", ctl5500[0x34 // 4]),
        ("5538", ctl5500[0x38 // 4]),
        ("553c", ctl5500[0x3C // 4]),
        ("5540", ctl5500[0x40 // 4]),
    ]
    for k, av in shared_ctl:
        bv = b75_ctl[k]
        emit(f"  0xe094{k}: Android=0x{av:08x} Boot75=0x{bv:08x} {'MATCH' if av == bv else 'DIFF'}")
        if args.check:
            require(av == bv, f"ctl 0xe094{k} diff: {av:#x} vs {bv:#x}")
    new_ctl = [
        ("4060", ctl4040[0x20 // 4]),
        ("4064", ctl4040[0x24 // 4]),
        ("4068", ctl4040[0x28 // 4]),
        ("406c", ctl4040[0x2C // 4]),
        ("4078", ctl4040[0x38 // 4]),
        ("407c", ctl4040[0x3C // 4]),
        ("4080", ctl4040[0x40 // 4]),
        ("4084", ctl4040[0x44 // 4]),
        ("4088", ctl4040[0x48 // 4]),
        ("4090", ctl4040[0x50 // 4]),
        ("4094", ctl4040[0x54 // 4]),
        ("409c", ctl4040[0x5C // 4]),
        ("5508", ctl5500[0x08 // 4]),
        ("550c", ctl5500[0x0C // 4]),
        ("5510", ctl5500[0x10 // 4]),
        ("551c", ctl5500[0x1C // 4]),
        ("5528", ctl5500[0x28 // 4]),
        ("5548", ctl5500[0x48 // 4]),
        ("5550", ctl5500[0x50 // 4]),
        ("5564", ctl5500[0x64 // 4]),
        ("5568", ctl5500[0x68 // 4]),
        ("6734", ctl6700[0x34 // 4]),
        ("6738", ctl6700[0x38 // 4]),
        ("673c", ctl6700[0x3C // 4]),
        ("6740", ctl6700[0x40 // 4]),
        ("6748", ctl6700[0x48 // 4]),
    ]
    emit("  Newly read Android ctl regs: " + " ".join(f"{k}={v:08x}" for k, v in new_ctl))

    # 6. HCRAM decode
    emit("\n=== (6) HCRAM Decode: dst0.m0/m1, rx3->rx1 Refs, rx1 Buffer Headers ===")
    rx0ring = (cap_dir / "s_rx0ring.bin").read_bytes()
    rx13ring = (cap_dir / "s_rx13ring.bin").read_bytes()
    hcram = (cap_dir / "s_hcram_rx3_dst0.bin").read_bytes()
    rx1buf = (cap_dir / "s_rx1buf.bin").read_bytes()

    p_rx0 = set(pool_pairs_from_ring(rx0ring, 0))
    p_rx1m0 = pool_pairs_from_ring(rx13ring, 0)
    p_rx3m0 = set(pool_pairs_from_ring(rx13ring, 0x01484BB0 - 0x01484AA8))
    p_rx1m1 = pool_pairs_from_ring(rx13ring, 0x01484CC0 - 0x01484AA8)
    p_rx3m1 = set(pool_pairs_from_ring(rx13ring, 0x01484DC8 - 0x01484AA8))

    dst0_m0 = classify_dst0_entries(hcram, 0x014A9EC0 - 0x014A9880, p_rx3m0, set(p_rx1m0), p_rx0)
    dst0_m1 = classify_dst0_entries(hcram, 0x014AA940 - 0x014A9880, p_rx3m1, set(p_rx1m1), p_rx0)
    emit(f"  dst0.m0 (32 entries): W0_pools={dst0_m0['counts']} W3={dst0_m0['w3']}")
    emit(f"  dst0.m1 (32 entries): W0_pools={dst0_m1['counts']} W3={dst0_m1['w3']}")

    ref_m0 = find_rx3_to_rx1_refs(hcram, 0x014A9880 - 0x014A9880, p_rx1m0)
    ref_m1 = find_rx3_to_rx1_refs(hcram, 0x014AA300 - 0x014A9880, p_rx1m1)
    emit(
        f"  rx3.m0->rx1.m0: exact={ref_m0['exact_buf_count']}/12, "
        f"magic_0x1234+exact_w1={ref_m0['magic_buf_count']}/12 at offsets {[hex(o) for o in ref_m0['magic_offsets']]}"
    )
    emit(
        f"  rx3.m1->rx1.m1: exact={ref_m1['exact_buf_count']}/12, "
        f"magic_0x1234+exact_w1={ref_m1['magic_buf_count']}/12 at offsets {[hex(o) for o in ref_m1['magic_offsets']]}"
    )
    for b in range(2):
        hdr = u32_words(rx1buf[b * 0x3C0 : b * 0x3C0 + 0x40])
        emit(f"  rx1.m0 buf[{b}] +00..+0c: {' '.join(f'{w:08x}' for w in hdr[:4])}")
    if args.check:
        require(dst0_m0["counts"]["rx3"] == 32 and dst0_m1["counts"]["rx3"] == 32, "dst0 W0 not 32/32 in rx3 pool")
        require(ref_m0["magic_buf_count"] == 12 and ref_m0["magic_offsets"] == [0x20], "rx3.m0->rx1.m0 ref mismatch")
        require(ref_m1["magic_buf_count"] == 12 and ref_m1["magic_offsets"] == [0x20], "rx3.m1->rx1.m1 ref mismatch")

    # 7. Snapshot A vs B TP advancement
    emit("\n=== (7) Snapshot A vs B TP Area (0x0147f300..0x0147f33c) ===")
    tpa = u32_words((cap_dir / "s_tp_a.bin").read_bytes())
    tpb = u32_words((cap_dir / "s_tp_b.bin").read_bytes())
    for off, label in (
        (0x0C, "rx0.m0"),
        (0x18, "rx1.m0"),
        (0x1C, "rx3.m0"),
        (0x20, "dst0.m0"),
        (0x38, "rx2.m0"),
    ):
        a, b = tpa[off // 4], tpb[off // 4]
        emit(f"  0x0147f3{off:02x} ({label:7s}): A=0x{a:08x} -> B=0x{b:08x} {'ADV' if a != b else 'const'}")
    if args.check:
        require(tpa[0x0C // 4] != tpb[0x0C // 4], "rx0.m0 TP did not advance")
        require(tpa[0x18 // 4] != tpb[0x18 // 4], "rx1.m0 TP did not advance")
        require(tpa[0x1C // 4] != tpb[0x1C // 4], "rx3.m0 TP did not advance")
        require(tpa[0x20 // 4] != tpb[0x20 // 4], "dst0.m0 HP did not advance")

    report = "\n".join(out_lines) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(report, encoding="utf-8")
    else:
        sys.stdout.write(report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
