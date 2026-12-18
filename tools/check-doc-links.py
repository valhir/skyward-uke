#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check local Markdown destinations, including images and reference definitions."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
FENCE = re.compile(r"^ {0,3}(`{3,}|~{3,})")
CODE = re.compile(r"(`+).*?\1")
LINK = re.compile(r"(?:\]\(\s*|^ {0,3}\[[^\]]+\]:\s*)(?:<([^>]+)>|((?:\\.|[^\s()\\]|\([^()]*\))+))")
EXTERNAL = re.compile(r"^(?:[a-zA-Z][\w+.-]*:|/)")


def links(text):
    fence = None
    for number, line in enumerate(text.splitlines(), 1):
        if fence:
            if re.fullmatch(r" {0,3}" + fence + r"\s*", line):
                fence = None
            continue
        start = FENCE.match(line)
        if start:
            fence = start[1][0] + "{%d,}" % len(start[1])
            continue
        for match in LINK.finditer(CODE.sub("", line)):
            target = match[1] or match[2]
            path = re.split("[?#]", target, maxsplit=1)[0]
            if path and not EXTERNAL.match(path):
                yield number, unquote(re.sub(r"\\([()])", r"\1", path))


def check(root, document, target):
    try:
        path = (document.parent / target).resolve()
        if not path.is_relative_to(root):
            return "outside repository"
        if not path.exists() or (target.endswith("/") and not path.is_dir()):
            return "missing destination"
    except (OSError, RuntimeError, ValueError):
        return "invalid destination"


def self_test():
    sample = """[`file`](../file%20a#x) ![image](img/a(b).png "title")
[id]: <file a>
[web](https://example.org) [ref](#anchor) [mail](mailto:x@y) `[inline](gone)`
~~~text
[example](ignore)
~~~~
[bad](missing?raw=1) [dir](../) [escape](../../)
"""
    found = list(links(sample))
    assert found == [(1, "../file a"), (1, "img/a(b).png"), (2, "file a"),
                     (7, "missing"), (7, "../"), (7, "../../")], found
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        (root / "docs").mkdir()
        (root / "file a").touch()
        doc = root / "docs/test.md"
        assert not check(root, doc, "../file a")
        assert not check(root, doc, "../")
        assert check(root, doc, "missing")
        assert check(root, doc, "../../")
    print("Documentation link self-test passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    if parser.parse_args().self_test:
        return self_test()
    files = subprocess.check_output(["git", "ls-files", "-co", "--exclude-standard", "-z"], cwd=ROOT, text=True)
    docs = [ROOT / f for f in files.split("\0") if f and
            (f in ("README.md", "CHANGELOG.md", "CONTRIBUTING.md", "SECURITY.md", "PROVENANCE.md", "tools/README.md") or f.startswith("kernel/patches/") and f.endswith("/README.md") or (f.startswith("docs/") and f.endswith(".md")) or
             (f.startswith(("drivers/", "userland/")) and Path(f).name == "README.md"))]
    failures = count = 0
    for doc in docs:
        try:
            content = doc.read_text(encoding="utf-8")
        except (OSError, UnicodeError) as error:
            print(f"{doc.relative_to(ROOT)}: {error}", file=sys.stderr)
            failures += 1
            continue
        for number, target in links(content):
            count += 1
            error = check(ROOT, doc, target)
            if error:
                print(f"{doc.relative_to(ROOT)}:{number}: {error}: {target}", file=sys.stderr)
                failures += 1
    print(f"{len(docs)} documents, {count} local links, {failures} failures")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
