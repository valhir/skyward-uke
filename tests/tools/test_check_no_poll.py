#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for tools/check-no-poll.py."""
from __future__ import annotations

from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "tools" / "check-no-poll.py"


def load_mod():
    loader = SourceFileLoader("check_no_poll_mod", str(SCRIPT))
    spec = spec_from_loader(loader.name, loader)
    assert spec is not None
    mod = module_from_spec(spec)
    sys.modules[loader.name] = mod
    loader.exec_module(mod)
    return mod


class CheckNoPollTests(unittest.TestCase):
    def setUp(self):
        self.mod = load_mod()

    def test_flags_iosleep_in_for_while_do_loops(self):
        src = """
void a() {
    IOSleep(10); // outside loop: allowed
    for (int i = 0; i < 10; ++i) IOSleep(5);
    while (busy) {
        IOSleep(1);
    }
    do {
        IOSleep(200);
    } while (retry);
}
"""
        findings = self.mod.scan_text(src, "drivers/foo.cpp")
        unex = [f for f in findings if not f.exempt]
        self.assertEqual([f.rule for f in unex], ["iosleep-in-loop"] * 3)
        self.assertEqual([f.severity for f in unex], ["high", "high", "medium"])
        self.assertIn("for loop", unex[0].message)
        self.assertIn("while loop", unex[1].message)
        self.assertIn("do loop", unex[2].message)

    def test_flags_short_timers_and_ternaries(self):
        src = """
void timers() {
    t->setTimeoutMS(100);
    t->setTimeoutMS(50);
    t->setTimeoutUS(100000);
    t->setTimeoutUS(16667);
    clock_interval_to_deadline(250, kMillisecondScale, &dl);
    clock_interval_to_deadline(20u, kMillisecondScale, &dl);
    clock_interval_to_deadline(fast ? 1u : 10u, kMillisecondScale, &dl);
    clock_interval_to_deadline(fast ? 1u : 100u, kMillisecondScale, &dl);
    clock_interval_to_deadline(50000, kMicrosecondScale, &dl);
    clock_interval_to_deadline(1, kSecondScale, &dl);
}
"""
        findings = self.mod.scan_text(src, "drivers/t.cpp")
        lines = [f.line for f in findings if f.rule == "short-timer"]
        self.assertEqual(lines, [4, 6, 8, 9, 10, 11])

    def test_ignores_comments_and_strings(self):
        src = """
void ok() {
    // while (1) { IOSleep(1); }
    /* for (;;) { setTimeoutMS(10); } */
    const char *s = "while (1) IOSleep(1); setTimeoutMS(5);";
    (void)s;
}
"""
        self.assertEqual(self.mod.scan_text(src, "drivers/ok.cpp"), [])

    def test_exemption_same_line_prev_line_and_empty_reason(self):
        src = """
void ex() {
    while (a) IOSleep(1); // no-poll-exempt: one-time IRQ drain
    // no-poll-exempt: fallback when IRQ is unavailable
    while (b) IOSleep(1);
    while (c) IOSleep(1); /* no-poll-exempt: bounded handshake */
    while (d) IOSleep(1); // no-poll-exempt:
}
"""
        findings = self.mod.scan_text(src, "drivers/ex.cpp")
        self.assertEqual(len(findings), 4)
        self.assertEqual([f.exempt for f in findings], [True, True, True, False])
        self.assertEqual(findings[0].exempt_reason, "one-time IRQ drain")
        self.assertEqual(findings[1].exempt_reason, "fallback when IRQ is unavailable")
        self.assertEqual(findings[2].exempt_reason, "bounded handshake")

    def test_cli_info_strict_diff_and_test_exclusion(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            (repo / "drivers" / "tests").mkdir(parents=True)
            clean = repo / "drivers" / "a.cpp"
            clean.write_text("void f() { while (x) IOSleep(100); // no-poll-exempt: ok\n}\n", encoding="utf-8")
            test_file = repo / "drivers" / "tests" / "fake_host.cpp"
            test_file.write_text("void g() { while (x) IOSleep(1); }\n", encoding="utf-8")

            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.email", "t@example.invalid"], cwd=repo, check=True)
            subprocess.run(["git", "add", "."], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True)

            # Strict passes when only exempted + tests exist.
            r_ok = subprocess.run(
                [sys.executable, "-B", str(SCRIPT), "--root", str(repo), "--strict", "--json"],
                capture_output=True, text=True,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stdout + r_ok.stderr)
            data = json.loads(r_ok.stdout)
            self.assertEqual(data["counts"]["unexempted"], 0)
            self.assertEqual(data["counts"]["exempted"], 1)

            # --include-tests catches fake_host.cpp.
            r_inc = subprocess.run(
                [sys.executable, "-B", str(SCRIPT), "--root", str(repo), "--strict", "--include-tests"],
                capture_output=True, text=True,
            )
            self.assertEqual(r_inc.returncode, 1)

            # Add an unexempted poll in a new line; --diff HEAD fails, --info passes.
            clean.write_text(
                "void f() { while (x) IOSleep(100); // no-poll-exempt: ok\n"
                "  for (int i = 0; i < 3; ++i) IOSleep(1);\n}\n",
                encoding="utf-8",
            )
            r_info = subprocess.run(
                [sys.executable, "-B", str(SCRIPT), "--root", str(repo), "--info"],
                capture_output=True, text=True,
            )
            self.assertEqual(r_info.returncode, 0)
            r_diff = subprocess.run(
                [sys.executable, "-B", str(SCRIPT), "--root", str(repo), "--diff", "HEAD"],
                capture_output=True, text=True,
            )
            self.assertEqual(r_diff.returncode, 1)
            self.assertIn("drivers/a.cpp:2: iosleep-in-loop", r_diff.stdout)


if __name__ == "__main__":
    unittest.main()
