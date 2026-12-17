#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Boot 82 fwlog Q6 cross-reference & Boot 83 source invariant verifier.

Verifies:
  1. Boot 82 `boot82-wifi.log` + `kiwi-Data20.msc` decode (`478/478`) & `gDeferDropped=316` audit.
  2. `amss20.bin` `wpm_change_req` function strings + Hexagon v68 disassembly of
     `wal_rx_ring_setup_msg_handler` (`0x0189c940..0x0189cb00`) around `caller 0x0189ca08`.
  3. Android Run 2 vs Boot 82 `0x3003` (`CTL_ENGINE regDmn=255` x58) & `g_ini_iteminfo` comparison.
  4. Boot 83 source invariants (`kFwlogFullMaxFrames=48`, `kFwlogFullMaxBytes=65536u`,
     `kFwlogRingMax=24, kFwlogWords=8`, `noteDrain()` per frame in `dumpFwlog`, default-OFF).

Supports `--selftest`, `--check`, and `--out` (refuses paths inside git repo with exit code 2).
Zero adb, zero flashing.
"""

from __future__ import annotations

import argparse
import datetime
import importlib.util
import json
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DUMP = ROOT.parent / "muyu-private-dump"
WIFI_DIR = ROOT / "drivers/soc/wifi/PianoWifi"

DEFAULT_LOG = DUMP / "boot82-wifi.log"
DEFAULT_MSC = DUMP / "kiwi-Data20.msc"
DEFAULT_AMSS = DUMP / "os4040/firmware/kiwi/amss20.bin"
DEFAULT_ANDROID_WMI = DUMP / "android-baseline-20261213/kprobe_wmi_init_full.txt"
DEFAULT_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")

WPM_STRING_VAS = (
    0x014FB9BD,
    0x01A5B044,
    0x01A5B690,
    0x01A5B02D,
    0x01A5B00E,
    0x01A5F3C0,
    0x01A5AFEA,
    0x01A59BA8,
)
ROM_ABSENT_STRINGS = (
    "wal_rx_control.c",
    "wal_rx_mgmt.c",
    "whal_recv_config_patch.c",
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def _load_decoder() -> Any:
    spec = importlib.util.spec_from_file_location("wifi_fwlog_decode", ROOT / "tools/wifi/firmware/wifi-fwlog-decode.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parse_elf_segments(data: bytes) -> list[tuple[int, int, int, int, int, int, int, int]]:
    """Parse ELF32 program headers into tuples."""
    (e_phoff,) = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    return [struct.unpack_from("<8I", data, e_phoff + i * e_phentsize) for i in range(e_phnum)]


def read_va(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int, n: int) -> bytes | None:
    """Read n bytes from virtual address va using PT_LOAD segments."""
    for _, p_off, p_vaddr, _, p_filesz, _, _, _ in segs:
        if p_vaddr <= va and va + n <= p_vaddr + p_filesz:
            off = p_off + (va - p_vaddr)
            return data[off : off + n]
    return None


def read_cstr(data: bytes, segs: list[tuple[int, int, int, int, int, int, int, int]], va: int) -> str | None:
    """Read a NUL-terminated ASCII string at virtual address va."""
    blob = read_va(data, segs, va, 96)
    if blob is None:
        return None
    return blob.split(b"\x00", 1)[0].decode("ascii", errors="replace")


def make_hexagon_elf(va: int, blob: bytes) -> bytes:
    """Wrap raw Hexagon machine code in a minimal ELF32 ET_EXEC EM_HEXAGON(164) image."""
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


def disasm_hexagon(blob: bytes, va: int, objdump_path: pathlib.Path = DEFAULT_OBJDUMP) -> str:
    """Disassemble a raw Hexagon v68 byte range using llvm-objdump."""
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


def parse_android_scan_chan_summary(wmi_text: str) -> dict[str, Any]:
    """Summarize Android Run 2 WMI 0x3003 SCAN_SET_CHAN_LIST commands."""
    lines_3003 = [ln.strip() for ln in wmi_text.splitlines() if "cmd=0x3003" in ln]
    sample_w16 = any("w16=0x221801" in ln and "w17=0x170000" in ln and "w18=0x11700" in ln for ln in lines_3003)
    return {
        "cmd_3003_lines": len(lines_3003),
        "sample_w16_w17_w18_match": sample_w16,
    }


def verify_boot83_source(wifi_dir: pathlib.Path = WIFI_DIR) -> dict[str, Any]:
    """Verify Boot 83 lossless 64 KiB / 48-frame + noteDrain() invariants in source."""
    link_h = (wifi_dir / "WifiLink.h").read_text(encoding="utf-8")
    cpp = (wifi_dir / "PianoWifi.cpp").read_text(encoding="utf-8")

    assert "constexpr unsigned kFwlogRingMax = 24, kFwlogWords = 8;" in link_h
    assert "constexpr unsigned kFwlogFullMaxFrames = 48;" in link_h
    assert "constexpr uint32_t kFwlogFullMaxBytes = 65536u;" in link_h
    assert "FwlogFullMeta *fwlogFullMeta = nullptr;" in link_h
    assert "link.fwlogFullCount < link.options.fwlogFullMaxFrames" in link_h

    assert 'bootArg("piano-wifi-fwlog", 0);' in cpp
    assert "static uint8_t gFwlogFullBuf[kFwlogFullMaxBytes];" in cpp
    assert "static FwlogFullMeta gFwlogFullMeta[kFwlogFullMaxFrames];" in cpp
    dump_start = cpp.index("static __attribute__((noinline)) void dumpFwlog")
    dump_end = cpp.index("static __attribute__((noinline)) void dumpL6FailureState")
    dump_fn = cpp[dump_start:dump_end]
    assert dump_fn.count("noteDrain();") >= 2, "dumpFwlog must call noteDrain() before loop and per frame"

    return {
        "fwlog_ring_max": 24,
        "fwlog_words": 8,
        "fwlog_full_max_frames": 48,
        "fwlog_full_max_bytes": 65536,
        "dump_note_drain_calls": dump_fn.count("noteDrain();"),
        "default_off": True,
    }


def check_all(
    log_path: pathlib.Path = DEFAULT_LOG,
    msc_path: pathlib.Path = DEFAULT_MSC,
    amss_path: pathlib.Path = DEFAULT_AMSS,
    android_wmi_path: pathlib.Path = DEFAULT_ANDROID_WMI,
    objdump_path: pathlib.Path = DEFAULT_OBJDUMP,
) -> dict[str, Any]:
    """Run all Boot 82 cross-references and Boot 83 source invariant checks offline."""
    for p in (log_path, msc_path, amss_path, android_wmi_path):
        if not p.is_file():
            raise FileNotFoundError(f"Missing required offline input: {p}")

    # 1. Boot 82 decode & gDeferDropped audit
    dec_mod = _load_decoder()
    dec = dec_mod.check_files(msc_path, log_path)
    assert dec["full_payloads"] == 9, dec["full_payloads"]
    assert dec["partial_payloads"] == 1, dec["partial_payloads"]
    assert dec["complete_trailing_bytes"] == 0, dec["complete_trailing_bytes"]
    assert dec["decoded_msgs_count"] == 478, dec["decoded_msgs_count"]
    assert dec["matched_id_count"] == 478 and dec["exact_argc_count"] == 478

    log_text = log_path.read_text(encoding="utf-8", errors="replace")
    assert "fwlogfull after-scan: frames 0/22 bytes 32288/32768 dropped 7 [+4731 ms]" in log_text
    defer_line = "316 line(s) came while 480 held ones were not printed yet and were not kept"
    assert defer_line in log_text

    # 2. Q6 amss20.bin string & Hexagon v68 disassembly
    amss_bytes = amss_path.read_bytes()
    segs = parse_elf_segments(amss_bytes)
    wpm_strings = {f"0x{va:08x}": read_cstr(amss_bytes, segs, va) for va in WPM_STRING_VAS}
    assert wpm_strings["0x014fb9bd"] == "wal_soc_fast_wake_request"
    assert wpm_strings["0x01a5b044"] == "wal_rx_ring_setup_msg_handler"
    assert wpm_strings["0x01a5b690"] == "wal_tx_mon_ring_setup_msg_handler"
    assert wpm_strings["0x01a59ba8"] == "wal_channel_change___RAM"

    rom_absent = {s: (s.encode("ascii") in amss_bytes) for s in ROM_ABSENT_STRINGS}
    assert all(not present for present in rom_absent.values()), rom_absent
    caller_01c45f90_in_amss = read_va(amss_bytes, segs, 0x01C45F90, 4) is not None
    assert not caller_01c45f90_in_amss

    blob = read_va(amss_bytes, segs, 0x0189C940, 0x1C0)
    assert blob is not None
    dis = disasm_hexagon(blob, 0x0189C940, objdump_path)
    for expected_insn in (
        "189ca04:",
        "call 0x1c49c68",
        "189ca5c:",
        "call 0x1288438",
        "189ca64:",
        "call 0x136fa90",
        "189cadc:",
        "##0x1a5b044",
    ):
        assert expected_insn in dis, f"Missing disassembly token: {expected_insn}"

    # 3. Android vs Boot 82 0x3003 (CTL_ENGINE) & g_ini_iteminfo comparison
    android_3003 = parse_android_scan_chan_summary(android_wmi_path.read_text(encoding="utf-8", errors="replace"))
    assert android_3003["cmd_3003_lines"] == 12 and android_3003["sample_w16_w17_w18_match"]

    msgs = dec["decoded_msgs"]
    boot82_scan_chans = [m["text"] for m in msgs if "SCAN_SET_CHAN_LIST" in m.get("text", "")]
    ctl_not_found_all = [m for m in msgs if "CTL_ENGINE: Rule NOT FOUND!" in m.get("text", "")]
    ctl_not_found = [m for m in ctl_not_found_all if "regDmn = 255" in m.get("text", "")]
    ini_unalloc = [m for m in msgs if "g_ini_iteminfo is not allocated" in m.get("text", "")]
    assert len(boot82_scan_chans) == 13
    assert any("ch_info=0x1, reg_info_1=0x2e2e00, reg_info_2=0x2e00" in t for t in boot82_scan_chans)
    assert len(ctl_not_found_all) == 58 and len(ctl_not_found) == 52
    assert {m["seq"] for m in ctl_not_found_all} == {8, 9}
    assert len(ini_unalloc) == 1 and ini_unalloc[0]["seq"] == 0

    # 4. Boot 83 source invariants
    src = verify_boot83_source(WIFI_DIR)

    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "boot82_decode": {
            "full": dec["full_payloads"],
            "partial": dec["partial_payloads"],
            "complete_trailing": dec["complete_trailing_bytes"],
            "msgs": dec["decoded_msgs_count"],
            "matched": dec["matched_id_count"],
            "exact_argc": dec["exact_argc_count"],
            "defer_dropped_lines": 316,
            "defer_ring_lines": 480,
        },
        "q6_amss20_xref": {
            "wpm_strings": wpm_strings,
            "rom_only_strings_in_amss": rom_absent,
            "caller_01c45f90_in_amss": caller_01c45f90_in_amss,
            "caller_0189ca08_chain": {
                "suspend_call": "0x0189ca04 -> call 0x01c49c68",
                "caller_lr": "0x0189ca08",
                "setup_call": "0x0189ca5c -> call 0x01288438",
                "resume_call": "0x0189ca64 -> call 0x0136fa90",
                "handler_name": "0x0189cadc -> ##0x01a5b044 (wal_rx_ring_setup_msg_handler)",
            },
        },
        "android_vs_boot82": {
            "android_3003": android_3003,
            "boot82_scan_chan_list_count": len(boot82_scan_chans),
            "ctl_engine_not_found_total": len(ctl_not_found_all),
            "ctl_engine_regdmn_255_hits": len(ctl_not_found),
            "g_ini_iteminfo_unalloc_hits": len(ini_unalloc),
        },
        "boot83_source": src,
    }


def selftest() -> None:
    """Self-test ELF segment lookup, Android 0x3003 parser, and path safety offline."""
    assert is_inside_repo(ROOT / "docs/_illegal.json")
    assert not is_inside_repo(pathlib.Path("/tmp/boot82-xref.json"))
    elf = make_hexagon_elf(0x0189C940, b"\x00\xc0\x9f\x52")
    segs = parse_elf_segments(elf)
    assert read_va(elf, segs, 0x0189C940, 4) == b"\x00\xc0\x9f\x52"
    a = parse_android_scan_chan_summary("cmd=0x3003 w16=0x221801 w17=0x170000 w18=0x11700\n")
    assert a["cmd_3003_lines"] == 1 and a["sample_w16_w17_w18_match"] is True
    print("SELFTEST PASS")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    if args.out:
        out_path = pathlib.Path(args.out)
        if is_inside_repo(out_path):
            print(f"REFUSE: --out path inside repo: {out_path}", file=sys.stderr)
            return 2

    if args.selftest:
        selftest()

    report: dict[str, Any] | None = None
    if args.check:
        report = check_all()
        print(
            "CHECK PASS: "
            f"boot82={report['boot82_decode']['matched']}/{report['boot82_decode']['msgs']} "
            f"(defer_drop={report['boot82_decode']['defer_dropped_lines']}), "
            f"ctl255={report['android_vs_boot82']['ctl_engine_regdmn_255_hits']}, "
            f"ini_unalloc={report['android_vs_boot82']['g_ini_iteminfo_unalloc_hits']}, "
            f"boot83={report['boot83_source']['fwlog_full_max_bytes']}B/"
            f"{report['boot83_source']['fwlog_full_max_frames']}f/"
            f"drain={report['boot83_source']['dump_note_drain_calls']}"
        )

    if args.out and report is not None:
        out_path = pathlib.Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(report, indent=2) + "\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
