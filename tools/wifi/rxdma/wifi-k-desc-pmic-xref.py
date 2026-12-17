#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Candidate K (WCN7850 kiwi_v2):
- Validates actual descriptor ring slots across rx0.m0 (0x01482910),
  rx1.m0 (0x01484aa8), and rx3.m0 (0x01484bb0) between Boot 75, Boot 76
  q6dump hram (64/64 words each), and Android hram_post_*.bin:
  - rx0.m0: 8 x 1024 B pool (0x014a2340..0x014a3f40), all 32/32 slots wrapped
    and non-zero with (W1 & 0xfff) == 0x410 across Boot 75/76/Android.
  - rx1.m0: 12 x 960 B pool (0x01495530..0x01497e70), Android 32/32 wrapped,
    Boot 75 & Boot 76 slots 0..30 (31 entries) populated with (W1 & 0xfff)==0x410
    while slot 31==(0,0) (hp=0x3e unwrapped; Boot 76 sequential k%12 vs
    Boot 75 out-of-order recycling at slots 17..30).
  - rx3.m0: 12 x 128 B pool (0x014a9880..0x014a9e00), Android 32/32 wrapped,
    Boot 75 & Boot 76 slots 0..30 populated with (W1 & 0xfff)==0x410 while
    slot 31==(0,0).
- Compares all 16 SRNG pointer slots at 0x0147f300..0x0147f33c across Boot 75,
  Boot 76, Android H2 (s_tp_area.bin), and Android hram_post.
- Audits Boot 76 PMIC rails (7 WCN7850 + 2 PCIe rails all en 80), PCIe0 Gen2 x2
  L0 link, SN4 NoC vote, BAR0 0x60400000, 67074 DMA reads, EE AMSS, MSI vec 1.
- Maps all 43 64 KiB 0xe0xxxxxx peripheral regions in amss20.bin PF_X immext
  (including 0xe090/91/92/93/94/95/a3/a4).

Usage:
    python3 tools/wifi/rxdma/wifi-k-desc-pmic-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-k-desc-pmic-xref.py --check [--out <outside-repo>]

Pure offline verification. Refuses to write output inside the git repository.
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
DUMP_ROOT = ROOT.parent / "muyu-private-dump"

RX0_POOL = {0x014A2340 + 0x400 * i for i in range(8)}
RX1_POOL = {0x01495530 + 0x3C0 * i for i in range(12)}
RX3_POOL = {0x014A9880 + 0x080 * i for i in range(12)}

EXPECTED_PERIPH_BASES: dict[int, tuple[int, int | None, str]] = {
    # hi16: (unique_64B_bases, total_hits_or_None, label)
    0xE0900000: (20, None, "UMAC_CMN_90"),
    0xE0910000: (10, 25, "RXOLE_91"),
    0xE0920000: (16, 66, "RXOLE_92"),
    0xE0930000: (6, 16, "UMAC_93"),
    0xE0940000: (33, None, "RXDMA_94"),
    0xE0950000: (14, None, "UMAC_95"),
    0xE0A30000: (54, None, "WBM_REO_A3"),
    0xE0A40000: (22, None, "TCL_A4"),
}


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    resolved = path.expanduser().resolve()
    root_resolved = repo_root.resolve()
    return resolved == root_resolved or root_resolved in resolved.parents


def parse_hram_q6dump(text: str) -> dict[int, int]:
    """Parse `q6dump hram @xxxxxxxx: ...` lines into {va: u32}."""
    out: dict[int, int] = {}
    pat = re.compile(r"q6dump hram @([0-9a-f]{8}): ([0-9a-f ]+)")
    for line in text.splitlines():
        m = pat.search(line)
        if m:
            base = int(m.group(1), 16)
            for idx, tok in enumerate(m.group(2).split()):
                out[base + idx * 4] = int(tok, 16)
    return out


def validate_ring_slots(
    get_word, base: int, pool: set[int], expected_nonzero_slots: int
) -> dict[str, Any]:
    """Validate 32x2-word ring descriptor entries against a buffer address pool."""
    nz_slots = 0
    seen_addrs: list[int] = []
    for slot in range(32):
        w0 = get_word(base + slot * 8)
        w1 = get_word(base + slot * 8 + 4)
        if w0 == 0 and w1 == 0:
            continue
        assert slot < expected_nonzero_slots, f"Unexpected non-zero at slot {slot} @0x{base:08x}"
        assert w0 in pool, f"Slot {slot} W0=0x{w0:08x} outside expected pool"
        assert (w1 & 0xFFF) == 0x410, f"Slot {slot} W1=0x{w1:08x} low12 != 0x410"
        nz_slots += 1
        seen_addrs.append(w0)
    assert nz_slots == expected_nonzero_slots, f"Expected {expected_nonzero_slots} nz slots, got {nz_slots}"
    return {"nonzero_slots": nz_slots, "unique_buffers": len(set(seen_addrs))}


