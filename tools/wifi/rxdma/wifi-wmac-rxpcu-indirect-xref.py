#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for amss20.bin indirect WMAC/RXPCU (0xe0a8xxxx/0xe0acxxxx via
memw(mac_handle+#4)), seg2 vs seg16 disambiguation, runtime PF_X 8-block WMAC census,
RXPCU<->RXDMA bridge call graph, and Android s_pdev0/1 + WMI_PDEV_SET_PARAM (0x4003) parity.

Usage:
    python3 tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository.
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_AMSS = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_HALMAC_DIR = ROOT.parent / "muyu-private-dump/android-halmac-4090-20261213"
DEFAULT_COLD_INIT_LOG = ROOT.parent / "muyu-private-dump/android-baseline-20261213/kprobe_cold_init.txt"

RUNTIME_PFX_SEGS: tuple[int, ...] = (7, 10, 11, 16)

# (name, phdr_idx, va, expected_u32)
AMSS_RXPCU_ANCHORS: tuple[tuple[str, int, int, int], ...] = (
    ("mac0_base_store", 11, 0x014C79B8, 0x0E0A6000),
    ("mac1_base_store", 11, 0x014C79D4, 0x0E0A7000),
    ("mac_handle_p4_st", 11, 0x014C79E0, 0xA19AC201),
    ("rxpcu_en_c384", 7, 0x01369094, 0x0000430E),
    ("rxpcu_en_cdd4", 7, 0x013690A0, 0x00004337),
    ("rxpcu_rst_c384", 7, 0x01369118, 0x0000430E),
    ("rxpcu_rst_cdd4", 7, 0x01369124, 0x00004337),
    ("rxpcu_flt_c06c", 7, 0x0136631C, 0x00004301),
    ("rxpcu_flt_vt", 10, 0x0141A1C8, 0x01366300),
    ("rxpcu_sleep_c080", 11, 0x014C4EA0, 0x00004302),
    ("rxpcu_init_c5a0", 16, 0x017A17D0, 0x00004316),
    ("rxpcu_init_c090", 16, 0x017A1844, 0x00004302),
    ("rxpcu_init_c0bc", 16, 0x017A1860, 0x00004302),
    ("rxpcu_p552_c384", 16, 0x017A1920, 0x0000430E),
    ("rxdma_dst_stall", 16, 0x017A196C, 0x0E095096),
    ("rxpcu_bssid_c708", 16, 0x017A2B68, 0x0000431C),
    ("rxpcu_cap_ca5c", 16, 0x017A3BF8, 0x00004329),
    ("rxpcu_wdog_c09c", 16, 0x018D3CA0, 0x00004302),
    ("rxpcu_cdd0_bit8", 16, 0x018D4658, 0x00004337),
    ("rxpcu_param_c0d0", 16, 0x018D46B0, 0x00004303),
    ("rxpcu_cap_ca74", 16, 0x018DDAE4, 0x00004329),
    ("rxpcu_rxdma_4078", 7, 0x0136F96C, 0x0E095101),
)

WMAC_BLOCKS: tuple[tuple[str, int, int, int], ...] = (
    ("blk_3000_cmn", 0x03000, 0x03514, 198),
    ("blk_6000_pdg", 0x06000, 0x077B4, 222),
    ("blk_9000_txpcu", 0x09000, 0x0A23C, 397),
    ("blk_c000_rxpcu", 0x0C000, 0x0D234, 724),
    ("blk_f000_ole", 0x0F000, 0x1114C, 1346),
    ("blk_12000", 0x12000, 0x13078, 72),
    ("blk_15000", 0x15000, 0x1A154, 656),
    ("blk_1e000", 0x1E000, 0x1F084, 20),
)

EXPECTED_RXPCU_SEGS: dict[int, int] = {7: 55, 11: 39, 16: 630}

EXPECTED_CALL_EDGES: tuple[tuple[int, int, str, int, str], ...] = (
    (7, 0x0136F788, "call", 0x01369080, "rxpcu_enable_bufsz_cdd4"),
    (7, 0x0136F95C, "call", 0x01369108, "rxpcu_reset_bufsz_cdd4"),
    (7, 0x0136FCBC, "call", 0x018D4658, "rxpcu_cdd0_bit8"),
    (16, 0x018A2F20, "call", 0x018D4658, "rxpcu_cdd0_bit8"),
    (16, 0x017B50D4, "call", 0x017A18F8, "rxpcu_pdev552_bufsz1"),
    (7, 0x01368990, "call", 0x017A1960, "rxdma_dst_stall_check"),
    (7, 0x01368BB0, "call", 0x017A1960, "rxdma_dst_stall_check"),
    (16, 0x017B9044, "call", 0x017A1960, "rxdma_dst_stall_check"),
    (16, 0x018D6BF0, "call", 0x017A1960, "rxdma_dst_stall_check"),
    (7, 0x0136D8E0, "call", 0x018D4670, "rxpcu_set_param"),
    (7, 0x0136DA7C, "call", 0x018D4670, "rxpcu_set_param"),
    (7, 0x0136DA8C, "call", 0x018D4670, "rxpcu_set_param"),
    (7, 0x0136DAB8, "call", 0x018D4670, "rxpcu_set_param"),
    (7, 0x0136DBB4, "call", 0x018D4670, "rxpcu_set_param"),
    (7, 0x0136DC7C, "call", 0x018D4670, "rxpcu_set_param"),
    (16, 0x018A3408, "call", 0x018D4670, "rxpcu_set_param"),
    (16, 0x018A3438, "jump", 0x018D4670, "rxpcu_set_param"),
)

EXPECTED_PDEV_PARAM_IDS: set[int] = {0x2C, 0x34, 0x97, 0x9A, 0x9B, 0xCA, 0xCF}


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf_loads(elf: bytes) -> list[tuple[int, int, int, int, int]]:
    """Parse ELF32 PT_LOAD headers as (phdr_idx, vaddr, offset, filesz, flags)."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("Expected little-endian ELF32 image")
    e_phoff, = struct.unpack_from("<I", elf, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf, 42)
    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _paddr, p_filesz, _memsz, p_flags, _align = struct.unpack_from(
            "<8I", elf, e_phoff + i * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
            segs.append((i, p_vaddr, p_offset, p_filesz, p_flags))
    return segs


def read_elf_u32_seg(
    elf: bytes, segs: list[tuple[int, int, int, int, int]], seg_idx: int, va: int
) -> int:
    """Read little-endian uint32 from explicit ELF phdr_idx (disambiguates overlapping seg2 vs seg16)."""
    for idx, vaddr, offset, filesz, _flags in segs:
        if idx == seg_idx and vaddr <= va and va + 4 <= vaddr + filesz:
            return struct.unpack_from("<I", elf, offset + (va - vaddr))[0]
    raise ValueError(f"VA 0x{va:08x} not mapped in seg{seg_idx}")


def decode_true_immext(word: int) -> int | None:
    """Decode Hexagon immext upper-26-bit base, rejecting duplex instructions (parse bits == 0)."""
    if (word >> 28) != 0:
        return None
    if ((word >> 14) & 3) not in (1, 2):
        return None
    top12 = (word >> 16) & 0xFFF
    low14 = word & 0x3FFF
    return (top12 << 20) | (low14 << 6)


def decode_call_target(va: int, word: int) -> tuple[str, int] | None:
    """Decode unconditional Hexagon J2_call / J2_jump relative target."""
    op = (word >> 25) & 0x7F
    if op not in (0x2D, 0x2C):
        return None
    hi9 = (word >> 16) & 0x1FF
    lo13 = (word >> 1) & 0x1FFF
    imm22 = (hi9 << 13) | lo13
    if imm22 & (1 << 21):
        imm22 -= 1 << 22
    return ("call" if op == 0x2D else "jump", (va + (imm22 << 2)) & 0xFFFFFFFF)


def scan_runtime_immext(
    elf: bytes,
    segs: list[tuple[int, int, int, int, int]],
    runtime_segs: tuple[int, ...] = RUNTIME_PFX_SEGS,
) -> list[tuple[int, int, int]]:
    """Return (phdr_idx, va, imm_base) for true immext instructions in runtime PF_X segments."""
    hits: list[tuple[int, int, int]] = []
    seg_set = set(runtime_segs)
    for idx, vaddr, offset, filesz, flags in segs:
        if idx not in seg_set or (flags & 1) == 0:
            continue
        words = struct.unpack_from(f"<{filesz // 4}I", elf, offset)
        for i, w in enumerate(words):
            base = decode_true_immext(w)
            if base is not None:
                hits.append((idx, vaddr + i * 4, base))
    return hits


def cluster_vas(vas: list[int], max_gap: int = 0x200) -> list[tuple[int, int, int]]:
    """Cluster sorted VAs using consecutive gap > max_gap."""
    if not vas:
        return []
    ordered = sorted(vas)
    clusters: list[tuple[int, int, int]] = []
    start = ordered[0]
    prev = ordered[0]
    count = 1
    for va in ordered[1:]:
        if va - prev > max_gap:
            clusters.append((start, prev, count))
            start = va
            count = 1
        else:
            count += 1
        prev = va
    clusters.append((start, prev, count))
    return clusters


def check_android_pdev_and_cold_init(
    halmac_dir: pathlib.Path, cold_init_log: pathlib.Path
) -> dict[str, Any]:
    """Verify s_pdev0/1.bin key fields and kprobe_cold_init.txt 0x4003 WMI_PDEV_SET_PARAM parity."""
    pdev_summary: dict[str, dict[str, int]] = {}
    for idx, exp_508 in ((0, 1), (1, 0)):
        raw = (halmac_dir / f"s_pdev{idx}.bin").read_bytes()
        if len(raw) != 512:
            raise AssertionError(f"s_pdev{idx}.bin size {len(raw)} != 512")
        p52 = struct.unpack_from("<I", raw, 52)[0]
        p58 = raw[58]
        p64 = struct.unpack_from("<I", raw, 64)[0]
        p508 = raw[508]
        if p52 != 2 or p58 != 0 or p64 != 0 or p508 != exp_508:
            raise AssertionError(
                f"s_pdev{idx}.bin mismatch: +52={p52}, +58={p58}, +64={p64}, +508={p508}"
            )
        pdev_summary[f"pdev{idx}"] = {"+52": p52, "+58": p58, "+64": p64, "+508": p508}

    txt = cold_init_log.read_text(encoding="utf-8", errors="ignore")
    wmi_cmds = re.findall(r"wmi_cmd:[^\n]*cmd=(0x[0-9a-fA-F]+)", txt)
    if len(wmi_cmds) != 422 or len(set(wmi_cmds)) != 91:
        raise AssertionError(
            f"kprobe_cold_init.txt wmi_cmd count/unique={len(wmi_cmds)}/{len(set(wmi_cmds))} != 422/91"
        )

    pdev_set_params = re.findall(
        r"wmi_cmd:[^\n]*cmd=0x4003\b[^\n]*\bw2=(0x[0-9a-fA-F]+)", txt
    )
    if len(pdev_set_params) != 12:
        raise AssertionError(f"cmd=0x4003 count {len(pdev_set_params)} != 12")
    param_ids = {int(x, 16) for x in pdev_set_params}
    if param_ids != EXPECTED_PDEV_PARAM_IDS:
        raise AssertionError(
            f"cmd=0x4003 param_ids {sorted(hex(x) for x in param_ids)} != expected"
        )
    if 0x33 in param_ids or 0x72 in param_ids:
        raise AssertionError("Unexpected param_id 0x33 or 0x72 in kprobe_cold_init.txt")

    return {
        "s_pdev": pdev_summary,
        "cold_init_wmi_total": len(wmi_cmds),
        "cold_init_wmi_unique": len(set(wmi_cmds)),
        "cmd_0x4003_count": len(pdev_set_params),
        "cmd_0x4003_param_ids": [f"0x{x:02x}" for x in sorted(param_ids)],
    }


def run_checks(
    amss_path: pathlib.Path, halmac_dir: pathlib.Path, cold_init_log: pathlib.Path
) -> dict[str, Any]:
    """Execute all 5 offline verification checks."""
    elf = amss_path.read_bytes()
    segs = parse_elf_loads(elf)

    # 1. 22 exact (seg_idx, va, u32) ELF32 anchors
    anchors_out: dict[str, str] = {}
    for name, seg_idx, va, expected in AMSS_RXPCU_ANCHORS:
        got = read_elf_u32_seg(elf, segs, seg_idx, va)
        if got != expected:
            raise AssertionError(
                f"Anchor {name} (seg{seg_idx} @ 0x{va:08x}): got 0x{got:08x}, expected 0x{expected:08x}"
            )
        anchors_out[name] = f"0x{got:08x}"

    # 2. Runtime PF_X (seg 7,10,11,16) 8-block WMAC indirect offset census
    imm_hits = scan_runtime_immext(elf, segs)
    block_counts: dict[str, int] = {}
    for bname, lo, hi, exp_cnt in WMAC_BLOCKS:
        cnt = sum(1 for _seg, _va, base in imm_hits if lo <= base < hi)
        if cnt != exp_cnt:
            raise AssertionError(f"WMAC {bname} count={cnt} != {exp_cnt}")
        block_counts[bname] = cnt

    # 3. RXPCU (0xc000..0xd23f) seg distribution, 103 clusters, and top-3 clusters
    rxpcu_hits = [(seg, va, base) for seg, va, base in imm_hits if 0xC000 <= base < 0xD240]
    rxpcu_segs = dict(sorted(Counter(seg for seg, _va, _base in rxpcu_hits).items()))
    rxpcu_clusters = cluster_vas([va for _seg, va, _base in rxpcu_hits])
    if len(rxpcu_hits) != 724 or rxpcu_segs != EXPECTED_RXPCU_SEGS or len(rxpcu_clusters) != 103:
        raise AssertionError(
            f"RXPCU mismatch: hits={len(rxpcu_hits)}, segs={rxpcu_segs}, clusters={len(rxpcu_clusters)}"
        )

    top3_ranges = (
        ("seg16_cap_17a3bf8", 0x017A3BF8, 0x017A4918, 229),
        ("seg16_param_18d4658", 0x018D4658, 0x018D50F4, 134),
        ("seg16_cap_18ddae4", 0x018DDAE4, 0x018DDEE8, 51),
    )
    top3_counts: dict[str, int] = {}
    for label, s_va, e_va, exp_cnt in top3_ranges:
        cnt = sum(1 for seg, va, _base in rxpcu_hits if seg == 16 and s_va <= va < e_va)
        if cnt != exp_cnt:
            raise AssertionError(f"RXPCU top cluster {label} count={cnt} != {exp_cnt}")
        top3_counts[label] = cnt

    # 4. Direct call-graph verification in runtime PF_X segments
    for seg_idx, call_va, exp_kind, exp_target, label in EXPECTED_CALL_EDGES:
        word = read_elf_u32_seg(elf, segs, seg_idx, call_va)
        decoded = decode_call_target(call_va, word)
        if decoded is None or decoded != (exp_kind, exp_target):
            raise AssertionError(
                f"Call edge {label} at seg{seg_idx}:0x{call_va:08x}: got {decoded!r}, "
                f"expected ({exp_kind!r}, 0x{exp_target:08x})"
            )

    # 5. Android s_pdev0/1.bin & kprobe_cold_init.txt parity
    android_out = check_android_pdev_and_cold_init(halmac_dir, cold_init_log)

    return {
        "anchors_verified": len(anchors_out),
        "wmac_blocks": block_counts,
        "rxpcu": {
            "runtime_hits": len(rxpcu_hits),
            "segs": rxpcu_segs,
            "clusters": len(rxpcu_clusters),
            "top3": top3_counts,
        },
        "call_edges_verified": len(EXPECTED_CALL_EDGES),
        "android": android_out,
    }


def _build_synthetic_elf(segs_spec: list[tuple[int, int, bytes]]) -> bytes:
    """Build minimal valid little-endian ELF32 from [(vaddr, flags, payload), ...]."""
    ehdr_sz = 52
    phdr_sz = 32
    offset = ((ehdr_sz + phdr_sz * len(segs_spec)) + 15) & ~15
    phdrs = bytearray()
    chunks = [bytearray(offset)]
    for vaddr, flags, data in segs_spec:
        phdrs += struct.pack("<8I", 1, offset, vaddr, vaddr, len(data), len(data), flags, 4)
        chunks.append(data)
        offset += len(data)
    blob = bytearray(b"".join(chunks))
    blob[0:4] = b"\x7fELF"
    blob[4] = 1
    blob[5] = 1
    struct.pack_into("<I", blob, 28, ehdr_sz)
    struct.pack_into("<HH", blob, 42, phdr_sz, len(segs_spec))
    blob[ehdr_sz : ehdr_sz + len(phdrs)] = phdrs
    return bytes(blob)


def run_selftest() -> None:
    """Synthetic self-tests requiring no private dump files."""
    assert is_inside_repo(ROOT / "tools/tmp.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "wmac_rxpcu.json") is False

    # True immext decoding must accept pb in {1,2} and reject pb==0 duplex instructions
    assert decode_true_immext(0x0000430E) == 0x0000C380
    assert decode_true_immext(0x00004337) == 0x0000CDC0
    assert decode_true_immext(0x0E0A6000) == 0xE0A80000
    assert decode_true_immext(0x0E0A7000) == 0xE0AC0000
    assert decode_true_immext(0x0000030E) is None  # pb == 0 duplex rejected
    assert decode_true_immext(0x1000430E) is None

    # Synthetic J2_call decode: call +0x10 from 0x01360000 -> 0x01360010 (op=0x2d, imm22=4)
    call_w = (0x2D << 25) | (4 << 1)
    assert decode_call_target(0x01360000, call_w) == ("call", 0x01360010)
    # Synthetic J2_jump -4 from 0x01360010 -> 0x0136000c (op=0x2c, imm22=-1 = 0x3fffff)
    imm22_neg1 = 0x3FFFFF
    jump_w = (0x2C << 25) | (((imm22_neg1 >> 13) & 0x1FF) << 16) | ((imm22_neg1 & 0x1FFF) << 1)
    assert decode_call_target(0x01360010, jump_w) == ("jump", 0x0136000C)

    assert cluster_vas([0x1000, 0x1100, 0x1301, 0x1400]) == [
        (0x1000, 0x1100, 2),
        (0x1301, 0x1400, 2),
    ]

    # Overlapping PT_LOAD segments (mimics seg2 PBL overlay vs seg16 main runtime)
    elf = _build_synthetic_elf(
        [
            (0x01795000, 5, struct.pack("<I", 0x11111111)),  # phdr 0 (overlay)
            (0x01795000, 5, struct.pack("<2I", 0x0000430E, 0x0000030E)),  # phdr 1 (runtime)
        ]
    )
    segs = parse_elf_loads(elf)
    assert read_elf_u32_seg(elf, segs, 0, 0x01795000) == 0x11111111
    assert read_elf_u32_seg(elf, segs, 1, 0x01795000) == 0x0000430E
    assert scan_runtime_immext(elf, segs, runtime_segs=(1,)) == [(1, 0x01795000, 0x0000C380)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run synthetic unit tests")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Run offline WMAC/RXPCU indirect & RXPCU<->RXDMA bridge verification",
    )
    parser.add_argument("--amss", type=pathlib.Path, default=DEFAULT_AMSS)
    parser.add_argument("--halmac-dir", type=pathlib.Path, default=DEFAULT_HALMAC_DIR)
    parser.add_argument("--cold-init-log", type=pathlib.Path, default=DEFAULT_COLD_INIT_LOG)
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
        report = run_checks(
            amss_path=args.amss,
            halmac_dir=args.halmac_dir,
            cold_init_log=args.cold_init_log,
        )
        r = report["rxpcu"]
        a = report["android"]
        print(
            f"check: PASS ({report['anchors_verified']} anchors, "
            f"wmac_8blk={sum(report['wmac_blocks'].values())}[rxpcu={r['runtime_hits']}/{r['clusters']}c,"
            f"top3={sum(r['top3'].values())}], "
            f"calls={report['call_edges_verified']}, "
            f"cold_wmi={a['cold_init_wmi_total']}/{a['cold_init_wmi_unique']}u[0x4003={a['cmd_0x4003_count']}])"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
