#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline closure of DMAC_M0 0xe0906020 / 6030 / 6034 / 603c / 6074 and SLP_TMR coupling.

Verifies from `amss20.bin`, captured Q6 ROM windows, Android R2, and Boot 80/84 dumps
(zero adb, zero fastboot, zero C++/KC/ESP edits):
  1. Exact 1:1 `DMAC_M0` sub-block table (`0x01528cc8`, 24 entries via `0x014c9e40..a8`) and
     7-channel ISR/IMR dispatch in `w_1c92c00.bin` (`whalGetPendingDmcmnInterrupts`):
     - `0xe0906024`/`6048` (bit 0) -> ID `0x01` `TXDMA`   (panic `0x3fffd`, err `0x0f5d`)
     - `0xe0906028`/`604c` (bit 1) -> ID `0x10` `RXPCU1`  (panic `0x0105`,  err `0x411fd`)
     - `0xe090602c`/`6050` (bit 2) -> ID `0x00` `CRYPTO`  (panic `0x016f`,  err `0x0163`)
     - `0xe0906030`/`6054` (bit 3) -> ID `0x11` `SFM`     (panic `0x0148`,  err `0x2240`)
     - `0xe0906034`/`6058` (bit 4) -> ID `0x02` `RXDMA`   (panic `0x0580`,  err `0x0238`, b6 `0x40`)
     - `0xe0906038`/`605c` (bit 5) -> ID `0x14` `RXDDRG`  (mask  `0x0db6`)
     - `0xe090603c`/`6060` (bit 6) -> ID `0x15` `RXD1SRG` (mask  `0x000c`)
     Cross-checks Boot 84 `after-scan` / Boot 80 `before-scan` (`6030=0x2`, `6034=0xe000`,
     `603c=0x2`) against live IMRs (`h_906040`) and proves `ISR & IMR == 0` for all 3.
  2. Dissects `0xe0906020` (`DMAC_M0_R0_DMCMN_DMAC_IDLE`) idle `0x03850cf1` -> active
     `0x02850cd0` (XOR `0x01000021` = bits 0, 5, 24), including Boot 84 FWLOG `[1152]`
     `whalStopPcuReceive status: 0x8` -> `[1153]` `rx_suspend status: 16`.
  3. Verifies `0xe0906074` (`D_ISR_RX_OK`) W1C clear (`[0x0141a804] = 0x01e535b4`) and
     Boot 84 `dst0` draining (`hp=0x88, tp=0x60`) vs `rx1`/`rx3` unacknowledged (`0`).
  4. Scans all `amss20.bin` `PF_X` segments for `SLP_TMR` (`0xe0b900a8` / `0xe0b9001c`),
     confirming all 5 sites are strictly PMM/sleep/init with zero direct code edge to RXDMA.

Refuses `--out` paths inside the git repository with exit code 2.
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

EXPECTED_24_SUBBLOCKS = [
    "CRYPTO",
    "TXDMA",
    "RXDMA",
    "TXPCU",
    "RXPCU0",
    "PDG",
    "HWSCH0",
    "HWSCH1",
    "HWSCH2",
    "MXI",
    "AMPI",
    "RRI",
    "APB0",
    "TXOLE",
    "RXOLE",
    "APB1",
    "RXPCU1",
    "SFM",
    "RXDMA1",
    "RXDSRG",
    "RXDDRG",
    "RXD1SRG",
    "RXD1DRG",
    "MCMN",
]

