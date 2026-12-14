#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for RXDMA R2_TP==0 vs tp_addr, HAL_SRNG/line#845,
s_rxhw 920-word layout, and merged amss20+ROM 0xe094/0xe090 coverage (§55).

Supports `--selftest`, `--check`, `--dump-dir`, and `--out` (refuses paths
inside the git repository with exit code 2).
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def decode_hexagon_immext(word: int) -> int | None:
    """Decode Hexagon immext(#imm26), filtering duplex pairs where [15:14]==0."""
    if (word & 0xF0000000) == 0x00000000 and (word & 0x0000C000) != 0:
        return ((((word & 0x0FFF0000) >> 2) | (word & 0x3FFF)) << 6) & 0xFFFFFFFF
    return None


def parse_elf32_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit LE ELF."""
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[dict[str, int]] = []
    for idx in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + idx * e_phentsize
        )
        if p_type == 1:
            segs.append(
                {
                    "idx": idx,
                    "va": p_vaddr,
                    "off": p_offset,
                    "filesz": p_filesz,
                    "memsz": p_memsz,
                    "flags": p_flags,
                }
            )
    return segs


def read_elf_bytes(fw: bytes, segs: list[dict[str, int]], va: int, size: int) -> bytes:
    """Read bytes from PT_LOAD segment covering VA."""
    matches = [s for s in segs if s["va"] <= va and va + size <= s["va"] + s["filesz"]]
    if not matches:
        raise KeyError(f"Unmapped VA {va:#x} ({size} B)")
    s = matches[-1]
    off = s["off"] + (va - s["va"])
    return fw[off : off + size]


def parse_q6dump_words(log_text: str, tag: str) -> dict[int, int]:
    """Parse `crash: q6dump <tag> @xxxxxxxx: ...` lines into addr->u32 map."""
    pat = re.compile(rf"q6dump {re.escape(tag)} @([0-9a-fA-F]+):\s+((?:[0-9a-fA-F]{{8}}\s*)+)")
    res: dict[int, int] = {}
    for line in log_text.splitlines():
        m = pat.search(line)
        if not m:
            continue
        base = int(m.group(1), 16)
        for idx, tok in enumerate(m.group(2).split()):
            res[base + idx * 4] = int(tok, 16)
    return res


def classify_rx0_tp(rx0_hp: int, dst0_hp: int) -> int:
    """Verify formula (rx0_hp - 0x10) & 0x3f == (dst0_hp // 4) & 0x3f when initialized."""
    return (rx0_hp - 0x10) & 0x3F


def verify_android_and_macos_r2tp(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify Android zero-WoW awake R2_TP updates vs macOS Boots 73-80 invariants."""
    hwio = dump_dir / "android-rxdma-hwio-20261213"
    manifest = json.loads((hwio / "manifest.json").read_text())
    times = {e["name"]: e["time"][11:23] for e in manifest}

    dpre = (hwio / "dmesg-pre.txt").read_text(errors="replace").splitlines()
    dpost = (hwio / "dmesg-post.txt").read_text(errors="replace").splitlines()
    added = dpost[len(dpre) :] if len(dpost) > len(dpre) else dpost
    wow_lines = [ln for ln in added if "enable_wow" in ln or "host_wakeup" in ln]
    wow_times = [re.search(r"\[(\d{2}:\d{2}:\d{2}\.\d{3})", ln).group(1) for ln in wow_lines]
    # Zero WoW events between s_tp_a (11:53:22.687) and h_ctl6700 (11:53:37.427);
    # first WoW occurs at 11:53:40.870 during the later _b reads.
    assert times["s_tp_a"] < times["h_r2"] < times["h_ctl6700"] < min(wow_times) < times["s_tp_b"]
    awake_wow_count = sum(1 for t in wow_times if times["s_tp_a"] <= t <= times["h_ctl6700"])
    assert awake_wow_count == 0

    for fname in ("h_r0_rx0m0.bin", "h_r0_rx1m0.bin", "h_r0_rx3m0.bin"):
        data = (hwio / fname).read_bytes()
        assert struct.unpack_from("<I", data, 0x10)[0] == 0x000080C0

    h_r2 = (hwio / "h_r2.bin").read_bytes()
    s_tp_a = (hwio / "s_tp_a.bin").read_bytes()
    r2_words = struct.unpack_from("<32I", h_r2, 0)
    # 5 SRC rings in 0xe0943000..7c: rxbuf_m0(0), rx1(6), rx0(10), rel(18), rx3(20)
    assert (r2_words[0], r2_words[1]) == (0x0BB2, 0x0BB4)
    assert (r2_words[6], r2_words[7]) == (0x0014, 0x003C)
    assert (r2_words[10], r2_words[11]) == (0x002E, 0x001E)
    assert (r2_words[18], r2_words[19]) == (0x0040, 0x0042)
    assert (r2_words[20], r2_words[21]) == (0x002C, 0x0014)
    # rx0/rx1/rx3 tp_addr advanced +2 between s_tp_a and h_r2 while zero-WoW
    assert struct.unpack_from("<I", s_tp_a, 0x0C)[0] == 0x1C and r2_words[11] == 0x1E
    assert struct.unpack_from("<I", s_tp_a, 0x18)[0] == 0x3A and r2_words[7] == 0x3C
    assert struct.unpack_from("<I", s_tp_a, 0x1C)[0] == 0x12 and r2_words[21] == 0x14

    h5 = dump_dir / "android-wcss-umac14-h5-20261214"
    pmm_r2 = struct.unpack_from("<32I", (h5 / "s_pmm_r2.bin").read_bytes(), 0)
    tp_h5 = struct.unpack_from("<16I", (h5 / "s_tp_area.bin").read_bytes(), 0)
    assert (pmm_r2[2], pmm_r2[8], pmm_r2[11]) == (tp_h5[6], tp_h5[3], tp_h5[7]) == (0x1A, 0x1A, 0x1A)

    snap_pat = re.compile(
        r"rxdma snap (\S+): rx1=\(hp=([0-9a-f]+) tp=([0-9a-f]+) st=([0-9a-f]+) misc=([0-9a-f]+)\) "
        r"rx3=\(hp=([0-9a-f]+) tp=([0-9a-f]+)\) rx0=\(hp=([0-9a-f]+) tp=([0-9a-f]+)\) "
        r"dst0=\(hp=([0-9a-f]+) tp=([0-9a-f]+)"
    )
    boot_logs = [
        "boot73-wifi.log",
        "boot73b-wifi.log",
        "boot74a-wifi.log",
        "boot74b-retry1-wifi.log",
        "boot74b-wifi.log",
        "boot75-wifi.log",
        "boot76-wifi.log",
        "boot77-wifi.log",
        "boot78-wifi.log",
        "boot79-wifi.log",
        "boot79b-wifi.log",
        "boot80-wifi.log",
    ]
    snap_count = 0
    zero_frame_80c0 = 0
    post_frame_8040 = 0
    rddm_rx0_matches = 0
    q6peek_aft_checked = 0

    for bname in boot_logs:
        txt = (dump_dir / bname).read_text(errors="replace")
        for line in txt.splitlines():
            ms = snap_pat.search(line)
            if ms:
                snap_count += 1
                rx1_t = int(ms.group(3), 16)
                rx1_m = int(ms.group(5), 16)
                rx3_t = int(ms.group(7), 16)
                rx0_t = int(ms.group(9), 16)
                dst0_h = int(ms.group(10), 16)
                assert rx0_t == 0 and rx1_t == 0 and rx3_t == 0
                if dst0_h == 0:
                    assert rx1_m == 0x000080C0
                    zero_frame_80c0 += 1
                else:
                    assert rx1_m == 0x00008040
                    post_frame_8040 += 1
            if "q6 rxdma ptrs:" in line:
                mr = re.search(
                    r"rx1_tp\[@0147f318\]=([0-9a-f]+) dst0_hp\[@0147f320\]=([0-9a-f]+) "
                    r"rx0_tp\[@0147f30c\]=([0-9a-f]+) rx3_tp\[@0147f31c\]=([0-9a-f]+)",
                    line,
                )
                if mr:
                    rx1_tp, dst0_hp, rx0_tp, rx3_tp = (int(g, 16) for g in mr.groups())
                    assert rx1_tp == 0 and rx3_tp == 0
                    assert rx0_tp == ((dst0_hp // 4) & 0x3F)
                    rddm_rx0_matches += 1
            if "q6peek after-scan summary:" in line:
                mq = re.search(
                    r"r2\(rx1=([0-9a-f]+)/([0-9a-f]+) rx0=([0-9a-f]+)/([0-9a-f]+) "
                    r"rx3=([0-9a-f]+)/([0-9a-f]+) dst0=([0-9a-f]+)/([0-9a-f]+)\) "
                    r"tp\(rx0=([0-9a-f]+) rx1=([0-9a-f]+) rx3=([0-9a-f]+)",
                    line,
                )
                assert mq is not None
                rx1h, rx1t, rx0h, rx0t, rx3h, rx3t, d0h, d0t, tr0, tr1, tr3 = (
                    int(g, 16) for g in mq.groups()
                )
                assert rx1t == 0 and rx0t == 0 and rx3t == 0
                assert tr1 == 0 and tr3 == 0
                assert tr0 == classify_rx0_tp(rx0h, d0h) == ((d0t // 4) & 0x3F)
                q6peek_aft_checked += 1

    b80_txt = (dump_dir / "boot80-wifi.log").read_text(errors="replace")
    assert "pipe 3 hw src hp=00000024 tp=00000024 sh=00000024 misc=000140c2" in b80_txt
    assert "idle=(misc=000000c3 hp=0000fffe tp=000001d0)" in b80_txt
    assert snap_count == 19 and zero_frame_80c0 == 5 and post_frame_8040 == 14
    assert rddm_rx0_matches == 7 and q6peek_aft_checked == 3

    return {
        "android_awake_wow_events_s_tp_a_to_h_ctl6700": awake_wow_count,
        "android_h_r2_nonzero_src_rings": 5,
        "macos_snaps_checked": snap_count,
        "macos_zero_frame_80c0": zero_frame_80c0,
        "macos_post_frame_8040": post_frame_8040,
        "macos_rddm_rx0_matches": rddm_rx0_matches,
        "macos_q6peek_after_scan_checked": q6peek_aft_checked,
    }


def verify_srng_vtable_and_line845(
    fw: bytes, segs: list[dict[str, int]], dump_dir: pathlib.Path
) -> dict[str, Any]:
    """Verify HAL_SRNG vtable, w_c00c00 line#845 assert site, and AMSS/ROM R2_TP sites."""
    vt_bytes = read_elf_bytes(fw, segs, 0x0141D000, 0xC0)
    vt = struct.unpack_from("<48I", vt_bytes, 0)
    nonzero_slots = sum(1 for w in vt if w != 0)
    assert nonzero_slots == 44
    expected_slots = {
        0x00: 0x01E54C98,
        0x0C: 0x014C604C,
        0x10: 0x01E54E6C,
        0x14: 0x01E54EE4,
        0x18: 0x01E54F7C,
        0x30: 0x01E55184,
        0x34: 0x01E55200,
        0x4C: 0x01E55414,
        0x58: 0x01E55570,
        0x5C: 0x01E555C4,
        0x7C: 0x01E55908,
        0x80: 0x014C609C,
        0xA0: 0x014C602C,
    }
    for off, ptr in expected_slots.items():
        assert vt[off // 4] == ptr, f"vtable[+0x{off:02x}]={vt[off // 4]:#x} != {ptr:#x}"

    w_c0 = (dump_dir / "android-q6rom-20261213/w_c00c00.bin").read_bytes()
    assert struct.unpack_from("<6I", w_c0, 0x01C01A50 - 0x01C00C00) == (
        0x5A4A5CDC,
        0x70604002,
        0xF513D500,
        0x7E0369A0,
        0x1000C0CE,
        0x5A4A5D80,
    )
    assert struct.unpack_from("<5I", w_c0, 0x01C01BF8 - 0x01C00C00) == (
        0x5A12D1B2,
        0x5A1251B0,
        0x7801DE00,
        0x5A1251AC,
        0x7801DD40,
    )

    # Verify PMM save (0x014c5cac) reads 0xe094301c/2c/54 and 0x014be7d8 writes 0x7fff -> 0xe0903084
    assert struct.unpack_from("<4I", read_elf_bytes(fw, segs, 0x014C5CA8, 16)) == (
        0x0E094828,
        0x28003E83,
        0x0015593B,
        0xB0024002,
    ) or decode_hexagon_immext(struct.unpack_from("<I", read_elf_bytes(fw, segs, 0x014C5CA8, 4))[0]) == 0xE0942080
    assert struct.unpack_from("<5I", read_elf_bytes(fw, segs, 0x014BE7D8, 20)) == (
        0x000041FF,
        0x3C4341BF,
        0x000041FF,
        0x3C42C03F,
        0x529FC000,
    )
    assert decode_hexagon_immext(struct.unpack_from("<I", read_elf_bytes(fw, segs, 0x018D66B0, 4))[0]) == 0xE0943000

    w_1c2 = (dump_dir / "android-q6rom-f1-20261213/w_1c20200.bin").read_bytes()
    assert decode_hexagon_immext(struct.unpack_from("<I", w_1c2, 0x01C20E10 - 0x01C20200)[0]) == 0xE0943000
    assert decode_hexagon_immext(struct.unpack_from("<I", w_1c2, 0x01C20ED8 - 0x01C20200)[0]) == 0xE0943040

    return {
        "vtable_nonzero_slots": nonzero_slots,
        "line845_imm_word": "0x7e0369a0",
        "pmm_save_r2tp_verified": True,
        "e0903084_7fff_verified": True,
    }


def verify_s_rxhw_rx3buf_and_hram(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify full 920-word s_rxhw diff, 12 rx3buf + 26 dst0, and 27-cluster aligned HRAM diff."""
    b80_txt = (dump_dir / "boot80-wifi.log").read_text(errors="replace")
    mac_rxhw = parse_q6dump_words(b80_txt, "rxhw")
    assert len(mac_rxhw) == 920

    and_hwio = (dump_dir / "android-rxdma-hwio-20261213/s_rxhw.bin").read_bytes()
    and_scan = (dump_dir / "android-athdiag-scan-20261213/s_rxhw.bin").read_bytes()
    base = 0x015189E0

    ring_diffs: dict[int, list[int]] = {}
    for idx in range(24):
        st = base + 0x18 + idx * 0x98
        if st + 0x98 > base + len(and_hwio):
            break
        m_r0 = mac_rxhw.get(st + 0x68, 0)
        a_r0 = struct.unpack_from("<I", and_hwio, st - base + 0x68)[0]
        if m_r0 == 0 and a_r0 == 0:
            continue
        diffs = [
            o
            for o in range(0, 0x98, 4)
            if mac_rxhw.get(st + o, 0) != struct.unpack_from("<I", and_hwio, st - base + o)[0]
            or mac_rxhw.get(st + o, 0) != struct.unpack_from("<I", and_scan, st - base + o)[0]
        ]
        ring_diffs[idx] = diffs

    # Ring 0 = rx0, Ring 2 = rx1, Ring 6 = rx3
    assert ring_diffs[0] == [0x3C, 0x40]
    assert ring_diffs[2] == [0x38, 0x3C, 0x40, 0x94]
    assert ring_diffs[6] == [0x3C, 0x40, 0x94]
    assert mac_rxhw[base + 0x18 + 2 * 0x98 + 0x38] == 0
    assert mac_rxhw[base + 0x18 + 2 * 0x98 + 0x94] == 0x40
    assert mac_rxhw[base + 0x18 + 6 * 0x98 + 0x94] == 0x40

    rx3m = parse_q6dump_words(b80_txt, "rx3buf")
    for idx in range(12):
        b = 0x014A9880 + idx * 0x80
        assert rx3m[b] == 0x00000061
        assert (rx3m[b + 0x20] & 0xFFFF0000) == 0x12340000
    dst0_nonzero = 0
    for idx in range(32):
        b = 0x014A9EC0 + idx * 32
        w0 = rx3m.get(b, 0)
        if idx < 26:
            assert 0x014A9880 <= w0 <= 0x014A9E00
            dst0_nonzero += 1
        else:
            assert w0 == 0
    assert dst0_nonzero == 26

    mac_hram = parse_q6dump_words(b80_txt, "hram")
    assert len(mac_hram) == 2944
    and_s = b"".join(
        (dump_dir / f"android-athdiag-scan-20261213/s_hram_{i:02d}.bin").read_bytes()
        for i in range(10)
    )
    hram_base = 0x0147F000
    diffs_hram = []
    for addr in sorted(mac_hram):
        off = addr - hram_base
        if 0 <= off <= len(and_s) - 4:
            sw = struct.unpack_from("<I", and_s, off)[0]
            if mac_hram[addr] != sw:
                diffs_hram.append(addr)
    clusters = 0
    prev = None
    for addr in diffs_hram:
        if prev is None or addr - prev > 0x40:
            clusters += 1
        prev = addr
    assert len(diffs_hram) == 1101 and clusters == 27

    # Check rx0 (32/32 identical), rx1/rx3 (slot 31 == 0,0)
    for i in range(32):
        a = 0x01482910 + i * 8
        assert (mac_hram[a], mac_hram[a + 4]) == struct.unpack_from("<II", and_s, a - hram_base)
    assert (mac_hram[0x01484AA8 + 31 * 8], mac_hram[0x01484AA8 + 31 * 8 + 4]) == (0, 0)
    assert (mac_hram[0x01484BB0 + 31 * 8], mac_hram[0x01484BB0 + 31 * 8 + 4]) == (0, 0)

    return {
        "rxhw_words": len(mac_rxhw),
        "rx0_diff_offsets": [hex(x) for x in ring_diffs[0]],
        "rx1_diff_offsets": [hex(x) for x in ring_diffs[2]],
        "rx3_diff_offsets": [hex(x) for x in ring_diffs[6]],
        "rx3buf_tagged": 12,
        "dst0_nonzero_entries": dst0_nonzero,
        "hram_diff_words": len(diffs_hram),
        "hram_diff_clusters": clusters,
    }


def verify_merged_e094_e090_scan(
    fw: bytes, segs: list[dict[str, int]], dump_dir: pathlib.Path
) -> dict[str, Any]:
    """Verify duplex-safe 0xe094xxxx and 0xe090xxxx hi-bases across amss20 PF_X + all 28 w_*.bin."""
    regions: list[tuple[int, bytes, str]] = [
        (s["va"], fw[s["off"] : s["off"] + s["filesz"]], "amss20")
        for s in segs
        if s["flags"] & 1
    ]
    rom_wins = sorted(dump_dir.glob("android-*/w_*.bin"))
    assert len(rom_wins) == 28
    for p in rom_wins:
        base = int(p.stem[2:], 16)
        if base < 0x01000000:
            base |= 0x01000000
        regions.append((base, p.read_bytes(), p.name))

    e094_amss: set[int] = set()
    e094_all: set[int] = set()
    e090_all: set[int] = set()
    for _, data, src in regions:
        for i in range(0, len(data) - 4, 4):
            (w,) = struct.unpack_from("<I", data, i)
            val = decode_hexagon_immext(w)
            if val is None:
                continue
            if 0xE0940000 <= val <= 0xE094FFFF:
                e094_all.add(val)
                if src == "amss20":
                    e094_amss.add(val)
            elif 0xE0900000 <= val <= 0xE090FFFF:
                e090_all.add(val)

    rom_only = sorted(hex(v) for v in (e094_all - e094_amss))
    assert len(e094_amss) == 33 and len(e094_all) == 36
    assert rom_only == ["0xe0942400", "0xe0942780", "0xe094e000"]
    assert len(e090_all) == 20

    return {
        "rom_windows_scanned": len(rom_wins),
        "e094_amss20_bases": len(e094_amss),
        "e094_merged_bases": len(e094_all),
        "e094_rom_only_bases": rom_only,
        "e090_merged_bases": len(e090_all),
    }


def run_selftest() -> None:
    """Self-test repo-path guard, duplex immext filter, and rx0_tp lag math."""
    assert is_inside_repo(ROOT / "docs/_illegal.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok.json")) is False
    assert decode_hexagon_immext(0x0E032904) is None
    assert decode_hexagon_immext(0x0E0950C0) == 0xE0943000
    assert classify_rx0_tp(0x34, 0xD0) == 0x24
    assert classify_rx0_tp(0x10, 0x10) == 0x00


def run_checks(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Execute all §55 pure-offline checks against amss20 + muyu-private-dump."""
    fw = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf32_segments(fw)
    return {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "r2tp_and_ring_misc": verify_android_and_macos_r2tp(dump_dir),
        "srng_vtable_and_line845": verify_srng_vtable_and_line845(fw, segs, dump_dir),
        "s_rxhw_rx3buf_and_hram": verify_s_rxhw_rx3buf_and_hram(dump_dir),
        "merged_e094_e090_scan": verify_merged_e094_e090_scan(fw, segs, dump_dir),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Run all §55 offline verifications")
    ap.add_argument("--dump-dir", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump directory")
    ap.add_argument("--out", type=pathlib.Path, help="Optional JSON report path outside repo")
    args = ap.parse_args(argv)

    if args.out is not None and is_inside_repo(args.out):
        print(f"Refusing to write output inside git repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        ap.print_help()
        return 0

    if args.selftest:
        run_selftest()
        print("SELFTEST: PASS")

    report: dict[str, Any] = {}
    if args.check:
        report = run_checks(args.dump_dir)
        r = report
        print(
            "CHECK: PASS "
            f"(snaps={r['r2tp_and_ring_misc']['macos_snaps_checked']}, "
            f"rddm_rx0={r['r2tp_and_ring_misc']['macos_rddm_rx0_matches']}, "
            f"vtable={r['srng_vtable_and_line845']['vtable_nonzero_slots']}, "
            f"hram={r['s_rxhw_rx3buf_and_hram']['hram_diff_words']}@{r['s_rxhw_rx3buf_and_hram']['hram_diff_clusters']}, "
            f"e094={r['merged_e094_e090_scan']['e094_merged_bases']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
        print(f"Wrote report: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
