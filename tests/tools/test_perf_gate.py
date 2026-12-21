# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for tools/perf-gate.py and docs/perf-history/ records."""
from __future__ import annotations

from datetime import datetime, timezone
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
PERF_GATE_PATH = REPO_ROOT / "tools" / "perf-gate.py"
HISTORY_DIR = REPO_ROOT / "docs" / "perf-history"
BASELINE_PATH = HISTORY_DIR / "baseline.json"
WINZ_CP1_PATH = HISTORY_DIR / "2026-12-21-winZ-cp1.json"

_SPEC = importlib.util.spec_from_file_location("perf_gate", PERF_GATE_PATH)
assert _SPEC is not None and _SPEC.loader is not None
perf_gate = importlib.util.module_from_spec(_SPEC)
sys.modules["perf_gate"] = perf_gate
_SPEC.loader.exec_module(perf_gate)


def _passing_candidate() -> dict:
    return {
        "schema_version": 1,
        "record_id": "test-pass",
        "metrics": {
            "avg_fps": 118.589,
            "long_frame_pct": 0.65,
            "dpu_us": 12.0,
            "timebase_traps": 0,
            "idle_wakes_per_s": 180.0,
            "soc_max_c": 41.0,
            "cpuidle_l3_off_pct": {"E": 62.0, "P": 85.0, "X": 90.0},
        },
    }


