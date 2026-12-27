#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate XNU boot-args length (<= 1023 B) and ASCII cleanliness.

Ported from Snapdragon-Hackintosh PR #26 (commit 8555fbf) and extended to
validate both MuyuCore XML .plist profiles and optional UniXNU TOML configs.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import plistlib
import re
import sys
import tempfile
from typing import Iterable

ROOT = Path(__file__).resolve().parents[2]
APPLE_COMMON_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
MAX_BOOTARGS_BYTES = 1023  # XNU BOOT_LINE_LENGTH (1024) minus trailing NUL

DEFAULT_TARGETS = (
    ROOT / "boards/muyu/profiles/archive/winZ29-16k-daily.plist",
    ROOT / "boards/muyu/profiles/archive/winZ29-16k-safe.plist",
    ROOT / "boards/muyu/profiles/winZ39-16k-daily-quiet.plist",
    ROOT / "boards/muyu/profiles/winZ40-16k-daily-quiet.plist",
    ROOT / "boards/muyu/profiles/winZ53-16k-daily-quiet.plist",
)


def _boot_arg_key(tok: str) -> str:
    return tok.split("=", 1)[0]


def merge_boot_args(base: str, override: str) -> str:
    """Merge override boot-args onto base matching MuyuCore merge semantics.

    - Matching keys replace in place (last value wins).
    - '!key' deletes an existing key.
    - 'piano-boot-args' is reserved for ADT tail storage and ignored.
    """
    tokens: list[str] = []
    index_by_key: dict[str, int] = {}

    def put_token(tok: str) -> None:
        key = _boot_arg_key(tok)
        if key == "piano-boot-args":
            return
        if key in index_by_key:
            tokens[index_by_key[key]] = tok
        else:
            index_by_key[key] = len(tokens)
            tokens.append(tok)

    for tok in base.split():
        if not tok.startswith("!"):
            put_token(tok)

    for tok in override.split():
        if tok.startswith("!"):
            del_key = tok[1:]
            if not del_key or "=" in del_key or del_key == "piano-boot-args":
                continue
            if del_key in index_by_key:
                del_idx = index_by_key.pop(del_key)
                tokens[del_idx] = ""
            continue
        put_token(tok)

    return " ".join(t for t in tokens if t)


def parse_simple_toml_entries(text: str) -> list[tuple[str, str]]:
    """On pre-3.11 Python, accept the simple single-line [[entry]] TOML subset."""
    entries: list[tuple[str, str]] = []
    cur_id = ""
    in_entry = False
    seen_args = False
    idx = 0
    for raw in text.splitlines():
        line = raw.strip()
        if re.fullmatch(r"\[\[\s*entry\s*\]\]\s*(?:#.*)?", line):
            seen_args = False
            in_entry = True
            idx += 1
            cur_id = f"entry-{idx}"
            continue
        if line.startswith("["):
            in_entry = False
            continue
        if not in_entry or not line or line.startswith("#"):
            continue
        m_id = re.match(r'^id\s*=\s*"([^"]*)"', line)
        if m_id:
            cur_id = m_id.group(1)
            continue
        if re.match(r"args\b", line):
            m_args = re.fullmatch(r'args\s*=\s*"([^"\\]*)"\s*(?:#.*)?', line)
            if not m_args or seen_args:
                raise ValueError(f"{cur_id}: ambiguous args, use Python 3.11+ to parse TOML")
            seen_args = True
            entries.append((cur_id, m_args.group(1)))
    return entries


def parse_toml_entries(text: str) -> list[tuple[str, str]]:
    try:
        import tomllib
    except ModuleNotFoundError:
        return parse_simple_toml_entries(text)
    entries: list[tuple[str, str]] = []
    for idx, entry in enumerate(tomllib.loads(text).get("entry", []), 1):
        if "args" in entry:
            if not isinstance(entry["args"], str):
                raise ValueError(f"entry {idx}: args must be a string")
            entries.append((str(entry.get("id") or f"entry-{idx}"), entry["args"]))
    return entries


