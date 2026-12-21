#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for W4: muyu-lab, record-build-provenance.py, verdict.py, and iterate.sh."""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
MUYU_LAB = REPO_ROOT / "tools" / "macos-lab" / "muyu-lab"
INSTALL_SH = REPO_ROOT / "tools" / "macos-lab" / "install.sh"
ITERATE_SH = REPO_ROOT / "tools" / "iterate.sh"
VERDICT_PY = REPO_ROOT / "tools" / "macos-lab" / "verdict.py"
PROV_PY = REPO_ROOT / "tools" / "record-build-provenance.py"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


VERDICT = _load_module("muyu_lab_verdict", VERDICT_PY)
PROV = _load_module("muyu_record_build_provenance", PROV_PY)


class MuyuLabDeployTests(unittest.TestCase):
    def test_deploy_dry_run_json(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "BOOT.BIN"
            src.write_bytes(b"new-boot-payload-12345")
            expect_sha = hashlib.sha256(src.read_bytes()).hexdigest()
            esp = root / "esp"
            (esp / "EFI" / "DARWIN").mkdir(parents=True)
            (esp / "EFI" / "DARWIN" / "BOOT.BIN").write_bytes(b"old-boot")

            proc = subprocess.run(
                [
                    str(MUYU_LAB), "deploy",
                    "--boot-bin", str(src),
                    "--expect-sha256", expect_sha,
                    "--esp-mount", str(esp),
                    "--dry-run",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            data = json.loads(proc.stdout)
            self.assertTrue(data["ok"])
            self.assertTrue(data["dry_run"])
            self.assertEqual(data["boot_bin"]["src_sha256"], expect_sha)
            # Dry-run must leave original BOOT.BIN untouched.
            self.assertEqual((esp / "EFI" / "DARWIN" / "BOOT.BIN").read_bytes(), b"old-boot")
            self.assertFalse((esp / "EFI" / "DARWIN" / "BOOT.PREV.BIN").exists())

    def test_deploy_atomic_replace_and_config_plist(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            old_bytes = b"previous-boot-bin-contents"
            new_bytes = b"new-boot-bin-contents-verified"
            new_sha = hashlib.sha256(new_bytes).hexdigest()
            old_sha = hashlib.sha256(old_bytes).hexdigest()

            src = root / "BOOT.BIN"
            src.write_bytes(new_bytes)
            cfg = root / "config.plist"
            cfg.write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
                '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
                '<plist version="1.0"><dict><key>test</key><true/></dict></plist>\n',
                encoding="utf-8",
            )
            esp = root / "esp"
            darwin = esp / "EFI" / "DARWIN"
            darwin.mkdir(parents=True)
            (darwin / "BOOT.BIN").write_bytes(old_bytes)

            proc = subprocess.run(
                [
                    str(MUYU_LAB), "deploy",
                    "--boot-bin", str(src),
                    "--expect-sha256", new_sha,
                    "--config-plist", str(cfg),
                    "--esp-mount", str(esp),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            data = json.loads(proc.stdout)
            self.assertTrue(data["ok"])
            self.assertTrue(data["boot_bin"]["verified"])
            self.assertEqual(data["boot_bin"]["readback_sha256"], new_sha)
            self.assertEqual(data["boot_bin"]["prev_sha256"], old_sha)
            self.assertTrue(data["config_plist"]["verified"])
            self.assertEqual((darwin / "BOOT.BIN").read_bytes(), new_bytes)
            self.assertEqual((darwin / "BOOT.PREV.BIN").read_bytes(), old_bytes)
            self.assertFalse((darwin / "BOOT.BIN.new").exists())
            self.assertTrue((darwin / "config.plist").is_file())

    def test_deploy_rejects_sha_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "BOOT.BIN"
            src.write_bytes(b"payload")
            esp = root / "esp"
            esp.mkdir()
            proc = subprocess.run(
                [
                    str(MUYU_LAB), "deploy",
                    "--boot-bin", str(src),
                    "--expect-sha256", "0" * 64,
                    "--esp-mount", str(esp),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(proc.returncode, 0)
            data = json.loads(proc.stdout)
            self.assertFalse(data["ok"])
            self.assertFalse(data["boot_bin"]["ok"])

    def test_deploy_early_return_no_unbound_variable(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "BOOT.BIN"
            src.write_bytes(b"payload")
            proc = subprocess.run(
                [
                    str(MUYU_LAB), "deploy",
                    "--boot-bin", str(src),
                    "--esp-label", "NONEXISTENT_ESP_XYZ_999",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertNotIn("unbound variable", proc.stderr)
            data = json.loads(proc.stdout)
            self.assertFalse(data["ok"])
            self.assertEqual(data["command"], "deploy")

    def test_deploy_rejects_non_esp_and_substring_label(self) -> None:
        import plistlib
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "BOOT.BIN"
            src.write_bytes(b"payload")
            list_plist = root / "list.plist"
            list_plist.write_bytes(plistlib.dumps({
                "AllDisksAndPartitions": [{
                    "DeviceIdentifier": "disk9",
                    "Partitions": [{
                        "DeviceIdentifier": "disk9s1",
                        "VolumeName": "NOT_MACOS_ESP_DATA",
                        "Content": "Apple_APFS",
                    }],
                }],
            }))
            info_apfs = root / "info.plist"
            info_apfs.write_bytes(plistlib.dumps({
                "DeviceIdentifier": "disk9s1",
                "Content": "Apple_APFS",
                "FilesystemType": "apfs",
                "FilesystemName": "APFS",
            }))
            mock_diskutil = root / "diskutil-mock"
            mock_diskutil.write_text(
                "#!/bin/sh\n"
                'if [ "$1" = "list" ] && [ "$2" = "-plist" ]; then cat "' + str(list_plist) + '"; exit 0; fi\n'
                'if [ "$1" = "info" ] && [ "$2" = "-plist" ]; then cat "' + str(info_apfs) + '"; exit 0; fi\n'
                "exit 1\n",
                encoding="utf-8",
            )
            mock_diskutil.chmod(0o755)
            env = os.environ.copy()
            env["MUYU_LAB_DISKUTIL_BIN"] = str(mock_diskutil)

            # Substring label "MACOS_ESP" must NOT match "NOT_MACOS_ESP_DATA".
            p_lbl = subprocess.run(
                [str(MUYU_LAB), "deploy", "--boot-bin", str(src), "--esp-label", "MACOS_ESP"],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(p_lbl.returncode, 0)
            self.assertNotIn("unbound variable", p_lbl.stderr)
            self.assertFalse(json.loads(p_lbl.stdout)["ok"])

            # Explicit --esp-dev pointing to an APFS partition must be rejected.
            p_dev = subprocess.run(
                [str(MUYU_LAB), "deploy", "--boot-bin", str(src), "--esp-dev", "/dev/disk9s1"],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(p_dev.returncode, 0)
            self.assertNotIn("unbound variable", p_dev.stderr)
            d_dev = json.loads(p_dev.stdout)
            self.assertFalse(d_dev["ok"])
            self.assertIn("EFI/FAT/MS-DOS", d_dev["error"])

    def test_soak_bogus_workload_no_unbound_variable(self) -> None:
        proc = subprocess.run(
            [str(MUYU_LAB), "soak", "--workload", "bogus"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 2)
        self.assertNotIn("unbound variable", proc.stderr)
        data = json.loads(proc.stdout)
        self.assertFalse(data["ok"])
        self.assertIn("unknown workload", data["error"])


class MuyuLabTelemetryTests(unittest.TestCase):
    def _mock_env(self, soc_deci: int = 485) -> dict[str, str]:
        env = os.environ.copy()
        env["MUYU_LAB_THERMAL_CMD"] = (
            f"echo 'ms=1234 sample_ms=1000 valid=1 soc={soc_deci} cpu=470 gpu=460 "
            "video=430 ddr=410 camera=-2049 modem=-2049 aoss=400 battery=350 pmic=380 "
            "unit=deciC stage=0 band=0 gpuCap=100 critical=0 shutdown=0 fallback=0 "
            "profile=balanced ac=1 percent=82 load_mW=3200 battery_mW=1500 "
            "busy_valid=1 busy_pct=12/34/5 live_MHz=1200/1800/2400 "
            "request_MHz=1200/1800/2400 clamp_episodes=0/0/0 low_live=0/0/0 gov=1'"
        )
        env["MUYU_LAB_POWER_CMD"] = (
            "printf '\"CurrentCapacity\" = 82\\n\"MaxCapacity\" = 100\\n"
            "\"Voltage\" = 4150\\n\"Amperage\" = 750\\n"
            "\"ExternalConnected\" = Yes\\n\"IsCharging\" = Yes\\n'"
        )
        env["MUYU_LAB_CHOSEN_CMD"] = "echo 'cp1-v1'"
        env["MUYU_LAB_PS_CMD"] = "echo '142 01:23:45 12.5 98304'"
        env["MUYU_LAB_WIFI_CMD"] = "echo 'active'"
        return env

    def test_health_json(self) -> None:
        proc = subprocess.run(
            [str(MUYU_LAB), "health"],
            env=self._mock_env(485), capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertEqual(data["command"], "health")
        self.assertEqual(data["thermal"]["soc_c"], 48.5)
        self.assertEqual(data["power"]["load_mW"], 3200)
        self.assertEqual(data["power"]["voltage_mV"], 4150)
        self.assertEqual(data["power"]["amperage_mA"], 750)
        self.assertEqual(data["muyucore_applied"], "cp1-v1")
        self.assertEqual(data["windowserver"]["pid"], 142)
        self.assertIn("ncm", data)
        self.assertEqual(data["ncm"]["mac"], "025049414e02")

    def test_power_sampling_json(self) -> None:
        proc = subprocess.run(
            [str(MUYU_LAB), "power", "--samples", "3", "--interval", "0"],
            env=self._mock_env(512), capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertEqual(data["sample_count"], 3)
        self.assertEqual(len(data["samples"]), 3)
        self.assertEqual(data["summary"]["avg_load_mW"], 3200.0)
        self.assertEqual(data["summary"]["peak_soc_c"], 51.2)

    def test_soak_aborts_at_80c(self) -> None:
        proc = subprocess.run(
            [str(MUYU_LAB), "soak", "--duration", "60", "--interval", "0", "--max-soc-c", "80", "--max-iterations", "5"],
            env=self._mock_env(805), capture_output=True, text=True, check=False,
        )
        self.assertNotEqual(proc.returncode, 0)
        data = json.loads(proc.stdout)
        self.assertFalse(data["ok"])
        self.assertTrue(data["aborted"])
        self.assertIn("thermal_limit_exceeded", data["abort_reason"])
        self.assertEqual(data["iterations"], 1)
        self.assertEqual(data["peak_soc_c"], 80.5)

    def test_soak_passes_below_threshold(self) -> None:
        proc = subprocess.run(
            [str(MUYU_LAB), "soak", "--duration", "10", "--interval", "0", "--max-soc-c", "80", "--max-iterations", "2"],
            env=self._mock_env(550), capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertFalse(data["aborted"])
        self.assertEqual(data["iterations"], 2)

    def test_ui_smoke_json_with_stub_ocr(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            img = root / "screen.png"
            img.write_bytes(b"\x89PNG\r\n\x1a\nfake")
            stub = root / "ocr-stub.sh"
            stub.write_text(
                "#!/bin/sh\n"
                'cat <<\'JSON\'\n'
                '[{"name":"screen.png","width":2880,"height":1800,"ok":true,"lines":["Finder File Edit","Safari Dock 12:30"],'
                '"items":[{"text":"Finder File Edit","top":0.01,"left":0.02,"height":0.02,"width":0.2},'
                '{"text":"Safari Dock","top":0.92,"left":0.4,"height":0.05,"width":0.2}]}]\n'
                "JSON\n",
                encoding="utf-8",
            )
            stub.chmod(0o755)
            env = os.environ.copy()
            env["MUYU_LAB_OCR_BIN"] = str(stub)
            proc = subprocess.run(
                [str(MUYU_LAB), "ui-smoke", "--image", str(img)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            data = json.loads(proc.stdout)
            self.assertTrue(data["ok"])
            self.assertTrue(data["checks"]["image_valid"])
            self.assertTrue(data["checks"]["menu_bar"])
            self.assertTrue(data["checks"]["dock"])
            self.assertTrue(data["checks"]["desktop"])

    def test_install_dry_run(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            proc = subprocess.run(
                [
                    str(INSTALL_SH),
                    "--prefix", str(root / "libexec"),
                    "--plist-dir", str(root / "daemons"),
                    "--state-dir", str(root / "state"),
                    "--log-dir", str(root / "log"),
                    "--dry-run",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            self.assertIn("dry-run", proc.stdout)
            self.assertFalse((root / "libexec").exists())

    def test_install_uninstall_refuses_unsafe_prefix(self) -> None:
        for bad in ("/", "", "/usr/local"):
            proc = subprocess.run(
                [str(INSTALL_SH), "--uninstall", "--prefix", bad, "--dry-run"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 2, f"expected refusal for {bad!r}")
            self.assertIn("unsafe", proc.stderr)


class ProvenanceTests(unittest.TestCase):
    def test_provenance_generation_and_redaction(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            out_dir = root / "out"
            out_dir.mkdir()
            (out_dir / "BOOT.BIN").write_bytes(b"boot-bin-data")
            (out_dir / "bundle-manifest.json").write_text(
                json.dumps({"schema_version": 1, "git_head": "abc123"}),
                encoding="utf-8",
            )
            (out_dir / "air-cache.provenance.json").write_text(
                json.dumps({"compiler_rev": "-nospill2", "entries": 42}),
                encoding="utf-8",
            )
            local_toml = root / "local.toml"
            local_toml.write_text(
                '[build]\nunique_chip_id = "0xDEADBEEFCAFE"\nboard = "muyu"\n',
                encoding="utf-8",
            )
            prov_out = root / "prov.json"
            proc = subprocess.run(
                [
                    sys.executable, str(PROV_PY), "unit-test",
                    "--output", str(out_dir),
                    "--local-config", str(local_toml),
                    "--out-file", str(prov_out),
                    "--no-toolchain",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            raw = prov_out.read_text(encoding="utf-8")
            self.assertNotIn("0xDEADBEEFCAFE", raw)
            data = json.loads(raw)
            self.assertEqual(data["label"], "unit-test")
            self.assertEqual(data["local_settings"]["values"]["build"]["unique_chip_id"], {"present": True})
            self.assertEqual(data["bundle_manifest"]["git_head"], "abc123")
            self.assertEqual(data["air_cache_provenance"]["compiler_rev"], "-nospill2")
            self.assertEqual(
                data["outputs"]["BOOT.BIN"]["sha256"],
                hashlib.sha256(b"boot-bin-data").hexdigest(),
            )

    def test_write_record_refuses_leaked_secret(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            target = Path(td) / "leaked.json"
            with self.assertRaises(ValueError):
                PROV.write_record({"note": "oops 0xCAFEBABE"}, [target], ["0xCAFEBABE"])
            self.assertFalse(target.exists())

    def test_repo_state_handles_git_rename_porcelain_z(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.email", "test@example.invalid"], cwd=repo, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
            (repo / "old.txt").write_text("hello\n", encoding="utf-8")
            subprocess.run(["git", "add", "old.txt"], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-qm", "init"], cwd=repo, check=True)
            subprocess.run(["git", "mv", "old.txt", "new.txt"], cwd=repo, check=True)
            state = PROV.repo_state(repo, submodules=False)
            self.assertEqual(len(state["uncommitted"]), 1)
            entry = state["uncommitted"][0]
            self.assertEqual(entry["status"], "R")
            self.assertEqual(entry["path"], "new.txt")
            self.assertEqual(entry["orig_path"], "old.txt")


class IterateVerdictTests(unittest.TestCase):
    def test_boot_mode_resolution(self) -> None:
        self.assertEqual(VERDICT.resolve_boot_mode("fastboot", cp1_ready=True), "fastboot")
        self.assertEqual(VERDICT.resolve_boot_mode("normal", cp1_ready=False), "normal")
        self.assertEqual(VERDICT.resolve_boot_mode("auto"), "fastboot")
        self.assertEqual(VERDICT.resolve_boot_mode("auto", cp1_ready=True), "normal")
        self.assertEqual(VERDICT.resolve_boot_mode("auto", esp_deployed=True, muyucore_applied="cp1"), "normal")
        self.assertEqual(VERDICT.resolve_boot_mode("auto", esp_deployed=True, muyucore_applied=None), "fastboot")

    def test_verdict_pass_and_fail_cases(self) -> None:
        ok_steps = {
            "build": {"status": "pass", "elapsed_ms": 12000, "detail": "ok"},
            "deploy": {"status": "pass", "elapsed_ms": 3000, "detail": "ok"},
            "health": {"status": "pass", "elapsed_ms": 1500, "detail": "ok"},
            "bench": {"status": "pass", "elapsed_ms": 40000, "detail": "ok"},
        }
        health = {"ok": True, "windowserver": {"pid": 123}, "thermal": {"soc_c": 45.0}}
        bench = {"ok": True, "results": [{"avg_fps": 119.5, "long_frame_pct": 0.4, "dpu_work_p50_us": 920.0, "peak_soc_c": 52.0}]}

        res_ok = VERDICT.evaluate_verdict(ok_steps, health=health, bench=bench)
        self.assertEqual(res_ok["verdict"], "PASS")
        self.assertTrue(res_ok["ok"])
        self.assertEqual(res_ok["total_elapsed_ms"], 56500)

        low_fps_bench = {"ok": True, "results": [{"avg_fps": 30.0, "long_frame_pct": 25.0, "peak_soc_c": 81.0}]}
        res_fail = VERDICT.evaluate_verdict(ok_steps, health=health, bench=low_fps_bench, min_fps=55.0, max_long_pct=15.0, max_soc_c=80.0)
        self.assertEqual(res_fail["verdict"], "FAIL")
        self.assertFalse(res_fail["ok"])
        self.assertEqual(len(res_fail["reasons"]), 3)

    def test_iterate_dry_run_fastboot_and_normal(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            report_fb = root / "fb.json"
            p1 = subprocess.run(
                [str(ITERATE_SH), "--dry-run", "--output", str(root), "--tag", "dry-fb", "--json-out", str(report_fb)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p1.returncode, 0, p1.stderr + p1.stdout)
            d1 = json.loads(report_fb.read_text(encoding="utf-8"))
            self.assertEqual(d1["verdict"], "PASS")
            self.assertEqual(d1["steps"]["loader"]["status"], "pass")

            report_norm = root / "norm.json"
            p2 = subprocess.run(
                [
                    str(ITERATE_SH), "--dry-run", "--cp1-ready",
                    "--output", str(root), "--tag", "dry-norm", "--json-out", str(report_norm),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p2.returncode, 0, p2.stderr + p2.stdout)
            d2 = json.loads(report_norm.read_text(encoding="utf-8"))
            self.assertEqual(d2["verdict"], "PASS")
            self.assertEqual(d2["steps"]["loader"]["status"], "skip")
            self.assertIn("normal reboot", d2["steps"]["loader"]["detail"])


class UsbNcmLabTests(unittest.TestCase):
    def test_select_host_prefers_ncm_then_falls_back_to_wifi(self) -> None:
        import socket

        # 1. Reachable TCP listener -> selects NCM endpoint.
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
            srv.bind(("127.0.0.1", 0))
            srv.listen(1)
            port = srv.getsockname()[1]

            p_ncm = subprocess.run(
                [
                    str(MUYU_LAB), "select-host",
                    "--ncm-host", "127.0.0.1",
                    "--wifi-host", "10.66.255.43",
                    "--port", str(port),
                    "--timeout", "1.0",
                    "--json",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p_ncm.returncode, 0, p_ncm.stderr + p_ncm.stdout)
            d_ncm = json.loads(p_ncm.stdout)
            self.assertTrue(d_ncm["ok"])
            self.assertEqual(d_ncm["host"], "127.0.0.1")
            self.assertEqual(d_ncm["kind"], "ncm")
            self.assertTrue(d_ncm["ncm_reachable"])

            # Explicit --host always wins without probing.
            p_exp = subprocess.run(
                [
                    str(MUYU_LAB), "select-host",
                    "--host", "10.0.0.99",
                    "--ncm-host", "127.0.0.1",
                    "--wifi-host", "10.66.255.43",
                    "--port", str(port),
                    "--json",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p_exp.returncode, 0, p_exp.stderr + p_exp.stdout)
            d_exp = json.loads(p_exp.stdout)
            self.assertEqual(d_exp["host"], "10.0.0.99")
            self.assertEqual(d_exp["kind"], "explicit")

        # 2. Closed port -> falls back cleanly to Wi-Fi host.
        p_wifi = subprocess.run(
            [
                str(MUYU_LAB), "select-host",
                "--ncm-host", "127.0.0.1",
                "--wifi-host", "10.66.255.43",
                "--port", str(port),
                "--timeout", "0.5",
                "--json",
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(p_wifi.returncode, 0, p_wifi.stderr + p_wifi.stdout)
        d_wifi = json.loads(p_wifi.stdout)
        self.assertEqual(d_wifi["host"], "10.66.255.43")
        self.assertEqual(d_wifi["kind"], "wifi")
        self.assertFalse(d_wifi["ncm_reachable"])

    def test_iterate_endpoint_selection_ncm_wifi_and_explicit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            env_ncm = os.environ.copy()
            env_ncm["MUYU_LAB_PROBE_CMD"] = "true"
            env_ncm["MUYU_NCM_HOST"] = "169.254.77.2"
            env_ncm["MUYU_HOST"] = "10.66.255.43"
            p1 = subprocess.run(
                [str(ITERATE_SH), "--dry-run", "--output", str(root), "--tag", "ep-ncm", "--json-out", str(root / "1.json")],
                env=env_ncm, capture_output=True, text=True, check=False,
            )
            self.assertEqual(p1.returncode, 0, p1.stderr + p1.stdout)
            self.assertIn("endpoint=169.254.77.2 (kind=ncm", p1.stderr)

            env_wifi = os.environ.copy()
            env_wifi["MUYU_LAB_PROBE_CMD"] = "false"
            env_wifi["MUYU_NCM_HOST"] = "169.254.77.2"
            env_wifi["MUYU_HOST"] = "10.66.255.43"
            p2 = subprocess.run(
                [str(ITERATE_SH), "--dry-run", "--output", str(root), "--tag", "ep-wifi", "--json-out", str(root / "2.json")],
                env=env_wifi, capture_output=True, text=True, check=False,
            )
            self.assertEqual(p2.returncode, 0, p2.stderr + p2.stdout)
            self.assertIn("endpoint=10.66.255.43 (kind=wifi", p2.stderr)

            p3 = subprocess.run(
                [
                    str(ITERATE_SH), "--dry-run", "--host", "10.9.8.7",
                    "--output", str(root), "--tag", "ep-exp", "--json-out", str(root / "3.json"),
                ],
                env=env_ncm, capture_output=True, text=True, check=False,
            )
            self.assertEqual(p3.returncode, 0, p3.stderr + p3.stdout)
            self.assertIn("endpoint=10.9.8.7 (kind=explicit", p3.stderr)

    def test_setup_ncm_host_and_tablet_dry_run_detection(self) -> None:
        setup_host = REPO_ROOT / "tools" / "macos-lab" / "setup-ncm-host.sh"
        setup_tablet = REPO_ROOT / "tools" / "macos-lab" / "setup-ncm-tablet.sh"

        other_mac = ":".join(("aa", "bb", "cc", "dd", "ee", "ff"))
        host_mac_short = ":".join(("2", "50", "49", "41", "4e", "3"))
        dev_mac = ":".join(("02", "50", "49", "41", "4e", "02"))

        env_host = os.environ.copy()
        env_host["MUYU_NCM_IFCONFIG_CMD"] = (
            f"printf 'en0: flags=8863<UP>\\n\\tether {other_mac}\\n"
            f"en7: flags=8863<UP>\\n\\tether {host_mac_short}\\n'"
        )
        ph = subprocess.run(
            [str(setup_host), "--dry-run", "--json"],
            env=env_host, capture_output=True, text=True, check=False,
        )
        self.assertEqual(ph.returncode, 0, ph.stderr + ph.stdout)
        dh = json.loads(ph.stdout)
        self.assertTrue(dh["ok"])
        self.assertEqual(dh["interface"], "en7")
        self.assertEqual(dh["ip"], "169.254.77.1")
        self.assertEqual(dh["netmask"], "255.255.255.0")

        env_tab = os.environ.copy()
        env_tab["MUYU_NCM_IFCONFIG_CMD"] = (
            f"printf 'en0: flags=8863<UP>\\n\\tether {other_mac}\\n"
            f"en3: flags=8863<UP>\\n\\tether {dev_mac}\\n'"
        )
        env_tab["MUYU_NCM_NETSTAT_CMD"] = "printf 'tcp4 0 0 *.22 *.* LISTEN\\n'"
        pt = subprocess.run(
            [str(setup_tablet), "--dry-run", "--json"],
            env=env_tab, capture_output=True, text=True, check=False,
        )
        self.assertEqual(pt.returncode, 0, pt.stderr + pt.stdout)
        dt = json.loads(pt.stdout)
        self.assertTrue(dt["ok"])
        self.assertEqual(dt["interface"], "en3")
        self.assertEqual(dt["ip"], "169.254.77.2")
        self.assertEqual(dt["sshd"], "listening")

    def test_install_with_ncm_dry_run(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            proc = subprocess.run(
                [
                    str(INSTALL_SH),
                    "--prefix", str(root / "libexec"),
                    "--plist-dir", str(root / "daemons"),
                    "--state-dir", str(root / "state"),
                    "--log-dir", str(root / "log"),
                    "--with-ncm",
                    "--dry-run",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)
            self.assertIn("setup-ncm-tablet.sh", proc.stdout)
            self.assertIn("com.muyu.ncm", proc.stdout)


if __name__ == "__main__":
    unittest.main()
