#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for image/bringup/project-links.sh and org.muyu.project-links.plist."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "image" / "bringup" / "project-links.sh"
PLIST = REPO_ROOT / "image" / "bringup" / "org.muyu.project-links.plist"
DISABLED_JOBS = REPO_ROOT / "image" / "disabled-jobs"


def _make_fake_launchctl(bin_dir: Path, log_path: Path, *, fail_on: str = "") -> Path:
    exe = bin_dir / "launchctl"
    exe.write_text(
        "#!/bin/sh\n"
        f'printf "%s\\n" "$*" >> "{log_path}"\n'
        f'if [ -n "{fail_on}" ] && [ "$2" = "{fail_on}" ]; then exit 42; fi\n'
        "exit 0\n"
    )
    exe.chmod(0o755)
    return exe


class ProjectLinksTests(unittest.TestCase):
    def test_script_syntax_and_no_bootout(self) -> None:
        subprocess.run(["/bin/sh", "-n", str(SCRIPT)], check=True)
        # Ensure no executable line calls launchctl bootout (comment may explain why).
        code_lines = [
            line for line in SCRIPT.read_text().splitlines()
            if not line.lstrip().startswith("#")
        ]
        for line in code_lines:
            self.assertNotIn("bootout", line, f"bootout forbidden in project-links.sh: {line!r}")

    def test_plist_valid_and_matches_overlay_path(self) -> None:
        if shutil.which("plutil"):
            subprocess.run(["plutil", "-lint", str(PLIST)], check=True, capture_output=True)
        data = plistlib.loads(PLIST.read_bytes())
        self.assertEqual(data["Label"], "org.muyu.project-links")
        self.assertEqual(
            data["ProgramArguments"],
            ["/bin/sh", "/Library/Application Support/Muyu/bin/project-links.sh"],
        )
        self.assertTrue(data["RunAtLoad"])
        self.assertTrue(data["LaunchOnlyOnce"])

    def test_disabled_jobs_excludes_perfpowerservices_and_powerloghelperd(self) -> None:
        entries = [
            line.split("#", 1)[0].strip()
            for line in DISABLED_JOBS.read_text().splitlines()
        ]
        entries = [e for e in entries if e]
        self.assertNotIn("com.apple.PerfPowerServices", entries)
        self.assertNotIn("com.apple.PerfPowerServicesExtended", entries)
        self.assertNotIn("com.apple.powerlogHelperd", entries)

    def _run(
        self,
        src: Path,
        state_dir: Path,
        launchctl: Path,
        *,
        gui_uids: str = "501",
    ) -> subprocess.CompletedProcess[str]:
        sandbox_root = state_dir.parent / "_sandbox"
        ssh_marker = sandbox_root / ".muyu-ssh-bootstrapped"
        sandbox_root.mkdir(parents=True, exist_ok=True)
        ssh_marker.write_text("")
        env = dict(os.environ)
        env["MUYU_DISABLED_JOBS_STATE_DIR"] = str(state_dir)
        env["MUYU_LAUNCHCTL"] = str(launchctl)
        env["MUYU_GUI_UIDS"] = gui_uids
        env["MUYU_SYS_ROOT"] = str(sandbox_root / "sys")
        env["MUYU_DATA_ROOT"] = str(sandbox_root / "data")
        env["MUYU_SSH_MARKER"] = str(ssh_marker)
        return subprocess.run(
            ["/bin/sh", str(SCRIPT), str(src)],
            env=env,
            capture_output=True,
            text=True,
        )

    def test_first_apply_idempotency_comment_edit_and_incremental_sync(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl = _make_fake_launchctl(root, log)

            # 1) First apply on real image/disabled-jobs
            res = self._run(DISABLED_JOBS, state_dir, lctl)
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = [ln for ln in log.read_text().splitlines() if ln]
            self.assertIn("disable system/com.apple.watchdogd", calls)
            self.assertIn("disable system/com.apple.mobileactivationd", calls)
            self.assertIn("disable system/com.apple.prngseedd", calls)
            self.assertIn("disable system/com.apple.security.xprotectd", calls)
            self.assertIn("disable system/com.apple.endpointsecurity.endpointsecurityd", calls)
            self.assertIn("disable system/com.apple.modelcatalogd", calls)
            self.assertIn("disable system/com.apple.security.cryptexd", calls)
            self.assertIn("disable gui/501/com.apple.ModelCatalogAgent", calls)
            self.assertEqual(len(calls), 8)
            for c in calls:
                self.assertNotIn("bootout", c)

            # Verify recorded hash matches SHA-256 of source.
            expected_hash = hashlib.sha256(DISABLED_JOBS.read_bytes()).hexdigest()
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs.sha256").read_text().strip(),
                expected_hash,
            )

            # 2) Second run with unchanged file -> zero launchctl calls
            log.write_text("")
            res2 = self._run(DISABLED_JOBS, state_dir, lctl)
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual(log.read_text(), "")
            self.assertEqual(res2.stderr, "")

            # 3) Comment/blank/CRLF-only edit -> hash updates, zero launchctl calls
            custom = root / "disabled-jobs"
            custom.write_bytes(
                b"\r\n# leading comment\r\n"
                + DISABLED_JOBS.read_text().replace("\n", "\r\n").encode()
                + b"\r\n   # trailing comment\r\n\r\n"
            )
            log.write_text("")
            res3 = self._run(custom, state_dir, lctl)
            self.assertEqual(res3.returncode, 0, res3.stderr)
            self.assertEqual(log.read_text(), "")
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs.sha256").read_text().strip(),
                hashlib.sha256(custom.read_bytes()).hexdigest(),
            )

            # 4) Incremental add + remove + invalid line
            custom.write_text(
                "com.apple.watchdogd  # keep\n"
                "com.apple.mobileactivationd\n"
                "com.apple.prngseedd\n"
                "# removed xprotectd & endpointsecurityd & modelcatalogd & cryptexd & ModelCatalogAgent\n"
                "com.example.newdaemon # newly added\n"
                "bad job;rm -rf /\n"
                "gui/bad;label\n"
                "\n"
            )
            log.write_text("")
            res4 = self._run(custom, state_dir, lctl)
            self.assertEqual(res4.returncode, 0, res4.stderr)
            calls4 = [ln for ln in log.read_text().splitlines() if ln]
            self.assertEqual(
                calls4,
                [
                    "disable system/com.example.newdaemon",
                    "enable system/com.apple.endpointsecurity.endpointsecurityd",
                    "enable system/com.apple.modelcatalogd",
                    "enable system/com.apple.security.cryptexd",
                    "enable system/com.apple.security.xprotectd",
                    "enable gui/501/com.apple.ModelCatalogAgent",
                ],
            )
            for c in calls4:
                self.assertNotIn("bootout", c)

    def test_missing_source_and_launchctl_failure_no_hash_commit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl = _make_fake_launchctl(root, log, fail_on="system/com.apple.prngseedd")

            # Missing source exits cleanly with zero launchctl calls.
            res_missing = self._run(root / "does-not-exist", state_dir, lctl)
            self.assertEqual(res_missing.returncode, 0)
            self.assertEqual(log.read_text(), "")

            # Failure commits actually-applied entries to STATE, omits failed entry,
            # and does NOT advance STATE_HASH so next boot retries the failed entry.
            src = root / "jobs"
            src.write_text("com.apple.prngseedd\ncom.apple.mobileactivationd")  # also no trailing newline
            res_fail = self._run(src, state_dir, lctl)
            self.assertNotEqual(res_fail.returncode, 0)
            self.assertFalse((state_dir / "muyu-disabled-jobs.sha256").exists())
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs").read_text().splitlines(),
                ["com.apple.mobileactivationd"],
            )

    def test_gui_failure_preserves_system_state_and_retries_then_commits_hash(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl_fail = _make_fake_launchctl(root, log, fail_on="gui/501/com.apple.ModelCatalogAgent")

            # Early boot: gui/501 fails, all 7 system/* jobs succeed and are committed to STATE.
            res1 = self._run(DISABLED_JOBS, state_dir, lctl_fail)
            self.assertNotEqual(res1.returncode, 0)
            self.assertFalse((state_dir / "muyu-disabled-jobs.sha256").exists())
            applied = (state_dir / "muyu-disabled-jobs").read_text().splitlines()
            self.assertIn("com.apple.watchdogd", applied)
            self.assertIn("com.apple.mobileactivationd", applied)
            self.assertIn("com.apple.prngseedd", applied)
            self.assertIn("com.apple.security.xprotectd", applied)
            self.assertIn("com.apple.endpointsecurity.endpointsecurityd", applied)
            self.assertIn("com.apple.modelcatalogd", applied)
            self.assertIn("com.apple.security.cryptexd", applied)
            self.assertNotIn("gui/com.apple.ModelCatalogAgent", applied)
            self.assertEqual(len(applied), 7)

            # Retry once gui/501 is available: only gui/501 is applied, then STATE_HASH is written.
            log.write_text("")
            lctl_ok = _make_fake_launchctl(root, log)
            res2 = self._run(DISABLED_JOBS, state_dir, lctl_ok)
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual(
                [ln for ln in log.read_text().splitlines() if ln],
                ["disable gui/501/com.apple.ModelCatalogAgent"],
            )
            self.assertIn(
                "gui/com.apple.ModelCatalogAgent",
                (state_dir / "muyu-disabled-jobs").read_text().splitlines(),
            )
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs.sha256").read_text().strip(),
                hashlib.sha256(DISABLED_JOBS.read_bytes()).hexdigest(),
            )

            # Removing a system/* job after a partial gui failure still re-enables it cleanly.
            res3_src = root / "jobs-no-xprotect"
            res3_src.write_text(
                "\n".join(
                    ln for ln in DISABLED_JOBS.read_text().splitlines()
                    if "com.apple.security.xprotectd" not in ln
                )
            )
            log.write_text("")
            res3 = self._run(res3_src, state_dir, lctl_fail)
            self.assertEqual(res3.returncode, 0, res3.stderr)
            self.assertEqual(
                [ln for ln in log.read_text().splitlines() if ln],
                ["enable system/com.apple.security.xprotectd"],
            )
            self.assertNotIn(
                "com.apple.security.xprotectd",
                (state_dir / "muyu-disabled-jobs").read_text().splitlines(),
            )

    def test_no_trailing_newline_is_not_dropped(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl = _make_fake_launchctl(root, log)
            src = root / "jobs-no-eol"
            src.write_bytes(b"com.apple.prngseedd\ncom.apple.mobileactivationd")
            res = self._run(src, state_dir, lctl)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                [ln for ln in log.read_text().splitlines() if ln],
                [
                    "disable system/com.apple.mobileactivationd",
                    "disable system/com.apple.prngseedd",
                ],
            )


if __name__ == "__main__":
    unittest.main()
