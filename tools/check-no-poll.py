#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Static lint for polling loops and sub-100 ms timer intervals in drivers/.

Flags:
  - iosleep-in-loop: IOSleep(...) calls inside for/while/do loops
  - short-timer:     setTimeoutMS(<100), setTimeoutUS(<100000), or
                     clock_interval_to_deadline(<100, kMillisecondScale, ...) /
                     clock_interval_to_deadline(<100000, kMicrosecondScale, ...)
                     (including numeric ternary arms)

Exemptions:
  Annotate the line (or the immediately preceding line) with:
      // no-poll-exempt: <reason>
  or:
      /* no-poll-exempt: <reason> */
  An empty reason is ignored and still reported as unexempted.

Usage:
  python3 tools/check-no-poll.py [--info | --strict] [--diff BASE] [--json]
                                 [--show-exempt] [--include-tests] [PATH ...]
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
from pathlib import Path
import re
import subprocess
import sys
from typing import Iterable, Sequence

ROOT = Path(__file__).resolve().parents[1]
SOURCE_EXTS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".m", ".mm", ".inc"}
TEST_DIR_NAMES = {"tests", "test", "stubs", "stubs_mem"}
EXEMPT_RE = re.compile(r"\bno-poll-exempt\s*:\s*(\S[^\n*]*)")
INT_LIT_RE = re.compile(r"^\s*(0[xX][0-9a-fA-F']+|\d[\d']*)\s*(?:[uUlL]{0,3})\s*$")
TIMER_CALL_RE = re.compile(r"\b(setTimeoutMS|setTimeoutUS|clock_interval_to_deadline)\s*\(")
IOSLEEP_RE = re.compile(r"\bIOSleep\s*\(")
TOKEN_RE = re.compile(r"\b(for|while|do)\b|[{}();]")
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")


@dataclass(frozen=True)
class Finding:
    path: str
    line: int
    rule: str          # iosleep-in-loop | short-timer
    severity: str      # high | medium
    message: str
    exempt: bool = False
    exempt_reason: str = ""
    snippet: str = ""


def strip_comments_and_strings(text: str) -> tuple[str, dict[int, str], set[int]]:
    """Strip C/C++ comments and string/char literals while preserving line numbers.

    Returns (sanitized_code, exemptions_by_line, comment_only_exemption_lines).
    """
    out: list[str] = []
    exemptions: dict[int, str] = {}
    i = 0
    n = len(text)
    line = 1

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "/" and nxt == "/":
            end = text.find("\n", i)
            if end == -1:
                end = n
            comment = text[i + 2 : end]
            m = EXEMPT_RE.search(comment)
            if m:
                exemptions[line] = m.group(1).strip()
            out.append(" " * (end - i))
            i = end
            continue

        if ch == "/" and nxt == "*":
            end = text.find("*/", i + 2)
            if end == -1:
                end = n
                comment = text[i + 2 : end]
            else:
                comment = text[i + 2 : end]
                end += 2
            start_line = line
            for c in text[i:end]:
                if c == "\n":
                    out.append("\n")
                    line += 1
                else:
                    out.append(" ")
            m = EXEMPT_RE.search(comment)
            if m:
                # Attach block exemption to the line where the comment closes (or starts if single-line).
                exemptions[line] = m.group(1).strip()
                exemptions.setdefault(start_line, m.group(1).strip())
            i = end
            continue

        if ch in ('"', "'"):
            quote = ch
            out.append(" ")
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    if text[i + 1] == "\n":
                        out.append(" \n")
                        line += 1
                    else:
                        out.append("  ")
                    i += 2
                    continue
                if c == "\n":
                    out.append("\n")
                    line += 1
                    i += 1
                    continue
                out.append(" ")
                i += 1
                if c == quote:
                    break
            continue

        if ch == "\n":
            line += 1
        out.append(ch)
        i += 1

    sanitized = "".join(out)
    sanitized_lines = sanitized.splitlines()
    comment_only_lines = {
        ln for ln in exemptions
        if 1 <= ln <= len(sanitized_lines) and not sanitized_lines[ln - 1].strip()
    }
    return sanitized, exemptions, comment_only_lines


def _line_offsets(text: str) -> list[int]:
    offsets = [0]
    pos = text.find("\n")
    while pos != -1:
        offsets.append(pos + 1)
        pos = text.find("\n", pos + 1)
    return offsets


