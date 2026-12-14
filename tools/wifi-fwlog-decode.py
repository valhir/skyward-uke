#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Data20.msc parser and WMI 0x1d011 (WMI_DIAG_EVENTID) decoder.

Parses:
  1. WoA FastConnect 7800 `Data20.msc` (`VERSION:<u32>` and `id,argtypes,fmt`).
  2. PianoWifi `fwlog[seq]` header summaries (as in `boot81b-wifi.log`) and full
     `fwloghex[seq] +off/len:<words>` TLV `0x11` payloads (Boot 82+).
  3. Concatenated `wlan_diag_data` sub-records inside TLV `0x11` (`dropped` u32
     followed by 4-byte-aligned `{hdr0, hdr1, payload[plen]}` frames).

Supports `--selftest`, `--check`, `--msc`, `--log`, and `--out` (refuses paths
inside the git repository with exit code 2). Zero adb, zero flashing.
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
DEFAULT_MSC = ROOT.parent / "muyu-private-dump/woa-fastconnect7800-1.0.4392.1500/Data20.msc"
DEFAULT_LOG = ROOT.parent / "muyu-private-dump/boot81b-wifi.log"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_msc_text(text: str) -> dict[str, Any]:
    """Parse Data20.msc into versions and id -> (argtypes, fmt) map."""
    versions: list[int] = []
    entries: dict[int, tuple[str, str]] = {}
    line_re = re.compile(r"^(\d+),([^,]*),(.*)$")
    for raw in text.splitlines():
        ln = raw.strip("\r\n")
        if not ln:
            continue
        if ln.startswith("VERSION:"):
            versions.append(int(ln.split(":", 1)[1].strip(), 0))
            continue
        m = line_re.match(ln)
        if m:
            msg_id = int(m.group(1))
            argtypes = m.group(2)
            fmt = m.group(3)
            entries[msg_id] = (argtypes, fmt)
    if not versions:
        raise ValueError("Data20.msc missing VERSION header")
    rom_count = sum(1 for k in entries if k >= 16384)
    ram_count = sum(1 for k in entries if k < 16384)
    return {
        "version": versions[0],
        "versions": versions,
        "entries": entries,
        "total_entries": len(entries),
        "rom_entries": rom_count,
        "ram_entries": ram_count,
    }


def format_msc_message(fmt: str, argtypes: str, args: list[int]) -> str:
    """Format an MSC printf-like string safely with integer arguments."""
    spec_re = re.compile(r"%[-+0 #]*\d*(?:\.\d+)?(?:ll|l)?([diuxXp])")
    idx = 0

    def repl(m: re.Match[str]) -> str:
        nonlocal idx
        if idx >= len(args):
            return m.group(0)
        val = args[idx]
        idx += 1
        conv = m.group(1)
        if conv in ("d", "i"):
            if val & 0x80000000:
                val -= 0x100000000
            return str(val)
        if conv in ("x", "X", "p"):
            spec = m.group(0).replace("ll", "").replace("l", "")
            try:
                return spec % val
            except Exception:
                return hex(val)
        return str(val & 0xFFFFFFFF)

    rendered = spec_re.sub(repl, fmt)
    if argtypes and idx < len(args):
        extra = " ".join(f"0x{a:x}" for a in args[idx:])
        rendered = f"{rendered} [extra: {extra}]"
    return rendered


def parse_fwlog_from_log(log_text: str) -> dict[str, Any]:
    """Extract fwlog header summaries, entries, and reconstructed full hex payloads."""
    header_re = re.compile(
        r"fwlog\[(\d+)\]\s+\+(\d+)ms\s+step=(\d+)\s+id=(0x[0-9a-fA-F]+)\s+"
        r"bytes=(\d+)\s+tlv=(0x[0-9a-fA-F]+|0)/(\d+):([0-9a-fA-F ]*)"
    )
    hex_re = re.compile(r"fwloghex\[(\d+)\]\s+\+(\d+)/(\d+):([0-9a-fA-F ]*)")

    headers: list[dict[str, Any]] = []
    chunks: dict[int, dict[str, Any]] = {}

    for ln in log_text.splitlines():
        if (mh := header_re.search(ln)):
            words = [int(tok, 16) for tok in mh.group(8).strip().split() if tok]
            headers.append({
                "seq": int(mh.group(1)),
                "at_ms": int(mh.group(2)),
                "step": int(mh.group(3)),
                "event_id": int(mh.group(4), 16),
                "bytes": int(mh.group(5)),
                "tag": int(mh.group(6), 16) if mh.group(6) != "0" else 0,
                "tlv_len": int(mh.group(7)),
                "words": words,
            })
        elif (mx := hex_re.search(ln)):
            seq = int(mx.group(1))
            off = int(mx.group(2))
            total_len = int(mx.group(3))
            words = [int(tok, 16) for tok in mx.group(4).strip().split() if tok]
            ent = chunks.setdefault(seq, {"total_len": total_len, "segments": []})
            assert ent["total_len"] == total_len, f"seq {seq} inconsistent len"
            raw = b"".join(struct.pack("<I", w) for w in words)
            ent["segments"].append((off, raw))

    full_payloads: dict[int, bytes] = {}
    for seq, ent in sorted(chunks.items()):
        total_len = ent["total_len"]
        buf = bytearray(total_len)
        seen = 0
        for off, raw in sorted(ent["segments"]):
            assert off == seen, f"seq {seq}: gap/overlap {off} != {seen}"
            take = min(len(raw), total_len - off)
            buf[off : off + take] = raw[:take]
            seen += take
        assert seen == total_len, f"seq {seq}: truncated {seen} != {total_len}"
        full_payloads[seq] = bytes(buf)

    return {"headers": headers, "full_payloads": full_payloads}


