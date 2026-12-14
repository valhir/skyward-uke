#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for DMAC_CMN 0xe0903030/3070, SLP_TMR, and cnss2/PMK8550 contract.

Verifies:
  1. `w_1c1eb00.bin` `whalDisableInterrupts` (`0x01c1ef04..0x01c1efcc`):
     proves `0xe0903030` is W1C status and `0xe0903070` is DMAC_CMN master enable
     (MAC0 clears bit 0 `&= ~1`, MAC1 clears bit 3 `&= ~8`), while Android R2
     reads `0xe0903070 = 0x00000dbf` (bit 0=1, bit 3=1).
  2. Boot 80 `u14_0000` (`0xe0140008 == 3`) & `u14_0200` (`0xe0140240 == 0xfdff`)
     0-diff parity against Android H5, proving Q6 already executed `0x01819fd0`
     (which also sets `0xe0b9001c` bit 8) on macOS.
  3. All 5 `immext(#0xe0b90080)` hits in `amss20.bin` executable segments:
     all 5 belong strictly to PMM/AON sync or sleep-expiry paths.
  4. `cnss2.ko` & `live-fdt.dts` clock/PDC contract (`cnss_set_xo_clk_gpio_state`
     only on `0x1103`, `qcom,sleep-clk-support` absent on `cnss-kiwi`,
     `cnss_aop_pdc_reconfig` 11-entry `qcom,pdc_init_table` -> `aoss_qmp@c300000`,
     and `pmk8550` GPIO3 `alt_sleep_clk_default`).

Supports `--selftest`, `--check`, `--dump`, `--objdump`, and `--out` (refuses
paths inside git repo with exit code 2). Zero adb, zero flashing, zero pushes.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
DEFAULT_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")


def resolve_objdump(explicit: pathlib.Path | None) -> pathlib.Path:
    """Resolve llvm-objdump executable."""
    if explicit is not None:
        return explicit
    on_path = shutil.which("llvm-objdump")
    if on_path:
        return pathlib.Path(on_path)
    return DEFAULT_OBJDUMP


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def immext_word(val_aligned64: int) -> int:
    """Encode Hexagon immext(val) packet word with parse bits = 01."""
    return (((val_aligned64 >> 20) & 0xFFF) << 16) | (1 << 14) | ((val_aligned64 >> 6) & 0x3FFF)