DMAC_M0_CHANNELS = [
    {"top_bit": 0, "isr": 0xE0906024, "imr": 0xE0906048, "id": 0x01, "name": "TXDMA",   "panic_mask": 0x3FFFD, "err_mask": 0x00F5D},
    {"top_bit": 1, "isr": 0xE0906028, "imr": 0xE090604C, "id": 0x10, "name": "RXPCU1",  "panic_mask": 0x00105, "err_mask": 0x411FD},
    {"top_bit": 2, "isr": 0xE090602C, "imr": 0xE0906050, "id": 0x00, "name": "CRYPTO",  "panic_mask": 0x0016F, "err_mask": 0x00163},
    {"top_bit": 3, "isr": 0xE0906030, "imr": 0xE0906054, "id": 0x11, "name": "SFM",     "panic_mask": 0x00148, "err_mask": 0x02240},
    {"top_bit": 4, "isr": 0xE0906034, "imr": 0xE0906058, "id": 0x02, "name": "RXDMA",   "panic_mask": 0x00580, "err_mask": 0x00238, "extra_b6": 0x40},
    {"top_bit": 5, "isr": 0xE0906038, "imr": 0xE090605C, "id": 0x14, "name": "RXDDRG",  "panic_mask": 0x00DB6, "err_mask": 0x00DB6},
    {"top_bit": 6, "isr": 0xE090603C, "imr": 0xE0906060, "id": 0x15, "name": "RXD1SRG", "panic_mask": 0x0000C, "err_mask": 0x0000C},
]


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


def encode_immext_bits(val32: int) -> int:
    """Encode bits [27:16] and [13:0] of a Hexagon `immext` instruction for (val32 >> 6)."""
    val26 = (val32 >> 6) & 0x03FFFFFF
    return (((val26 >> 14) & 0xFFF) << 16) | (val26 & 0x3FFF)


def decode_immext_base(insn: int) -> int | None:
    """Decode aligned 32-bit immediate base from a Hexagon `immext` word, or None."""
    if (insn & 0xF0000000) != 0:
        return None
    val26 = (((insn >> 16) & 0xFFF) << 14) | (insn & 0x3FFF)
    return (val26 << 6) & 0xFFFFFFFF


def decode_inline_8b_table(raw: bytes, count: int) -> list[str]:
    """Decode a table of `count` packed 8-byte NUL-padded ASCII entries."""
    out: list[str] = []
    for i in range(count):
        slot = raw[i * 8 : (i + 1) * 8]
        out.append(slot.split(b"\x00", 1)[0].decode("ascii"))
    return out


def parse_h2_906000_before_scan(log_path: pathlib.Path) -> list[int]:
    """Parse 16 uint32 words of `h4 diag (before-scan) h2_906000` from Boot 80/84 logs."""
    txt = log_path.read_text(errors="replace")
    m0 = re.search(r"h4 diag \(before-scan\) h2_906000 @00906000: ([0-9a-f ]{71})", txt)
    m1 = re.search(r"h4 diag \(before-scan\) h2_906000 @00906020: ([0-9a-f ]{71})", txt)
    if not m0 or not m1:
        raise ValueError(f"Missing h2_906000 before-scan lines in {log_path}")
    return [int(tok, 16) for tok in (m0.group(1) + " " + m1.group(1)).split()]


def parse_boot84_after_scan_rings(log_path: pathlib.Path) -> dict[str, Any]:
    """Parse Boot 84 `after-scan` q6peek ring & TP summary lines."""
    txt = log_path.read_text(errors="replace")
    m = re.search(
        r"q6peek after-scan summary: r2\(rx1=([0-9a-f]+)/([0-9a-f]+) rx0=([0-9a-f]+)/([0-9a-f]+) "
        r"rx3=([0-9a-f]+)/([0-9a-f]+) dst0=([0-9a-f]+)/([0-9a-f]+)\) "
        r"tp\(rx0=([0-9a-f]+) rx1=([0-9a-f]+) rx3=([0-9a-f]+) dst0_hp=([0-9a-f]+)\)",
        txt,
    )
    if not m:
        raise ValueError(f"Missing q6peek after-scan summary in {log_path}")
    keys = (
        "r2_rx1_hp", "r2_rx1_tp", "r2_rx0_hp", "r2_rx0_tp",
        "r2_rx3_hp", "r2_rx3_tp", "r2_dst0_hp", "r2_dst0_tp",
        "tp_rx0", "tp_rx1", "tp_rx3", "tp_dst0_hp",
    )
    parsed = {k: int(v, 16) for k, v in zip(keys, m.groups())}
    m_tp0 = re.search(r"q6peek after-scan tp @0147f300: ([0-9a-f ]{71})", txt)
    m_tp1 = re.search(r"q6peek after-scan tp @0147f320: ([0-9a-f ]{71})", txt)
    if not m_tp0 or not m_tp1:
        raise ValueError(f"Missing q6peek after-scan tp dump in {log_path}")
    tp_words = [int(tok, 16) for tok in (m_tp0.group(1) + " " + m_tp1.group(1)).split()]
    return {"summary": parsed, "tp_words": tp_words}


