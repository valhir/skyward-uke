#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verifier for Candidate H5: zero-reboot Android read-only capture of
UMAC_REG (0xe014xxxx), WCSS_REG (0xe0b4/b5/b6/ba), DMAC_REG (0xe094b/900),
s_pmm_r2 (@0x01564ec0), live rx0/1/3 R0 +0x30..+0x4c, and PHYA0_REG (0x01a6b600)
power-domain correction.

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
PRIVATE_DUMP = ROOT.parent / "muyu-private-dump"
AMSS20_BIN = PRIVATE_DUMP / "os4040/firmware/kiwi/amss20.bin"
KPROBE_MMIO = PRIVATE_DUMP / "android-baseline-20261213/kprobe_mmio_init.txt"
H5_DIR = PRIVATE_DUMP / "android-wcss-umac14-h5-20261214"
OBJDUMP_BIN = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")
EXPECTED_PROBE_SHA = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def load_elf_segments(fw: bytes) -> list[tuple[int, int, int, int]]:
    """Return non-empty PT_LOAD (va_start, va_end, file_off, p_flags) tuples."""
    e_phoff = struct.unpack_from("<I", fw, 28)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[tuple[int, int, int, int]] = []
    for i in range(e_phnum):
        pt, p_off, p_va, _pa, p_filesz, _msz, p_fl, _al = struct.unpack_from(
            "<8I", fw, e_phoff + i * e_phentsize
        )
        if pt == 1 and p_filesz > 0:
            segs.append((p_va, p_va + p_filesz, p_off, p_fl))
    return segs


def read_va(fw: bytes, segs: list[tuple[int, int, int, int]], va: int, size: int) -> bytes:
    """Read byte slice from ELF VA."""
    for s, e, off, _fl in segs:
        if s <= va and va + size <= e:
            return fw[off + (va - s) : off + (va - s) + size]
    raise KeyError(f"VA 0x{va:08x}+{size} not mapped in ELF")


