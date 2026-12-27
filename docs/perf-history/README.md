<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Performance & Power History (`docs/perf-history/`)

Authoritative hardware telemetry records and promotion-gate baselines for `muyu` (Xiaomi Pad 7 Pro, SM8635).

## Files

| File | Purpose |
| --- | --- |
| `baseline.json` | Authoritative promotion baseline (`winW` normal `118.589 fps`, `long_frame_pct=0.691%`, `dpu_us=11.0 µs`, `timebase_traps=0`) and Phase 2 power/residency targets |
| `2026-12-21-winZ-cp1.json` | Live CP1 `winZ` capture (`113.14 fps`, `4.05%` long frames, `11.0 µs` DPU, `0` traps, `5153–5494 mW`, `2929 wakes/s`, `l3-off=0.0%`, `gate_pass=false`) |
| `YYYY-MM-DD-*.json` | Timestamped candidate records written via `tools/lab/perf-gate.py --record` |

## Schema (v1)

Every JSON record in this directory uses `schema_version: 1`:

| Field | Type | Required | Description |
| --- | --- | --- | --- |
| `schema_version` | `int` (`1`) | Yes | Record format version |
| `record_id` | `str` | Yes (recommended) | Short identifier (e.g. `2026-12-21-winZ-cp1`) |
| `date` | `str` | Recommended | ISO date (`YYYY-MM-DD`) |
| `phase` | `int` (`1\|2\|3`) | Optional | Target sprint phase for wake budget evaluation |
| `label` | `str` | Optional | Human-readable run summary |
| `build` | `object` | Optional | Build name and SHA-256 digests (`esp_sha256`, `boot_bin_sha256`, `loader_sha256`) |
| `workload` | `object` | Optional | Display mode, profile, and per-round drag arrays |
| `metrics` | `object` | Yes | Measured telemetry (see below) |
| `targets` | `object` | Baseline only | Gate thresholds, phase wake budgets, `l3-off` and idle power targets |
| `gate_pass` | `bool` | Recorded verdicts | Gate result computed by `tools/lab/perf-gate.py` |
| `gate_failures` | `list[str]` | Recorded verdicts | Human-readable failing checks |

### Required `metrics` fields

| Key | Type | Unit / Range | Description |
| --- | --- | --- | --- |
| `avg_fps` | `number` | `>= 0` | Mean sustained frame rate |
| `long_frame_pct` | `number` | `0..100` | Percentage of frames classified as long/jank |
| `dpu_us` | `number` | `>= 0` | DPU flip work time p50 in microseconds |
| `timebase_traps` | `int` | `>= 0` | Slow-path EL0 timebase trap count |
| `total_wakes_per_s` | `number` | `>= 0` | Total idle CPU wakeups per second (`timer + ipi`, including WindowServer fixed ~240/s at 120 Hz); legacy alias: `idle_wakes_per_s` |
| `kernel_wakes_per_s` | `number` (optional) | `>= 0` | Kernel-only idle wakeups per second excluding WindowServer fixed cadence |
| `soc_max_c` | `number` | finite `°C` | Maximum SoC TSENS temperature |

Optional `metrics` fields include `idle_load_mw`, `idle_load_mw_min`, `idle_load_mw_max`, `idle_wakes_breakdown`, `cpuidle_l3_off_pct` (`{"E": float, "P": float, "X": float}`), `cpuidle_rail_pc_pct`, `drag_peak_soc_c`, and `cpu_live_mhz`.

## Gatekeeper Rules (`tools/lab/perf-gate.py`)

Promotion fails (`gate_pass=false`, exit code `1`) if **any** of the following hold:

1. **FPS regression**: `avg_fps` drops by more than `2.0%` vs `baseline.json` (`< 116.217 fps` for `winW` `118.589 fps`).
2. **Long-frame rate**: `long_frame_pct` exceeds the baseline/threshold (`0.691%` by default; overridable with `--max-long-frame-pct`).
3. **DPU p50 latency**: `dpu_us > 30.0 µs`.
4. **Timebase traps**: `timebase_traps > 0`.
5. **Idle wake budgets** (`--phase 1|2|3`):
   - Total wakeups (`total_wakes_per_s`, legacy alias `idle_wakes_per_s`) fail if `>= budget`:
     - Phase 1: `< 3500 wakes/s`
     - Phase 2: `< 300 wakes/s` (includes WindowServer's fixed ~240/s at 120 Hz)
     - Phase 3: `< 100 wakes/s`
   - Kernel-only wakeups (`kernel_wakes_per_s`, when present) fail if exceeding the phase target:
     - Phase 2: `<= 200.0 wakes/s` (excludes WindowServer's fixed cadence so kernel improvements are not masked)
6. **Thermal ceiling**: `soc_max_c >= 80.0 °C`.

Phase 2 deep-idle residency targets (reported as warnings if below target when `cpuidle_l3_off_pct` is present):
- E cluster (`CPU 0..2`): `l3-off >= 50%`
- P cluster (`CPU 3..6`): `l3-off >= 80%`
- X cluster (`CPU 7`): `l3-off >= 80%`

Idle power targets (reference in `baseline.json`):
- Target range: `2800–3800 mW` (matching `baseline.json`; prior `5086 mW` / `1470 mW` entries invalidated).

## Subsystem Functional Performance Gates

Schema v1 remains backward-compatible: candidates that omit the optional top-level `subsystems` object emit a warning in legacy mode, or fail when `--require-subsystems` is passed. When `subsystems` is present, every populated metric is strictly type-validated and gated against `targets.subsystems` in `baseline.json` (unpopulated `null` targets warn non-blockingly until baselined on hardware):

Throughput keys use `_MBps` (megabytes per second, `MB/s`); legacy `_mbps` keys are rejected by schema validation.

- `wifi`: `tcp_MBps` (`wifi_tcp_MBps_min: 20.0` MB/s), `udp_MBps` (optional), `rtt_p50_ms` (`wifi_rtt_p50_ms_max: 10.0` ms)
- `storage`: `seq_read_MBps`, `seq_write_MBps`, `rand4k_read_iops`, `rand4k_write_iops` (targets `null` until measured)
- `usb_ncm`: `throughput_MBps` (target `null` until measured)
- `bluetooth`: `disconnects`, `timeouts`, `error_count` (max `0`), `rssi_dbm` (optional, target `null` until measured)
- `audio`: `audio_xruns`, `audio_underruns` (placeholder hook; non-blocking until baseline targets are populated)

## Usage

```sh
# Evaluate a candidate against baseline.json for Phase 2 (default):
python3 tools/lab/perf-gate.py docs/perf-history/2026-12-21-winZ-cp1.json --phase 2

# Require subsystem functional metrics to be present:
python3 tools/lab/perf-gate.py /tmp/candidate.json --phase 2 --require-subsystems

# Record a timestamped JSON verdict into docs/perf-history/:
python3 tools/lab/perf-gate.py /tmp/candidate.json --phase 2 --record

# Use a custom baseline or history directory:
python3 tools/lab/perf-gate.py /tmp/candidate.json --baseline docs/perf-history/baseline.json --history-dir /tmp/perf-out --record
```

## Automatic Attribution Hints

When a gate check fails, `tools/lab/perf-gate.py` emits follow-up hints in `attribution_hints`:

- Frame-rate / long-frame / DPU regressions → `tools/lab/trace/to_perfetto.py`
- Idle wake-budget / `l3-off` / thermal failures → `tools/lab/powertop/muyu-powertop`
