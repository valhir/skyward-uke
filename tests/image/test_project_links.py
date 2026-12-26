#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for image/bringup/project-links.sh, org.muyu.project-links.plist, and B7 overlay hardening."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "image" / "bringup" / "project-links.sh"
PLIST = REPO_ROOT / "image" / "bringup" / "org.muyu.project-links.plist"
SPOTLIGHT_PLIST = REPO_ROOT / "image" / "bringup" / "org.unixnu.spotlight-off.plist"
DISABLED_JOBS = REPO_ROOT / "image" / "disabled-jobs"


def _make_fake_launchctl(
    bin_dir: Path,
    log_path: Path,
    *,
    fail_on: str = "",
    gui_session_up: bool = True,
    print_states: dict[str, str] | None = None,
) -> Path:
    exe = bin_dir / "launchctl"
    state_cases = []
    for target, output in (print_states or {}).items():
        escaped = output.replace("'", "'\\''")
        state_cases.append(f"  '{target}') printf '%s\\n' '{escaped}'; exit 0 ;;")
    state_block = "\n".join(state_cases)
    gui_rc = "0" if gui_session_up else "113"
    exe.write_text(
        "#!/bin/sh\n"
        f'printf "%s\\n" "$*" >> "{log_path}"\n'
        'if [ "$1" = "print" ]; then\n'
        '  case "$2" in\n'
        f"{state_block}\n"
        f'    gui/[0-9]*) exit {gui_rc} ;;\n'
        "    *) exit 113 ;;\n"
        "  esac\n"
        "fi\n"
        f'if [ -n "{fail_on}" ] && [ "$2" = "{fail_on}" ]; then exit 42; fi\n'
        "exit 0\n"
    )
    exe.chmod(0o755)
    return exe