def decode_diag_payload(payload: bytes, msc: dict[int, tuple[str, str]]) -> dict[str, Any]:
    """Decode one TLV 0x11 byte array (`dropped` u32 + wlan_diag_data records)."""
    if len(payload) < 4:
        return {"dropped": None, "records": [], "trailing": len(payload)}
    (dropped,) = struct.unpack_from("<I", payload, 0)
    pos = 4
    records: list[dict[str, Any]] = []
    while pos + 8 <= len(payload):
        hdr0, hdr1 = struct.unpack_from("<II", payload, pos)
        diag_type = (hdr0 >> 24) & 0xFF
        timestamp = hdr0 & 0x00FFFFFF
        plen = hdr1 & 0xFFFF
        rec_id = (hdr1 >> 16) & 0xFFFF
        aligned_len = (plen + 3) & ~3
        if pos + 8 + aligned_len > len(payload):
            break
        rec_bytes = payload[pos + 8 : pos + 8 + plen]
        pos += 8 + aligned_len

        rec: dict[str, Any] = {
            "diag_type": diag_type,
            "timestamp": timestamp,
            "rec_id": rec_id,
            "plen": plen,
        }
        if diag_type == 0 and rec_id == 0 and plen >= 4:
            (ver,) = struct.unpack_from("<I", rec_bytes, 0)
            rec["kind"] = "CONFIG_VERSION"
            rec["text"] = f"VERSION=0x{ver:08x} ({ver})"
        elif diag_type == 0 and rec_id == 2 and plen >= 4:
            (bid,) = struct.unpack_from("<I", rec_bytes, 0)
            rec["kind"] = "CONFIG_BUILD_ID"
            rec["text"] = f"BUILD_ID=0x{bid:08x} ({bid})"
        elif diag_type in (1, 2, 3, 4) and plen >= 4:
            # Candidate message ID encodings used across Kiwi/HMT diag sub-records:
            # either rec_bytes[0..3] holds msg_id (+ args), or rec_id/bits of word0 holds msg_id.
            u32s = [struct.unpack_from("<I", rec_bytes, i)[0] for i in range(0, (plen // 4) * 4, 4)]
            msg_id = None
            arg_start = 0
            if u32s[0] in msc:
                msg_id = u32s[0]
                arg_start = 1
            elif len(u32s) >= 2 and u32s[1] in msc:
                msg_id = u32s[1]
                arg_start = 2
            elif rec_id in msc:
                msg_id = rec_id
                arg_start = 0
            if msg_id is not None:
                argtypes, fmt = msc[msg_id]
                scope = "ROM" if msg_id >= 16384 else "RAM-PATCH-UNVERIFIED"
                rec["kind"] = f"MSG_{scope}"
                rec["msg_id"] = msg_id
                rec["text"] = f"[{scope} #{msg_id}] " + format_msc_message(fmt, argtypes, u32s[arg_start:])
            else:
                rec["kind"] = f"RAW_TYPE_{diag_type}"
                rec["text"] = "words=" + " ".join(f"0x{w:08x}" for w in u32s[:8])
        else:
            rec["kind"] = f"TYPE_{diag_type}_ID_{rec_id}"
            rec["text"] = rec_bytes[:32].hex()
        records.append(rec)

    return {"dropped": dropped, "records": records, "trailing": len(payload) - pos}


def check_files(msc_path: pathlib.Path, log_path: pathlib.Path) -> dict[str, Any]:
    """Run offline MSC + log verification on real dump artifacts."""
    if not msc_path.is_file():
        raise FileNotFoundError(f"Missing MSC file: {msc_path}")
    if not log_path.is_file():
        raise FileNotFoundError(f"Missing log file: {log_path}")

    msc_info = parse_msc_text(msc_path.read_text(encoding="utf-8", errors="replace"))
    parsed_log = parse_fwlog_from_log(log_path.read_text(encoding="utf-8", errors="replace"))
    headers = parsed_log["headers"]
    full_payloads = parsed_log["full_payloads"]

    config_versions = 0
    config_builds = 0
    decoded_msgs: list[dict[str, Any]] = []

    if full_payloads:
        for seq, raw in sorted(full_payloads.items()):
            d = decode_diag_payload(raw, msc_info["entries"])
            for r in d["records"]:
                if r.get("kind") == "CONFIG_VERSION":
                    config_versions += 1
                elif r.get("kind") == "CONFIG_BUILD_ID":
                    config_builds += 1
                elif str(r.get("kind", "")).startswith("MSG_"):
                    decoded_msgs.append({"seq": seq, **r})
    else:
        # Fallback for header-only logs (e.g. Boot 81b with kFwlogWords=8):
        for h in headers:
            raw_prefix = b"".join(struct.pack("<I", w) for w in h["words"])
            d = decode_diag_payload(raw_prefix, msc_info["entries"])
            for r in d["records"]:
                if r.get("kind") == "CONFIG_VERSION":
                    config_versions += 1
                elif r.get("kind") == "CONFIG_BUILD_ID":
                    config_builds += 1

    return {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "msc_version": f"0x{msc_info['version']:08x}",
        "msc_versions": [f"0x{v:08x}" for v in msc_info["versions"]],
        "msc_total_entries": msc_info["total_entries"],
        "msc_rom_entries": msc_info["rom_entries"],
        "msc_ram_entries": msc_info["ram_entries"],
        "header_entries": len(headers),
        "full_payloads": len(full_payloads),
        "config_version_hits": config_versions,
        "config_build_hits": config_builds,
        "decoded_msgs_count": len(decoded_msgs),
        "decoded_msgs_sample": decoded_msgs[:25],
    }


def selftest() -> None:
    """Self-test parser, log reassembler, and ROM message decoding cleanly offline."""
    assert is_inside_repo(ROOT / "docs/_illegal.json")
    assert not is_inside_repo(pathlib.Path("/tmp/fwlog.json"))

    sample_msc = (
        "VERSION:268535144\n"
        "17105,III,[ whal_sring_patch.c : 137 ] DMXI err=%u, DMAC_IDLE_CMN=0x%x, SRNG=0x%x\n"
        "17180,II,[ whal_error_handler.c : 365 ] DMCMN RXDMA_SRC_RING error mask 0x%x, count 0x%x\n"
    )
    msc = parse_msc_text(sample_msc)
    assert msc["version"] == 0x10018568 and msc["rom_entries"] == 2 and msc["ram_entries"] == 0

    # Build a synthetic TLV 0x11 payload: dropped=0, CONFIG_VERSION, CONFIG_BUILD_ID, and ROM msg 17105
    rec0 = struct.pack("<III", 0, 0x00000004, 0x10018568)
    rec1 = struct.pack("<III", 0, 0x00020004, 0x000132A6)
    rec2 = struct.pack("<IIIIII", (3 << 24) | 0x123, 16, 17105, 5, 0xAA, 0xBB)
    payload = struct.pack("<I", 0) + rec0 + rec1 + rec2
    lines = []
    for off in range(0, len(payload), 64):
        chunk = payload[off : off + 64]
        if len(chunk) % 4:
            chunk += b"\x00" * (4 - len(chunk) % 4)
        ws = " ".join(f"{w:08x}" for w in struct.unpack(f"<{len(chunk)//4}I", chunk))
        lines.append(f"fwloghex[0] +{off}/{len(payload)}:{ws} [+4609 ms]")
    parsed = parse_fwlog_from_log("\n".join(lines))
    assert parsed["full_payloads"][0] == payload
    dec = decode_diag_payload(parsed["full_payloads"][0], msc["entries"])
    assert dec["dropped"] == 0 and dec["trailing"] == 0 and len(dec["records"]) == 3
    assert dec["records"][0]["kind"] == "CONFIG_VERSION"
    assert dec["records"][1]["kind"] == "CONFIG_BUILD_ID"
    assert "[ROM #17105]" in dec["records"][2]["text"]
    assert "DMXI err=5, DMAC_IDLE_CMN=0xaa, SRNG=0xbb" in dec["records"][2]["text"]
    print("SELFTEST PASS")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--msc", default=str(DEFAULT_MSC))
    ap.add_argument("--log", default=str(DEFAULT_LOG))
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
        report = check_files(pathlib.Path(args.msc), pathlib.Path(args.log))
        print(
            "CHECK PASS: "
            f"msc={'/'.join(report['msc_versions'])} ({report['msc_rom_entries']} ROM / {report['msc_total_entries']} total), "
            f"headers={report['header_entries']}, full={report['full_payloads']}, "
            f"cfg_ver={report['config_version_hits']}, cfg_build={report['config_build_hits']}, "
            f"msgs={report['decoded_msgs_count']}"
        )
        for m in report["decoded_msgs_sample"]:
            print(f"  seq={m['seq']} +{m['timestamp']}: {m['text']}")

    if args.out and report is not None:
        out_path = pathlib.Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(report, indent=2) + "\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
