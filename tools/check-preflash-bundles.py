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


def _resolve_dtb(external_dir: Path, explicit_dtb: Path | None) -> Path | None:
    if explicit_dtb is not None:
        return explicit_dtb.expanduser()
    for rel in ("boot-inputs/muyu-abl.dtb", "inputs/muyu-stock-abl.dtb"):
        candidate = external_dir / rel
        if candidate.is_file():
            return candidate
    return None


def check_preflash_bundles(
    external_dir: Path,
    *,
    require_external: bool = False,
    boot_bin: Path | None = None,
    negative_boot_bin: Path | None = None,
    dtb_path: Path | None = None,
) -> tuple[bool, list[str]]:
    """Verify BOOT bundle(s) against muyu-abl.dtb (or inputs/muyu-stock-abl.dtb).

    Modes:
      - Dual mode: directory contains both BOOT-27ff.BIN (positive) and BOOT.BIN (negative).
      - Single mode: directory contains only BOOT.BIN (or --boot-bin is given); negative is optional.
    """
    resolved_dtb = _resolve_dtb(external_dir, dtb_path)
    missing: list[Path] = []
    neg_bin: Path | None = negative_boot_bin.expanduser() if negative_boot_bin is not None else None

    if boot_bin is not None:
        pos_bin = boot_bin.expanduser()
        if not pos_bin.is_file():
            missing.append(pos_bin)
        if neg_bin is not None and not neg_bin.is_file():
            missing.append(neg_bin)
        mode = "dual" if neg_bin is not None else "single"
    else:
        golden_bin = external_dir / "BOOT-27ff.BIN"
        default_bin = external_dir / "BOOT.BIN"
        if golden_bin.is_file() and default_bin.is_file():
            pos_bin = golden_bin
            if neg_bin is None:
                neg_bin = default_bin
            mode = "dual"
        elif default_bin.is_file():
            pos_bin = default_bin
            mode = "single"
        elif golden_bin.is_file():
            pos_bin = golden_bin
            mode = "single"
        else:
            pos_bin = default_bin
            missing.append(pos_bin)
            mode = "single"

    if resolved_dtb is None or not resolved_dtb.is_file():
        missing.append(
            resolved_dtb
            if resolved_dtb is not None
            else external_dir / "boot-inputs/muyu-abl.dtb"
        )

    if missing:
        names = ", ".join(str(p) for p in missing)
        if require_external:
            return False, [f"FAIL missing required preflash file(s): {names}"]
        return True, [f"SKIP external preflash bundle check (missing: {names})"]

    assert resolved_dtb is not None
    dyn = runpy.run_path(str(ROOT / "tools/muyu_memory_dynamic.py"))
    mem = runpy.run_path(str(ROOT / "tools/muyu-memory.py"))
    notes: list[str] = []
    ok = True

    try:
        # Match DarwinLoader.c / MuyuMemoryFdt.c default: apply SM8635 12 GiB top 1 MiB guard.
        _, layout, _ = dyn["extract_from_fdt"](
            resolved_dtb.read_bytes(),
            board_dts=None,
            board_reserved=mem["board_reserved"](),
            sku_top_reserve="auto",
        )
    except (dyn["MemoryLayoutError"], OSError) as exc:
        return False, [f"FAIL parsing {resolved_dtb}: {exc}"]

    try:
        report = dyn["verify_boot_bundle_memory"](pos_bin.read_bytes(), layout)
        notes.append(
            f"PASS external {pos_bin.name} verified (mode={mode}, "
            f"main_span={report['main_span']}, sku_top_reserved={report['sku_top_reserved']})"
        )
    except (dyn["MemoryLayoutError"], OSError) as exc:
        ok = False
        notes.append(f"FAIL external {pos_bin.name}: {exc}")

    if neg_bin is not None:
        try:
            dyn["verify_boot_bundle_memory"](neg_bin.read_bytes(), layout)
        except dyn["LayoutMismatchError"] as exc:
            notes.append(f"PASS external negative {neg_bin.name} rejected as expected: {exc}")
        except (dyn["MemoryLayoutError"], OSError) as exc:
            ok = False
            notes.append(f"FAIL external negative {neg_bin.name} unexpected error: {exc}")
        else:
            ok = False
            notes.append(f"FAIL external negative {neg_bin.name} unexpectedly passed memory verification")

    return ok, notes


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--external-dir",
        type=Path,
        default=None,
        help="directory holding BOOT.BIN (single mode) or BOOT-27ff.BIN + BOOT.BIN (dual mode), "
             "plus boot-inputs/muyu-abl.dtb or inputs/muyu-stock-abl.dtb "
             "(default: $MUYU_PREFLASH_DIR or ~/muyu-build/winF-phase1-12g)",
    )
    parser.add_argument(
        "--boot-bin",
        type=Path,
        default=None,
        help="explicit BOOT.BIN to verify positively (enables single-bundle mode unless --negative-boot-bin is set)",
    )
    parser.add_argument(
        "--negative-boot-bin",
        type=Path,
        default=None,
        help="optional negative-control BOOT.BIN expected to fail memory verification",
    )
    parser.add_argument(
        "--dtb",
        type=Path,
        default=None,
        help="explicit DTB path overriding boot-inputs/muyu-abl.dtb / inputs/muyu-stock-abl.dtb",
    )
    parser.add_argument(
        "--require-external",
        action="store_true",
        help="fail instead of skipping when any external bundle/DTB file is missing",
    )
    args = parser.parse_args(argv)

    ext_dir = resolve_external_dir(args.external_dir)
    ok, notes = check_preflash_bundles(
        ext_dir,
        require_external=args.require_external,
        boot_bin=args.boot_bin,
        negative_boot_bin=args.negative_boot_bin,
        dtb_path=args.dtb,
    )
    for line in notes:
        stream = sys.stdout if ok else sys.stderr
        print(line, file=stream)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