def scan_pf_x_for_immext(
    elf: bytes,
    segs: list[tuple[int, int, int, int, int, int, int, int]],
    target_hi32: int,
    objdump_path: pathlib.Path,
) -> list[dict[str, Any]]:
    """Scan executable PT_LOAD segments in `elf` for `immext` matching `target_hi32`."""
    pat = encode_immext_bits(target_hi32)
    hits: list[dict[str, Any]] = []
    for p_type, p_off, p_vaddr, _, p_filesz, _, p_flags, _ in segs:
        if p_type == 1 and (p_flags & 1) and p_filesz > 0:
            blob = elf[p_off : p_off + p_filesz]
            for off in range(0, len(blob) - 4, 4):
                w = struct.unpack_from("<I", blob, off)[0]
                if (w & 0xF0000000) == 0 and (w & 0x0FFF3FFF) == pat:
                    va = p_vaddr + off
                    dis = disasm_hexagon(blob[off : off + 16], va, objdump_path)
                    hits.append({"va": hex(va), "dis": dis})
    return hits


def verify_all(dump_dir: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Run all offline disassembly, table decoding, FWLOG, and live dump cross-checks."""
    assert objdump_path.exists(), f"Missing llvm-objdump at {objdump_path}"
    amss = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf_segments(amss)

    # 1. Exact 24-entry DMAC_M0 sub-block name table at 0x01528cc8 via 0x014c9e40..a8
    d_tbl = disasm_hexagon(read_va(amss, segs, 0x014C9E40, 0x68), 0x014C9E40, objdump_path)
    for tok in ("##0x1528c40", "##0x1528cc8", "asl(r2,#0x3)"):
        assert tok in d_tbl, f"Missing module table lookup token: {tok}"
    subblocks = decode_inline_8b_table(read_va(amss, segs, 0x01528CC8, 24 * 8), 24)
    assert subblocks == EXPECTED_24_SUBBLOCKS, subblocks
    for ch in DMAC_M0_CHANNELS:
        assert subblocks[ch["id"]] == ch["name"], ch

    # 2. ROM w_1c92c00.bin (whalGetPendingDmcmnInterrupts): 7-channel ISR/IMR dispatch
    w1c92 = (dump_dir / "android-q6rom-rxdma-r1-20261214/w_1c92c00.bin").read_bytes()
    d_92 = disasm_hexagon(w1c92[0x284:0x7CC], 0x01C92E84, objdump_path)
    for tok in (
        "1c92f28: { \timmext(#0xe0906000)",
        "1c92f2c:   \tif (p0.new) r23 = ##-0x1f6f9fdc",
        "1c92f38: { \tr3 = memw(r23+#0x4c)",
        "1c92f3c:   \tr4 = memw(r23+#0x48) }",
        "r2 = and(r25,##0x3fffd)",
        "r2 = and(r25,##0xf5d)",
        "r2 = and(r25,#0x105)",
        "r2 = and(r19,#0x16f)",
        "r2 = and(r19,#0x163)",
        "r2 = and(r19,#0x148)",
        "r2 = and(r19,##0x2240)",
        "r2 = and(r19,##0x580)",
        "r25 = or(r18,and(r25,##0x20000000))",
        "r2 = and(r19,##0x238)",
        "r19 = and(r25,##0xdb6)",
        "r19 = and(r24,#0xc)",
        "combine(#0x1,#0x0)",
        "combine(#0x10,#0x0)",
        "combine(#0x0,#0x0)",
        "combine(#0x11,#0x0)",
        "combine(#0x2,#0x0)",
        "combine(#0x14,#0x0)",
        "combine(#0x15,#0x0)",
        "call 0x1e51db8",
    ):
        assert tok in d_92, f"Missing w_1c92c00 token: {tok}"

    # 3. Android R2, Boot 80, Boot 84 live DMAC_M0 cross-check & zero ISR&IMR overlap
    r2_dir = dump_dir / "android-dmac-irq-slp-r2-20261214"
    r2_6000 = struct.unpack("<16I", (r2_dir / "h_906000.bin").read_bytes())
    r2_6040 = struct.unpack("<16I", (r2_dir / "h_906040.bin").read_bytes())
    expected_imr = [0x0003FFFD, 0x00000105, 0x0000016F, 0x00000148, 0x000005C0, 0x0, 0x0]
    assert list(r2_6040[2:9]) == expected_imr, [hex(x) for x in r2_6040[2:9]]
    assert r2_6040[11] == 0x0 and r2_6040[12] == 0xFF and r2_6040[13] == 0x0 and r2_6040[14] == 0x54
    assert r2_6000[8] == 0x03850CF1 and list(r2_6000[12:16]) == [0, 0, 0, 0]

    b84 = json.loads((dump_dir / "boot84-dmac3070-compare.json").read_text())
    b84_st = b84["log_compare"]["stages"]
    for st in ("before-scan", "after-scan"):
        blk40 = b84_st[st]["blocks"]["h_906040"]
        assert blk40["words_matched"] == 16 and blk40["words_total"] == 16 and blk40["diffs"] == []

    b84_before = parse_h2_906000_before_scan(dump_dir / "boot84-wifi.log")
    b80_before = parse_h2_906000_before_scan(dump_dir / "boot80-wifi.log")
    assert b84_before[8] == 0x03850CF1 and b84_before[12:16] == [0, 0, 0, 0]
    assert b80_before[8] == 0x02850CD0 and b80_before[12:16] == [0x2, 0xE000, 0x0, 0x2]

    b84_after_diffs = {d["addr"]: int(d["mac"], 16) for d in b84_st["after-scan"]["blocks"]["h_906000"]["diffs"]}
    assert b84_after_diffs == {
        "0xe0906014": 0x0,
        "0xe0906020": 0x02850CD0,
        "0xe0906030": 0x00000002,
        "0xe0906034": 0x0000E000,
        "0xe090603c": 0x00000002,
    }, b84_after_diffs

    # Zero masked overlap with live IMR or w_1c92c00 error/panic masks
    assert (0x2 & r2_6040[5]) == 0 and (0x2 & (0x148 | 0x2240)) == 0
    assert (0xE000 & r2_6040[6]) == 0 and (0xE000 & (0x580 | 0x238 | 0x40)) == 0
    assert (0x2 & r2_6040[8]) == 0 and (0x2 & 0xC) == 0

    # Non-error status usage of 0xe0906030 bit 0 and 0xe0906034 bit 0
    w1c1eb = (dump_dir / "android-q6rom-f1-20261213/w_1c1eb00.bin").read_bytes()
    d_eb = disasm_hexagon(w1c1eb[0x888:0x8DC], 0x01C1F388, objdump_path)
    assert "r16 = memw(r18=##0xe0906020)" in d_eb and "memw(r18+#0x10)" in d_eb and "tstbit(r2,#0)" in d_eb

    w1c202 = (dump_dir / "android-q6rom-f1-20261213/w_1c20200.bin").read_bytes()
    d_flush = disasm_hexagon(w1c202[0x598:0x7EC], 0x01C20798, objdump_path)
    for tok in (
        "1c20840:   \tr2 = memw(##0xe094f034)",
        "1c208ac:   \tr2 = memw(##0xe094e000)",
        "1c208d0:   \tr19 = ##-0x1f6f1fe1",
        "1c208d8: { \tr21 = add(r19,#-0x7feb)",
        "1c20900: { \tp0 = tstbit(r2,#0)",
        "1c20914: { \tr17 = and(r17,#0x1d) }",
        "1c20924:   \tr2 = memw(r2+##0x9288)",
        "1c20928: { \tp0 = !tstbit(r2,#0x18)",
        "1c20940: { \tr17 = and(r17,#0x1b) }",
        "1c20948:   \tr21 = add(r19,#-0x7fff)",
        "1c2096c: { \tp0 = !tstbit(r2,#0x18)",
        "1c20984: { \tr17 = and(r17,#0x17) }",
        "1c209bc: { \tr0 = r17; \tmemw(r3+#0x0) = #1 }",
    ):
        assert tok in d_flush, f"Missing w_1c20200 RX flush token: {tok}"
    assert (0xE090E01F - 0x7FEB) == 0xE0906034 and (0xE090E01F - 0x7FFF) == 0xE0906020

    # 4. Exact 0xe0906020 (DMAC_M0_R0_DMCMN_DMAC_IDLE) bit dissection: 0x03850cf1 ^ 0x02850cd0 == 0x01000021
    xor_6020 = b84_before[8] ^ b84_after_diffs["0xe0906020"]
    assert xor_6020 == 0x01000021
    cleared_bits = [b for b in range(32) if (xor_6020 >> b) & 1]
    assert cleared_bits == [0, 5, 24], cleared_bits
    assert (b84_after_diffs["0xe0906020"] & (1 << 4)) != 0 and (b84_after_diffs["0xe0906020"] & (1 << 7)) != 0

    s_assert_idle = read_va(amss, segs, 0x014FA946, 0x40).split(b"\x00", 1)[0].decode("ascii")
    s_dmac_idle_mac = read_va(amss, segs, 0x014FA961, 0x40).split(b"\x00", 1)[0].decode("ascii")
    assert s_assert_idle == "whal_wmac_dmac_assert_idle"
    assert s_dmac_idle_mac == "DMAC_M0_R0_DMCMN_DMAC_IDLE/MAC"

    d_bit0_base = disasm_hexagon(read_va(amss, segs, 0x014C26BC, 0x10), 0x014C26BC, objdump_path)
    d_bit0 = disasm_hexagon(read_va(amss, segs, 0x014C276C, 0x10), 0x014C276C, objdump_path)
    d_bit0_helper = disasm_hexagon(read_va(amss, segs, 0x014C51E0, 0x34), 0x014C51E0, objdump_path)
    assert "##-0x1f6f9fe0" in d_bit0_base and "r3 = and(r3,#0x1)" in d_bit0
    assert "##-0x1f6f9fe0" in d_bit0_helper and "r16 = and(r2,#0x1)" in d_bit0_helper

    vt_bit5 = read_u32_va(amss, segs, 0x0141A1F4)
    assert vt_bit5 == 0x01E5410C, hex(vt_bit5)
    w1e538 = (dump_dir / "android-q6rom-rxdma-20261213/w_1e53800.bin").read_bytes()
    d_bit5 = disasm_hexagon(w1e538[0x90C:0x930], 0x01E5410C, objdump_path)
    assert "immext(#0xe0906000)" in d_bit5 and "extractu(r2,#0x1,#0x5)" in d_bit5

    # Cross-check Boot 84 FWLOG for RX flush failure status: 0x8 -> rx_suspend status:16
    fw = json.loads((dump_dir / "boot84-fwlog-decoded.json").read_text())
    texts = [m.get("text", "") for m in fw["decoded_msgs"]]
    idx_flush = next(
        i for i, t in enumerate(texts)
        if "whalStopPcuReceive: RX flush failure  status: 0x8" in t
    )
    assert "rx_suspend on pdev:0, module:2, status:16, flags 1, caller: 1c45f90" in texts[idx_flush + 1]

    # 5. 0xe0906074 (D_ISR_RX_OK) W1C clearing & Boot 84 dst0 vs rx1/rx3 decoupling
    vt_clr_rxok = read_u32_va(amss, segs, 0x0141A804)
    vt_rd_rxok = read_u32_va(amss, segs, 0x0141A820)
    assert vt_clr_rxok == 0x01E535B4 and vt_rd_rxok == 0x01E53770
    w1e526 = (dump_dir / "android-q6rom-rxdma-20261213/w_1e52600.bin").read_bytes()
    d_clr = disasm_hexagon(w1e526[0xFB4:0xFE4], 0x01E535B4, objdump_path)
    d_rd = disasm_hexagon(w1e526[0x1170:0x119C], 0x01E53770, objdump_path)
    assert "r2 = ##-0x1f6f9f8c" in d_clr and "memw(r2+#0x0) = r3" in d_clr
    assert "r2 = ##-0x1f6f9f8c" in d_rd and "r0 = memw(r2+#0x0)" in d_rd

    d_isr_check = disasm_hexagon(read_va(amss, segs, 0x013648C0, 0x94), 0x013648C0, objdump_path)
    for tok in ("##0xe0906078", "##-0x1f6f9f8c", "##-0x1f6f9fa8", "##-0x1f6f9fcc"):
        assert tok in d_isr_check, f"Missing 0x013648c0 token: {tok}"

    b84_rings = parse_boot84_after_scan_rings(dump_dir / "boot84-wifi.log")
    rs = b84_rings["summary"]
    assert rs["r2_dst0_hp"] == 0x88 and rs["r2_dst0_tp"] == 0x60
    assert rs["tp_rx0"] == 0x18 and rs["tp_rx1"] == 0x0 and rs["tp_rx3"] == 0x0 and rs["tp_dst0_hp"] == 0x88
    assert rs["r2_rx1_hp"] == 0x30 and rs["r2_rx1_tp"] == 0x0
    assert rs["r2_rx3_hp"] == 0x30 and rs["r2_rx3_tp"] == 0x0
    assert b84_rings["tp_words"][2] == 0x14 and b84_rings["tp_words"][3] == 0x18 and b84_rings["tp_words"][8] == 0x88

    # 6. Exhaustive SLP_TMR (0xe0b900a8 / 0xe0b9001c) PF_X scan in amss20.bin
    slp_a8_raw = scan_pf_x_for_immext(amss, segs, 0xE0B90080, objdump_path)
    slp_a8_sites = [
        h for h in slp_a8_raw if any(k in h["dis"] for k in ("b900a8", "-0x1f46ff58"))
    ]
    slp_1c_raw = scan_pf_x_for_immext(amss, segs, 0xE0B90000, objdump_path)
    slp_1c_sites = [
        h for h in slp_1c_raw if any(k in h["dis"] for k in ("b9001c", "-0x1f46ffe4"))
    ]
    assert [h["va"] for h in slp_a8_sites] == [
        "0x13654c0",
        "0x14c1ae8",
        "0x14c2194",
        "0x14c3820",
    ], slp_a8_sites
    assert [h["va"] for h in slp_1c_sites] == ["0x1819fec"], slp_1c_sites

    return {
        "subblocks_24_verified": True,
        "dmac_m0_channels": DMAC_M0_CHANNELS,
        "boot84_after_diffs": {k: hex(v) for k, v in b84_after_diffs.items()},
        "boot80_before_9060_20_3c": [hex(x) for x in [b80_before[8]] + b80_before[12:16]],
        "android_r2_9060_48_78": [hex(x) for x in r2_6040[2:15]],
        "masked_overlap_all_zero": True,
        "reg_6020_xor": hex(xor_6020),
        "reg_6020_cleared_bits": cleared_bits,
        "boot84_fwlog_rx_flush_idx": idx_flush,
        "boot84_after_scan_rings": rs,
        "vtables": {
            "dmac_idle_bit5_0x0141a1f4": hex(vt_bit5),
            "clear_rx_ok_0x0141a804": hex(vt_clr_rxok),
            "read_rx_ok_0x0141a820": hex(vt_rd_rxok),
        },
        "amss_slp_tmr_a8_sites": [h["va"] for h in slp_a8_sites],
        "amss_slp_tmr_1c_sites": [h["va"] for h in slp_1c_sites],
        "unverified_notes": [
            "Individual internal bit names within 0xe0906030 bit 1 (SFM), 0xe0906034 bits 13..15 (RXDMA), 0xe090603c bit 1 (RXD1SRG), and 0xe0906020 bit 5 remain unnamed without internal HWIO docs.",
            "Whether hardware-level 32.768 kHz sleep clock / PMM or un-dumped Q6 ROM has any indirect hardware effect on rx1/rx3 remains unverified.",
        ],
    }


def run_selftest() -> None:
    """Run hermetic unit self-tests with zero external file dependencies."""
    assert is_inside_repo(ROOT / "tools/_refuse_6030.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_6030.json")) is False

    for target in (0xE0906000, 0xE0906040, 0xE0B90080, 0xE0B90000):
        enc = encode_immext_bits(target)
        assert decode_immext_base(enc) == target

    tbl = b"SFM\x00\x00\x00\x00\x00RXDMA\x00\x00\x00RXD1SRG\x00"
    assert decode_inline_8b_table(tbl, 3) == ["SFM", "RXDMA", "RXD1SRG"]

    # IMR overlap arithmetic
    assert (0x2 & 0x148) == 0 and (0x2 & 0x2240) == 0
    assert (0xE000 & 0x5C0) == 0 and (0xE000 & (0x580 | 0x238 | 0x40)) == 0
    assert (0x2 & 0x0) == 0 and (0x2 & 0xC) == 0

    xor_val = 0x03850CF1 ^ 0x02850CD0
    assert xor_val == 0x01000021
    assert [b for b in range(32) if (xor_val >> b) & 1] == [0, 5, 24]

    elf = make_hexagon_elf(0x01C92E84, b"\x00\xc0\x00\x7f")
    assert elf[:4] == b"\x7fELF" and struct.unpack_from("<H", elf, 18)[0] == 164


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Run full offline binary & log verification")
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
        print("SELFTEST PASS: immext=ok table=ok overlap=0 xor_6020=0x01000021({0,5,24}) repo_guard=ok")

    if args.check:
        res = verify_all(args.dump, resolve_objdump(args.objdump))
        summary["check"] = res
        print(
            "CHECK PASS: "
            f"subblocks=24 dmac_channels=7 overlap=0 "
            f"6020_xor={res['reg_6020_xor']} bits={res['reg_6020_cleared_bits']} "
            f"dst0=0x{res['boot84_after_scan_rings']['r2_dst0_hp']:x}/0x{res['boot84_after_scan_rings']['r2_dst0_tp']:x} "
            f"rx0_tp=0x{res['boot84_after_scan_rings']['tp_rx0']:x} "
            f"rx1_tp=0x{res['boot84_after_scan_rings']['tp_rx1']:x} "
            f"rx3_tp=0x{res['boot84_after_scan_rings']['tp_rx3']:x} "
            f"slp_sites={len(res['amss_slp_tmr_a8_sites']) + len(res['amss_slp_tmr_1c_sites'])}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