class TestPerfGate(unittest.TestCase):
    def setUp(self) -> None:
        self.baseline = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))

    def test_baseline_and_winz_records_valid(self) -> None:
        perf_gate.validate_record(self.baseline, kind="baseline")
        winz = json.loads(WINZ_CP1_PATH.read_text(encoding="utf-8"))
        perf_gate.validate_record(winz, kind="candidate")

        verdict = perf_gate.evaluate(winz, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        self.assertEqual(winz["gate_pass"], False)
        self.assertEqual(winz["metrics"]["avg_fps"], 113.14)
        self.assertEqual(winz["metrics"]["long_frame_pct"], 4.05)
        self.assertEqual(winz["metrics"]["dpu_us"], 11.0)
        self.assertEqual(winz["metrics"]["timebase_traps"], 0)
        self.assertEqual(winz["metrics"]["idle_wakes_per_s"], 2929)
        self.assertEqual(winz["metrics"]["cpuidle_l3_off_pct"], {"E": 0.0, "P": 0.0, "X": 0.0})

        failed_metrics = {c["metric"] for c in verdict["checks"] if not c["pass"]}
        self.assertEqual(failed_metrics, {"avg_fps", "long_frame_pct", "idle_wakes_per_s"})
        hint_tools = {h["tool"] for h in verdict["attribution_hints"]}
        self.assertIn("tools/trace/to_perfetto.py", hint_tools)
        self.assertIn("tools/powertop/muyu-powertop", hint_tools)
        self.assertEqual(len(verdict["warnings"]), 4)
        self.assertTrue(any("subsystems: omitted" in w for w in verdict["warnings"]))

    def test_pass_candidate(self) -> None:
        verdict = perf_gate.evaluate(_passing_candidate(), self.baseline, phase=2)
        self.assertTrue(verdict["gate_pass"])
        self.assertEqual(verdict["failures"], [])
        self.assertEqual(len(verdict["warnings"]), 1)
        self.assertTrue(any("subsystems: omitted" in w for w in verdict["warnings"]))
        self.assertEqual(verdict["attribution_hints"], [])

    def test_fps_regression_reject_and_boundary(self) -> None:
        cand = _passing_candidate()
        # 1.9% below 118.589 passes
        cand["metrics"]["avg_fps"] = 118.589 * 0.981
        self.assertTrue(perf_gate.evaluate(cand, self.baseline, phase=2)["gate_pass"])

        # 2.1% below 118.589 fails
        cand["metrics"]["avg_fps"] = 118.589 * 0.979
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        self.assertTrue(any("avg_fps:" in f for f in verdict["failures"]))
        self.assertTrue(
            any(h["tool"] == "tools/trace/to_perfetto.py" for h in verdict["attribution_hints"])
        )

    def test_long_frame_and_dpu_reject(self) -> None:
        cand = _passing_candidate()
        cand["metrics"]["long_frame_pct"] = 0.70
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        self.assertTrue(any("long_frame_pct:" in f for f in verdict["failures"]))

        cand2 = _passing_candidate()
        cand2["metrics"]["dpu_us"] = 30.1
        verdict2 = perf_gate.evaluate(cand2, self.baseline, phase=2)
        self.assertFalse(verdict2["gate_pass"])
        self.assertTrue(any("dpu_us:" in f for f in verdict2["failures"]))

    def test_wake_budget_reject_per_phase(self) -> None:
        cand = _passing_candidate()
        cand["metrics"]["idle_wakes_per_s"] = 300.0
        # Phase 2 requires strictly < 300
        v2 = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(v2["gate_pass"])
        self.assertTrue(any("idle_wakes_per_s:" in f for f in v2["failures"]))
        self.assertTrue(
            any(h["tool"] == "tools/powertop/muyu-powertop" for h in v2["attribution_hints"])
        )

        # Phase 1 budget (< 3500) allows 300
        self.assertTrue(perf_gate.evaluate(cand, self.baseline, phase=1)["gate_pass"])

        # Phase 3 budget (< 100) rejects 100 and accepts 99
        cand["metrics"]["idle_wakes_per_s"] = 100.0
        self.assertFalse(perf_gate.evaluate(cand, self.baseline, phase=3)["gate_pass"])
        cand["metrics"]["idle_wakes_per_s"] = 99.0
        self.assertTrue(perf_gate.evaluate(cand, self.baseline, phase=3)["gate_pass"])

    def test_thermal_reject(self) -> None:
        cand = _passing_candidate()
        cand["metrics"]["soc_max_c"] = 79.9
        self.assertTrue(perf_gate.evaluate(cand, self.baseline, phase=2)["gate_pass"])

        cand["metrics"]["soc_max_c"] = 80.0
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        self.assertTrue(any("soc_max_c:" in f for f in verdict["failures"]))

    def test_timebase_trap_reject(self) -> None:
        cand = _passing_candidate()
        cand["metrics"]["timebase_traps"] = 1
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        self.assertTrue(any("timebase_traps:" in f for f in verdict["failures"]))

    def test_schema_validation_errors(self) -> None:
        cases = [
            [],
            {"schema_version": 2, "metrics": {}},
            {"schema_version": True, "metrics": {}},
            {"schema_version": 1},
            {"schema_version": 1, "metrics": {"avg_fps": 120.0}},
        ]
        for bad in cases:
            with self.assertRaises(perf_gate.SchemaError):
                perf_gate.validate_record(bad, kind="candidate")

        bad_trap = _passing_candidate()
        bad_trap["metrics"]["timebase_traps"] = False
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_trap, kind="candidate")

        bad_pct = _passing_candidate()
        bad_pct["metrics"]["long_frame_pct"] = 101.0
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_pct, kind="candidate")

        bad_nan = _passing_candidate()
        bad_nan["metrics"]["soc_max_c"] = float("nan")
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_nan, kind="candidate")

    def test_record_writes_timestamped_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            cand_path = tmp_path / "cand.json"
            hist_dir = tmp_path / "history"
            cand = _passing_candidate()
            cand["record_id"] = "my-run 01"
            cand_path.write_text(json.dumps(cand), encoding="utf-8")

            stdout = io.StringIO()
            with mock.patch("sys.stdout", stdout):
                rc = perf_gate.main(
                    [
                        str(cand_path),
                        "--baseline",
                        str(BASELINE_PATH),
                        "--history-dir",
                        str(hist_dir),
                        "--phase",
                        "2",
                        "--record",
                    ]
                )
            self.assertEqual(rc, 0)
            payload = json.loads(stdout.getvalue())
            self.assertTrue(payload["gate_pass"])
            recorded = Path(payload["recorded_path"])
            self.assertTrue(recorded.exists())
            self.assertEqual(recorded.parent, hist_dir)
            self.assertTrue(recorded.name.endswith("-my-run-01.json"))

            stored = json.loads(recorded.read_text(encoding="utf-8"))
            self.assertTrue(stored["gate_pass"])
            self.assertEqual(stored["gate_failures"], [])
            self.assertEqual(stored["phase"], 2)
            self.assertIn("recorded_at", stored)

    def test_record_run_deterministic_timestamp(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cand = _passing_candidate()
            verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
            fixed = datetime(2026, 12, 21, 6, 30, 0, tzinfo=timezone.utc)
            out = perf_gate.record_run(cand, verdict, history_dir=Path(tmp), now=fixed)
            self.assertEqual(out.name, "2026-12-21T063000Z-test-pass.json")

    def test_cli_exit_codes(self) -> None:
        stdout = io.StringIO()
        with mock.patch("sys.stdout", stdout):
            rc = perf_gate.main([str(WINZ_CP1_PATH), "--baseline", str(BASELINE_PATH), "--phase", "2"])
        self.assertEqual(rc, 1)
        self.assertFalse(json.loads(stdout.getvalue())["gate_pass"])

        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "bad.json"
            bad.write_text('{"schema_version": 99}', encoding="utf-8")
            stderr = io.StringIO()
            with mock.patch("sys.stderr", stderr):
                rc2 = perf_gate.main([str(bad), "--baseline", str(BASELINE_PATH)])
            self.assertEqual(rc2, 2)

    def test_legacy_candidate_without_subsystems_require_flag(self) -> None:
        cand = _passing_candidate()
        verdict_legacy = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertTrue(verdict_legacy["gate_pass"])
        self.assertTrue(any("subsystems: omitted" in w for w in verdict_legacy["warnings"]))

        verdict_req = perf_gate.evaluate(cand, self.baseline, phase=2, require_subsystems=True)
        self.assertFalse(verdict_req["gate_pass"])
        self.assertTrue(any("subsystems: missing required" in f for f in verdict_req["failures"]))

        with tempfile.TemporaryDirectory() as tmp:
            cand_path = Path(tmp) / "legacy.json"
            cand_path.write_text(json.dumps(cand), encoding="utf-8")
            stdout = io.StringIO()
            with mock.patch("sys.stdout", stdout):
                rc = perf_gate.main(
                    [
                        str(cand_path),
                        "--baseline",
                        str(BASELINE_PATH),
                        "--phase",
                        "2",
                        "--require-subsystems",
                    ]
                )
            self.assertEqual(rc, 1)
            self.assertFalse(json.loads(stdout.getvalue())["gate_pass"])

    def test_subsystems_pass_with_full_targets(self) -> None:
        baseline = json.loads(json.dumps(self.baseline))
        baseline["targets"]["subsystems"].update(
            {
                "wifi_udp_mbps_min": 15.0,
                "storage_seq_read_mbps_min": 1000.0,
                "storage_seq_write_mbps_min": 600.0,
                "storage_rand4k_read_iops_min": 40000,
                "storage_rand4k_write_iops_min": 25000,
                "usb_ncm_mbps_min": 25.0,
                "bt_rssi_dbm_min": -70.0,
            }
        )
        cand = _passing_candidate()
        cand["subsystems"] = {
            "wifi": {"tcp_mbps": 24.5, "udp_mbps": 18.0, "rtt_p50_ms": 4.2},
            "storage": {
                "seq_read_mbps": 1200.0,
                "seq_write_mbps": 750.0,
                "rand4k_read_iops": 52000,
                "rand4k_write_iops": 31000,
            },
            "usb_ncm": {"throughput_mbps": 34.0},
            "bluetooth": {"disconnects": 0, "timeouts": 0, "error_count": 0, "rssi_dbm": -58.0},
        }
        verdict = perf_gate.evaluate(cand, baseline, phase=2, require_subsystems=True)
        self.assertTrue(verdict["gate_pass"])
        self.assertEqual(verdict["failures"], [])
        self.assertEqual(verdict["warnings"], [])

    def test_subsystems_wifi_throughput_and_rtt_fail(self) -> None:
        cand = _passing_candidate()
        cand["subsystems"] = {
            "wifi": {"tcp_mbps": 19.9, "rtt_p50_ms": 10.5},
        }
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        failed = {c["metric"] for c in verdict["checks"] if not c["pass"]}
        self.assertEqual(failed, {"subsystems.wifi.tcp_mbps", "subsystems.wifi.rtt_p50_ms"})

    def test_subsystems_storage_usb_ncm_bt_fail(self) -> None:
        baseline = json.loads(json.dumps(self.baseline))
        baseline["targets"]["subsystems"].update(
            {
                "storage_seq_read_mbps_min": 1000.0,
                "storage_seq_write_mbps_min": 600.0,
                "storage_rand4k_read_iops_min": 40000,
                "storage_rand4k_write_iops_min": 25000,
                "usb_ncm_mbps_min": 30.0,
                "bt_rssi_dbm_min": -65.0,
            }
        )
        cand = _passing_candidate()
        cand["subsystems"] = {
            "storage": {
                "seq_read_mbps": 900.0,
                "seq_write_mbps": 500.0,
                "rand4k_read_iops": 30000,
                "rand4k_write_iops": 20000,
            },
            "usb_ncm": {"throughput_mbps": 22.0},
            "bluetooth": {"disconnects": 1, "timeouts": 2, "error_count": 3, "rssi_dbm": -75.0},
        }
        verdict = perf_gate.evaluate(cand, baseline, phase=2)
        self.assertFalse(verdict["gate_pass"])
        failed = {c["metric"] for c in verdict["checks"] if not c["pass"]}
        self.assertEqual(
            failed,
            {
                "subsystems.storage.seq_read_mbps",
                "subsystems.storage.seq_write_mbps",
                "subsystems.storage.rand4k_read_iops",
                "subsystems.storage.rand4k_write_iops",
                "subsystems.usb_ncm.throughput_mbps",
                "subsystems.bluetooth.disconnects",
                "subsystems.bluetooth.timeouts",
                "subsystems.bluetooth.error_count",
                "subsystems.bluetooth.rssi_dbm",
            },
        )

    def test_subsystems_audio_placeholder_nonblocking_until_baselined(self) -> None:
        cand = _passing_candidate()
        cand["subsystems"] = {
            "audio": {"audio_xruns": 5, "audio_underruns": 2},
        }
        verdict = perf_gate.evaluate(cand, self.baseline, phase=2)
        self.assertTrue(verdict["gate_pass"])
        self.assertEqual(verdict["failures"], [])
        self.assertTrue(any("audio_xruns" in w and "placeholder" in w for w in verdict["warnings"]))
        self.assertTrue(
            any("audio_underruns" in w and "placeholder" in w for w in verdict["warnings"])
        )

        # Once baseline audio targets are populated, the same candidate fails
        baseline = json.loads(json.dumps(self.baseline))
        baseline["targets"]["subsystems"]["audio_xruns_max"] = 0
        baseline["targets"]["subsystems"]["audio_underruns_max"] = 0
        verdict_gated = perf_gate.evaluate(cand, baseline, phase=2)
        self.assertFalse(verdict_gated["gate_pass"])
        failed = {c["metric"] for c in verdict_gated["checks"] if not c["pass"]}
        self.assertEqual(
            failed, {"subsystems.audio.audio_xruns", "subsystems.audio.audio_underruns"}
        )

    def test_subsystems_schema_validation_errors(self) -> None:
        bad = _passing_candidate()
        bad["subsystems"] = "invalid"
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad, kind="candidate")

        bad_wifi = _passing_candidate()
        bad_wifi["subsystems"] = {"wifi": {"tcp_mbps": -1.0}}
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_wifi, kind="candidate")

        bad_bt = _passing_candidate()
        bad_bt["subsystems"] = {"bluetooth": {"disconnects": 1.5}}
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_bt, kind="candidate")

        bad_audio = _passing_candidate()
        bad_audio["subsystems"] = {"audio": {"audio_xruns": True}}
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_audio, kind="candidate")

        bad_base = json.loads(json.dumps(self.baseline))
        bad_base["targets"]["subsystems"]["wifi_tcp_mbps_min"] = -5.0
        with self.assertRaises(perf_gate.SchemaError):
            perf_gate.validate_record(bad_base, kind="baseline")


if __name__ == "__main__":
    unittest.main()
