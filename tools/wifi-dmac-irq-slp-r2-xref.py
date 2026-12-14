#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Candidate R2 Android DMAC_M0/M1 + SLP_TMR + Q6 ROM verifier.

Verifies:
  1. Capture integrity for `../muyu-private-dump/android-dmac-irq-slp-r2-20261214/`
     (15/15 reads, `rc=0`, zero alerts, `probe_hi == probe_hi_end`, `h_probe == 0x09249249`,
     `macos_esp` unchanged Pre==Post).
  2. Live Android DMAC_CMN (`0xe0903030=0`, `0xe0903070=0x0dbf`) & DMAC_M0/M1
     (`0xe0906078 == 0xe0909078 == 0x00000054` matching `amss20.bin` `0x01363ae4`,
     proving `D_IMR_RX_OK` bit 1 is also 0 on healthy Android).
  3. Live Android `GLOTIM` (`0x25d9fb7c`) & `SLP_TMR_VAL` (`0x013e24aa` ~= 32.768 kHz)
     vs macOS Boot 83 (`0 / 0` across 8 sync attempts), plus `live-fdt.dts`
     `alt_sleep_clk` (`pmk8550` GPIO 3) & `qcom,pdc_init_table` anchors.
  4. Hexagon v68 disassembly of `w_1c45800.bin` (`0x01c45f84 -> LR 0x01c45f90` +
     `0x01c4638c FORCE_RESET`) and `w_1c49800.bin` (`0x01c49c68 rx_suspend` ->
     `0x01c4a08c -> 0x01368784`, `status == 16 -> 0x9`, `0x01c49f50 -> rx_suspend_resume_msg`).

Supports `--selftest`, `--check`, `--dump`, `--objdump`, and `--out` (refuses
paths inside git repo with exit code 2).
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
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
EXPECTED_PROBE_SHA = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"


def resolve_objdump(explicit: pathlib.Path | None) -> pathlib.Path:
    """Resolve llvm-objdump path."""
    if explicit is not None:
        return explicit
    on_path = shutil.which("llvm-objdump")
    if on_path:
        return pathlib.Path(on_path)
    return DEFAULT_OBJDUMP


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside git repo root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def rom_va_to_msc_id(va: int) -> int:
    """Convert Q6 ROM Data20 VA (0xf2xxxxxx) to 1-based Data20.msc ID."""
    if not (0xF2000000 <= va < 0xF3000000) or (va & 0xF) != 0:
        raise ValueError(f"Invalid ROM msg VA: {va:#x}")
    return 16384 + ((va - 0xF2000000) >> 4)


def slp_freq_hz(slp_ticks: int, glotim_us: int) -> float:
    """Estimate SLP_TMR clock frequency in Hz given GLOTIM_US elapsed."""
    return slp_ticks / (glotim_us / 1_000_000.0)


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
    """Disassemble Hexagon v68 machine code via llvm-objdump."""
    if not objdump_path.is_file():
        raise FileNotFoundError(f"Missing llvm-objdump: {objdump_path}")
    elf = make_hexagon_elf(va, blob)
    with tempfile.NamedTemporaryFile(suffix=".elf") as tmp:
        tmp.write(elf)
        tmp.flush()
        return subprocess.check_output(
            [str(objdump_path), "-d", "--mcpu=hexagonv68", tmp.name],
            text=True,
        )


def parse_kv(path: pathlib.Path) -> dict[str, str]:
    """Parse simple key=value metadata files."""
    out: dict[str, str] = {}
    for ln in path.read_text(errors="replace").splitlines():
        if "=" in ln:
            k, _, v = ln.partition("=")
            out[k.strip()] = v.strip()
    return out


def read_u32_words(path: pathlib.Path) -> tuple[int, ...]:
    """Read little-endian uint32 words from a binary file."""
    raw = path.read_bytes()
    assert len(raw) % 4 == 0
    return struct.unpack(f"<{len(raw) // 4}I", raw)


def run_selftest() -> None:
    """Run unit self-tests."""
    assert rom_va_to_msc_id(0xF2011190) == 20761
    assert rom_va_to_msc_id(0xF200E940) == 20116
    assert rom_va_to_msc_id(0xF2002670) == 16999
    hz = slp_freq_hz(0x013E24AA, 0x25D9FB7C)
    assert 32000.0 <= hz <= 33500.0, f"Unexpected hz {hz}"
    assert (0x00000580 | 0x00000040) == 0x000005C0
    assert is_inside_repo(ROOT / "tmp-reject.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/r2-xref.json")) is False