class ProjectLinksTests(unittest.TestCase):
    def test_script_syntax_and_safe_bootout_guards(self) -> None:
        subprocess.run(["/bin/sh", "-n", str(SCRIPT)], check=True)
        text = SCRIPT.read_text(encoding="utf-8")
        self.assertNotIn("/Users/", text)
        code_lines = [
            line for line in text.splitlines()
            if not line.lstrip().startswith("#")
        ]
        code_body = "\n".join(code_lines)
        self.assertNotIn("kickstart", code_body)
        # Safe bootout must explicitly protect watchdogd and running jobs.
        self.assertIn("system/com.apple.watchdogd", code_body)
        self.assertIn('*"state = running"*', code_body)
        self.assertIn("bootout", code_body)

    def test_plists_valid_and_match_overlay_paths(self) -> None:
        for plist_path in (PLIST, SPOTLIGHT_PLIST):
            if shutil.which("plutil"):
                subprocess.run(["plutil", "-lint", str(plist_path)], check=True, capture_output=True)
        data = plistlib.loads(PLIST.read_bytes())
        self.assertEqual(data["Label"], "org.muyu.project-links")
        self.assertEqual(
            data["ProgramArguments"],
            ["/bin/sh", "/Library/Application Support/Muyu/bin/project-links.sh"],
        )
        self.assertTrue(data["RunAtLoad"])
        self.assertTrue(data["LaunchOnlyOnce"])

        sp = plistlib.loads(SPOTLIGHT_PLIST.read_bytes())
        self.assertEqual(sp["Label"], "org.unixnu.spotlight-off")
        self.assertTrue(sp["RunAtLoad"])
        self.assertTrue(sp["LaunchOnlyOnce"])
        self.assertIn(".unixnu-spotlight-enable", sp["ProgramArguments"][2])
        self.assertIn("/usr/bin/mdutil -a -i off", sp["ProgramArguments"][2])

    def test_disabled_jobs_policy_b7(self) -> None:
        entries = [
            line.split("#", 1)[0].strip()
            for line in DISABLED_JOBS.read_text().splitlines()
        ]
        entries = [e for e in entries if e]
        # Must remain enabled:
        for kept in (
            "com.apple.PerfPowerServices",
            "com.apple.PerfPowerServicesExtended",
            "com.apple.powerlogHelperd",
            "com.apple.security.cryptexd",
            "gui/com.apple.campo",
        ):
            self.assertNotIn(kept, entries)
        # Must be disabled (erhai parity + Z53 B7 CPU storm suppression):
        for required in (
            "com.apple.watchdogd",
            "com.apple.mobileactivationd",
            "com.apple.prngseedd",
            "com.apple.security.xprotectd",
            "com.apple.endpointsecurity.endpointsecurityd",
            "com.apple.modelcatalogd",
            "com.apple.spindump",
            "gui/com.apple.ModelCatalogAgent",
            "gui/com.apple.SoftwareUpdateNotificationManager",
            "gui/com.apple.mediaanalysisd",
            "gui/com.apple.photoanalysisd",
        ):
            self.assertIn(required, entries)

    def _run(
        self,
        src: Path,
        state_dir: Path,
        launchctl: Path,
        *,
        gui_uids: str = "501",
        extra_env: dict[str, str] | None = None,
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
        if extra_env:
            env.update(extra_env)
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
            lctl = _make_fake_launchctl(root, log, gui_session_up=True)

            # 1) First apply on real image/disabled-jobs
            res = self._run(DISABLED_JOBS, state_dir, lctl)
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = [ln for ln in log.read_text().splitlines() if ln]
            disable_calls = [c for c in calls if c.startswith("disable ")]
            for expected in (
                "disable system/com.apple.watchdogd",
                "disable system/com.apple.mobileactivationd",
                "disable system/com.apple.prngseedd",
                "disable system/com.apple.security.xprotectd",
                "disable system/com.apple.endpointsecurity.endpointsecurityd",
                "disable system/com.apple.modelcatalogd",
                "disable system/com.apple.spindump",
                "disable gui/501/com.apple.ModelCatalogAgent",
                "disable gui/501/com.apple.SoftwareUpdateNotificationManager",
                "disable gui/501/com.apple.mediaanalysisd",
                "disable gui/501/com.apple.photoanalysisd",
            ):
                self.assertIn(expected, disable_calls)
            self.assertNotIn("disable system/com.apple.security.cryptexd", disable_calls)
            self.assertEqual(len(disable_calls), 11)
            for c in calls:
                self.assertNotIn("bootout", c)

            # On macOS, disabled.501.plist is populated directly via PlistBuddy.
            if Path("/usr/libexec/PlistBuddy").is_file():
                d501 = root / "_sandbox/data/private/var/db/com.apple.xpc.launchd/disabled.501.plist"
                self.assertTrue(d501.is_file())
                parsed = plistlib.loads(d501.read_bytes())
                self.assertIs(parsed["com.apple.ModelCatalogAgent"], True)
                self.assertIs(parsed["com.apple.mediaanalysisd"], True)
                self.assertIs(parsed["com.apple.photoanalysisd"], True)
                self.assertIs(parsed["com.apple.SoftwareUpdateNotificationManager"], True)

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
                "com.example.newdaemon # newly added\n"
                "bad job;rm -rf /\n"
                "gui/bad;label\n"
                "\n"
            )
            log.write_text("")
            res4 = self._run(custom, state_dir, lctl)
            self.assertEqual(res4.returncode, 0, res4.stderr)
            calls4 = [
                ln for ln in log.read_text().splitlines()
                if ln.startswith(("disable ", "enable "))
            ]
            self.assertEqual(
                calls4,
                [
                    "disable system/com.example.newdaemon",
                    "enable system/com.apple.endpointsecurity.endpointsecurityd",
                    "enable system/com.apple.modelcatalogd",
                    "enable system/com.apple.security.xprotectd",
                    "enable system/com.apple.spindump",
                    "enable gui/501/com.apple.ModelCatalogAgent",
                    "enable gui/501/com.apple.SoftwareUpdateNotificationManager",
                    "enable gui/501/com.apple.mediaanalysisd",
                    "enable gui/501/com.apple.photoanalysisd",
                ],
            )
            if Path("/usr/libexec/PlistBuddy").is_file():
                d501 = root / "_sandbox/data/private/var/db/com.apple.xpc.launchd/disabled.501.plist"
                parsed = plistlib.loads(d501.read_bytes())
                self.assertIs(parsed["com.apple.ModelCatalogAgent"], False)
                self.assertIs(parsed["com.apple.mediaanalysisd"], False)

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").is_file(), "requires macOS PlistBuddy")
    def test_early_boot_gui_session_absent_writes_disabled_plist_and_succeeds(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            # Early boot: gui/501 session does not exist yet (launchctl print gui/501 -> 113).
            lctl = _make_fake_launchctl(root, log, gui_session_up=False)

            res = self._run(DISABLED_JOBS, state_dir, lctl)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue((state_dir / "muyu-disabled-jobs.sha256").is_file())
            applied = (state_dir / "muyu-disabled-jobs").read_text().splitlines()
            self.assertIn("gui/com.apple.mediaanalysisd", applied)
            self.assertIn("gui/com.apple.ModelCatalogAgent", applied)
            self.assertEqual(len(applied), 11)

            # Should NOT call `launchctl disable gui/501/...` when session is down;
            # instead disabled.501.plist is updated directly on disk via PlistBuddy.
            calls = log.read_text().splitlines()
            self.assertFalse(any(c.startswith("disable gui/501/") for c in calls), calls)
            d501 = root / "_sandbox/data/private/var/db/com.apple.xpc.launchd/disabled.501.plist"
            self.assertTrue(d501.is_file())
            parsed = plistlib.loads(d501.read_bytes())
            self.assertIs(parsed["com.apple.mediaanalysisd"], True)
            self.assertIs(parsed["com.apple.photoanalysisd"], True)
            self.assertIs(parsed["com.apple.ModelCatalogAgent"], True)
            self.assertIs(parsed["com.apple.SoftwareUpdateNotificationManager"], True)

    def test_bootout_only_non_running_and_never_watchdogd(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl = _make_fake_launchctl(
                root,
                log,
                gui_session_up=True,
                print_states={
                    "system/com.apple.watchdogd": "state = waiting",
                    "system/com.apple.spindump": "state = waiting",
                    "system/com.apple.prngseedd": "state = running",
                    "gui/501/com.apple.mediaanalysisd": "state = waiting",
                    "gui/501/com.apple.photoanalysisd": "state = running",
                },
            )
            src = root / "jobs"
            src.write_text(
                "com.apple.watchdogd\n"
                "com.apple.spindump\n"
                "com.apple.prngseedd\n"
                "gui/com.apple.mediaanalysisd\n"
                "gui/com.apple.photoanalysisd\n"
            )
            res = self._run(src, state_dir, lctl)
            self.assertEqual(res.returncode, 0, res.stderr)
            bootouts = [ln for ln in log.read_text().splitlines() if ln.startswith("bootout ")]
            self.assertIn("bootout system/com.apple.spindump", bootouts)
            self.assertIn("bootout gui/501/com.apple.mediaanalysisd", bootouts)
            self.assertNotIn("bootout system/com.apple.watchdogd", bootouts)
            self.assertNotIn("bootout system/com.apple.prngseedd", bootouts)
            self.assertNotIn("bootout gui/501/com.apple.photoanalysisd", bootouts)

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
            src.write_text("com.apple.prngseedd\ncom.apple.mobileactivationd")
            res_fail = self._run(src, state_dir, lctl)
            self.assertNotEqual(res_fail.returncode, 0)
            self.assertFalse((state_dir / "muyu-disabled-jobs.sha256").exists())
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs").read_text().splitlines(),
                ["com.apple.mobileactivationd"],
            )

    def test_gui_failure_without_plistbuddy_preserves_system_state_and_retries(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            log = root / "calls.log"
            log.write_text("")
            lctl_fail = _make_fake_launchctl(
                root, log, fail_on="gui/501/com.apple.ModelCatalogAgent", gui_session_up=False
            )
            no_pb = {"MUYU_PLISTBUDDY": str(root / "no-plistbuddy")}

            # Without PlistBuddy, gui/501 fails, all 7 system/* jobs succeed and are committed to STATE.
            res1 = self._run(DISABLED_JOBS, state_dir, lctl_fail, extra_env=no_pb)
            self.assertNotEqual(res1.returncode, 0)
            self.assertFalse((state_dir / "muyu-disabled-jobs.sha256").exists())
            applied = (state_dir / "muyu-disabled-jobs").read_text().splitlines()
            for sys_job in (
                "com.apple.watchdogd",
                "com.apple.mobileactivationd",
                "com.apple.prngseedd",
                "com.apple.security.xprotectd",
                "com.apple.endpointsecurity.endpointsecurityd",
                "com.apple.modelcatalogd",
                "com.apple.spindump",
            ):
                self.assertIn(sys_job, applied)
            self.assertNotIn("gui/com.apple.ModelCatalogAgent", applied)

            # Retry once gui/501 is available: only the missing gui job is applied, then STATE_HASH commits.
            log.write_text("")
            lctl_ok = _make_fake_launchctl(root, log, gui_session_up=True)
            res2 = self._run(DISABLED_JOBS, state_dir, lctl_ok, extra_env=no_pb)
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertIn("disable gui/501/com.apple.ModelCatalogAgent", log.read_text().splitlines())
            self.assertEqual(
                (state_dir / "muyu-disabled-jobs.sha256").read_text().strip(),
                hashlib.sha256(DISABLED_JOBS.read_bytes()).hexdigest(),
            )

    def test_erhai_runtime_defaults_and_spotlight_off_wiring(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            sandbox_data = root / "_sandbox/data"
            sandbox_sys = root / "_sandbox/sys"
            (sandbox_data / "private/var/db").mkdir(parents=True)
            (sandbox_data / "private/var/db/.AppleSetupDone").write_text("")

            # Stage org.unixnu.spotlight-off.plist in overlay.
            sp_overlay = sandbox_sys / "Library/Application Support/Muyu/LaunchDaemons/org.unixnu.spotlight-off.plist"
            sp_overlay.parent.mkdir(parents=True)
            sp_overlay.write_bytes(SPOTLIGHT_PLIST.read_bytes())

            lctl_log = root / "lctl.log"
            lctl_log.write_text("")
            chflags_log = root / "chflags.log"
            chflags_log.write_text("")
            dscl_log = root / "dscl.log"
            dscl_log.write_text("")
            defaults_log = root / "defaults.log"
            defaults_log.write_text("")

            lctl = _make_fake_launchctl(root, lctl_log)
            chflags = root / "chflags"
            chflags.write_text(f'#!/bin/sh\nprintf "%s\\n" "$*" >> "{chflags_log}"\nexit 0\n')
            chflags.chmod(0o755)
            dscl = root / "dscl"
            dscl.write_text(
                "#!/bin/sh\n"
                f'printf "%s\\n" "$*" >> "{dscl_log}"\n'
                'if [ "$2" = "-search" ]; then printf "muyu\\t\\tUniqueID = (\\n\\t501\\n)\\n"; exit 0; fi\n'
                'if [ "$2" = "-read" ]; then printf "AuthenticationAuthority: ;ShadowHash; ;DisabledTags;SecureToken\\n"; exit 0; fi\n'
                "exit 0\n"
            )
            dscl.chmod(0o755)
            defaults = root / "defaults"
            defaults.write_text(
                "#!/bin/sh\n"
                f'printf "%s\\n" "$*" >> "{defaults_log}"\n'
                'if [ "$1" = "read" ]; then exit 1; fi\n'
                "exit 0\n"
            )
            defaults.chmod(0o755)

            empty_jobs = root / "empty"
            empty_jobs.write_text("")
            res = self._run(
                empty_jobs,
                state_dir,
                lctl,
                extra_env={
                    "MUYU_CHFLAGS": str(chflags),
                    "MUYU_DSCL": str(dscl),
                    "MUYU_DEFAULTS": str(defaults),
                },
            )
            self.assertEqual(res.returncode, 0, res.stderr)

            # 1. SkipBluetoothAutomaticFirmwareUpdate created.
            bt_skip = sandbox_data / "private/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate"
            self.assertTrue(bt_skip.is_file())

            # 2. SetupAssistant.managed.plist written (valid plist) + chflags uchg invoked.
            setup_plist = sandbox_data / "Library/Managed Preferences/com.apple.SetupAssistant.managed.plist"
            self.assertTrue(setup_plist.is_file())
            if shutil.which("plutil"):
                subprocess.run(["plutil", "-lint", str(setup_plist)], check=True, capture_output=True)
            self.assertEqual(plistlib.loads(setup_plist.read_bytes()), {"SkipSetupItems": ["All"]})
            self.assertEqual(chflags_log.read_text().splitlines(), [f"uchg {setup_plist}"])

            # 3. SecureToken DisabledTags removed via dscl.
            self.assertTrue(
                any("-delete" in ln and ";DisabledTags;SecureToken" in ln for ln in dscl_log.read_text().splitlines())
            )

            # 4. Defaults written for BT GATT MTU 512, ScreenSharing, AirDrop.
            def_lines = defaults_log.read_text().splitlines()
            self.assertTrue(any("com.apple.MobileBluetooth.debug GATT -dict-add MTU -int 512" in ln for ln in def_lines))
            self.assertTrue(any("preventHighPerformanceConnections -bool true" in ln for ln in def_lines))
            self.assertTrue(any("PINPairingAirDrop -bool false" in ln for ln in def_lines))

            # 5. org.unixnu.spotlight-off.plist installed & bootstrapped.
            sp_data = sandbox_data / "Library/LaunchDaemons/org.unixnu.spotlight-off.plist"
            self.assertTrue(sp_data.is_file())
            self.assertEqual(stat.S_IMODE(sp_data.stat().st_mode), 0o644)
            self.assertEqual(sp_data.read_bytes(), SPOTLIGHT_PLIST.read_bytes())
            lctl_lines = lctl_log.read_text().splitlines()
            self.assertIn("enable system/org.unixnu.spotlight-off", lctl_lines)
            self.assertIn(f"bootstrap system {sp_data}", lctl_lines)

            # 6. Second run is idempotent on SetupAssistant (no second chflags) & BT skip.
            chflags_log.write_text("")
            res2 = self._run(
                empty_jobs,
                state_dir,
                lctl,
                extra_env={"MUYU_CHFLAGS": str(chflags)},
            )
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertEqual(chflags_log.read_text(), "")

    def test_wire_display_override_idempotent(self) -> None:
        override_src = REPO_ROOT / "drivers/soc/display/NativeGopDisplay/overrides/DisplayVendorID-610/DisplayProductID-8635"
        self.assertTrue(override_src.is_file())
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            state_dir = root / "state"
            sys_root = root / "sys"
            data_root = root / "data"
            staged = sys_root / "Library/Application Support/Muyu/share/Displays/DisplayVendorID-610/DisplayProductID-8635"
            staged.parent.mkdir(parents=True, exist_ok=True)
            staged.write_bytes(override_src.read_bytes())
            log = root / "calls.log"
            log.write_text("")
            lctl = _make_fake_launchctl(root, log)
            empty_jobs = root / "empty-jobs"
            empty_jobs.write_text("")
            env = {
                "MUYU_SYS_ROOT": str(sys_root),
                "MUYU_DATA_ROOT": str(data_root),
                "MUYU_DEFAULTS": "/usr/bin/true",
                "MUYU_DSCL": "/usr/bin/true",
                "MUYU_CHFLAGS": "/usr/bin/true",
            }
            res = self._run(empty_jobs, state_dir, lctl, extra_env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            dst = data_root / "Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/DisplayProductID-8635"
            self.assertTrue(dst.is_file())
            self.assertEqual(stat.S_IMODE(dst.stat().st_mode), 0o644)
            self.assertEqual(dst.read_bytes(), override_src.read_bytes())
            # Second run is idempotent (no re-install message).
            res2 = self._run(empty_jobs, state_dir, lctl, extra_env=env)
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertNotIn("installed", res2.stderr)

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
            disable_calls = [ln for ln in log.read_text().splitlines() if ln.startswith("disable ")]
            self.assertEqual(
                disable_calls,
                [
                    "disable system/com.apple.mobileactivationd",
                    "disable system/com.apple.prngseedd",
                ],
            )


if __name__ == "__main__":
    unittest.main()
