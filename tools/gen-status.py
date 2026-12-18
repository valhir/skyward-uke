#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Render the evidence table in README.md from porting.toml."""
import argparse
from collections import Counter
from pathlib import Path
import tomllib

ROOT = Path(__file__).resolve().parents[1]
START = "<!-- status:start -->"
END = "<!-- status:end -->"


def render(text, areas):
    if text.count(START) != 1 or text.count(END) != 1 or text.index(START) >= text.index(END):
        raise ValueError("expected one ordered pair of status markers")
    lines = ["| 子系统 | 证据等级 | 下一步 |", "| --- | --- | --- |"]
    for area in areas:
        grade = area["status"] + (" *" if area.get("evidence_incomplete") else "")
        cells = [area["title"], grade, area["review"]]
        lines.append("| " + " | ".join(cell.replace("|", r"\|").replace("\n", " ") for cell in cells) + " |")
    return text.partition(START)[0] + START + "\n" + "\n".join(lines) + "\n" + END + text.partition(END)[2]


def summary(areas, patches):
    def counts(rows, key):
        totals = Counter(row[key] for row in rows)
        return ", ".join(f"{name}={n}" for name, n in sorted(totals.items()))

    return (f"areas ({len(areas)}): {counts(areas, 'status')}\n"
            f"patches ({len(patches)}): {counts(patches.values(), 'classification')}")


def self_test():
    data = [dict(title="A|B", status="code-written", evidence_incomplete=True, review="C\nD")]
    patches = {"first": {"classification": "b"}, "second": {"classification": "a"}}
    assert summary(data * 2, patches) == "areas (2): code-written=2\npatches (2): a=1, b=1"
    result = render("a" + START + END + "b", data)
    assert r"| A\|B | code-written * | C D |" in result and result.startswith("a") and result.endswith("b")
    assert render(result, data) == result
    try:
        render(END + START, data)
    except ValueError:
        print("status rendering tests passed")
        return
    raise AssertionError("reversed markers accepted")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--summary", action="store_true", help="print evidence and patch counts only")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    areas = tomllib.loads((ROOT / "porting.toml").read_text(encoding="utf-8"))["area"]
    if args.summary:
        inventory = ROOT / "kernel/patches/xnu-12377.121.6/CLASSIFICATION.toml"
        patches = tomllib.loads(inventory.read_text(encoding="utf-8"))["patches"]
        print(summary(areas, patches))
        return
    path = ROOT / "README.md"
    text = path.read_text(encoding="utf-8")
    output = render(text, areas)
    if args.check and output != text:
        raise SystemExit("README.md out of date. Run python3 tools/gen-status.py")
    if output != text:
        path.write_text(output, encoding="utf-8")
    print(f"{len(areas)} status rows synchronized")


if __name__ == "__main__":
    main()
