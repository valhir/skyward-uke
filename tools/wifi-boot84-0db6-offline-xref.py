#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline closure of Boot 84 live deltas: 0xe0903070 (0x0db6), 0xe0903084, and 0xe0906014=0x6.

Verifies from `amss20.bin` + Android R2/H2 + Boot 84 dumps (zero adb, zero flashing):
  1. Hexagon VLIW semantics in `whalEnableInterrupts` (`0x01363ae4..0x01363ba0`):
     `{ r7 = #0x54; memw(r9+#0x0) |= r7 }` at `0x01363b8c..90` ORs old `r7` (`0x1`/`0x8`)
     into `0xe0903070` (producing Boot 84's `0x00000009`), and writes new `r7=0x54` into
     `0xe0906078`/`0xe0909078`.
  2. Complete closure of `0x0db6` (`0x00000dbf ^ 0x00000009`) and `0xe0903084 = 0x7fff`:
     UMAC error/panic vtable (`[0x0141a828] = 0x014be7ec` ISR, `[0x0141a82c] = 0x014be69c`
     enable) + disable `0x014bee18` + PM gate `0x013647c4 -> 0x01364748`. Thus `0x0db6`
     is strictly UMAC/DMAC error & panic interrupts, NOT `dst0` RX_OK or `rx1/rx3` TP IRQ.
  3. Complete closure of `0xe0906014 = 0x6` vs `0`:
     `0x01364e48` (`[0x0141ce48]`, `"_whal_pmm_wlan_pwr_seq_sleep_cmn___RAM"`) sets
     `0xe0906014 |= 0x6` during PMM sleep entry, closing why connected/PM-cycled Android
     reads `0x6` whereas cold-boot macOS reads `0x0`.
  4. Cross-checks Android R2/H2, Boot 77 `u_3080`, and Boot 84 `boot84-dmac3070-compare.json`.

Refuses `--out` paths inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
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
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf_segments(data: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers."""
    (e_phoff,) = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    return [struct.unpack_from("<8I", data, e_phoff + i * e_phentsize) for i in range(e_phnum)]


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int, n: int) -> bytes:
    """Read n bytes from virtual address va via PT_LOAD segments."""
    for p_type, p_off, p_vaddr, _, p_filesz, _, _, _ in segs:
        if p_type == 1 and p_vaddr <= va and va + n <= p_vaddr + p_filesz:
            off = p_off + (va - p_vaddr)
            return data[off : off + n]
    raise KeyError(f"VA {va:#x}+{n:#x} not mapped")


def read_u32_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int) -> int:
    """Read little-endian uint32 at VA."""
    return struct.unpack("<I", read_va(data, segs, va, 4))[0]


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
    """Disassemble Hexagon v68 blob via llvm-objdump."""
    with tempfile.NamedTemporaryFile(suffix=".elf") as f:
        f.write(make_hexagon_elf(va, blob))
        f.flush()
        return subprocess.check_output(
            [str(objdump_path), "-d", "--mcpu=hexagonv68", "--no-show-raw-insn", f.name],
            text=True,
        )


def verify_all(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Run all offline disassembly and baseline cross-checks."""
    assert objdump_path.exists(), f"Missing llvm-objdump at {objdump_path}"
    amss = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf_segments(amss)

    # 1. whalEnableInterrupts VLIW semantics (0xe0903070 |= 0x1/0x8 -> 0x9, 0xe0906078/9078 |= 0x54)
    d_en = disasm_hexagon(read_va(amss, segs, 0x01363ae4, 0xd0), 0x01363ae4, objdump_path)
    for tok in (
        "1363b60: { \tr7 = #0x8",
        "1363b74: { \tr7 = #0x1",
        "1363b80: { \tr8 = add(r5,#-0x7fff)",
        "1363b84:   \tr9 = add(r5,#-0x7fbf) }",
        "1363b88: { \tmemw(r8+#0x0) |= r7 }",
        "1363b8c: { \tr7 = #0x54",
        "1363b90:   \tmemw(r9+#0x0) |= r7 }",
        "1363b94: { \tmemw(r6+#0x0) |= r7 }",
    ):
        assert tok in d_en, f"Missing whalEnableInterrupts VLIW token: {tok}"

    # 2. Vtable pointers & UMAC error/panic handlers for 0x0db6 + 0xe0903084=0x7fff
    vt_isr = read_u32_va(amss, segs, 0x0141a828)
    vt_en = read_u32_va(amss, segs, 0x0141a82c)
    vt_pm_gate = read_u32_va(amss, segs, 0x0141ce18)
    vt_pm_sleep = read_u32_va(amss, segs, 0x0141ce48)
    assert vt_isr == 0x014be7ec, hex(vt_isr)
    assert vt_en == 0x014be69c, hex(vt_en)
    assert vt_pm_gate == 0x013647c4, hex(vt_pm_gate)
    assert vt_pm_sleep == 0x01364e48, hex(vt_pm_sleep)

    d_umac_en = disasm_hexagon(read_va(amss, segs, 0x014be69c, 0x150), 0x014be69c, objdump_path)
    for tok in (
        "immext(#0xe0903000)",
        "r2 = memw(##0x14052a0)",
        "r4 = #0xdb6",
        "memw(r1+#0x0) |= r4",
        "memw(r3+#0xc) = ##0x7fff",
        "memw(r2+#0x0) = ##0x7fff",
    ):
        assert tok in d_umac_en, f"Missing 0x014be69c token: {tok}"

    d_umac_dis = disasm_hexagon(read_va(amss, segs, 0x014bee18, 0x188), 0x014bee18, objdump_path)
    for tok in (
        "immext(#0xe0903000)",
        "r2 = memw(##0x14052a0)",
        "r1 = #0xdb6",
        "r0 = #-0xdb7",
        "memw(r3+#0xc) = #0;\tmemw(r2+#0x0) = #0".replace("\t", " \t"),
    ):
        assert tok in d_umac_dis, f"Missing 0x014bee18 token: {tok}"

    d_umac_isr = disasm_hexagon(read_va(amss, segs, 0x014becb0, 0x68), 0x014becb0, objdump_path)
    for tok in (
        "r1 = and(r17,##0xdbf)",
        "call 0x14bedf0",
        "r2 = #0xdb6",
        "r1 = and(r17,##0xdb6)",
        "call 0x14bee08",
    ):
        assert tok in d_umac_isr, f"Missing 0x014be7ec ISR slot 0xc token: {tok}"

    d_pm_gate = disasm_hexagon(read_va(amss, segs, 0x01364748, 0x180), 0x01364748, objdump_path)
    for tok in (
        "136479c: { \tcall 0x1286c64",
        "13647a4: { \tcall 0x14bee18",
        "13648a0: { \tcall 0x1364748",
        "13648b8: { \tcall 0x1364748",
    ):
        assert tok in d_pm_gate, f"Missing PM gate token: {tok}"

    # 3. 0xe0906014 |= 0x6 PMM sleep sequence
    s_sleep = read_va(amss, segs, 0x01a4a74e, 0x28).split(b"\x00", 1)[0].decode("ascii")
    s_pmm_stat = read_va(amss, segs, 0x01a4a775, 0x28).split(b"\x00", 1)[0].decode("ascii")
    assert s_sleep == "_whal_pmm_wlan_pwr_seq_sleep_cmn___RAM", repr(s_sleep)
    assert s_pmm_stat == "PMM_TOP_AON_INT_RAW_STAT", repr(s_pmm_stat)

    d_sleep = disasm_hexagon(read_va(amss, segs, 0x01364e90, 0x128), 0x01364e90, objdump_path)
    for tok in (
        "1364e98:   \timmext(#0xe0906000)",
        "1364e9c:   \tr18 = ##-0x1f6f9fec",
        "1364ed4:   \tr5 = ##0x1a4a775",
        "1364edc:   \tr3 = ##0x1a4a74e",
        "1364f94: { \tr0 = #0x6",
        "1364fa4: { \tmemw(r18+#0x0) |= r0 }",
    ):
        assert tok in d_sleep, f"Missing 0xe0906014 sleep token: {tok}"

    # 4. Cross-check captured hardware baselines & Boot 84 live comparison
    r2_dir = dump_dir / "android-dmac-irq-slp-r2-20261214"
    h2_dir = dump_dir / "android-srng-h2-20261213"
    r2_903070 = struct.unpack("<I", (r2_dir / "h_903070.bin").read_bytes())[0]
    r2_906000 = struct.unpack("<16I", (r2_dir / "h_906000.bin").read_bytes())
    h2_903080 = struct.unpack("<16I", (h2_dir / "h_903080.bin").read_bytes())
    assert r2_903070 == 0x00000DBF, hex(r2_903070)
    assert r2_906000[5] == 0x6, hex(r2_906000[5])
    assert h2_903080[1] == 0x7FFF, hex(h2_903080[1])

    b84 = json.loads((dump_dir / "boot84-dmac3070-compare.json").read_text())
    b84_st = b84["log_compare"]["stages"]
    b84_before_903070 = int(b84_st["before-scan"]["highlights"]["903070"], 16)
    b84_after_903070 = int(b84_st["after-scan"]["highlights"]["903070"], 16)
    assert b84_before_903070 == 0x9 and b84_after_903070 == 0x9
    assert (b84_before_903070 | 0x0DB6) == r2_903070
    assert (r2_903070 & ~0x0DB6) == 0x9

    g3 = b84["log_compare"]["pmk8550_gpios"]["pmk8550_gpio3"]
    assert g3["ppid"] == "0x0ba" and g3["owner"] == 0 and g3["mode"] == 0 and g3["src"] == 0 and g3["en"] == 0x80

    b77_3084 = None
    for ln in (dump_dir / "boot77-wifi.log").read_text(errors="replace").splitlines():
        if "u_3080 @00903080:" in ln:
            words = ln.split("@00903080:", 1)[1].strip().split()
            b77_3084 = int(words[1], 16)
            break
    assert b77_3084 == 0x0, b77_3084

    return {
        "whal_enable_interrupts_or_903070": "0x1 | 0x8 = 0x9",
        "whal_enable_interrupts_6078_9078": "0x54",
        "vtable": {
            "isr_0x0141a828": hex(vt_isr),
            "en_0x0141a82c": hex(vt_en),
            "pm_gate_0x0141ce18": hex(vt_pm_gate),
            "pm_sleep_0x0141ce48": hex(vt_pm_sleep),
        },
        "r2_903070": hex(r2_903070),
        "boot84_903070": hex(b84_after_903070),
        "umac_err_mask_delta": "0x0db6",
        "android_903084": hex(h2_903080[1]),
        "boot77_903084": hex(b77_3084),
        "android_906014": hex(r2_906000[5]),
        "boot84_pmk8550_gpio3": g3,
    }


def run_selftest() -> None:
    """Verify Hexagon VLIW packet semantics, bit arithmetic, ELF wrapper, and repo guard."""
    # Simulate whalEnableInterrupts packet at 0x01363b8c..90: { r7 = #0x54; memw(r9) |= r7 }
    r7_old_mac0, r7_old_mac1 = 0x1, 0x8
    r7_new = 0x54
    reg_903070 = (0 | r7_old_mac0) | r7_old_mac1
    reg_6078 = 0 | r7_new
    assert reg_903070 == 0x9
    assert reg_6078 == 0x54
    assert (reg_903070 | 0x0DB6) == 0x0DBF
    assert (0x0DBF & ~0x0DB6) == 0x9
    elf = make_hexagon_elf(0x01363AE4, b"\x00\xc0\x00\x7f")
    assert elf[:4] == b"\x7fELF" and struct.unpack_from("<H", elf, 18)[0] == 164
    assert is_inside_repo(ROOT / "tools/_refuse_0db6.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_0db6.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Run full offline disassembly & baseline checks")
    parser.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root directory")
    parser.add_argument("--objdump", type=pathlib.Path, default=None, help="Path to llvm-objdump")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path (outside repo)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        args.check = True

    summary: dict[str, Any] = {"generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    if args.selftest:
        run_selftest()
        summary["selftest"] = "PASS"
        print("SELFTEST PASS: vliw_old_new=0x9/0x54 mask=0x0db6 elf=164 repo_guard=ok")

    if args.check:
        res = verify_all(args.dump, resolve_objdump(args.objdump))
        summary["check"] = res
        print(
            f"CHECK PASS: boot84_903070={res['boot84_903070']} r2={res['r2_903070']} "
            f"err_delta={res['umac_err_mask_delta']} 903084=({res['boot77_903084']} vs {res['android_903084']}) "
            f"6014_and={res['android_906014']}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