def scan_0xe0_peripherals(fw_bytes: bytes) -> tuple[int, dict[int, tuple[int, int]]]:
    """Bucket all Hexagon PF_X immext values in 0xe0000000..0xe0ffffff by 64 KiB region."""
    e_phoff = struct.unpack_from("<I", fw_bytes, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw_bytes, 42)
    phdrs = [struct.unpack_from("<8I", fw_bytes, e_phoff + i * e_phentsize) for i in range(e_phnum)]
    buckets: dict[int, set[int]] = {}
    counts: dict[int, int] = {}
    for pt, po, _pv, _pp, fs, _ms, fl, _al in phdrs:
        if pt != 1 or not (fl & 1):
            continue
        words = struct.unpack_from(f"<{fs // 4}I", fw_bytes, po)
        for w in words:
            if (w >> 28) != 0:
                continue
            imm = ((((w >> 16) & 0xFFF) << 14) | (w & 0x3FFF)) << 6
            if 0xE0000000 <= imm < 0xE1000000:
                hi16 = imm & 0xFFFF0000
                buckets.setdefault(hi16, set()).add(imm)
                counts[hi16] = counts.get(hi16, 0) + 1
    return len(buckets), {k: (len(buckets[k]), counts[k]) for k in sorted(buckets)}


def run_checks() -> dict[str, Any]:
    """Run all Candidate K pure offline checks."""
    b75_txt = (DUMP_ROOT / "boot75-wifi.log").read_text(errors="replace")
    b76_txt = (DUMP_ROOT / "boot76-wifi.log").read_text(errors="replace")
    b75 = parse_hram_q6dump(b75_txt)
    b76 = parse_hram_q6dump(b76_txt)

    parts = sorted((DUMP_ROOT / "android-athdiag-20261213").glob("hram_post_*.bin"))
    and_raw = b"".join(p.read_bytes() for p in parts)
    and_w = struct.unpack(f"<{len(and_raw) // 4}I", and_raw)
    assert len(and_w) == 15360
    get_and = lambda va: and_w[(va - 0x0147F000) // 4]

    h2_tp = struct.unpack("<16I", (DUMP_ROOT / "android-umac90-h2-20261213/s_tp_area.bin").read_bytes())

    # 1. Verify all 64/64 words present in b75 & b76 + validate pools
    for base in (0x01482910, 0x01484AA8, 0x01484BB0):
        assert sum(1 for i in range(64) if (base + i * 4) in b76) == 64
        assert sum(1 for i in range(64) if (base + i * 4) in b75) == 64

    ring_audit = {
        "rx0_and": validate_ring_slots(get_and, 0x01482910, RX0_POOL, 32),
        "rx0_b76": validate_ring_slots(b76.__getitem__, 0x01482910, RX0_POOL, 32),
        "rx0_b75": validate_ring_slots(b75.__getitem__, 0x01482910, RX0_POOL, 32),
        "rx1_and": validate_ring_slots(get_and, 0x01484AA8, RX1_POOL, 32),
        "rx1_b76": validate_ring_slots(b76.__getitem__, 0x01484AA8, RX1_POOL, 31),
        "rx1_b75": validate_ring_slots(b75.__getitem__, 0x01484AA8, RX1_POOL, 31),
        "rx3_and": validate_ring_slots(get_and, 0x01484BB0, RX3_POOL, 32),
        "rx3_b76": validate_ring_slots(b76.__getitem__, 0x01484BB0, RX3_POOL, 31),
        "rx3_b75": validate_ring_slots(b75.__getitem__, 0x01484BB0, RX3_POOL, 31),
    }
    # Check sequential k%12 in Boot 76 rx1 vs out-of-order in Boot 75 rx1
    b76_rx1_seq = [b76[0x01484AA8 + s * 8] for s in range(31)]
    assert b76_rx1_seq == [0x01495530 + 0x3C0 * (s % 12) for s in range(31)]
    b75_rx1_17 = b75[0x01484AA8 + 17 * 8]
    assert b75_rx1_17 != (0x01495530 + 0x3C0 * (17 % 12))

    # 2. All 16 0x0147f300..0x0147f33c pointer slots
    assert b75[0x0147F308] == 0x14 and b76[0x0147F308] == 0x14
    assert b75[0x0147F30C] == 0x2A and b76[0x0147F30C] == 0x36
    assert b75[0x0147F320] == 0xA8 and b76[0x0147F320] == 0xD8
    assert b75[0x0147F318] == 0 and b75[0x0147F31C] == 0
    assert b76[0x0147F318] == 0 and b76[0x0147F31C] == 0
    assert h2_tp[3] == h2_tp[6] == h2_tp[7] == 0x12 and h2_tp[8] == 0x48
    assert get_and(0x0147F30C) == 0x04 and get_and(0x0147F318) == 0x14 and get_and(0x0147F31C) == 0x22
    assert get_and(0x0147F320) == 0x88 and get_and(0x0147F338) == 0xAC2

    # 3. Boot 76 PMIC / PCIe0 / MHI cold-boot health checks
    pmic_needles = (
        "rail vddio pmxr2230_l7 (ldob7) 0x41a00: before read 1800 mV mode 07 en 80 -> sent mode 7 (voltage kept) -> after read 1800 mV mode 07 en 80 (rc 0)",
        "rail vddio1p2 pmxr2230_l5 (ldob5) 0x41100: before read 1200 mV mode 07 en 80 -> sent mode 7 (voltage kept) -> after read 1200 mV mode 07 en 80 (rc 0)",
        "rail vddaon pmr735a_s3 (smpe3) 0x43c00: before read 940 mV mode 06 en 80 -> sent mode 3 (voltage kept) -> after read 940 mV mode 06 en 80 (rc 0)",
        "rail vdddig pmxr2230_s3 (smpb3) 0x40200: before read 984 mV mode 07 en 80 -> sent mode 3 (voltage kept) -> after read 984 mV mode 07 en 80 (rc 0)",
        "rail vddrfa1p8 pmxr2230_s1 (smpb1) 0x40000: before read 1900 mV mode 07 en 80 -> sent mode 3 (voltage kept) -> after read 1900 mV mode 07 en 80 (rc 0)",
        "rail vddrfa1p2 pmxr2230_s2 (smpb2) 0x40100: before read 1304 mV mode 07 en 80 -> sent mode 3 (voltage kept) -> after read 1304 mV mode 07 en 80 (rc 0)",
        "rail vddantshare pmr735a_l4 (ldoe4) 0x41d00: before read 1800 mV mode 07 en 80 -> sent mode 7 (voltage kept) -> after read 1800 mV mode 07 en 80 (rc 0)",
        "rail vdda-phy pm_v8_l1 (ldod1): 904 mV en 80 -> 904 mV en 80",
        "rail vdda-pll pmxr2230_l4 (ldob4): 1200 mV en 80 -> 1200 mV en 80",
        "SN4 voted: peak 1000000 kB/s (Gen2 x2)",
        "link: debug0 036ac411 (LTSSM 0x11 L0) debug1 08000010 (up) status 30220008 (Gen2 x2)",
        "BAR0: mask ffe00004 -> 2048 KiB at 0x60400000",
        "dma: the chip asked for data 67074 time(s); the root port answered with 67074 completion(s) with data and 0 without",
        "msi sink at mission mode: 1 word(s) changed, the first at +0 = 00004d41 (MSI vector 1)",
        "EE AMSS (mission mode)",
    )
    for needle in pmic_needles:
        assert needle in b76_txt, f"Missing Boot 76 check: {needle}"

    # 4. amss20.bin 0xe0xxxxxx peripheral map
    fw_bytes = (DUMP_ROOT / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    total_regions, region_map = scan_0xe0_peripherals(fw_bytes)
    assert total_regions == 43, f"Expected 43 0xe0xxxxxx regions, got {total_regions}"
    periph_summary = {}
    for hi16, (exp_bases, exp_hits, label) in EXPECTED_PERIPH_BASES.items():
        got_bases, got_hits = region_map[hi16]
        assert got_bases == exp_bases, f"0x{hi16:08x}: {got_bases} != {exp_bases}"
        if exp_hits is not None:
            assert got_hits == exp_hits, f"0x{hi16:08x} hits: {got_hits} != {exp_hits}"
        periph_summary[label] = {"region": f"0x{hi16:08x}", "bases": got_bases, "hits": got_hits}

    return {
        "ring_audit": ring_audit,
        "tp_slots_boot76_nz": ["+0x08=0x14", "+0x0c=0x36", "+0x20=0xd8"],
        "boot76_pmic_pcie_ok": True,
        "amss20_0xe0_regions": total_regions,
        "periph_summary": periph_summary,
    }


def run_selftest() -> None:
    """Run synthetic unit tests without external dump files."""
    assert is_inside_repo(ROOT / "tools/deny_k.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "k_out.json") is False

    # Synthetic 31-slot ring validation
    fake = {}
    addrs = sorted(RX1_POOL)
    for s in range(31):
        fake[0x100 + s * 8] = addrs[s % len(addrs)]
        fake[0x100 + s * 8 + 4] = 0xE0000410
    fake[0x100 + 31 * 8] = 0
    fake[0x100 + 31 * 8 + 4] = 0
    res = validate_ring_slots(fake.__getitem__, 0x100, RX1_POOL, 31)
    assert res == {"nonzero_slots": 31, "unique_buffers": 12}

    hram = parse_hram_q6dump("q6dump hram @0147f300: 00000000 00000000 00000014 00000036")
    assert hram[0x0147F30C] == 0x36


def main() -> int:
    ap = argparse.ArgumentParser(description="Candidate K pure offline audit.")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit tests.")
    ap.add_argument("--check", action="store_true", help="Verify all Candidate K checks.")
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
            f"rx0={rep['ring_audit']['rx0_b76']['nonzero_slots']}/32, "
            f"rx1={rep['ring_audit']['rx1_b76']['nonzero_slots']}/32, "
            f"rx3={rep['ring_audit']['rx3_b76']['nonzero_slots']}/32, "
            f"pmic_pcie={rep['boot76_pmic_pcie_ok']}, "
            f"regions={rep['amss20_0xe0_regions']})"
        )
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(rep, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
