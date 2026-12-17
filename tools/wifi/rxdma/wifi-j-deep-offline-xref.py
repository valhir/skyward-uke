#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Candidate J (WCN7850 kiwi_v2):
- Pillar 1 (HRAM clusters #08/#25/#27/#28):
  - #08 (0x0147fd80..0x0147fef4): identical function pointers in Android & Boot 76
    (0x0198a648 WMI_PEER_SET_PARAM 0x7006, 0x0198a830 WMI_PEER_CREATE 0x7001,
    0x018c21c8 HTC service ID 0x0100/0x0107 check), 2040 B max payload (0x7f8),
    and 6-slot HTC endpoint table (stride 0x2c) where Boot 75/76 populate 1 active
    slot (0x02000504, matching PianoWifi's 2 HTC connects WMI+HTT) vs Android 6 slots.
  - #25 (0x0147f500..0f) & #28 (0x0147f588..9c): 0x0147f50c=0x07f80102 HTC cfg,
    0x0147f508 (0x01000401 vs 0x01070401), 0x0147f58c (0x500 vs 0x600).
  - #27 (0x0147f000): 0 (b75/b76) vs 0x01439148 (hram_post); single PF_X immext
    in amss20.bin is 0x01857878 (athdiag HRAM region table).
- Pillar 2 (amss20.bin 0xe090xxxx & 0xe095xxxx complete classification):
  - Scans all PT_LOAD PF_X segments: 20 unique 64 B bases / 89 hits for 0xe090xxxx
    (UMAC_CMN + clock/vote + telemetry) and 14 unique 64 B bases / 34 hits for
    0xe095xxxx (unconditional boot-init + debug telemetry).
  - Verifies parallel UMAC_CMN vs WBM/REO helper 0x014c6b24/30 (0xe09000c0 /
    0xe0a300c0), clock manager 0x014be69c/a4 (0xe0903000 + 0x014052a0), dump
    0x014c9380..45c, and init sites 0x018d8be4 / 0x018d815c / 0x018d81f4 /
    0x018d3154 / 0x018d31f0 / 0x018d32ac.
- Pillar 3 (QMI 0x0055 pcss recovery, 0x002f INI, 0x0057 PHY_CAP):
  - cnss2.ko has wlfw_subsys_restart_level_req_msg_v01_ei & mov w3, #0x55
    (0x52800aa3); amss20.bin QMI table 0x01a39880..980 lists 0x0020/22/23/2f/
    30/34/55/57 and contains pcss_ssr.bin.
- Pillar 4 (CE4_SRC & REO2SW5..8 exoneration cross-check):
  - WifiHw.h kCePipes[4].entries=256 vs kCeHostPipes[4].srcEntries=32 while
    boot76-wifi.log sent only 16 HTT H2T messages (< 32, zero wrap); PianoWifi
    connects only 2 HTC services (kSvcWmiControl & kSvcHttData) matching #08.

Usage:
    python3 tools/wifi/rxdma/wifi-j-deep-offline-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-j-deep-offline-xref.py --check [--out <outside-repo>]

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

EXPECTED_IMM_SITES: tuple[tuple[int, int, str], ...] = (
    (0x0198A660, 0x785840C2, "#08 fn 0x0198a648 WMI_PEER_SET_PARAM (#0x7006)"),
    (0x0198A844, 0x78584022, "#08 fn 0x0198a830 WMI_PEER_CREATE (#0x7001)"),
    (0x018C21C8, 0x9160C102, "#08 fn 0x018c21c8 reads memuh(r0+#0x10)"),
    (0x014C6B24, 0x0E094003, "immext(#0xe09000c0) paired with UMAC 0xe0a300c0"),
    (0x014C6B30, 0x0E0A4C03, "immext(#0xe0a300c0) WBM/REO sibling"),
    (0x014BE69C, 0x0E0940C0, "immext(#0xe0903000) UMAC clock manager"),
    (0x014BE6A4, 0x0014414A, "immext(#0x01405280) UMAC clock vote ptr"),
    (0x01857878, 0x00145FC0, "immext(#0x0147f000) athdiag HRAM region table"),
    (0x014C9380, 0x0E0940C0, "immext(#0xe0903000) telemetry dump"),
    (0x014C945C, 0x0E095502, "immext(#0xe0954080) telemetry dump"),
    (0x018D8BE4, 0x00144158, "seg10@0x0142222c target 0x018d8be4"),
    (0x018D815C, 0x0E095700, "immext(#0xe095c000) UMAC table init"),
    (0x018D81F4, 0x0E095694, "immext(#0xe095a500) UMAC table init"),
    (0x018D3154, 0x0E095654, "immext(#0xe0959500) UMAC boot init"),
    (0x018D31F0, 0x0E095540, "immext(#0xe0955000) UMAC boot init"),
    (0x018D32AC, 0x0E095480, "immext(#0xe0952000) UMAC boot init"),
)

SLOT_DDR_BASES = (
    0x042A6A08,
    0x042A6B88,
    0x042A6D08,
    0x042A6E88,
    0x042A7008,
    0x042A7188,
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    resolved = path.expanduser().resolve()
    root_resolved = repo_root.resolve()
    return resolved == root_resolved or root_resolved in resolved.parents


def decode_hexagon_immext(word: int) -> int | None:
    """Decode Hexagon constant-extender immext value if word bits[31:28] == 0."""
    if (word >> 28) != 0:
        return None
    imm26 = (((word >> 16) & 0xFFF) << 14) | (word & 0x3FFF)
    return imm26 << 6


def parse_elf32_phdrs(fw_bytes: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers."""
    e_phoff = struct.unpack_from("<I", fw_bytes, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw_bytes, 42)
    return [
        struct.unpack_from("<8I", fw_bytes, e_phoff + i * e_phentsize)
        for i in range(e_phnum)
    ]


def read_elf32_va(
    fw_bytes: bytes, phdrs: list[tuple[int, int, int, int, int, int, int, int]], va: int, count: int
) -> tuple[int, ...]:
    """Read `count` u32 words at virtual address `va` from PT_LOAD file segments."""
    need = count * 4
    for p_type, p_off, p_vaddr, _pp, p_filesz, _ms, _fl, _al in phdrs:
        if p_type == 1 and p_vaddr <= va and va + need <= p_vaddr + p_filesz:
            return struct.unpack_from(f"<{count}I", fw_bytes, p_off + (va - p_vaddr))
    raise KeyError(f"VA 0x{va:08x} not in PT_LOAD")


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


def parse_slot_08_array(words_fn) -> list[dict[str, str]]:
    """Decode the 6-slot stride-0x2c array at 0x0147fdf4..0x0147fef4."""
    slots = []
    for idx in range(6):
        base_va = 0x0147FDF4 + idx * 0x2C
        slots.append(
            {
                "slot": idx,
                "va": f"0x{base_va:08x}",
                "ddr0": f"0x{words_fn(base_va):08x}",
                "w04": f"0x{words_fn(base_va + 0x04):08x}",
                "ddr1": f"0x{words_fn(base_va + 0x10):08x}",
                "w18": f"0x{words_fn(base_va + 0x18):08x}",
                "tag": f"0x{words_fn(base_va + 0x20):08x}",
            }
        )
    return slots


def scan_immext_ranges(
    fw_bytes: bytes, phdrs: list[tuple[int, int, int, int, int, int, int, int]]
) -> dict[str, Any]:
    """Scan all PF_X segments for Hexagon immext targeting 0xe090xxxx, 0xe095xxxx, 0x0147fxxx."""
    hits_90: dict[int, list[int]] = {}
    hits_95: dict[int, list[int]] = {}
    hits_hram: list[tuple[int, int]] = []
    for p_type, p_off, p_vaddr, _pp, p_filesz, _ms, p_flags, _al in phdrs:
        if p_type != 1 or not (p_flags & 1):
            continue
        words = struct.unpack_from(f"<{p_filesz // 4}I", fw_bytes, p_off)
        for idx, w in enumerate(words):
            imm = decode_hexagon_immext(w)
            if imm is None:
                continue
            pc = p_vaddr + idx * 4
            if 0xE0900000 <= imm < 0xE0910000:
                hits_90.setdefault(imm, []).append(pc)
            elif 0xE0950000 <= imm < 0xE0960000:
                hits_95.setdefault(imm, []).append(pc)
            elif 0x0147F000 <= imm < 0x01480000:
                hits_hram.append((pc, imm))
    return {
        "u90_bases": len(hits_90),
        "u90_total_hits": sum(len(v) for v in hits_90.values()),
        "u95_bases": len(hits_95),
        "u95_total_hits": sum(len(v) for v in hits_95.values()),
        "hram_immext": [(f"0x{pc:08x}", f"0x{imm:08x}") for pc, imm in hits_hram],
    }


def run_checks() -> dict[str, Any]:
    """Run all 4 Candidate J offline audit pillars."""
    wifi_dir = ROOT / "drivers/soc/wifi/PianoWifi"
    wifi_hw = (wifi_dir / "WifiHw.h").read_text()
    wifi_link = (wifi_dir / "WifiLink.h").read_text()

    # Load firmware & cnss2 & logs
    fw_bytes = (DUMP_ROOT / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    phdrs = parse_elf32_phdrs(fw_bytes)
    ko_bytes = (DUMP_ROOT / "os4040/modules/wifi-ref/cnss2.ko").read_bytes()

    b75 = parse_hram_q6dump((DUMP_ROOT / "boot75-wifi.log").read_text(errors="replace"))
    b76_txt = (DUMP_ROOT / "boot76-wifi.log").read_text(errors="replace")
    b76 = parse_hram_q6dump(b76_txt)
    parts = sorted((DUMP_ROOT / "android-athdiag-20261213").glob("hram_post_*.bin"))
    assert len(parts) > 0
    and_raw = b"".join(p.read_bytes() for p in parts)
    and_words = struct.unpack(f"<{len(and_raw) // 4}I", and_raw)
    assert len(and_words) == 15360

    def get_and(va: int) -> int:
        return and_words[(va - 0x0147F000) // 4]

    # Pillar 1: HRAM clusters #08, #25, #27, #28
    for fn_va, exp_fn in ((0x0147FD9C, 0x0198A648), (0x0147FDA0, 0x0198A830), (0x0147FDBC, 0x018C21C8)):
        assert get_and(fn_va) == exp_fn and b76[fn_va] == exp_fn, f"0x{fn_va:08x} mismatch"
    assert get_and(0x0147FDC0) == 0x00010107 and b75[0x0147FDC0] == 0x00000107 and b76[0x0147FDC0] == 0x00000107
    assert get_and(0x0147FDC4) == 0x000007F8 and b76[0x0147FDC4] == 0x000007F8

    slots_and = parse_slot_08_array(get_and)
    slots_b76 = parse_slot_08_array(lambda va: b76.get(va, 0))
    for i, ddr_base in enumerate(SLOT_DDR_BASES):
        assert int(slots_and[i]["ddr0"], 16) == ddr_base
        assert int(slots_b76[i]["ddr0"], 16) == ddr_base
        assert int(slots_and[i]["tag"], 16) == (0x00090001 + i * 0x00010000)
        if i == 0:
            assert int(slots_b76[i]["w04"], 16) == 0x02000504
            assert int(slots_and[i]["w04"], 16) == 0x02000134
        else:
            assert int(slots_b76[i]["w04"], 16) == 0 and int(slots_b76[i]["tag"], 16) == 0

    # #25, #28, #27
    assert get_and(0x0147F50C) == 0x07F80102 and b76[0x0147F50C] == 0x07F80102
    assert get_and(0x0147F508) == 0x01070401 and b75[0x0147F508] == 0x01000401 and b76[0x0147F508] == 0x01000401
    assert get_and(0x0147F58C) == 0x00000600 and b75[0x0147F58C] == 0x00000500 and b76[0x0147F58C] == 0x00000500
    assert get_and(0x0147F000) == 0x01439148 and b75.get(0x0147F000, 0) == 0 and b76.get(0x0147F000, 0) == 0

    # Pillar 2: 0xe090xxxx, 0xe095xxxx & anchor words in amss20.bin
    imm_scan = scan_immext_ranges(fw_bytes, phdrs)
    assert imm_scan["u90_bases"] == 20 and imm_scan["u90_total_hits"] == 89
    assert imm_scan["u95_bases"] == 14 and imm_scan["u95_total_hits"] == 34
    assert imm_scan["hram_immext"] == [("0x01857878", "0x0147f000")]

    anchor_results = []
    for va, exp_word, desc in EXPECTED_IMM_SITES:
        got, = read_elf32_va(fw_bytes, phdrs, va, 1)
        assert got == exp_word, f"amss20 @0x{va:08x}: 0x{got:08x} != 0x{exp_word:08x}"
        anchor_results.append({"va": f"0x{va:08x}", "word": f"0x{got:08x}", "desc": desc})

    # Pillar 3: QMI 0x0055 pcss recovery & QMI WLFW table
    assert b"wlfw_subsys_restart_level_req_msg_v01_ei" in ko_bytes
    assert struct.pack("<I", 0x52800AA3) in ko_bytes  # mov w3, #0x55
    assert b"pcss_ssr.bin" in fw_bytes
    qmi_tbl_raw = b"".join(struct.pack("<I", w) for w in read_elf32_va(fw_bytes, phdrs, 0x01A39880, 0x40))
    u16_tbl = struct.unpack(f"<{len(qmi_tbl_raw) // 2}H", qmi_tbl_raw)
    qmi_ids = {}
    for msg in (0x0020, 0x0022, 0x0023, 0x002F, 0x0030, 0x0034, 0x0055, 0x0057):
        offs = [f"0x{0x01A39880 + i * 2:08x}" for i, val in enumerate(u16_tbl) if val == msg]
        assert offs, f"QMI msg 0x{msg:04x} missing from 0x01a39880..980"
        qmi_ids[f"0x{msg:04x}"] = offs

    # Pillar 4: CE4_SRC & HTC connects cross-check
    assert "{4, kCeDirOut, 256, 256," in wifi_hw and "{4, 32, 0, 0}," in wifi_hw
    assert "16 message(s) out" in b76_txt
    htc_connects = re.findall(r"htcBuildConnect\([^)]+uint16_t\(([^)]+)\)", wifi_link)
    assert htc_connects == ["kSvcWmiControl", "kSvcHttData"], htc_connects

    return {
        "hram_clusters": {
            "c08_slots_android_active": 6,
            "c08_slots_boot76_active": 1,
            "c25_f508": {"boot75_76": "0x01000401", "android": "0x01070401"},
            "c28_f58c": {"boot75_76": "0x00000500", "android": "0x00000600"},
            "c27_f000": {"boot75_76": "0x00000000", "android": "0x01439148"},
            "slots_b76": slots_b76,
            "slots_android": slots_and,
        },
        "amss20_imm_scan": imm_scan,
        "amss20_anchors": anchor_results,
        "qmi_verification": {
            "cnss2_req55_mov_w3_0x55": True,
            "amss20_pcss_ssr_str": True,
            "amss20_qmi_table_ids": qmi_ids,
        },
        "ce4_and_htc": {
            "ce4_qmi_entries": 256,
            "ce4_bar0_src_entries": 32,
            "boot76_htt_msgs_out": 16,
            "piano_htc_connects": htc_connects,
        },
    }


def run_selftest() -> None:
    """Run synthetic unit tests without external dumps."""
    assert is_inside_repo(ROOT / "tools/deny_j.json") is True
    assert is_inside_repo(pathlib.Path(tempfile.gettempdir()) / "j_out.json") is False

    assert decode_hexagon_immext(0x0E0940C0) == 0xE0903000
    assert decode_hexagon_immext(0x0E095700) == 0xE095C000
    assert decode_hexagon_immext(0x9160C102) is None

    # Synthetic slot table
    fake = {}
    for i, b in enumerate(SLOT_DDR_BASES):
        base = 0x0147FDF4 + i * 0x2C
        fake[base] = b
        fake[base + 0x04] = 0x02000504 if i == 0 else 0
        fake[base + 0x20] = 0x00090001 + i * 0x00010000
    slots = parse_slot_08_array(lambda va: fake.get(va, 0))
    assert slots[0]["ddr0"] == "0x042a6a08" and slots[5]["tag"] == "0x000e0001"


def main() -> int:
    ap = argparse.ArgumentParser(description="Candidate J pure offline deep verifier.")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit tests.")
    ap.add_argument("--check", action="store_true", help="Verify all 4 Candidate J offline pillars.")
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
            f"c08_slots={rep['hram_clusters']['c08_slots_boot76_active']}/{rep['hram_clusters']['c08_slots_android_active']}, "
            f"u90={rep['amss20_imm_scan']['u90_bases']}/{rep['amss20_imm_scan']['u90_total_hits']}, "
            f"u95={rep['amss20_imm_scan']['u95_bases']}/{rep['amss20_imm_scan']['u95_total_hits']}, "
            f"anchors={len(rep['amss20_anchors'])}, "
            f"qmi_ids={len(rep['qmi_verification']['amss20_qmi_table_ids'])}, "
            f"ce4_out={rep['ce4_and_htc']['boot76_htt_msgs_out']}/{rep['ce4_and_htc']['ce4_bar0_src_entries']})"
        )
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(rep, indent=2) + "\n")
            print(f"wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
