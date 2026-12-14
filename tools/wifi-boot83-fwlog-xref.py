#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Boot 83 fwlog & Q6 Hexagon v68 cross-disassembly verifier.

Verifies:
  1. `Data20.msc` <-> Hexagon VA formula (`ROM: 16384 + ((va - 0xf2000000) >> 4)`,
     `RAM: (va - 0xf0000000) >> 4`) against `kiwi-Data20.msc`.
  2. Boot 83 lossless fwlog (`1608/1608` decoded in `boot83-fwlog-decoded.json`)
     correlated with `boot83-wifi.log` burst-only beacon delivery (`ring snap 0..8`
     stalled during `2412`/`2462` dwell; drained only at channel switch; `dst0=0xb0/0x80`
     leaving 3 beacons undrained on `2437 MHz`).
  3. Hexagon v68 disassembly of `amss20.bin` & captured Q6 ROM windows:
     - `whalStopPcuReceive` (`0x013687c0..0x01368e40`) -> `0x01368b64 call 0x1364dc8`
       -> ROM `w_1c20200.bin` `0x01c20798..0x01c209c4` (`0xe0906020` bit 24 == 0
       -> `status = 0x8` -> `0x01368de8` `status = 16`).
     - `0x018d6b3c..0x018d6c10` (`rx1 R2_TP == 0` -> skips `dst0` & `D_ISR_RX_OK`
       bit-1 check -> `rx_stop = 0x9` `FORCE_RESET`).
     - Patched `whalEnableInterrupts` (`w_1e52600.bin` `0x01e527e0` -> `[0x0141a7ac] =
       0x01363ae4`) writing `0xe0903070 |= 0x54` / `0xe0906078 |= 0x54` (ROM `0x64`,
       neither setting bit 1 `0x2`), plus `0x013648c0..0x01364958` (`ROM #17030`).
     - `aon_pmm_sync_success 0` (`0x014c37d4..0x014c3900` reading `0xe0b51030` vs
       `0xe0b900a8 == 0`, and `0x01819fd0..0x0181a038`).
     - `0x01850d64..0x01850ea0` ring stats updater (`+0x37a8..+0x37cc`).
  4. Cross-boot & Android DMAC / `dst0` hardware dumps (`h_906000.bin`, `h_909000.bin`,
     `h_r0_dst0m0.bin`, `h_r0_dst0m1.bin`, `boot80-wifi.log`, `boot83-wifi.log`).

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
    """Resolve llvm-objdump path via explicit path, PATH, or Homebrew default."""
    if explicit is not None:
        return explicit
    on_path = shutil.which("llvm-objdump")
    if on_path:
        return pathlib.Path(on_path)
    return DEFAULT_OBJDUMP


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside the git repository root."""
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


def ram_va_to_msc_id(va: int) -> int:
    """Convert Q6 RAM Data20 VA (0xf0xxxxxx) to Data20.msc ID."""
    if not (0xF0000000 <= va < 0xF1000000) or (va & 0xF) != 0:
        raise ValueError(f"Invalid RAM msg VA: {va:#x}")
    return (va - 0xF0000000) >> 4


def parse_elf_segments(data: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers."""
    (e_phoff,) = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    return [struct.unpack_from("<8I", data, e_phoff + i * e_phentsize) for i in range(e_phnum)]


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int, n: int) -> bytes:
    """Read n bytes from virtual address va using PT_LOAD segments."""
    for p_type, p_off, p_vaddr, _, p_filesz, _, _, _ in segs:
        if p_type == 1 and p_vaddr <= va and va + n <= p_vaddr + p_filesz:
            off = p_off + (va - p_vaddr)
            return data[off : off + n]
    raise KeyError(f"VA {va:#x}+{n:#x} not mapped in PT_LOAD segments")


def read_u32(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int) -> int:
    """Read little-endian uint32 at virtual address va."""
    return struct.unpack("<I", read_va(data, segs, va, 4))[0]


def make_hexagon_elf(va: int, blob: bytes) -> bytes:
    """Wrap raw Hexagon code in minimal ELF32 ET_EXEC EM_HEXAGON(164) image."""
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
    """Disassemble Hexagon v68 machine code via temporary ELF wrapper."""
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