def wrap_hexagon_elf(buf: bytes, va: int) -> bytes:
    """Wrap raw Hexagon bytes into an ELF32 for llvm-objdump."""
    ehdr_sz, phdr_sz, shdr_sz = 52, 32, 40
    code_off = 0x100
    shstr = b"\x00.text\x00.shstrtab\x00"
    shstr_off = code_off + len(buf)
    shoff = (shstr_off + len(shstr) + 3) & ~3
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
        2, 0xA4, 1, va, ehdr_sz, shoff, 0x73, ehdr_sz, phdr_sz, 1, shdr_sz, 3, 2,
    )
    phdr = struct.pack("<8I", 1, code_off, va, va, len(buf), len(buf), 5, 0x1000)
    sh0 = struct.pack("<10I", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<10I", 1, 1, 6, va, code_off, len(buf), 0, 0, 4, 0)
    sh2 = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    pad = b"\x00" * (shoff - (shstr_off + len(shstr)))
    return ehdr + phdr + b"\x00" * (code_off - ehdr_sz - phdr_sz) + buf + shstr + pad + sh0 + sh1 + sh2


def disasm_hexagon(buf: bytes, va: int) -> str:
    """Disassemble a Hexagon snippet with llvm-objdump."""
    elf = wrap_hexagon_elf(buf, va)
    with tempfile.NamedTemporaryFile(suffix=".elf") as f:
        f.write(elf)
        f.flush()
        return subprocess.check_output([str(OBJDUMP_BIN), "-d", f.name], text=True)


def scan_immext_domain(fw: bytes, segs: list[tuple[int, int, int, int]], lo: int, hi: int) -> list[int]:
    """Scan all PF_X segments for Hexagon immext instructions in [lo, hi)."""
    hits: list[int] = []
    for sva, eva, soff, fl in segs:
        if not (fl & 1):
            continue
        chunk = fw[soff : soff + (eva - sva)]
        for i in range(0, len(chunk), 4):
            w = struct.unpack_from("<I", chunk, i)[0]
            if (w & 0xF0000000) == 0:
                hi26 = ((w & 0x0FFF0000) >> 2) | (w & 0x3FFF)
                val = (hi26 << 6) & 0xFFFFFFFF
                if lo <= val < hi:
                    hits.append(sva + i)
    return hits


def verify_reg_descriptors(fw: bytes, segs: list[tuple[int, int, int, int]]) -> dict[str, Any]:
    """Verify _REG descriptors (WCSS/UMAC/DMAC always-on vs PHYA0 separate power domain)."""
    expected = {
        "WCSS_REG": (0x01531674, 0x01A6A458, 68, 0x5, 0x3),
        "UMAC_REG": (0x015317E4, 0x01A6AEF8, 14, 0x5, 0x3),
        "DMAC_REG": (0x01531954, 0x01A6B128, 13, 0x5, 0x3),
        "PHYA0_REG": (0x01531B7C, 0x01A6B600, 15, 0x19, 0x0),
    }
    summary: dict[str, Any] = {}
    for name, (dva, tbl, cnt, exp_w11, exp_w12) in expected.items():
        raw_name = read_va(fw, segs, dva, 16).split(b"\x00", 1)[0].decode("ascii")
        assert raw_name == name, f"{dva:#x} -> {raw_name!r}"
        ws = struct.unpack("<16I", read_va(fw, segs, dva, 64))
        assert (ws[8], ws[9], ws[11], ws[12]) == (tbl, cnt, exp_w11, exp_w12), (name, ws[8:13])
        summary[name] = {
            "tbl": hex(ws[8]),
            "cnt": ws[9],
            "pwr_w11": hex(ws[11]),
            "pwr_w12": hex(ws[12]),
            "cb": hex(ws[13]),
        }

    # Verify zero PF_X immext hits in PHYA0 0xe037fxxx / 0xe0440xxx and only 1+1 in 0xe0348/3c0
    assert len(scan_immext_domain(fw, segs, 0xE037F000, 0xE0380000)) == 0
    assert len(scan_immext_domain(fw, segs, 0xE0440000, 0xE0441000)) == 0
    assert scan_immext_domain(fw, segs, 0xE0348000, 0xE034A000) == [0x014C0E3C]
    assert scan_immext_domain(fw, segs, 0xE03C0000, 0xE03C1000) == [0x01A25B14]

    # Disassemble key callers for H5 captured domains
    d_900 = disasm_hexagon(read_va(fw, segs, 0x018D2EF0, 0xA0), 0x018D2EF0)
    assert "0xe0900000" in d_900 and "setbit(r4,#0x2)" in d_900
    d_u14 = disasm_hexagon(read_va(fw, segs, 0x01819FC0, 0x74), 0x01819FC0)
    assert "immext(#0xe0140000)" in d_u14 and "-0x1febfff8" in d_u14 and "memw(r6+#0x0) = #0x3" in d_u14
    assert "setbit(#0x0)" in d_u14
    d_pmm = disasm_hexagon(read_va(fw, segs, 0x014C5CA4, 0x7C), 0x014C5CA4)
    assert "##0x1564ec0" in d_pmm and "r3+#0xf5c" in d_pmm and "r3+#0xf98" in d_pmm
    return summary


def verify_h5_capture() -> dict[str, Any]:
    """Verify H5 capture safety manifest, SHA256SUMS, values, and 0 host writes in kprobe_mmio_init."""
    manifest = json.loads((H5_DIR / "manifest.json").read_text())
    assert len(manifest) == 20, f"Expected 20 reads, got {len(manifest)}"
    total_bytes = sum(e["len"] for e in manifest)
    assert total_bytes == 1740, f"Unexpected byte total: {total_bytes}"

    for e in manifest:
        assert e["rc"] == 0 and e["got_len"] == e["len"], e
        assert e["hard_alerts"] == [] and e["soft_alerts"] == [], e
        assert e["wifi_ok"] is True, e
        data = (H5_DIR / f"{e['name']}.bin").read_bytes()
        assert len(data) == e["len"]
        assert hashlib.sha256(data).hexdigest() == e["sha256"]

    assert manifest[0]["sha256"] == EXPECTED_PROBE_SHA
    assert manifest[-1]["sha256"] == EXPECTED_PROBE_SHA
    assert struct.unpack("<I", (H5_DIR / "h_probe.bin").read_bytes())[0] == 0x09249249
    assert struct.unpack("<I", (H5_DIR / "h_probe_end.bin").read_bytes())[0] == 0x09249249

    sha_lines = [l.strip() for l in (H5_DIR / "SHA256SUMS").read_text().splitlines() if l.strip()]
    assert len(sha_lines) == 20
    for ln in sha_lines:
        h, fname = ln.split()
        assert hashlib.sha256((H5_DIR / fname).read_bytes()).hexdigest() == h

    props_pre = (H5_DIR / "props-pre.txt").read_text()
    props_post = (H5_DIR / "props-post.txt").read_text()
    esp_pre = re.search(r"macos_esp=([0-9a-f]{64})", props_pre).group(1)
    esp_post = re.search(r"macos_esp=([0-9a-f]{64})", props_post).group(1)
    assert esp_pre == esp_post, "macos_esp mismatch!"
    assert "slot=_a" in props_post and "boot_completed=1" in props_post

    # Decode observed H5 values
    u14_0 = struct.unpack("<16I", (H5_DIR / "u14_0000.bin").read_bytes())
    u14_2 = struct.unpack("<32I", (H5_DIR / "u14_0200.bin").read_bytes())
    u14_6 = struct.unpack("<32I", (H5_DIR / "u14_0600.bin").read_bytes())
    u14_4 = struct.unpack("<25I", (H5_DIR / "u14_4020.bin").read_bytes())
    assert u14_0[1] == u14_2[1] == u14_6[1] == 0xBC66D227
    assert u14_0[2] == 0x3 and (u14_2[0x40 // 4] & 1) == 1
    assert u14_4[0] == 0x0140083F

    b5_2 = struct.unpack("<32I", (H5_DIR / "wcss_b5_0200.bin").read_bytes())
    assert b5_2[0x30 // 4] == 0x00100000  # 0xe0b50230 wake bit8 == 0 during active Wi-Fi

    d900 = struct.unpack("<32I", (H5_DIR / "dmac_900000.bin").read_bytes())
    assert d900[0x1C // 4] == 0x22000001
    assert d900[0x30 // 4] == 0x22000004
    assert d900[0x44 // 4] == 0x22000002
    assert d900[0x58 // 4] == 0x1A000004

    tp = struct.unpack("<16I", (H5_DIR / "s_tp_area.bin").read_bytes())
    pmm = struct.unpack("<32I", (H5_DIR / "s_pmm_r2.bin").read_bytes())
    # s_tp_area: rx0_tp(0x0c), rx1_tp(0x18), rx3_tp(0x1c) vs MAC1 0x14/0x24/0x28
    assert tp[3] == tp[6] == tp[7] == 0x1A
    assert tp[5] == tp[9] == tp[10] == 0x3C
    assert pmm[1] - pmm[2] == 0x18 and pmm[2] == 0x1A  # rx1.m0 hp/tp in s_pmm_r2
    assert pmm[7] - pmm[8] == 0x10 and pmm[8] == 0x1A  # rx0.m0 hp/tp in s_pmm_r2
    assert pmm[10] - pmm[11] == 0x18 and pmm[11] == 0x1A  # rx3.m0 hp/tp in s_pmm_r2
    assert (pmm[13], pmm[14]) == (0x14, 0x3C) and (pmm[19], pmm[20]) == (0x0C, 0x3C)

    rx0_30 = struct.unpack("<8I", (H5_DIR / "h_r0_rx0_30.bin").read_bytes())
    rx1_30 = struct.unpack("<8I", (H5_DIR / "h_r0_rx1_30.bin").read_bytes())
    rx3_30 = struct.unpack("<8I", (H5_DIR / "h_r0_rx3_30.bin").read_bytes())
    assert rx0_30 == (0x40000, 4, 0x40000, 0, 1, 0, 0, 0)
    assert rx1_30 == (0x40000, 8, 0x40000, 0, 1, 0, 0, 0)
    assert rx3_30 == (0x40000, 8, 0x40000, 0, 3, 0, 0, 0)

    # Confirm 0 host writes to H5 domains in kprobe_mmio_init.txt
    host_hits = 0
    for ln in KPROBE_MMIO.read_text().splitlines():
        m = re.search(r"reg=(0x[0-9a-fA-F]+)", ln)
        if m:
            r = int(m.group(1), 16)
            if (
                0x140000 <= r < 0x145000
                or 0x900000 <= r < 0x901000
                or 0x94B000 <= r < 0x94C000
                or 0xB40000 <= r < 0xBB0000
            ):
                host_hits += 1
    assert host_hits == 0, f"Unexpected host writes to H5 Q6 domains: {host_hits}"

    return {
        "reads": len(manifest),
        "bytes": total_bytes,
        "esp_sha256_prefix": esp_pre[:12],
        "host_mmio_writes": host_hits,
        "s_tp_area_m0": [hex(tp[3]), hex(tp[6]), hex(tp[7]), hex(tp[8])],
        "s_pmm_r2_rx1_rx0_rx3": [[hex(pmm[1]), hex(pmm[2])], [hex(pmm[7]), hex(pmm[8])], [hex(pmm[10]), hex(pmm[11])]],
    }


def run_selftest() -> None:
    # Verify inside-repo path guard & immext decoder
    assert is_inside_repo(ROOT / "tools/_refuse.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/h5_ok.json")) is False

    # Known word: 0x0e0950c1 -> immext(#0xe0943040)
    w = 0x0E0950C1
    assert (((((w & 0x0FFF0000) >> 2) | (w & 0x3FFF)) << 6) & 0xFFFFFFFF) == 0xE0943040


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Run H5 offline + device-capture verification")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--out", type=pathlib.Path, help="Optional JSON report path (outside repo only)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.check and not args.selftest:
        args.check = True

    if args.selftest:
        run_selftest()
        print("SELFTEST PASS")

    summary: dict[str, Any] = {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    }
    if args.check:
        fw = AMSS20_BIN.read_bytes()
        segs = load_elf_segments(fw)
        summary["descriptors"] = verify_reg_descriptors(fw, segs)
        summary["h5_capture"] = verify_h5_capture()
        print(
            "CHECK PASS:",
            f"reads={summary['h5_capture']['reads']}/20",
            f"bytes={summary['h5_capture']['bytes']}",
            f"host_writes={summary['h5_capture']['host_mmio_writes']}",
            f"s_tp_m0={summary['h5_capture']['s_tp_area_m0']}",
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