def _pos_to_line(offsets: Sequence[int], pos: int) -> int:
    lo, hi = 0, len(offsets) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        if offsets[mid] <= pos:
            lo = mid + 1
        else:
            hi = mid - 1
    return hi + 1


def _find_matching_paren(text: str, open_idx: int) -> int:
    depth = 0
    for i in range(open_idx, len(text)):
        ch = text[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def _split_top_level_args(arg_text: str) -> list[str]:
    args: list[str] = []
    start = 0
    depth = 0
    for i, ch in enumerate(arg_text):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth = max(0, depth - 1)
        elif ch == "," and depth == 0:
            args.append(arg_text[start:i].strip())
            start = i + 1
    tail = arg_text[start:].strip()
    if tail:
        args.append(tail)
    return args


def _parse_int_literal(expr: str) -> int | None:
    expr = expr.strip()
    while expr.startswith("(") and expr.endswith(")") and _find_matching_paren(expr, 0) == len(expr) - 1:
        expr = expr[1:-1].strip()
    m = INT_LIT_RE.match(expr)
    if not m:
        return None
    raw = m.group(1).replace("'", "")
    try:
        return int(raw, 0)
    except ValueError:
        return None


def _short_numeric_values(expr: str, limit: int) -> list[int]:
    """Return numeric literal values < limit from expr or top-level ternary arms."""
    direct = _parse_int_literal(expr)
    if direct is not None:
        return [direct] if direct < limit else []

    # Handle simple ternary: cond ? a : b (including nested ternaries).
    values: list[int] = []
    depth = 0
    q_idx = -1
    for i, ch in enumerate(expr):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth = max(0, depth - 1)
        elif ch == "?" and depth == 0:
            q_idx = i
            break
    if q_idx == -1:
        return []

    ternary_depth = 0
    colon_idx = -1
    depth = 0
    for i in range(q_idx + 1, len(expr)):
        ch = expr[i]
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth = max(0, depth - 1)
        elif depth == 0:
            if ch == "?":
                ternary_depth += 1
            elif ch == ":":
                if ternary_depth == 0:
                    colon_idx = i
                    break
                ternary_depth -= 1
    if colon_idx == -1:
        return []

    left = expr[q_idx + 1 : colon_idx].strip()
    right = expr[colon_idx + 1 :].strip()
    values.extend(_short_numeric_values(left, limit))
    values.extend(_short_numeric_values(right, limit))
    return values


def _loop_spans(code: str) -> list[tuple[int, int, str]]:
    """Return (start_pos, end_pos, keyword) spans for loop bodies in sanitized code."""
    spans: list[tuple[int, int, str]] = []
    n = len(code)
    i = 0

    def skip_ws(pos: int) -> int:
        while pos < n and code[pos].isspace():
            pos += 1
        return pos

    def find_matching_brace(open_idx: int) -> int:
        depth = 0
        for p in range(open_idx, n):
            c = code[p]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return p
        return n - 1

    def find_stmt_end(start: int) -> int:
        paren = 0
        brace = 0
        for p in range(start, n):
            c = code[p]
            if c == "(":
                paren += 1
            elif c == ")":
                paren = max(0, paren - 1)
            elif c == "{":
                brace += 1
            elif c == "}":
                if brace == 0:
                    return p
                brace -= 1
            elif c == ";" and paren == 0 and brace == 0:
                return p
        return n - 1

    while i < n:
        m = TOKEN_RE.search(code, i)
        if not m:
            break
        tok = m.group(0)
        if tok in ("for", "while"):
            # Skip 'while (...)' closing clause of a do-while? We still record the loop span for the body below.
            p = skip_ws(m.end())
            if p >= n or code[p] != "(":
                i = m.end()
                continue
            close_paren = _find_matching_paren(code, p)
            if close_paren == -1:
                i = m.end()
                continue
            body_start = skip_ws(close_paren + 1)
            if body_start >= n or code[body_start] == ";":
                i = body_start + 1
                continue
            if code[body_start] == "{":
                body_end = find_matching_brace(body_start)
                spans.append((body_start, body_end, tok))
                # Continue scanning inside the body so nested loops are also captured.
                i = body_start + 1
            else:
                body_end = find_stmt_end(body_start)
                spans.append((body_start, body_end, tok))
                i = body_start
            continue
        if tok == "do":
            body_start = skip_ws(m.end())
            if body_start < n and code[body_start] == "{":
                body_end = find_matching_brace(body_start)
                spans.append((body_start, body_end, "do"))
                i = body_start + 1
                continue
            if body_start < n and code[body_start] != ";":
                body_end = find_stmt_end(body_start)
                spans.append((body_start, body_end, "do"))
                i = body_start
                continue
        i = m.end()
    return spans


def _exemption_for(exemptions: dict[int, str], comment_only_lines: set[int], line: int) -> str | None:
    if line in exemptions:
        return exemptions[line]
    if (line - 1) in comment_only_lines:
        return exemptions[line - 1]
    return None


def scan_text(text: str, rel_path: str) -> list[Finding]:
    """Scan a single C/C++ source string and return all findings."""
    raw_lines = text.splitlines()
    code, exemptions, comment_only_lines = strip_comments_and_strings(text)
    offsets = _line_offsets(code)
    findings: list[Finding] = []
    seen: set[tuple[int, str]] = set()

    # 1. IOSleep(...) inside for/while/do loop body.
    spans = _loop_spans(code)
    for m in IOSLEEP_RE.finditer(code):
        pos = m.start()
        enclosing = [s for s in spans if s[0] <= pos <= s[1]]
        if not enclosing:
            continue
        # Pick innermost enclosing loop for clearest message.
        inner = min(enclosing, key=lambda s: s[1] - s[0])
        line = _pos_to_line(offsets, pos)
        if (line, "iosleep-in-loop") in seen:
            continue
        seen.add((line, "iosleep-in-loop"))
        open_paren = m.end() - 1
        close_paren = _find_matching_paren(code, open_paren)
        arg = code[open_paren + 1 : close_paren].strip() if close_paren != -1 else "?"
        ms_val = _parse_int_literal(arg)
        severity = "medium" if (ms_val is not None and ms_val >= 100) else "high"
        reason = _exemption_for(exemptions, comment_only_lines, line)
        snippet = raw_lines[line - 1].strip() if 1 <= line <= len(raw_lines) else ""
        findings.append(
            Finding(
                path=rel_path,
                line=line,
                rule="iosleep-in-loop",
                severity=severity,
                message=f"IOSleep({arg}) inside {inner[2]} loop",
                exempt=reason is not None,
                exempt_reason=reason or "",
                snippet=snippet[:160],
            )
        )

    # 2. Sub-100 ms timers.
    for m in TIMER_CALL_RE.finditer(code):
        fn = m.group(1)
        open_paren = m.end() - 1
        close_paren = _find_matching_paren(code, open_paren)
        if close_paren == -1:
            continue
        args = _split_top_level_args(code[open_paren + 1 : close_paren])
        if not args:
            continue

        short_vals: list[int] = []
        unit = "ms"
        limit = 100
        if fn == "setTimeoutMS":
            short_vals = _short_numeric_values(args[0], 100)
        elif fn == "setTimeoutUS":
            unit = "us"
            limit = 100_000
            short_vals = _short_numeric_values(args[0], 100_000)
        elif fn == "clock_interval_to_deadline" and len(args) >= 2:
            scale = args[1].strip()
            if scale == "kMillisecondScale":
                short_vals = _short_numeric_values(args[0], 100)
            elif scale == "kMicrosecondScale":
                unit = "us"
                limit = 100_000
                short_vals = _short_numeric_values(args[0], 100_000)
            else:
                continue
        else:
            continue

        if not short_vals:
            continue
        line = _pos_to_line(offsets, m.start())
        if (line, "short-timer") in seen:
            continue
        seen.add((line, "short-timer"))
        reason = _exemption_for(exemptions, comment_only_lines, line)
        snippet = raw_lines[line - 1].strip() if 1 <= line <= len(raw_lines) else ""
        smallest = min(short_vals)
        msg = (
            f"{fn}({args[0]}) uses {smallest} {unit} (< {limit} {unit})"
            if len(short_vals) == 1
            else f"{fn}({args[0]}) has interval < {limit} {unit} (min {smallest} {unit})"
        )
        findings.append(
            Finding(
                path=rel_path,
                line=line,
                rule="short-timer",
                severity="high",
                message=msg,
                exempt=reason is not None,
                exempt_reason=reason or "",
                snippet=snippet[:160],
            )
        )

    findings.sort(key=lambda f: (f.path, f.line, f.rule))
    return findings


def is_test_path(rel_path: Path) -> bool:
    parts = set(rel_path.parts)
    if parts & TEST_DIR_NAMES:
        return True
    name = rel_path.name
    return "_host." in name or "_test." in name or name.startswith("test_")


def iter_source_files(root: Path, targets: Sequence[Path], include_tests: bool) -> Iterable[tuple[Path, str]]:
    seen: set[Path] = set()
    for target in targets:
        abs_target = target if target.is_absolute() else root / target
        if not abs_target.exists():
            continue
        candidates = [abs_target] if abs_target.is_file() else sorted(abs_target.rglob("*"))
        for path in candidates:
            if not path.is_file() or path.suffix not in SOURCE_EXTS:
                continue
            resolved = path.resolve()
            if resolved in seen:
                continue
            seen.add(resolved)
            try:
                rel = resolved.relative_to(root.resolve())
            except ValueError:
                rel = path
            if not include_tests and is_test_path(rel):
                continue
            yield path, rel.as_posix()


def git_changed_lines(root: Path, diff_base: str) -> dict[str, set[int]]:
    """Return mapping of repo-relative path -> added/modified line numbers vs diff_base."""
    out = subprocess.check_output(
        ["git", "-C", str(root), "diff", "-U0", "--no-color", diff_base, "--"],
        text=True,
    )
    changed: dict[str, set[int]] = {}
    cur_file: str | None = None
    for line in out.splitlines():
        if line.startswith("+++ b/"):
            cur_file = line[6:]
            changed.setdefault(cur_file, set())
        elif line.startswith("+++ /dev/null"):
            cur_file = None
        elif line.startswith("@@") and cur_file is not None:
            m = HUNK_RE.match(line)
            if not m:
                continue
            start = int(m.group(1))
            count = int(m.group(2)) if m.group(2) is not None else 1
            if count > 0:
                changed[cur_file].update(range(start, start + count))
    return changed


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", help="Files or directories to scan (default: drivers/)")
    parser.add_argument("--root", type=Path, default=ROOT, help="Repository root (default: auto-detected)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--info", action="store_true", help="Report findings without failing (default)")
    mode.add_argument("--strict", action="store_true", help="Exit 1 if any unexempted finding is present")
    parser.add_argument(
        "--diff",
        metavar="BASE",
        default=None,
        help="Check only added/modified lines against Git revision BASE (exits 1 unless --info)",
    )
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    parser.add_argument("--show-exempt", action="store_true", help="Also print exempted sites in text output")
    parser.add_argument("--include-tests", action="store_true", help="Include tests/ and stubs/ files")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    targets = [Path(p) for p in args.paths] if args.paths else [Path("drivers")]

    changed: dict[str, set[int]] | None = None
    if args.diff is not None:
        try:
            changed = git_changed_lines(root, args.diff)
        except subprocess.CalledProcessError as exc:
            print(f"no-poll: git diff failed for {args.diff}: {exc}", file=sys.stderr)
            return 2

    all_findings: list[Finding] = []
    scanned_files = 0
    for path, rel in iter_source_files(root, targets, include_tests=args.include_tests):
        if changed is not None and rel not in changed:
            continue
        scanned_files += 1
        try:
            content = path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            print(f"no-poll: failed to read {rel}: {exc}", file=sys.stderr)
            continue
        for f in scan_text(content, rel):
            if changed is not None and f.line not in changed[rel]:
                continue
            all_findings.append(f)

    unexempted = [f for f in all_findings if not f.exempt]
    exempted = [f for f in all_findings if f.exempt]
    iosleep_count = sum(1 for f in unexempted if f.rule == "iosleep-in-loop")
    timer_count = sum(1 for f in unexempted if f.rule == "short-timer")

    if args.json:
        payload = {
            "scanned_files": scanned_files,
            "diff_base": args.diff,
            "counts": {
                "unexempted": len(unexempted),
                "exempted": len(exempted),
                "iosleep_in_loop": iosleep_count,
                "short_timer": timer_count,
            },
            "findings": [asdict(f) for f in all_findings],
        }
        print(json.dumps(payload, indent=2))
    else:
        print(
            f"no-poll: scanned={scanned_files} unexempted={len(unexempted)} "
            f"(iosleep_in_loop={iosleep_count}, short_timer={timer_count}) exempted={len(exempted)}"
        )
        for f in unexempted:
            print(f"  [{f.severity:<6}] {f.path}:{f.line}: {f.rule}: {f.message}")
        if args.show_exempt:
            for f in exempted:
                print(f"  [exempt] {f.path}:{f.line}: {f.rule}: {f.message} ({f.exempt_reason})")

    fail_on_findings = args.strict or (args.diff is not None and not args.info)
    if fail_on_findings and unexempted:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