def parse_msc(msc_path: pathlib.Path) -> dict[int, str]:
    """Load id -> full line mapping from kiwi-Data20.msc."""
    entries: dict[int, str] = {}
    with msc_path.open("r", errors="replace") as f:
        for line in f:
            s = line.strip()
            if not s or not s[0].isdigit():
                continue
            head, _, _ = s.partition(",")
            if head.isdigit():
                entries[int(head)] = s
    return entries


def parse_boot83_log(log_path: pathlib.Path) -> dict[str, Any]:
    """Extract scan timeline, ring snaps, first-non-idle, and q6peek from boot83-wifi.log."""
    txt = log_path.read_text(errors="replace")
    scan_events = {}
    for m in re.finditer(r"scan event (\d+): \+(\d+) ms type (0x[0-9a-f]+) reason (\d+) freq (\d+)", txt):
        scan_events[int(m.group(1))] = {
            "ms": int(m.group(2)),
            "type": m.group(3),
            "reason": int(m.group(4)),
            "freq": int(m.group(5)),
        }
    ring_snaps = {}
    for m in re.finditer(r"ring snap (\d+): \+(\d+) ms .*?events (\d+), scan events (\d+)", txt):
        ring_snaps[int(m.group(1))] = {
            "ms": int(m.group(2)),
            "events": int(m.group(3)),
            "scan_events": int(m.group(4)),
        }
    probe_m = re.search(r"probe results at exit: (\d+) BSSs, (\d+) management events", txt)
    first_non_idle_m = re.search(
        r"rxdma stage first-non-idle \(step=609\): misc\([^)]*dst0=([0-9a-f]{8})[^)]*\) st\([^)]*dst0_hp=([0-9a-f]{8})",
        txt,
    )
    q6peek_m = re.search(
        r"q6peek after-scan summary: r2\(rx1=([0-9a-f/]+) rx0=([0-9a-f/]+) rx3=([0-9a-f/]+) dst0=([0-9a-f/]+)\) "
        r"tp\(rx0=([0-9a-f]+) rx1=([0-9a-f]+) rx3=([0-9a-f]+) dst0_hp=([0-9a-f]+)\)",
        txt,
    )
    return {
        "scan_events": scan_events,
        "ring_snaps": ring_snaps,
        "probe_exit": {"bss": int(probe_m.group(1)), "mgmt": int(probe_m.group(2))} if probe_m else None,
        "first_non_idle": (
            {"dst0_misc": first_non_idle_m.group(1), "dst0_hp": first_non_idle_m.group(2)}
            if first_non_idle_m
            else None
        ),
        "q6peek_after_scan": (
            {
                "r2_rx1": q6peek_m.group(1),
                "r2_rx0": q6peek_m.group(2),
                "r2_rx3": q6peek_m.group(3),
                "r2_dst0": q6peek_m.group(4),
                "tp_rx0": q6peek_m.group(5),
                "tp_rx1": q6peek_m.group(6),
                "tp_rx3": q6peek_m.group(7),
                "tp_dst0_hp": q6peek_m.group(8),
            }
            if q6peek_m
            else None
        ),
    }


def parse_h2_906000_before_scan(log_path: pathlib.Path) -> list[int]:
    """Parse 16 words of `h4 diag (before-scan) h2_906000` from Boot 78/80 logs."""
    txt = log_path.read_text(errors="replace")
    m0 = re.search(r"h4 diag \(before-scan\) h2_906000 @00906000: ([0-9a-f ]{71})", txt)
    m1 = re.search(r"h4 diag \(before-scan\) h2_906000 @00906020: ([0-9a-f ]{71})", txt)
    if not m0 or not m1:
        raise ValueError(f"Missing h2_906000 before-scan lines in {log_path}")
    return [int(w, 16) for w in (m0.group(1).split() + m1.group(1).split())]