def parse_plist_entries(data: bytes) -> list[tuple[str, str]]:
    """Extract boot-args, profile BootArgs, and merged active profile boot-args."""
    doc = plistlib.loads(data)
    if not isinstance(doc, dict):
        raise ValueError("plist root must be a dict")
    entries: list[tuple[str, str]] = []
    common_boot_args: str | None = None
    nvram_add = doc.get("NVRAM", {}).get("Add", {})
    if isinstance(nvram_add, dict):
        for guid, kv in nvram_add.items():
            if isinstance(kv, dict) and "boot-args" in kv:
                val = kv["boot-args"]
                if not isinstance(val, str):
                    raise ValueError(f"NVRAM.Add.{guid}.boot-args must be a string")
                entries.append((f"NVRAM.Add.{guid}.boot-args", val))
                if guid.upper() == APPLE_COMMON_GUID:
                    common_boot_args = val
    profiles = doc.get("Misc", {}).get("Profiles", {})
    profile_map: dict[str, tuple[str, str]] = {}
    if isinstance(profiles, dict):
        for name, cfg in profiles.items():
            if isinstance(cfg, dict) and "BootArgs" in cfg:
                val = cfg["BootArgs"]
                if not isinstance(val, str):
                    raise ValueError(f"Misc.Profiles.{name}.BootArgs must be a string")
                entries.append((f"Misc.Profiles.{name}.BootArgs", val))
                profile_map[name.lower()] = (name, val)
    active_name = doc.get("Misc", {}).get("Boot", {}).get("Profile")
    if (
        common_boot_args is not None
        and isinstance(active_name, str)
        and active_name.lower() in profile_map
    ):
        canon_name, prof_args = profile_map[active_name.lower()]
        merged = merge_boot_args(common_boot_args, prof_args)
        entries.append((f"merged(boot-args + Misc.Profiles.{canon_name})", merged))
    return entries


def check_entries(
    label: str,
    entries: Iterable[tuple[str, str]],
    max_bytes: int = MAX_BOOTARGS_BYTES,
) -> tuple[int, int, list[str]]:
    errors: list[str] = []
    count = 0
    max_seen = 0
    for entry_id, args in entries:
        count += 1
        nbytes = len(args.encode("utf-8"))
        if not args.isascii() or "\0" in args:
            errors.append(f"{label}: '{entry_id}' requires pure ASCII boot-args without NUL")
        if nbytes > max_seen:
            max_seen = nbytes
        if nbytes > max_bytes:
            errors.append(
                f"{label}: '{entry_id}' is {nbytes} bytes (limit {max_bytes}; "
                f"XNU BOOT_LINE_LENGTH=1024 minus NUL)"
            )
    return count, max_seen, errors


def check_file(path: Path, max_bytes: int = MAX_BOOTARGS_BYTES) -> tuple[int, int, list[str]]:
    if path.suffix.lower() == ".plist":
        entries = parse_plist_entries(path.read_bytes())
    else:
        entries = parse_toml_entries(path.read_text(encoding="utf-8"))
    return check_entries(str(path), entries, max_bytes=max_bytes)


