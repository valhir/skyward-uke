#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline unit tests for tools/pr-check using synthetic temporary repositories."""
from __future__ import annotations

import hashlib
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
import io
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

REPO_ROOT = Path(__file__).resolve().parents[2]
PR_CHECK_PATH = REPO_ROOT / "tools" / "pr-check"

SCRIPT_NAMES = (
    "privacy-scan.py",
    "check-doc-links.py",
    "gen-status.py",
    "check-local-paths.py",
    "check-licenses.py",
    "check-repo-integrity.py",
    "check-porting.py",
    "check-patch-series.py",
    "check-pins.py",
    "check-boot-args-golden.py",
    "check-preflash-bundles.py",
    "host-tests.py",
)


def load_pr_check_module():
    loader = SourceFileLoader("pr_check_mod", str(PR_CHECK_PATH))
    spec = spec_from_loader(loader.name, loader)
    assert spec is not None
    module = module_from_spec(spec)
    sys.modules[loader.name] = module
    loader.exec_module(module)
    return module


def snapshot_tree(root: Path) -> dict[str, str]:
    state: dict[str, str] = {}
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_dir():
            state[rel + "/"] = "DIR"
        else:
            state[rel] = hashlib.sha256(path.read_bytes()).hexdigest()
    return state


def make_fake_repo(base: Path, *, log_file: Path, fail_map: dict[str, int] | None = None,
                   omit: set[str] | None = None) -> Path:
    fail_map = fail_map or {}
    omit = omit or set()
    repo = base / "repo"
    tools = repo / "tools"
    tools.mkdir(parents=True)
    shutil.copy2(PR_CHECK_PATH, tools / "pr-check")
    (repo / "helper_mod.py").write_text("VALUE = 1\n", encoding="utf-8")

    for name in SCRIPT_NAMES:
        if name in omit:
            continue
        code = fail_map.get(name, 0)
        script = f"""#!/usr/bin/env python3
import os, py_compile, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
py_compile.compile(str(root / "helper_mod.py"), doraise=True)
assert os.environ.get("PYTHONDONTWRITEBYTECODE") == "1"
assert os.environ.get("PYTHONPYCACHEPREFIX")
with open({str(log_file)!r}, "a", encoding="utf-8") as fh:
    fh.write({name!r} + " " + " ".join(sys.argv[1:]) + "\\n")
sys.exit({code})
"""
        (tools / name).write_text(script, encoding="utf-8")

    subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
    subprocess.run(["git", "config", "user.name", "Test User"], cwd=repo, check=True)
    subprocess.run(["git", "config", "user.email", "test@example.invalid"], cwd=repo, check=True)
    subprocess.run(["git", "add", "."], cwd=repo, check=True)
    subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True)
    return repo


