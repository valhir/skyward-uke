#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only pre-flash verification for external BOOT-27ff.BIN / BOOT.BIN bundles."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import runpy
import sys

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_EXTERNAL_DIR = Path.home() / "muyu-build/winF-phase1-12g"


def resolve_external_dir(explicit: Path | None = None) -> Path:
    if explicit is not None:
        return explicit.expanduser()
    env = os.environ.get("MUYU_PREFLASH_DIR")
    if env:
        return Path(env).expanduser()
    return DEFAULT_EXTERNAL_DIR


def check_preflash_bundles(
    external_dir: Path,
    *,
    require_external: bool = False,
) -> tuple[bool, list[str]]:
    """Verify BOOT-27ff.BIN passes and winF BOOT.BIN is rejected against muyu-abl.dtb."""
    dtb_path = external_dir / "boot-inputs/muyu-abl.dtb"
    golden_bin = external_dir / "BOOT-27ff.BIN"
    winf_bin = external_dir / "BOOT.BIN"

    missing = [
        p for p in (dtb_path, golden_bin, winf_bin) if not p.is_file()
    ]
    if missing:
        names = ", ".join(str(p) for p in missing)
        if require_external:
            return False, [f"FAIL missing required preflash file(s): {names}"]
        return True, [f"SKIP external preflash bundle check (missing: {names})"]

    dyn = runpy.run_path(str(ROOT / "tools/muyu_memory_dynamic.py"))
    mem = runpy.run_path(str(ROOT / "tools/muyu-memory.py"))
    notes: list[str] = []
    ok = True

    try:
        # Match DarwinLoader.c / MuyuMemoryFdt.c default: apply SM8635 12 GiB top 1 MiB guard.
        _, layout, _ = dyn["extract_from_fdt"](
            dtb_path.read_bytes(),
            board_dts=None,
            board_reserved=mem["board_reserved"](),
            sku_top_reserve="auto",
        )
    except (dyn["MemoryLayoutError"], OSError) as exc:
        return False, [f"FAIL parsing {dtb_path}: {exc}"]

    try:
        report = dyn["verify_boot_bundle_memory"](golden_bin.read_bytes(), layout)
        notes.append(
            f"PASS external {golden_bin.name} verified (main_span={report['main_span']}, "
            f"sku_top_reserved={report['sku_top_reserved']})"
        )
    except (dyn["MemoryLayoutError"], OSError) as exc:
        ok = False
        notes.append(f"FAIL external {golden_bin.name}: {exc}")

    try:
        dyn["verify_boot_bundle_memory"](winf_bin.read_bytes(), layout)
    except dyn["LayoutMismatchError"] as exc:
        notes.append(f"PASS external winF {winf_bin.name} rejected as expected: {exc}")
    except (dyn["MemoryLayoutError"], OSError) as exc:
        ok = False
        notes.append(f"FAIL external winF {winf_bin.name} unexpected error: {exc}")
    else:
        ok = False
        notes.append(f"FAIL external winF {winf_bin.name} unexpectedly passed memory verification")

    return ok, notes


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--external-dir",
        type=Path,
        default=None,
        help="directory holding BOOT-27ff.BIN, BOOT.BIN, and boot-inputs/muyu-abl.dtb "
             "(default: $MUYU_PREFLASH_DIR or ~/muyu-build/winF-phase1-12g)",
    )
    parser.add_argument(
        "--require-external",
        action="store_true",
        help="fail instead of skipping when any external bundle/DTB file is missing",
    )
    args = parser.parse_args(argv)

    ext_dir = resolve_external_dir(args.external_dir)
    ok, notes = check_preflash_bundles(ext_dir, require_external=args.require_external)
    for line in notes:
        stream = sys.stdout if ok else sys.stderr
        print(line, file=stream)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