def self_test() -> int:
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        # 1. Boundary 1023 vs 1024 in plist
        ok_plist = root / "ok.plist"
        ok_plist.write_bytes(plistlib.dumps({
            "NVRAM": {"Add": {APPLE_COMMON_GUID: {"boot-args": "a" * 1023}}}
        }))
        count, max_seen, errors = check_file(ok_plist)
        assert count == 1 and max_seen == 1023 and not errors, (count, max_seen, errors)

        bad_plist = root / "bad.plist"
        bad_plist.write_bytes(plistlib.dumps({
            "NVRAM": {"Add": {APPLE_COMMON_GUID: {"boot-args": "a" * 1024}}}
        }))
        count, max_seen, errors = check_file(bad_plist)
        assert count == 1 and max_seen == 1024 and len(errors) == 1, (count, max_seen, errors)
        assert "1024 bytes" in errors[0], errors[0]

        # 2. Non-ASCII and NUL checks
        nonascii = root / "nonascii.plist"
        nonascii.write_bytes(plistlib.dumps({
            "NVRAM": {"Add": {APPLE_COMMON_GUID: {"boot-args": "-v test=中文"}}}
        }))
        _, _, errors = check_file(nonascii)
        assert errors and "ASCII" in errors[0], errors

        nul = root / "nul.plist"
        _, _, errors = check_entries(str(nul), [("boot-args", "-v\0foo")])
        assert errors and "ASCII" in errors[0], errors

        # 3. TOML subset and boundary
        toml_ok = root / "ok.toml"
        toml_ok.write_text('[[entry]] # test\nid = "edge-ok"\nargs = "' + ("a" * 1023) + '"\n', encoding="utf-8")
        assert not check_file(toml_ok)[2]
        assert parse_simple_toml_entries('[[entry]] # test\nargs = "a#b" # note') == [("entry-1", "a#b")]

        for bad_toml in ('args = 1', 'args = "a"\nargs = "b"', 'args = """a"""'):
            try:
                parse_simple_toml_entries("[[entry]]\n" + bad_toml)
            except ValueError:
                continue
            raise AssertionError(f"accepted ambiguous TOML: {bad_toml}")

    # 4. Merged boot-args + active profile boundary, override, and deletion
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        merged_ok = root / "merged_ok.plist"
        merged_ok.write_bytes(plistlib.dumps({
            "Misc": {
                "Boot": {"Profile": "Performance"},
                "Profiles": {"Performance": {"BootArgs": "b=1"}},
            },
            "NVRAM": {"Add": {APPLE_COMMON_GUID: {"boot-args": "a=" + ("x" * 1017)}}},
        }))
        count, max_seen, errors = check_file(merged_ok)
        assert count == 3 and max_seen == 1023 and not errors, (count, max_seen, errors)

        merged_bad = root / "merged_bad.plist"
        merged_bad.write_bytes(plistlib.dumps({
            "Misc": {
                "Boot": {"Profile": "performance"},
                "Profiles": {"Performance": {"BootArgs": "b=12"}},
            },
            "NVRAM": {"Add": {APPLE_COMMON_GUID: {"boot-args": "a=" + ("x" * 1017)}}},
        }))
        _, max_seen, errors = check_file(merged_bad)
        assert max_seen == 1024 and len(errors) == 1 and "merged(" in errors[0], (max_seen, errors)

        assert merge_boot_args("a=1 b=2 c=3", "b=99 !c d=4") == "a=1 b=99 d=4"

    # 5. Latest quiet profiles must fit within 1023 B (and <= 895 B HEAD cap)
    for quiet_name in ("winZ39-16k-daily-quiet.plist", "winZ40-16k-daily-quiet.plist"):
        quiet = ROOT / "boards/muyu/profiles" / quiet_name
        if quiet.is_file():
            count, max_seen, errors = check_file(quiet)
            assert count >= 1 and not errors and max_seen <= 895, (quiet, max_seen, errors)
    print("check-bootargs-len self-test passed")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true", help="Run built-in unit tests.")
    parser.add_argument(
        "--max-bytes",
        type=int,
        default=MAX_BOOTARGS_BYTES,
        help=f"Maximum allowed boot-args UTF-8 byte length (default: {MAX_BOOTARGS_BYTES}).",
    )
    parser.add_argument("paths", nargs="*", type=Path, help="Plist or TOML files to check.")
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()

    targets = list(args.paths) if args.paths else list(DEFAULT_TARGETS)
    failed = False
    for target in targets:
        try:
            count, max_seen, errors = check_file(target, max_bytes=args.max_bytes)
        except (OSError, ValueError, plistlib.InvalidFileException) as error:
            print(f"ERROR: {target}: {error}", file=sys.stderr)
            failed = True
            continue
        if errors:
            for err in errors:
                print(f"ERROR: {err}", file=sys.stderr)
            failed = True
        else:
            print(f"OK: {target} ({count} entries, max {max_seen}/{args.max_bytes} B)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