def run_selftest() -> None:
    """Self-test VA->MSC formula, DMAC register offsets/masks, and repo guard."""
    assert rom_va_to_msc_id(0xF2003400) == 17216
    assert rom_va_to_msc_id(0xF2002860) == 17030
    assert rom_va_to_msc_id(0xF2012CB0) == 21195
    assert rom_va_to_msc_id(0xF2011180) == 20760
    assert rom_va_to_msc_id(0xF2002670) == 16999
    assert ram_va_to_msc_id(0xF0003F30) == 1011
    assert (0x03850CF1 ^ 0x02850CD0) == 0x01000021
    assert 0xE090B02F - 0x4FB7 == 0xE0906078
    assert 0xE090B02F - 0x7FFF == 0xE0903030
    assert 0xE090B02F - 0x7FBF == 0xE0903070
    assert 0xE090E01F - 0x7FFF == 0xE0906020
    assert 0xE090E01F - 0x7FEB == 0xE0906034
    assert is_inside_repo(ROOT / "tmp-reject.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/boot83-fwlog-xref-outside.json")) is False


def run_check(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Run all pure-offline Boot 83 fwlog & Q6 Hexagon cross-disassembly checks."""
    decoded_path = dump_dir / "boot83-fwlog-decoded.json"
    boot83_log_path = dump_dir / "boot83-wifi.log"
    boot80_log_path = dump_dir / "boot80-wifi.log"
    msc_path = dump_dir / "kiwi-Data20.msc"
    amss_path = dump_dir / "os4040/firmware/kiwi/amss20.bin"
    w_1c20200_path = dump_dir / "android-q6rom-f1-20261213/w_1c20200.bin"
    w_1e52600_path = dump_dir / "android-q6rom-rxdma-20261213/w_1e52600.bin"
    h_906000_path = dump_dir / "android-srng-h2-20261213/h_906000.bin"
    h_909000_path = dump_dir / "android-srng-h2-20261213/h_909000.bin"
    h_dst0m0_path = dump_dir / "android-rxdma-hwio-20261213/h_r0_dst0m0.bin"
    h_dst0m1_path = dump_dir / "android-rxdma-hwio-20261213/h_r0_dst0m1.bin"

    # 1. Boot 83 lossless decoded JSON + scan timing log correlation
    dec = json.loads(decoded_path.read_text())
    msgs = dec["decoded_msgs"]
    assert len(msgs) == 1608, f"Expected 1608 msgs, got {len(msgs)}"
    assert dec.get("full_payloads") == 28 and dec.get("partial_payloads") == 0
    assert dec.get("matched_id_count") == 1608

    seq19 = [m for m in msgs if m.get("seq") == 19]
    seq24 = [m for m in msgs if m.get("seq") == 24]
    assert any("whalStopPcuReceive: RX flush failure  status: 0x8" in m["text"] for m in seq19)
    assert any("rx_suspend on pdev:0, module:2, status:16, flags 1, caller: 1c45f90" in m["text"] for m in seq19)
    assert any("rx_suspend_resume_msg on pdev:0, data_value:1, status ring flag 1, head 10, tail 0" in m["text"] for m in seq19)
    wal_rx_seq19 = [m for m in seq19 if "wal_rx.c : 2256" in m["text"]]
    wal_rx_total = [m for m in msgs if "wal_rx.c : 2256" in m["text"]]
    assert len(wal_rx_seq19) == 8 and len(wal_rx_total) == 8

    assert any("WAL_DBGID_CHANNEL_CHANGE_FORCE_RESET" in m["text"] and "rx_stop|tx_stop = 0x90001" in m["text"] for m in seq24)
    sync_zeros = [
        m
        for m in msgs
        if "aon_pmm_sync_success 0" in m["text"] and "SLP_TMR_VAL_HI 0 SLP_TMR_VAL_LO 0" in m["text"]
    ]
    assert len([m for m in sync_zeros if m["seq"] == 15]) == 4
    assert len([m for m in sync_zeros if m["seq"] == 24]) == 4

    ilp_full_zero = [
        m for m in msgs if m["seq"] in (6, 26) and "PRODUCER RING FULL COUNTERS" in m["text"] and "0x1" not in m["text"]
    ]
    wbm_empty = [
        m for m in msgs if m["seq"] in (6, 26) and "WBM2RXDMA_LINK 0x1" in m["text"]
    ]
    assert len(ilp_full_zero) >= 4 and len(wbm_empty) >= 2

    log83 = parse_boot83_log(boot83_log_path)
    se, rs = log83["scan_events"], log83["ring_snaps"]
    assert se[1]["freq"] == 2412 and se[2]["freq"] == 2462 and se[3]["freq"] == 2437 and se[4]["type"] == "0x2"
    assert rs[0]["events"] == 13 and rs[1]["events"] == 13 and rs[2]["events"] == 13
    assert rs[4]["events"] == 37 and rs[5]["events"] == 37 and rs[6]["events"] == 38
    assert rs[7]["events"] == 61 and rs[8]["events"] == 61
    assert log83["probe_exit"] == {"bss": 9, "mgmt": 15}
    assert log83["first_non_idle"] == {"dst0_misc": "004080c0", "dst0_hp": "00000018"}
    assert log83["q6peek_after_scan"] == {
        "r2_rx1": "00000038/00000000",
        "r2_rx0": "00000030/00000000",
        "r2_rx3": "00000038/00000000",
        "r2_dst0": "000000b0/00000080",
        "tp_rx0": "00000020",
        "tp_rx1": "00000000",
        "tp_rx3": "00000000",
        "tp_dst0_hp": "000000b0",
    }

    # 2. Data20.msc ID cross-verification
    msc = parse_msc(msc_path)
    assert "aon_pmm_sync_success" in msc[rom_va_to_msc_id(0xF2002670)]
    assert "D_ISR_BUS_REQ" in msc[rom_va_to_msc_id(0xF2002860)] and "D_ISR_RX_OK" in msc[17030]
    assert "whalStopPcuReceive: RX flush failure" in msc[rom_va_to_msc_id(0xF2003400)]
    assert "rx_dest_ring_setup" in msc[rom_va_to_msc_id(0xF2011180)]
    assert "rx_suspend_resume_msg" in msc[rom_va_to_msc_id(0xF2012CB0)]

    # 3. Hexagon v68 disassembly across amss20.bin + Q6 ROM dumps
    amss = amss_path.read_bytes()
    segs = parse_elf_segments(amss)
    rom_1c20200 = w_1c20200_path.read_bytes()
    rom_1e52600 = w_1e52600_path.read_bytes()

    dis_stop = disasm_hexagon(read_va(amss, segs, 0x01368B50, 0x2F0), 0x01368B50, objdump_path)
    assert "call 0x1364dc8" in dis_stop
    assert "immext(#0xf2003400)" in dis_stop
    assert "tstbit(r20,#0x3)" in dis_stop and "r19 = #0x10" in dis_stop

    dis_1c20798 = disasm_hexagon(rom_1c20200[0x01C20798 - 0x01C20200 : 0x01C20A30 - 0x01C20200], 0x01C20798, objdump_path)
    assert "r17 = #0xf" in dis_1c20798
    assert "#-0x7feb" in dis_1c20798 and "#-0x7fff" in dis_1c20798
    assert "tstbit(r2,#0x11)" in dis_1c20798 and "tstbit(r2,#0)" in dis_1c20798 and "!tstbit(r2,#0x18)" in dis_1c20798
    assert "and(r17,#0x1d)" in dis_1c20798 and "and(r17,#0x1b)" in dis_1c20798 and "and(r17,#0x17)" in dis_1c20798

    dis_force = disasm_hexagon(read_va(amss, segs, 0x018D6B3C, 0xD4), 0x018D6B3C, objdump_path)
    assert "call 0x18d6ad8" in dis_force and "call 0x18d6ae0" in dis_force
    assert "call 0x1e53764" in dis_force and "tstbit(r0,#0x1)" in dis_force and "r16 = #0x9" in dis_force

    dis_en_rom = disasm_hexagon(rom_1e52600[0x01E527E0 - 0x01E52600 : 0x01E528B0 - 0x01E52600], 0x01E527E0, objdump_path)
    assert "memw(##0x141a7ac)" in dis_en_rom and "r7 = #0x64" in dis_en_rom
    patch_target = read_u32(amss, segs, 0x0141A7AC)
    assert patch_target == 0x01363AE4, f"Expected 0x01363ae4, got {patch_target:#x}"

    dis_en_ram = disasm_hexagon(read_va(amss, segs, 0x01363AE4, 0xCC), 0x01363AE4, objdump_path)
    assert "immext(#0xe090b000)" in dis_en_ram and "#-0x4fb7" in dis_en_ram
    assert "#-0x7fff" in dis_en_ram and "#-0x7fbf" in dis_en_ram and "r7 = #0x54" in dis_en_ram

    dis_17030 = disasm_hexagon(read_va(amss, segs, 0x013648C0, 0xA0), 0x013648C0, objdump_path)
    assert "##0xe0906078" in dis_17030 and "immext(#0xf2002840)" in dis_17030 and "immext(#0xe0906000)" in dis_17030

    dis_slp = disasm_hexagon(read_va(amss, segs, 0x014C37D4, 0x12C), 0x014C37D4, objdump_path)
    assert "##0xe0b51030" in dis_slp and "##0xe0b900a8" in dis_slp and "immext(#0xf2002640)" in dis_slp

    dis_slp_init = disasm_hexagon(read_va(amss, segs, 0x01819FD0, 0x68), 0x01819FD0, objdump_path)
    assert "immext(#0xe0b90000)" in dis_slp_init and "setbit(#0x8)" in dis_slp_init

    dis_stats = disasm_hexagon(read_va(amss, segs, 0x01850D64, 0x13C), 0x01850D64, objdump_path)
    assert "#0x37c8" in dis_stats and "#0x37a8" in dis_stats and "#0x37cc" in dis_stats

    # 4. Android vs Boot 80 DMAC & dst0 hardware comparison
    h9060 = struct.unpack("<16I", h_906000_path.read_bytes())
    h9090 = struct.unpack("<16I", h_909000_path.read_bytes())
    assert len(h_906000_path.read_bytes()) == 64  # +0x00..+0x3c only; does NOT cover +0x40..+0x7f
    assert h9060[8] == 0x03850CF1 and h9060[12:16] == (0, 0, 0, 0)
    assert h9090[8] == 0x02850CD0 and h9090[12:16] == (0, 0, 0, 0)

    b80_9060 = parse_h2_906000_before_scan(boot80_log_path)
    assert b80_9060[8] == 0x02850CD0, f"Expected Boot80 0x906020=0x02850cd0, got {b80_9060[8]:#x}"
    assert b80_9060[12] == 0x00000002  # 0x906030
    assert b80_9060[13] == 0x0000E000  # 0x906034 D_ISR_BUS_REQ bits 13/14/15
    assert b80_9060[14] == 0x00000000  # 0x906038
    assert b80_9060[15] == 0x00000002  # 0x90603c

    dst0m0 = struct.unpack("<30I", h_dst0m0_path.read_bytes())
    dst0m1 = struct.unpack("<30I", h_dst0m1_path.read_bytes())
    assert dst0m0[4] == 0x028080C0 and dst0m0[11] == 0x0000002B
    assert dst0m1[4] == 0x01C080C0 and dst0m1[11] == 0x00000000

    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "boot83_msgs": len(msgs),
        "wal_rx_burst_seq19": len(wal_rx_seq19),
        "slp_tmr_zero_hits": len(sync_zeros),
        "scan_events": se,
        "ring_snaps": rs,
        "boot83_q6peek": log83["q6peek_after_scan"],
        "boot80_9060_20_3c": [f"{w:08x}" for w in b80_9060[8:16]],
        "android_9060_20_3c": [f"{w:08x}" for w in h9060[8:16]],
        "android_9090_20_3c": [f"{w:08x}" for w in h9090[8:16]],
        "whal_enable_intr_patch": f"{patch_target:#010x}",
        "android_dst0_r0_misc": {"m0": f"{dst0m0[4]:08x}", "m1": f"{dst0m1[4]:08x}"},
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Verify all offline artifacts and disassembly")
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
        print("SELFTEST PASS: msc_va_formula=6 dmac_offsets=5 repo_guard=ok")

    summary: dict[str, Any] = {}
    if args.check:
        objdump_path = resolve_objdump(args.objdump)
        summary = run_check(args.dump, objdump_path)
        print(
            "CHECK PASS: "
            f"msgs={summary['boot83_msgs']}/1608 wal_rx_burst={summary['wal_rx_burst_seq19']} "
            f"slp_tmr_zero={summary['slp_tmr_zero_hits']} "
            f"whal_en_intr={summary['whal_enable_intr_patch']} "
            f"boot80_906020={summary['boot80_9060_20_3c'][0]} "
            f"android_906020={summary['android_9060_20_3c'][0]} "
            f"dst0_r0_misc=004080c0/{summary['android_dst0_r0_misc']['m0']}/{summary['android_dst0_r0_misc']['m1']}"
        )

    if args.out is not None and summary:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"WROTE {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