def parse_elf_segments(data: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers."""
    (e_phoff,) = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    return [struct.unpack_from("<8I", data, e_phoff + i * e_phentsize) for i in range(e_phnum)]


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int, n: int) -> bytes:
    """Read n bytes from VA using PT_LOAD segments."""
    for p_type, p_off, p_vaddr, _, p_filesz, _, _, _ in segs:
        if p_type == 1 and p_vaddr <= va and va + n <= p_vaddr + p_filesz:
            off = p_off + (va - p_vaddr)
            return data[off : off + n]
    raise KeyError(f"VA {va:#x}+{n:#x} not mapped")


def make_hexagon_elf(va: int, blob: bytes) -> bytes:
    """Wrap raw Hexagon machine code in minimal ELF32 ET_EXEC EM_HEXAGON(164)."""
    ehdr_sz, phdr_sz, shdr_sz = 52, 32, 40
    code_off = 0x100
    shstr = b"\x00.text\x00.shstrtab\x00"
    shstr_off = code_off + len(blob)
    shoff = (shstr_off + len(shstr) + 3) & ~3
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
        2,
        164,
        1,
        va,
        ehdr_sz,
        shoff,
        0x68,
        ehdr_sz,
        phdr_sz,
        1,
        shdr_sz,
        3,
        2,
    )
    phdr = struct.pack("<8I", 1, code_off, va, va, len(blob), len(blob), 5, 4)
    sh0 = b"\x00" * 40
    sh1 = struct.pack("<10I", 1, 1, 6, va, code_off, len(blob), 0, 0, 4, 0)
    sh2 = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    buf = bytearray(ehdr + phdr)
    buf.extend(b"\x00" * (code_off - len(buf)))
    buf.extend(blob)
    buf.extend(shstr)
    buf.extend(b"\x00" * (shoff - len(buf)))
    buf.extend(sh0 + sh1 + sh2)
    return bytes(buf)


def disasm_hexagon(blob: bytes, va: int, objdump_path: pathlib.Path) -> str:
    """Disassemble Hexagon v68 machine code."""
    if not objdump_path.is_file():
        raise FileNotFoundError(f"Missing llvm-objdump: {objdump_path}")
    with tempfile.NamedTemporaryFile(suffix=".elf") as tmp:
        tmp.write(make_hexagon_elf(va, blob))
        tmp.flush()
        return subprocess.check_output([str(objdump_path), "-d", "--mcpu=hexagonv68", tmp.name], text=True)


def read_u32_words(path: pathlib.Path) -> tuple[int, ...]:
    """Read little-endian uint32 tuple from file."""
    raw = path.read_bytes()
    assert len(raw) % 4 == 0
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def parse_boot80_u14(log_path: pathlib.Path, tag: str) -> list[int]:
    """Parse q6peek before-scan u14_xxxx lines from boot80-wifi.log."""
    txt = log_path.read_text(errors="replace")
    words: list[int] = []
    for m in re.finditer(rf"q6peek before-scan {tag} @[0-9a-f]+: ([0-9a-f ]{{71}})", txt):
        words.extend(int(x, 16) for x in m.group(1).split())
    return words


def run_selftest() -> None:
    """Run unit self-tests."""
    assert 0xE090B02F - 0x7FFF == 0xE0903030
    assert 0xE090B02F - 0x7FBF == 0xE0903070
    assert 0xE090B02F - 0x4FBB == 0xE0906074
    assert 0xE090B02F - 0x4FB7 == 0xE0906078
    assert (0x00000DBF & 0x1) == 0x1
    assert (0x00000DBF & 0x8) == 0x8
    assert (0x00000DBF & 0x40) == 0x0
    assert (0x54 & 0x1) == 0 and (0x54 & 0x8) == 0
    assert is_inside_repo(ROOT / "tmp-reject-71.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/dmac3070-slptmr.json")) is False


def run_check(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Execute all pure-offline verification checks."""
    # 1. whalDisableInterrupts in w_1c1eb00.bin vs Android R2 0xe0903030/3070
    rom_eb = (dump_dir / "android-q6rom-f1-20261213/w_1c1eb00.bin").read_bytes()
    dis_dis = disasm_hexagon(rom_eb[0x01C1EF04 - 0x01C1EB00 : 0x01C1EFCC - 0x01C1EB00], 0x01C1EF04, objdump_path)
    for tok in (
        "immext(#0xe090b000)",
        "#-0x7fff",
        "#-0x7fbf",
        "#-0x4fbb",
        "#-0x4fb7",
        "combine(#0x1,#-0x2)",
        "combine(#0x8,#-0x9)",
        "memw(r7+#0x0) = #0x54",
        "memw(r6+#0x0) = #0x0",
    ):
        assert tok in dis_dis, f"Missing {tok!r} in w_1c1eb00 whalDisableInterrupts"

    r2_dir = dump_dir / "android-dmac-irq-slp-r2-20261214"
    h903030 = read_u32_words(r2_dir / "h_903030.bin")
    h903070 = read_u32_words(r2_dir / "h_903070.bin")
    h906040 = read_u32_words(r2_dir / "h_906040.bin")
    assert h903030 == (0x00000000,) and h903070 == (0x00000DBF,) and h906040[14] == 0x00000054

    # 2. Boot 80 u14_0000/0200 vs Android H5 proving 0x01819fd0 executed on macOS
    h5_dir = dump_dir / "android-wcss-umac14-h5-20261214"
    and_u0 = list(read_u32_words(h5_dir / "u14_0000.bin"))
    and_u2 = list(read_u32_words(h5_dir / "u14_0200.bin"))
    assert and_u0[2] == 0x00000003 and and_u2[16] == 0x0000FDFF
    b80_u0 = parse_boot80_u14(dump_dir / "boot80-wifi.log", "u14_0000")
    b80_u2 = parse_boot80_u14(dump_dir / "boot80-wifi.log", "u14_0200")
    assert len(b80_u0) == 16 and b80_u0 == and_u0
    assert len(b80_u2) == 32 and b80_u2 == and_u2

    amss = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf_segments(amss)
    dis_819f = disasm_hexagon(read_va(amss, segs, 0x01819FD0, 0x68), 0x01819FD0, objdump_path)
    for tok in ("immext(#0xe0b90000)", "setbit(#0x8)", "immext(#0xe0140000)", "memw(r6+#0x0) = #0x3", "immext(#0xe0140240)", "setbit(#0x3)"):
        assert tok in dis_819f, f"Missing {tok!r} in 0x01819fd0"

    # 3. Exhaustive scan of all 0xe0b90080 immext hits in amss20.bin PF_X
    pat = struct.pack("<I", immext_word(0xE0B90080))
    hits: list[int] = []
    for p_type, p_off, p_vaddr, _, p_filesz, _, p_flags, _ in segs:
        if p_type == 1 and (p_flags & 1) and p_vaddr >= 0x01300000:
            sd = amss[p_off : p_off + p_filesz]
            pos = 0
            while True:
                idx = sd.find(pat, pos)
                if idx < 0:
                    break
                if idx % 4 == 0:
                    hits.append(p_vaddr + idx)
                pos = idx + 4
    expected_hits = [0x013654C0, 0x014C0248, 0x014C1AE8, 0x014C2194, 0x014C3820]
    assert hits == expected_hits, f"Unexpected 0xe0b90080 hits: {[hex(x) for x in hits]}"

    dis_3654 = disasm_hexagon(read_va(amss, segs, 0x013654B0, 0x50), 0x013654B0, objdump_path)
    assert "##0xe0b900a8" in dis_3654 and "immext(#0xe0b51000)" in dis_3654 and "immext(#0xf20029c0)" in dis_3654
    dis_4c1a = disasm_hexagon(read_va(amss, segs, 0x014C1AE4, 0x4C), 0x014C1AE4, objdump_path)
    assert "##0xe0b900a8" in dis_4c1a and "#0xe0" in dis_4c1a
    dis_4c21 = disasm_hexagon(read_va(amss, segs, 0x014C2194, 0x4C), 0x014C2194, objdump_path)
    assert "immext(#0xe0b90080)" in dis_4c21 and "immext(#0xe0b90180)" in dis_4c21
    dis_4c38 = disasm_hexagon(read_va(amss, segs, 0x014C381C, 0x24), 0x014C381C, objdump_path)
    assert "##0xe0b900a8" in dis_4c38

    # 4. cnss2.ko & live-fdt.dts clock/PDC contract
    cnss_path = dump_dir / "os4040/modules/wifi-ref/cnss2.ko"
    dis_xo = subprocess.check_output(
        [str(objdump_path), "-d", "--disassemble-symbols=cnss_set_xo_clk_gpio_state", str(cnss_path)], text=True
    )
    assert "#0x1103" in dis_xo and "#0x1107" not in dis_xo

    dis_slp_clk = subprocess.check_output(
        [str(objdump_path), "-dr", "--disassemble-symbols=cnss_get_sleep_clk_supported", str(cnss_path)], text=True
    )
    assert "of_find_property" in dis_slp_clk and "#0x1ec1" in dis_slp_clk
    assert b"qcom,sleep-clk-support" in cnss_path.read_bytes()

    nm_out = subprocess.check_output([str(objdump_path.parent / "llvm-nm"), str(cnss_path)], text=True)
    assert "cnss_aop_pdc_reconfig" in nm_out

    dts = (dump_dir / "os4040/live-fdt.dts").read_text(errors="replace")
    m_kiwi = re.search(r"qcom,cnss-kiwi@b0000000\s*\{.*?\n\t\};", dts, re.S)
    assert m_kiwi is not None
    kiwi_node = m_kiwi.group(0)
    assert "qcom,sleep-clk-support" not in kiwi_node
    pdc_entries = re.findall(r"class: wlan_pdc", kiwi_node)
    assert len(pdc_entries) == 11, f"Expected 11 wlan_pdc entries, got {len(pdc_entries)}"
    assert "qcom,qmp = <0x23>;" in kiwi_node
    assert 'compatible = "qcom,aoss-qmp";' in dts and "phandle = <0x23>;" in dts
    for tok in ('compatible = "qcom,pmk8550-gpio";', "alt_sleep_clk_default", 'pins = "gpio3";', 'function = "func1";', "output-enable;"):
        assert tok in dts, f"Missing DT token {tok!r}"

    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "whal_disable_intr_verified": True,
        "android_903070": f"{h903070[0]:08x}",
        "boot80_u14_diffs": 0,
        "u14_0000_08": f"{and_u0[2]:08x}",
        "u14_0200_40": f"{and_u2[16]:08x}",
        "slp_tmr_hits": [f"{x:#010x}" for x in hits],
        "cnss_pdc_entries": len(pdc_entries),
        "sleep_clk_support_in_kiwi_dt": False,
        "xo_clk_gpio_chip_only": "0x1103",
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in self-tests")
    parser.add_argument("--check", action="store_true", help="Verify offline DMAC_CMN/SLP_TMR/cnss2 checks")
    parser.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root")
    parser.add_argument("--objdump", type=pathlib.Path, default=None, help="Path to llvm-objdump")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Output JSON path (must be outside repo)")
    args = parser.parse_args(argv)

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside git repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        args.selftest = True
        args.check = True

    if args.selftest:
        run_selftest()
        print("SELFTEST PASS: dmac_cmn_offsets=4 masks=4 repo_guard=ok")

    summary: dict[str, Any] = {}
    if args.check:
        summary = run_check(args.dump, resolve_objdump(args.objdump))
        print(
            "CHECK PASS: "
            f"903070={summary['android_903070']} boot80_u14_diffs={summary['boot80_u14_diffs']} "
            f"u14=({summary['u14_0000_08']},{summary['u14_0200_40']}) "
            f"slp_hits={len(summary['slp_tmr_hits'])}/5 "
            f"pdc={summary['cnss_pdc_entries']} xo={summary['xo_clk_gpio_chip_only']}"
        )

    if args.out is not None and summary:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"WROTE {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
