#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Inspect the private OS4.0.4.0 ACF or generate a local MuyuAudio.h bank."""
import argparse
import hashlib
from pathlib import Path
import struct

STOCK = "3a30a3037bdc0ee0121bd8b1dc2af7fa3233f0df797a871c72e5b16b7ea63aa1"


def crc8(data):
    value = 0
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x8c if value & 1 else 0)
    return value


def parse(data):
    if len(data) != 5328 or data[:4] != bytes.fromhex("08f9150a"):
        raise ValueError("expected muyu ACF v1")
    if struct.unpack_from("<4I", data, 52) != (1024, 16, 80, 1):
        raise ValueError("unexpected directory")
    profiles, monitors = {}, {}
    cursor = 1104
    for offset in range(80, 1104, 64):
        device, name, ch, bus, addr, pid, kind, size, start, crc = struct.unpack_from(
            "<I16s4H4I", data, offset)
        if (device, name.rstrip(b"\0"), bus, addr) != (2, b"aw88261", 65535, 65535) or ch >= 4:
            raise ValueError(f"unexpected device at {offset}")
        block = data[start:start + size]
        if start != cursor or len(block) != size or size < 8 or crc8(block) != crc:
            raise ValueError(f"bad section at {offset}")
        cursor += size
        if int.from_bytes(block[:4], "little") != sum(block[4:]):
            raise ValueError(f"bad payload checksum at {start}")
        if kind == 10 and size == 180 and pid == 0 and ch not in monitors:
            if block[8:16] != b"AW88261\0":
                raise ValueError("unexpected monitor model")
            monitors[ch] = block
        elif kind == 4 and size == 292 and pid in (0, 6, 10) and (ch, pid) not in profiles:
            if (block[24:32] != b"AW88261\0" or struct.unpack_from("<II", block, 32) != (2, 2)
                    or struct.unpack_from("<I", block, 60)[0] != 57):
                raise ValueError("unexpected register format")
            profiles[ch, pid] = list(struct.iter_unpack("<HH", block[64:]))
        else:
            raise ValueError(f"invalid or duplicate section at {offset}")
    if cursor != len(data) or len(profiles) != 12 or len(monitors) != 4:
        raise ValueError("incomplete bank")
    return profiles, monitors


def header(profiles, monitors):
    lines = ['#pragma once', '#include "MuyuAudio.h"', 'namespace muyuaudio {',
             'static constexpr Bank kStockBank = {{']
    for (ch, pid), pairs in sorted(profiles.items()):
        regs = ",".join("{%#x,%#x}" % pair for pair in pairs)
        lines.append("    {%d,%d,{%s}}," % (ch, pid, regs))
    lines.append("}, {")
    for ch in range(4):
        lines.append("    {" + ",".join(map(hex, monitors[ch])) + "},")
    return "\n".join(lines + ["}};", "}", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("acf", type=Path)
    parser.add_argument("--out-dir", type=Path, help="private build directory")
    parser.add_argument("--strict-stock", action="store_true",
                        help="require exact OS4.0.4.0 stock SHA-256")
    args = parser.parse_args()
    try:
        data = args.acf.read_bytes()
        profiles, monitors = parse(data)
        digest = hashlib.sha256(data).hexdigest()
        print(f"AW88261 sha256={digest}")
        for ch in range(4):
            ids = sorted(pid for c, pid in profiles if c == ch)
            print(f"channel {ch}: profiles {ids}, 57 pairs each, monitor {len(monitors[ch])} B")
        if args.out_dir:
            if digest != STOCK:
                if args.strict_stock:
                    parser.error("refusing to generate from an unrecognized firmware revision")
                print("note: AW88261 ACF digest differs from OS4.0.4.0 baseline; "
                      "structural and CRC checks passed")
            args.out_dir.mkdir(parents=True, exist_ok=True)
            (args.out_dir / "MuyuAudioBank.h").write_text(header(profiles, monitors))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
