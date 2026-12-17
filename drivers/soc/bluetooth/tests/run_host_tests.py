#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile and run all 8 Sm8750Bluetooth host unit tests under ASan + UBSan."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

CPP_TESTS = (
    "bt_host",
    "bt_bringup_host",
    "h4_att_mtu_replay",
    "h4_decoder_replay",
    "hci_shim",
    "nvm",
    "sleep_resume_host",
    "uart_irq",
)

SANITIZER_FLAGS = (
    "-O1",
    "-g",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fsanitize=address,undefined",
    "-fno-sanitize-recover=all",
    "-fno-omit-frame-pointer",
)


def resolve_cmd_db_dir(repo: Path, inputs: Path) -> Path:
    candidates = (
        inputs / "git/native/package/PianoKeyboard",
        repo.parent / "muyu-build/bluetooth/kernel-source/package/PianoKeyboard",
    )
    for cand in candidates:
        if (cand / "CmdDb.h").is_file():
            return cand
    searched = ", ".join(str(c) for c in candidates)
    sys.exit(f"error: CmdDb.h not found (searched: {searched}); pass --inputs <path> or set MUYU_INPUTS")


def run_cmd(cmd: list[str]) -> None:
    subprocess.run(cmd, check=True)


def run_suite(out_dir: Path, inputs: Path) -> None:
    bt_dir = Path(__file__).resolve().parents[1]
    repo = bt_dir.parents[2]
    wifi_dir = repo / "drivers/soc/wifi"
    board_toml = repo / "boards/muyu/board.toml"
    board_header = out_dir / "MuyuWifiBoard.h"
    cmd_db_dir = resolve_cmd_db_dir(repo, inputs)

    cxx = os.environ.get("CXX", "clang++")
    cc = os.environ.get("CC", "cc")

    run_cmd([sys.executable, str(wifi_dir / "board-header.py"), str(board_toml), str(board_header)])

    cpp_flags = [
        "-std=c++20",
        *SANITIZER_FLAGS,
        "-I",
        str(bt_dir),
        "-I",
        str(out_dir),
                "-I",
        str(wifi_dir / "include"),
        "-I",
        str(repo / "drivers/common/include"),
        "-I",
        str(cmd_db_dir),
    ]

    passed = 0
    for name in CPP_TESTS:
        src = bt_dir / "tests" / f"{name}.cpp"
        bin_path = out_dir / name
        run_cmd([cxx, *cpp_flags, str(src), "-o", str(bin_path)])
        run_cmd([str(bin_path)])
        print(f"PASS {name}")
        passed += 1

    with tempfile.TemporaryDirectory(prefix="bt-fw-host-") as fw_tmp:
        inc = Path(fw_tmp)
        (inc / "sys").mkdir()
        (inc / "IOKit").mkdir()
        (inc / "sys/systm.h").write_text("#include <string.h>\n#include <errno.h>\n", encoding="utf-8")
        (inc / "IOKit/IOLib.h").write_text(
            "#include <stddef.h>\n"
            "extern void *bt_fw_alloc(size_t);\n"
            "extern void bt_fw_free(void *);\n"
            "#define IOMallocType(t) ((t *)bt_fw_alloc(sizeof(t)))\n"
            "#define IOFreeType(p,t) bt_fw_free(p)\n"
            "#define IOLog(...) ((void)0)\n",
            encoding="utf-8",
        )
        fw_bin = out_dir / "firmware_host"
        run_cmd([
            cc,
            "-std=c11",
            *SANITIZER_FLAGS,
            "-I",
            str(inc),
            "-I",
            str(bt_dir),
            "-I",
            str(wifi_dir / "PianoWifi"),
            str(bt_dir / "tests/firmware_host.c"),
            str(bt_dir / "BtFirmware.c"),
            str(wifi_dir / "PianoWifi/FatVolume.c"),
            "-o",
            str(fw_bin),
        ])
        run_cmd([str(fw_bin)])
        print("PASS firmware_host")
        passed += 1

    print(f"PASS: {passed}/9 Bluetooth host tests")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="Output directory for generated headers and test binaries")
    parser.add_argument(
        "--inputs",
        type=Path,
        default=Path(os.environ.get("MUYU_INPUTS", str(Path(__file__).resolve().parents[4].parent / "muyu-inputs"))),
        help="Inputs directory containing git/native/package/PianoKeyboard/CmdDb.h",
    )
    args = parser.parse_args()

    if args.out is not None:
        args.out.mkdir(parents=True, exist_ok=True)
        run_suite(args.out, args.inputs)
    else:
        with tempfile.TemporaryDirectory(prefix="bt-host-tests-") as tmp:
            run_suite(Path(tmp), args.inputs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
