#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the RAM review checklist with the current worktree, read-only."""
import argparse
from collections import Counter
import os
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
DOCUMENT = ROOT / "docs/RAM-COMMIT-GROUPS.md"
verification_level = "host-only"


def status_paths(raw):
    """Read porcelain v1 -z. For renames and copies Git lists the destination first."""
    records = iter(raw.split(b"\0"))
    paths = set()
    for record in records:
        if not record:
            continue
        if len(record) < 4 or record[2:3] != b" ":
            raise ValueError("malformed status record")
        paths.add(os.fsdecode(record[3:]))
        if set(record[:2]).intersection(b"RC") and not next(records, None):
            raise ValueError("missing rename or copy source")
    return paths


def compare(document, paths):
    counts = Counter()
    grouped = False
    for line in document.splitlines():
        if line.startswith("# "):
            grouped = False
        elif line.startswith("## "):
            grouped = True
        elif line.startswith("- "):
            if not grouped or not line[2:].strip():
                raise ValueError("path missing or outside a group")
            counts[line[2:]] += 1
    return {
        "未分组": sorted(paths - counts.keys()),
        "重复": sorted(path for path, count in counts.items() if count > 1),
        "失效": sorted(counts.keys() - paths),
    }


class GroupTests(unittest.TestCase):
    document = "## First\n- a file\n## Second\n- 乙\n"
    paths = {"a file", "乙"}

    def test_status(self):
        raw = " M a file\0?? 乙\0R  new name\0old name\0 D removed\0".encode()
        self.assertEqual(status_paths(raw), self.paths | {"new name", "removed"})
        with self.assertRaises(ValueError):
            status_paths(b"R  new\0")

    def test_complete(self):
        self.assertFalse(any(compare(self.document, self.paths).values()))

    def test_missing(self):
        self.assertEqual(compare(self.document, self.paths | {"extra"})["未分组"], ["extra"])

    def test_duplicate_across_groups(self):
        self.assertEqual(compare(self.document + "- a file\n", self.paths)["重复"], ["a file"])

    def test_stale(self):
        self.assertEqual(compare(self.document, {"乙"})["失效"], ["a file"])

    def test_ungrouped_bullet(self):
        with self.assertRaises(ValueError):
            compare("- path\n", {"path"})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    print(f'verification_level = "{verification_level}"', flush=True)
    if args.self_test:
        tests = unittest.defaultTestLoader.loadTestsFromTestCase(GroupTests)
        return int(not unittest.TextTestRunner(verbosity=2).run(tests).wasSuccessful())
    try:
        raw = subprocess.check_output(
            ["git", "--no-optional-locks", "status", "--porcelain=v1", "-z", "-uall"],
            cwd=ROOT,
        )
        paths = status_paths(raw)
        errors = compare(DOCUMENT.read_text(encoding="utf-8"), paths)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print(f"{len(paths)} paths", *(f"{k}={len(v)}" for k, v in errors.items()))
    for kind, names in errors.items():
        for name in names:
            print(kind, repr(name))
    return int(any(errors.values()))


if __name__ == "__main__":
    raise SystemExit(main())