class PrCheckTests(unittest.TestCase):
    def _run_cli(self, repo: Path, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, "-B", str(repo / "tools" / "pr-check"), *args],
            cwd=repo,
            capture_output=True,
            text=True,
        )

    def test_list_quick_and_full_do_not_execute_anything(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)

            quick = self._run_cli(repo, "--quick", "--list")
            self.assertEqual(quick.returncode, 0, quick.stderr)
            self.assertIn("[RUN ] pins", quick.stdout)
            self.assertIn("[SKIP] host-tests", quick.stdout)
            self.assertIn("host-tests.py --all", quick.stdout)
            self.assertFalse(log.exists())

            full = self._run_cli(repo, "--full", "--list")
            self.assertEqual(full.returncode, 0, full.stderr)
            self.assertIn("[RUN ] host-tests", full.stdout)
            self.assertIn("host-tests.py --all", full.stdout)
            self.assertFalse(log.exists())

    def test_quick_all_pass_skips_host_tests_and_is_readonly(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)
            before = snapshot_tree(repo)

            proc = self._run_cli(repo, "--quick")
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS    privacy-scan", proc.stdout)
            self.assertIn("PASS    pins", proc.stdout)
            self.assertIn("PASS    boot-args", proc.stdout)
            self.assertIn("SKIP    host-tests", proc.stdout)
            self.assertIn("Summary: 11 passed, 0 failed, 1 skipped", proc.stdout)

            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(calls), 10)
            self.assertFalse(any(line.startswith("host-tests.py") for line in calls))
            self.assertEqual(snapshot_tree(repo), before)
            self.assertFalse((repo / "__pycache__").exists())

    def test_full_runs_host_tests_with_all_flag(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)
            before = snapshot_tree(repo)

            proc = self._run_cli(repo, "--full")
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS    host-tests", proc.stdout)
            self.assertIn("Summary: 12 passed, 0 failed, 0 skipped", proc.stdout)

            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertIn("host-tests.py --all", calls)
            self.assertEqual(snapshot_tree(repo), before)

    def test_failure_aggregation_continues_remaining_steps(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log, fail_map={"check-doc-links.py": 2})

            proc = self._run_cli(repo, "--full")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("FAIL    doc-links", proc.stdout)
            self.assertIn("exit=2", proc.stdout)
            self.assertIn("PASS    pins", proc.stdout)
            self.assertIn("PASS    host-tests", proc.stdout)
            self.assertIn("Summary: 11 passed, 1 failed, 0 skipped", proc.stdout)

            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertIn("check-pins.py ", calls)
            self.assertIn("host-tests.py --all", calls)

    def test_missing_script_fails_and_continues(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log, omit={"check-licenses.py"})

            proc = self._run_cli(repo, "--quick")
            self.assertEqual(proc.returncode, 1)
            self.assertIn("FAIL    licenses", proc.stdout)
            self.assertIn("missing script: tools/check-licenses.py", proc.stdout)
            self.assertIn("PASS    pins", proc.stdout)
            self.assertIn("SKIP    host-tests", proc.stdout)
            self.assertIn("Summary: 10 passed, 1 failed, 1 skipped", proc.stdout)

    def test_diff_and_staged_passthrough_and_arg_validation(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)

            diff_run = self._run_cli(repo, "--quick", "--diff", "HEAD")
            self.assertEqual(diff_run.returncode, 0, diff_run.stdout + diff_run.stderr)
            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertIn("privacy-scan.py --diff HEAD", calls)

            log.unlink()
            staged_run = self._run_cli(repo, "--quick", "--staged")
            self.assertEqual(staged_run.returncode, 0, staged_run.stdout + staged_run.stderr)
            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertIn("privacy-scan.py --staged", calls)

            bad_cases = (
                ("--quick", "--full"),
                ("--diff", "HEAD", "--staged"),
                ("--diff", "-bad"),
                ("--diff", ""),
            )
            for bad in bad_cases:
                res = self._run_cli(repo, *bad)
                self.assertEqual(res.returncode, 2, f"expected usage error for {bad}")

    def test_keyboard_interrupt_marks_remaining_skipped_and_returns_130(self):
        mod = load_pr_check_module()
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)
            seen: list[str] = []

            def fake_runner(cmd, _cwd, _env):
                seen.append(Path(cmd[-1]).name if cmd[0] == sys.executable else cmd[0])
                if len(seen) == 2:
                    raise KeyboardInterrupt()
                return 0

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = mod.main(["--full"], root=repo, runner=fake_runner)
            output = buf.getvalue()
            self.assertEqual(rc, 130)
            self.assertIn("PASS    whitespace", output)
            self.assertIn("SKIP    privacy-scan", output)
            self.assertIn("interrupted", output)
            self.assertIn("Summary: 1 passed, 0 failed, 11 skipped", output)

    def test_preflash_plan_and_require_external_no_skip(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "calls.log"
            repo = make_fake_repo(Path(tmp), log_file=log)

            plan = self._run_cli(repo, "--preflash", "--list")
            self.assertEqual(plan.returncode, 0, plan.stderr)
            self.assertIn("pr-check plan (preflash mode, read-only):", plan.stdout)
            self.assertIn("[RUN ] boot-args", plan.stdout)
            self.assertIn("--require-external", plan.stdout)
            self.assertIn("[RUN ] verify-bundle", plan.stdout)
            self.assertIn("[SKIP] host-tests", plan.stdout)
            self.assertFalse(log.exists())

            ext_dir = Path(tmp) / "custom-winf"
            proc = self._run_cli(repo, "--preflash", "--preflash-dir", str(ext_dir))
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS    boot-args", proc.stdout)
            self.assertIn("PASS    verify-bundle", proc.stdout)
            self.assertIn("SKIP    host-tests", proc.stdout)
            self.assertIn("Summary: 12 passed, 0 failed, 1 skipped", proc.stdout)
            calls = log.read_text(encoding="utf-8").splitlines()
            self.assertIn("check-boot-args-golden.py --require-external", calls)
            self.assertIn(
                f"check-preflash-bundles.py --require-external --external-dir {ext_dir}",
                calls,
            )

            # Real script: missing external directory MUST fail (exit != 0), never SKIP.
            missing_dir = Path(tmp) / "does-not-exist"
            real_bundle_chk = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(REPO_ROOT / "tools/check-preflash-bundles.py"),
                    "--require-external",
                    "--external-dir",
                    str(missing_dir),
                ],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(real_bundle_chk.returncode, 0)
            self.assertIn("FAIL missing required preflash file(s)", real_bundle_chk.stderr)
            self.assertNotIn("SKIP", real_bundle_chk.stdout + real_bundle_chk.stderr)

            # In fake repo wired to exit 1 when external files are missing, --preflash fails loudly.
            log2 = Path(tmp) / "calls2.log"
            repo2_base = Path(tmp) / "r2"
            repo2 = make_fake_repo(
                repo2_base,
                log_file=log2,
                fail_map={
                    "check-boot-args-golden.py": 1,
                    "check-preflash-bundles.py": 1,
                },
            )
            fail_run = self._run_cli(repo2, "--preflash")
            self.assertEqual(fail_run.returncode, 1)
            self.assertIn("FAIL    boot-args", fail_run.stdout)
            self.assertIn("FAIL    verify-bundle", fail_run.stdout)
            self.assertNotIn("SKIP    boot-args", fail_run.stdout)
            self.assertNotIn("SKIP    verify-bundle", fail_run.stdout)


if __name__ == "__main__":
    unittest.main()
