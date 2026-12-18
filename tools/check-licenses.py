#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check NOTICE and component license/provenance metadata offline."""
import argparse
from pathlib import Path
import re
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]

def check():
    errors = []
    notice = ROOT / "NOTICE"
    if not notice.is_file() or not notice.read_text(encoding="utf-8").strip():
        errors.append("NOTICE is missing or empty")
    licenses = list(ROOT.rglob("LICENSE")) + list(ROOT.rglob("LICENSE.license"))
    for path in licenses:
        text = path.read_text(encoding="utf-8", errors="replace")
        if not re.search(r"(?i)(spdx-license-identifier|license|copyright)", text):
            errors.append(f"{path.relative_to(ROOT)} has no recognizable license text")
    origins = list(ROOT.rglob("ORIGIN.toml"))
    for path in origins:
        try:
            data = tomllib.loads(path.read_text(encoding="utf-8"))
        except (OSError, tomllib.TOMLDecodeError) as exc:
            errors.append(f"{path.relative_to(ROOT)}: {exc}")
            continue
        upstream = bool(data.get("url") and re.fullmatch(r"[0-9a-f]{40}", str(data.get("commit", ""))))
        local_record = bool(data.get("scope") and data.get("comparison"))
        if not data.get("license") or not (upstream or local_record):
            errors.append(f"{path.relative_to(ROOT)}: license and upstream pin or local scope/comparison required")
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"license check passed: NOTICE, {len(licenses)} license files, {len(origins)} ORIGIN files")
    return 0

def self_test():
    assert re.fullmatch(r"[0-9a-f]{40}", "a" * 40)
    assert not re.fullmatch(r"[0-9a-f]{40}", "z" * 40)
    print("license checker self-test passed")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    sys.exit(self_test() if parser.parse_args().self_test else check())

