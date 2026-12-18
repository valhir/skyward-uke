#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Render the evidence table in README.md from porting.toml."""
import argparse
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


def self_test():
    data = [dict(title="A|B", status="code-written", evidence_incomplete=True, review="C\nD")]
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
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    path = ROOT / "README.md"
    text = path.read_text(encoding="utf-8")
    areas = tomllib.loads((ROOT / "porting.toml").read_text(encoding="utf-8"))["area"]
    output = render(text, areas)
    if args.check and output != text:
        raise SystemExit("README.md out of date. Run python3 tools/gen-status.py")
    if output != text:
        path.write_text(output, encoding="utf-8")
    print(f"{len(areas)} status rows synchronized")


if __name__ == "__main__":
    main()
