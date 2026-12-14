#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Candidate R4 Android active-burst + RXDMA R0 + Q6 ROM verifier.

Verifies:
  1. Capture integrity for `../muyu-private-dump/android-rxdma-r4-20261214/`
     (31/31 reads, 12,716 B, `rc=0`, zero hard/soft alerts, `wifi_ok=True`,
     `probe_hi == probe_hi_end`, `h_probe == h_probe_end == 0x09249249`,
     `macos_esp` unchanged Pre==Post, and `SHA256SUMS` match).
  2. Live Android active-traffic burst `t0 -> t1` (`s_tp_t0`/`t1`, `DMAC_M0`/`M1`
     `6020..3c`/`9020..3c`/`6074`/`9074`, `rx0/1/3/dst0` `R0_RING_MISC`):
     - `dst0.m0` `LOOP_CNT` `6 -> 9` (`0x018080c0 -> 0x024080c0`), `0x0f8 -> 0x0c0`
       (`Δdst0 = 0x2c8` B = 178 descriptors, `mod 0x40 = 0x32`).
     - `rx1.m0` (`0x26 -> 0x18`) & `rx3.m0` (`0x3e -> 0x30`) both obey
       `Δrx1 == Δrx3 == Δ(dst0/4) (mod 0x40) == 0x32`.
     - `DMAC_M0`/`M1` `+0x20 == 0x03850cf1` and `+0x30/+0x34/+0x3c/+0x74 == 0`
       at both `t0` & `t1`; all `rx0/1/3` `R0_RING_MISC == 0x000080c0`.
  3. Missing RXDMA `R0` baselines: `WBM2RXDMA_LINK` (`0xe0942438`),
     `RXDMA2REO_CMD` (`0xe09425a0`), and `RXDMA_ERR_DST` (`0xe0942618`).
  4. Hexagon v68 disassembly of `w_1c4cc00.bin` (`0x01c4cdc4` & `0x01c4cf2c`
     software ring cleanup/poll + `0x01c4d0e0 -> 0x014c40a0`), `w_1c4e400.bin`
     (`0x01c4e7bc` `dst0` drain worker), `w_1e51800.bin` (`0x01e51db8 -> [0x0141a788]`
     `= 0x01e51dc4` DMAC/UMAC IRQ dispatcher & logger), and `w_1c92c00.bin` `16` calls.