def run_check(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Verify R2 Android capture, registers, timers, ROM disassembly, and DT."""
    cap_dir = dump_dir / "android-dmac-irq-slp-r2-20261214"
    manifest = json.loads((cap_dir / "manifest.json").read_text())
    assert len(manifest) == 15

    sha_map = {}
    for ln in (cap_dir / "SHA256SUMS").read_text().splitlines():
        h, fn = ln.split()
        sha_map[fn] = h
    assert len(sha_map) == 15

    total_bytes = 0
    for entry in manifest:
        assert entry["rc"] == 0 and entry["got_len"] == entry["len"]
        assert entry["hard_alerts"] == [] and entry["soft_alerts"] == []
        assert entry["wifi_ok"] is True
        p = cap_dir / f"{entry['name']}.bin"
        actual_sha = hashlib.sha256(p.read_bytes()).hexdigest()
        assert actual_sha == entry["sha256"] == sha_map[p.name]
        total_bytes += entry["got_len"]

    assert sha_map["probe_hi.bin"] == sha_map["probe_hi_end.bin"] == EXPECTED_PROBE_SHA
    assert read_u32_words(cap_dir / "h_probe.bin") == (0x09249249,)
    assert read_u32_words(cap_dir / "h_probe_end.bin") == (0x09249249,)

    pre = parse_kv(cap_dir / "props-pre.txt")
    post = parse_kv(cap_dir / "props-post.txt")
    assert pre["device"] == "muyu" and pre["slot"] == "_a" and pre["boot_completed"] == "1"
    assert post["slot"] == "_a" and post["boot_completed"] == "1"
    assert pre["macos_esp"] == post["macos_esp"]

    # 2. Live DMAC_CMN / DMAC_M0 / DMAC_M1 parity
    h903030 = read_u32_words(cap_dir / "h_903030.bin")
    h903070 = read_u32_words(cap_dir / "h_903070.bin")
    h906000 = read_u32_words(cap_dir / "h_906000.bin")
    h906040 = read_u32_words(cap_dir / "h_906040.bin")
    h909040 = read_u32_words(cap_dir / "h_909040.bin")
    assert h903030 == (0x00000000,) and h903070 == (0x00000DBF,)
    assert h906000[8] == 0x03850CF1 and h906000[12:16] == (0, 0, 0, 0)
    assert h906040[2:7] == (0x0003FFFD, 0x00000105, 0x0000016F, 0x00000148, 0x000005C0)
    assert h906040[12:15] == (0x000000FF, 0x00000000, 0x00000054)
    assert h909040[:5] == h906040[:5] and h909040[6:] == h906040[6:]
    assert h909040[5] == 0x00000048 and h909040[14] == 0x00000054

    # 3. Live Android GLOTIM & SLP_TMR vs Boot 83 SLP_TMR=0
    hb51030 = read_u32_words(cap_dir / "h_b51030.bin")
    hb9001c = read_u32_words(cap_dir / "h_b9001c.bin")
    hb900a8 = read_u32_words(cap_dir / "h_b900a8.bin")
    assert hb51030 == (0x25D9FB7C, 0x00000000)
    assert hb9001c == (0x00000100,)
    assert hb900a8 == (0x013E24AA, 0x00000000)
    hz = slp_freq_hz(hb900a8[0], hb51030[0])
    assert 32000.0 <= hz <= 33500.0

    dec = json.loads((dump_dir / "boot83-fwlog-decoded.json").read_text())
    slp_zeros = [
        m
        for m in dec["decoded_msgs"]
        if "aon_pmm_sync_success 0" in m["text"] and "SLP_TMR_VAL_HI 0 SLP_TMR_VAL_LO 0" in m["text"]
    ]
    assert len(slp_zeros) == 8
    assert any("GLOTIM_US_TIMER_L 52ab78" in m["text"] for m in slp_zeros)
    assert any("GLOTIM_US_TIMER_L 58f572" in m["text"] for m in slp_zeros)

    tp = read_u32_words(cap_dir / "s_tp_area.bin")
    assert (tp[3], tp[6], tp[7], tp[8]) == (0x1C, 0x22, 0x34, 0xD0)

    # 4. Hexagon v68 disassembly of w_1c45800.bin & w_1c49800.bin + MSC
    rom_458 = (cap_dir / "w_1c45800.bin").read_bytes()
    rom_498 = (cap_dir / "w_1c49800.bin").read_bytes()

    dis_45f7 = disasm_hexagon(rom_458[0x01C45F70 - 0x01C45800 : 0x01C45FB0 - 0x01C45800], 0x01C45F70, objdump_path)
    assert "call 0x1c49c68" in dis_45f7 and "1c45f84:" in dis_45f7 and "1c45f90:" in dis_45f7
    dis_4638 = disasm_hexagon(rom_458[0x01C46380 - 0x01C45800 : 0x01C463B0 - 0x01C45800], 0x01C46380, objdump_path)
    assert "immext(#0xf200e940)" in dis_4638 and "1c4638c:" in dis_4638

    dis_49dc = disasm_hexagon(rom_498[0x01C49DC0 - 0x01C49800 : 0x01C49F60 - 0x01C49800], 0x01C49DC0, objdump_path)
    assert "call 0x1c4a08c" in dis_49dc
    assert "immext(#0xf2011180)" in dis_49dc and "##-0xdfeee70" in dis_49dc
    assert "cmp.eq(r22,#0x10)" in dis_49dc and "mux(p0,#0x9,#0x3)" in dis_49dc
    assert "call 0x1c965fc" in dis_49dc

    dis_4a08 = disasm_hexagon(rom_498[0x01C4A080 - 0x01C49800 : 0x01C4A0A0 - 0x01C49800], 0x01C4A080, objdump_path)
    assert "jump 0x1368784" in dis_4a08

    msc = {}
    for ln in (dump_dir / "kiwi-Data20.msc").read_text(errors="replace").splitlines():
        if ln and ln[0].isdigit():
            k, _, _ = ln.partition(",")
            msc[int(k)] = ln
    assert "rx_suspend on pdev:%d" in msc[20761]
    assert "WAL_DBGID_CHANNEL_CHANGE_FORCE_RESET" in msc[20116]

    # 5. DT alt_sleep_clk & pdc_init_table anchors
    dts = (dump_dir / "os4040/live-fdt.dts").read_text(errors="replace")
    for tok in ("qcom,pmk8550-gpio", "alt_sleep_clk_default", 'pins = "gpio3"', 'function = "func1"', "output-enable", "qcom,pdc_init_table"):
        assert tok in dts, f"Missing DT token {tok!r}"

    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "reads": len(manifest),
        "total_bytes": total_bytes,
        "dmac_cmn": {"903030": f"{h903030[0]:08x}", "903070": f"{h903070[0]:08x}"},
        "dmac_m0_imr_rx_ok": f"{h906040[14]:08x}",
        "dmac_m1_imr_rx_ok": f"{h909040[14]:08x}",
        "glotim_us": hb51030[0],
        "slp_tmr_val": hb900a8[0],
        "slp_freq_hz": round(hz, 2),
        "boot83_slp_zero_hits": len(slp_zeros),
        "android_tp": {"rx0": tp[3], "rx1": tp[6], "rx3": tp[7], "dst0_hp": tp[8]},
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Verify R2 artifacts, registers, and ROM")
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
        print("SELFTEST PASS: msc_va=3 slp_hz=ok d_imr_bus_req=ok repo_guard=ok")

    summary: dict[str, Any] = {}
    if args.check:
        summary = run_check(args.dump, resolve_objdump(args.objdump))
        print(
            "CHECK PASS: "
            f"reads={summary['reads']}/15 bytes={summary['total_bytes']} "
            f"903070={summary['dmac_cmn']['903070']} "
            f"6078={summary['dmac_m0_imr_rx_ok']} 9078={summary['dmac_m1_imr_rx_ok']} "
            f"slp_tmr=0x{summary['slp_tmr_val']:08x} ({summary['slp_freq_hz']} Hz) "
            f"boot83_slp_zero={summary['boot83_slp_zero_hits']}"
        )

    if args.out is not None and summary:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"WROTE {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
