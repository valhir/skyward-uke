#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Report the exact CommandLine and ADT payload sizes used by the packer."""
import argparse
from pathlib import Path
import runpy
import sys

packer = runpy.run_path(str(Path(__file__).resolve().parents[2] / "tools/boot/boot-build-kc.py"))
split = packer["split_boot_args"]


def duplicate_keys(text):
    seen = set()
    dups = []
    for tok in text.split():
        key = tok.partition("=")[0]
        if key in seen and key not in dups:
            dups.append(key)
        seen.add(key)
    return dups


def self_test():
    assert split("  x" + " " * 4096 + "y ") == (b"x y", None)
    assert split("a" * 895)[1] is None
    head, tail = split("x" * 880 + " long=" + "1" * 50 + " y long=2 ca-test=1")
    assert head.startswith(b"ca-test=1 ") and head.endswith(b" y") and tail.endswith(" long=2")
    assert duplicate_keys("a=1 b=2 ca-metal-stats=1") == []
    assert duplicate_keys("ca-metal-stats=1 b=2 ca-metal-stats=1 b=3 b=4") == ["ca-metal-stats", "b"]
    for bad in ("", "x " * 2049, "ca-" + "x" * 893, "piano-boot-args=x", "a\0"):
        try:
            split(bad)
        except ValueError:
            continue
        raise AssertionError("invalid boot argument accepted")
    print("boot argument boundary tests passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--boot-args", default=packer["BASE_ARGS"])
    args = parser.parse_args()
    if args.self_test:
        self_test()
    else:
        try:
            head, tail = split(args.boot_args)
        except ValueError as error:
            parser.error(str(error))
        head_cap = packer["COMMAND_LINE_HEAD_CAP"] - 1
        if len(head) > head_cap:
            parser.error(f"CommandLine head ({len(head)} bytes) exceeds {head_cap}-byte budget")
        merged = len(head) + (1 + len(tail) if tail else 0)
        print(f"head {len(head)}/{head_cap}, tail {len(tail or '')}, merged {merged}/4095 bytes")
        dups = duplicate_keys(args.boot_args)
        if dups:
            print(f"warning: duplicate boot-args keys: {', '.join(dups)}", file=sys.stderr)