Supports `--selftest`, `--check`, `--dump`, `--objdump`, and `--out` (refuses
paths inside git repo with exit code 2). Zero adb, zero flashing.
"""

from __future__ import annotations

import argparse
import hashlib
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
EXPECTED_PROBE_SHA = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
EXPECTED_ESP_SHA = "f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a"

TP_OFFSETS: tuple[tuple[int, str], ...] = (
    (0x0C, "rx0.m0"),
    (0x10, "word_310"),
    (0x14, "rx0.m1"),
    (0x18, "rx1.m0"),
    (0x1C, "rx3.m0"),
    (0x20, "dst0.m0"),
    (0x24, "rx1.m1"),
    (0x28, "rx3.m1"),
    (0x2C, "dst0.m1"),
    (0x38, "rx2.m0"),
    (0x3C, "rx2.m1"),
)


def resolve_objdump(explicit: pathlib.Path | None) -> pathlib.Path:
    """Resolve llvm-objdump executable path."""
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


def make_hexagon_elf(vaddr: int, code: bytes) -> bytes:
    """Build minimal 32-bit little-endian Hexagon ELF wrapping a raw binary blob."""
    ehdr_size = 52
    phdr_size = 32
    off = ehdr_size + phdr_size
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01\x00" + b"\x00" * 8,
        2,
        164,  # EM_HEXAGON
        1,
        vaddr,
        ehdr_size,
        0,
        0,
        ehdr_size,
        phdr_size,
        1,
        0,
        0,
        0,
    )
    phdr = struct.pack("<8I", 1, off, vaddr, vaddr, len(code), len(code), 5, 4)
    return ehdr + phdr + code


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
    """Parse key=value metadata files."""
    out: dict[str, str] = {}
    for ln in path.read_text(errors="replace").splitlines():
        if "=" in ln:
            k, _, v = ln.partition("=")
            out[k.strip()] = v.strip()
    return out


def read_u32_words(path: pathlib.Path) -> tuple[int, ...]:
    """Read little-endian uint32 words from a binary file."""
    data = path.read_bytes()
    assert len(data) % 4 == 0, f"Unaligned binary size: {path}"
    return struct.unpack(f"<{len(data) // 4}I", data)


def load_amss_segments(amss_path: pathlib.Path) -> list[tuple[int, int, int, bytes]]:
    """Load PT_LOAD segments from amss20.bin ELF."""
    raw = amss_path.read_bytes()
    (phoff,) = struct.unpack("<I", raw[0x1C:0x20])
    phentsz, phnum = struct.unpack("<HH", raw[0x2A:0x2E])
    segs: list[tuple[int, int, int, bytes]] = []
    for i in range(phnum):
        off = phoff + i * phentsz
        ptype, p_offset, p_vaddr, _, p_filesz, _, _, _ = struct.unpack("<8I", raw[off : off + 32])
        if ptype == 1 and p_filesz > 0:
            segs.append((p_vaddr, p_vaddr + p_filesz, p_offset, raw[p_offset : p_offset + p_filesz]))
    return segs


def read_amss_va(segs: list[tuple[int, int, int, bytes]], va: int, length: int) -> bytes:
    """Read bytes from an amss20.bin virtual address."""
    for s, e, _, buf in segs:
        if s <= va and va + length <= e:
            rel = va - s
            return buf[rel : rel + length]
    raise KeyError(f"VA 0x{va:08x}+{length:#x} not found in amss20.bin")


def verify_capture_integrity(r4_dir: pathlib.Path) -> dict[str, Any]:
    """Verify all 31 R4 reads, zero alerts, sentinels, ESP hash, and SHA256SUMS."""
    manifest = json.loads((r4_dir / "manifest.json").read_text())
    assert len(manifest) == 31, f"Expected 31 reads, got {len(manifest)}"
    total_bytes = 0
    for e in manifest:
        assert e["rc"] == 0, f"Non-zero rc in {e}"
        assert e["got_len"] == e["len"], f"Short read in {e}"
        assert not e["hard_alerts"], f"Hard alerts in {e}"
        assert not e["soft_alerts"], f"Soft alerts in {e}"
        assert e["wifi_ok"] is True, f"wifi_ok=False in {e}"
        raw = (r4_dir / f"{e['name']}.bin").read_bytes()
        assert len(raw) == e["len"], f"Size mismatch on disk for {e['name']}"
        sha = hashlib.sha256(raw).hexdigest()
        assert sha == e["sha256"], f"SHA mismatch for {e['name']}"
        total_bytes += len(raw)
    assert total_bytes == 12716, f"Expected 12716 B, got {total_bytes}"

    probe_sha = hashlib.sha256((r4_dir / "probe_hi.bin").read_bytes()).hexdigest()
    probe_end_sha = hashlib.sha256((r4_dir / "probe_hi_end.bin").read_bytes()).hexdigest()
    assert probe_sha == EXPECTED_PROBE_SHA
    assert probe_end_sha == EXPECTED_PROBE_SHA
    assert struct.unpack("<I", (r4_dir / "h_probe.bin").read_bytes())[0] == 0x09249249
    assert struct.unpack("<I", (r4_dir / "h_probe_end.bin").read_bytes())[0] == 0x09249249

    pre_kv = parse_kv(r4_dir / "props-pre.txt")
    post_kv = parse_kv(r4_dir / "props-post.txt")
    assert pre_kv.get("device") == "muyu" and pre_kv.get("slot") == "_a"
    assert post_kv.get("slot") == "_a" and post_kv.get("boot_completed") == "1"
    assert pre_kv.get("macos_esp") == EXPECTED_ESP_SHA
    assert post_kv.get("macos_esp") == EXPECTED_ESP_SHA

    sums_lines = [ln.strip() for ln in (r4_dir / "SHA256SUMS").read_text().splitlines() if ln.strip()]
    assert len(sums_lines) == 31, f"Expected 31 SHA256SUMS entries, got {len(sums_lines)}"
    for ln in sums_lines:
        digest, fname = ln.split(None, 1)
        assert hashlib.sha256((r4_dir / fname).read_bytes()).hexdigest() == digest

    return {
        "reads": len(manifest),
        "total_bytes": total_bytes,
        "probe_hi_sha256": probe_sha,
        "macos_esp_sha256": post_kv["macos_esp"],
        "esp_unchanged": True,
        "hard_alerts": 0,
        "soft_alerts": 0,
    }


def verify_active_burst(r4_dir: pathlib.Path) -> dict[str, Any]:
    """Verify live HyperOS t0->t1 active RX burst across s_tp_area, DMAC_M0/M1, and R0_RING_MISC."""
    tp0 = read_u32_words(r4_dir / "s_tp_t0.bin")
    tp1 = read_u32_words(r4_dir / "s_tp_t1.bin")
    tp_cmp = {
        label: {"t0": hex(tp0[off // 4]), "t1": hex(tp1[off // 4])}
        for off, label in TP_OFFSETS
    }

    dst0_misc0 = read_u32_words(r4_dir / "h_dst0_m0_misc_t0.bin")[0]
    dst0_misc1 = read_u32_words(r4_dir / "h_dst0_m0_misc_t1.bin")[0]
    loop0 = (dst0_misc0 >> 22) & 0xF
    loop1 = (dst0_misc1 >> 22) & 0xF
    assert dst0_misc0 == 0x018080C0 and loop0 == 6
    assert dst0_misc1 == 0x024080C0 and loop1 == 9

    dst0_tp0 = tp0[0x20 // 4]
    dst0_tp1 = tp1[0x20 // 4]
    lin0 = loop0 * 0x100 + dst0_tp0
    lin1 = loop1 * 0x100 + dst0_tp1
    delta_dst_bytes = lin1 - lin0
    assert delta_dst_bytes > 0 and delta_dst_bytes % 4 == 0
    delta_dst_desc = delta_dst_bytes // 4
    delta_dst_mod40 = delta_dst_desc % 0x40
    assert delta_dst_bytes == 0x2C8 and delta_dst_desc == 178 and delta_dst_mod40 == 0x32

    rx0_d = (tp1[0x0C // 4] - tp0[0x0C // 4]) % 0x40
    rx1_d = (tp1[0x18 // 4] - tp0[0x18 // 4]) % 0x40
    rx3_d = (tp1[0x1C // 4] - tp0[0x1C // 4]) % 0x40
    assert rx1_d == delta_dst_mod40 == 0x32
    assert rx3_d == delta_dst_mod40 == 0x32
    assert tp1[0x38 // 4] - tp0[0x38 // 4] == 8

    # m1 remained static during the burst
    for off in (0x14, 0x24, 0x28, 0x2C, 0x3C):
        assert tp0[off // 4] == tp1[off // 4]

    dmac_words: dict[str, dict[str, str]] = {}
    for tag in ("906000_t0", "906000_t1", "909000_t0", "909000_t1"):
        w = read_u32_words(r4_dir / f"h_{tag}.bin")
        assert w[0x20 // 4] == 0x03850CF1, f"{tag} +20 = {w[8]:#x}"
        assert w[0x30 // 4] == 0 and w[0x34 // 4] == 0 and w[0x3C // 4] == 0
        rx_ok = read_u32_words(r4_dir / f"h_{tag[:4]}74_{tag[-2:]}.bin")[0]
        assert rx_ok == 0
        dmac_words[tag] = {
            "dmac_idle_20": hex(w[8]),
            "sfm_30": hex(w[12]),
            "rxdma_34": hex(w[13]),
            "rxd1srg_3c": hex(w[15]),
            "d_isr_rx_ok_74": hex(rx_ok),
        }

    misc_names = (
        "h_rx0_m0_misc_t0",
        "h_rx0_m0_misc_t1",
        "h_rx1_m0_misc_t0",
        "h_rx1_m0_misc_t1",
        "h_rx3_m0_misc_t0",
        "h_rx3_m0_misc_t1",
        "h_rx0_m1_misc_t1",
        "h_rx1_m1_misc_t1",
        "h_rx3_m1_misc_t1",
    )
    for mname in misc_names:
        val = read_u32_words(r4_dir / f"{mname}.bin")[0]
        assert val == 0x000080C0, f"{mname} expected 0x000080c0, got {val:#x}"

    return {
        "tp_t0_t1": tp_cmp,
        "dst0_m0_misc_t0": hex(dst0_misc0),
        "dst0_m0_misc_t1": hex(dst0_misc1),
        "delta_dst0_bytes": hex(delta_dst_bytes),
        "delta_dst0_descs": delta_dst_desc,
        "delta_mod40": {
            "dst0_div4": hex(delta_dst_mod40),
            "rx0_m0": hex(rx0_d),
            "rx1_m0": hex(rx1_d),
            "rx3_m0": hex(rx3_d),
        },
        "dmac_m0_m1": dmac_words,
        "all_rx_src_misc_eq_0x80c0": True,
    }


def verify_r0_baselines(r4_dir: pathlib.Path) -> dict[str, Any]:
    """Verify WBM2RXDMA_LINK, RXDMA2REO_CMD, and RXDMA_ERR_DST R0 baselines."""
    wbm = read_u32_words(r4_dir / "h_r0_wbm2rxdma_link.bin")
    cmd = read_u32_words(r4_dir / "h_r0_rxdma2reo_cmd.bin")
    err = read_u32_words(r4_dir / "h_r0_rxdma_err_dst.bin")
    assert len(wbm) == 30 and len(cmd) == 30 and len(err) == 30

    assert wbm[0x0C // 4] == 0x00280056
    assert wbm[0x10 // 4] == 0x000080C3
    assert wbm[0x1C // 4] == 0x00A3709C  # TP_ADDR 0xe0a3709c
    assert wbm[0x3C // 4] == 0x00000001
    assert wbm[0x40 // 4] == 0x00000003
    assert wbm[0x44 // 4] == 0x0000002A

    assert cmd[0x0C // 4] == 0x01F80000
    assert cmd[0x10 // 4] == 0x028080C3
    assert cmd[0x14 // 4] == 0x00A3B000  # HP_ADDR 0xe0a3b000
    assert cmd[0x2C // 4] == 0x00000073

    assert err[0x00 // 4] == 0x9B540000 and err[0x04 // 4] == 0x00200000
    assert err[0x0C // 4] == 0x1FF80000
    assert err[0x10 // 4] == 0x000080C0
    assert err[0x24 // 4] == 0x00010008 and err[0x28 // 4] == 0x00010000

    return {
        "wbm2rxdma_link_e0942438": {
            "size": hex(wbm[3]),
            "misc": hex(wbm[4]),
            "tp_addr": hex(wbm[7]),
            "w3c_w40_w44": [hex(wbm[15]), hex(wbm[16]), hex(wbm[17])],
        },
        "rxdma2reo_cmd_e09425a0": {
            "size": hex(cmd[3]),
            "misc": hex(cmd[4]),
            "hp_addr": hex(cmd[5]),
            "w2c": hex(cmd[11]),
        },
        "rxdma_err_dst_e0942618": {
            "base_lsb_msb": [hex(err[0]), hex(err[1])],
            "size": hex(err[3]),
            "misc": hex(err[4]),
            "batch_timer_24_28": [hex(err[9]), hex(err[10])],
        },
    }


def verify_rom_disasm(dump_root: pathlib.Path, objdump_path: pathlib.Path) -> dict[str, Any]:
    """Disassemble and assert R4 Q6 ROM windows and amss20/w_1c92c00 links."""
    r4_dir = dump_root / "android-rxdma-r4-20261214"
    segs = load_amss_segments(dump_root / "os4040/firmware/kiwi/amss20.bin")

    # 1. w_1c4cc00.bin [0x01c4cdc4..0x01c4d188]
    w_cc = (r4_dir / "w_1c4cc00.bin").read_bytes()
    d_cc = disasm_hexagon(w_cc[0x1C4 : 0x588], 0x01C4CDC4, objdump_path)
    for tok in (
        "call 0x1c1e824",
        "r20 = #0x7",
        "r16 = add(r16,#0x78)",
        "call 0x1c4a094",
        "r19 = #0x5",
        "call 0x1c1ed34",
        "call 0x1c4d054",
        "r2 = #0x2710",
        "call 0x14c40a0",
        "call 0x1e54100",
    ):
        assert tok in d_cc, f"Missing {tok!r} in w_1c4cc00 slice"
    assert not re.search(r"0xe09[0-9a-f]{5}", d_cc, re.I), "Unexpected 0xe09xxxxx in w_1c4cc00 slice"

    # 2. w_1c4e400.bin [0x01c4e7bc..0x01c4e8e0]
    w_e4 = (r4_dir / "w_1c4e400.bin").read_bytes()
    d_e4 = disasm_hexagon(w_e4[0x3BC : 0x4E0], 0x01C4E7BC, objdump_path)
    for tok in (
        "call 0x1c1ed34",
        "call 0x1e54e60",
        "call 0x1c4be44",
        "0x151e298",
        "0x151e29c",
        "call 0x1e55cf4",
        "call 0x1e553ac",
    ):
        assert tok in d_e4, f"Missing {tok!r} in w_1c4e400 slice"
    assert not re.search(r"0xe09[0-9a-f]{5}", d_e4, re.I), "Unexpected 0xe09xxxxx in w_1c4e400 slice"

    # 3. w_1e51800.bin [0x01e51c88..0x01e51f24] (covers [0x0141a784] & 0x01e51db8 -> 0x01e51dc4)
    w_51 = (r4_dir / "w_1e51800.bin").read_bytes()
    d_51 = disasm_hexagon(w_51[0x488 : 0x724], 0x01E51C88, objdump_path)
    for tok in (
        "0xe0a40034",
        "0x141a788",
        "1e51db8:",
        "jumpr r7",
        "1e51dc4:",
        "call 0x1e2dab4",
        "0x1405006",
        "call 0x1e48884",
    ):
        assert tok in d_51, f"Missing {tok!r} in w_1e51800 slice"

    # 4. amss20.bin [0x0141a784..0x0141a79c] pointers and 0x014c40a0 logger
    slots = struct.unpack("<6I", read_amss_va(segs, 0x0141A784, 24))
    assert slots == (0x01E51C88, 0x01E51DC4, 0x01E51F24, 0x01E520F0, 0x014BEFAC, 0x01E525E4)

    d_log = disasm_hexagon(read_amss_va(segs, 0x014C40A0, 0x5C), 0x014C40A0, objdump_path)
    assert "0xe0906020" in d_log and "0xe0943040" in d_log and "0x1564308" in d_log

    # 5. w_1c92c00.bin 16 calls to 0x01e51db8
    w_c9 = (dump_root / "android-q6rom-rxdma-r1-20261214/w_1c92c00.bin").read_bytes()
    d_c9 = disasm_hexagon(w_c9, 0x01C92C00, objdump_path)
    c9_calls = len(re.findall(r"call 0x1e51db8\b", d_c9))
    assert c9_calls == 16, f"Expected 16 calls to 0x01e51db8 in w_1c92c00, got {c9_calls}"

    return {
        "w_1c4cc00_hwio_hits": 0,
        "w_1c4e400_hwio_hits": 0,
        "amss_141a784_798_slots": [hex(x) for x in slots],
        "amss_14c40a0_logs_6020_and_dst0_r2": True,
        "w_1c92c00_1e51db8_calls": c9_calls,
    }


def run_selftest() -> None:
    """Self-test helpers including repo-path refusal guard."""
    assert is_inside_repo(ROOT / "docs/should-fail.json") is True
    assert is_inside_repo(DEFAULT_DUMP / "android-rxdma-r4-xref.json") is False
    elf = make_hexagon_elf(0x01E51DB8, b"\x00\x40\x00\x00")
    assert elf[:4] == b"\x7fELF" and len(elf) == 88


def parse_args(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root")
    ap.add_argument("--objdump", type=pathlib.Path, default=None, help="Path to llvm-objdump")
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify all R4 offline assertions")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Output JSON outside git repo")
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write output inside git repo: {args.out}", file=sys.stderr)
        return 2

    if args.selftest:
        run_selftest()

    report: dict[str, Any] = {}
    if args.check or args.out is not None or not args.selftest:
        objdump_path = resolve_objdump(args.objdump)
        r4_dir = args.dump / "android-rxdma-r4-20261214"
        report = {
            "capture": verify_capture_integrity(r4_dir),
            "burst": verify_active_burst(r4_dir),
            "r0_baselines": verify_r0_baselines(r4_dir),
            "rom_disasm": verify_rom_disasm(args.dump, objdump_path),
        }

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")

    if args.selftest and args.check and report:
        b = report["burst"]
        r = report["rom_disasm"]
        print(
            "PASS: reads=%d bytes=%d esp_ok=%s dst0_descs=%d rx1_d=%s rx3_d=%s c9_calls=%d"
            % (
                report["capture"]["reads"],
                report["capture"]["total_bytes"],
                report["capture"]["esp_unchanged"],
                b["delta_dst0_descs"],
                b["delta_mod40"]["rx1_m0"],
                b["delta_mod40"]["rx3_m0"],
                r["w_1c92c00_1e51db8_calls"],
            )
        )
    elif args.selftest and not report:
        print("PASS: selftest")
    elif report:
        print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
