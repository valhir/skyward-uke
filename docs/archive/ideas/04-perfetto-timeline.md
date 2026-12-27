<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #4: Perfetto Unified Timeline + Automatic Jank Classifier

- **Verdict**: **GO** (v1 implemented on branch `wt/ideas-b`)
- **Gain**: High — replaces manual cross-file eyeballing of `cap.disp.bin`, `cap.gpu.bin`, `thermal-series.txt`, `ktrace`/`kdebug`, and CoreAnimation signposts with a single interactive Perfetto timeline and deterministic per-frame jank classification.
- **Effort**: Low (~1 day for v1 Python converter + classifier + unit tests; no kernel/driver rebuild required).
- **Risk**: Low — pure host offline tooling, zero runtime overhead on device.

## Feasibility & Evidence

All required inputs already exist in the repository with documented, stable formats:

1. **`ETR1` v1 binary rings (`cap.disp.bin`, `cap.gpu.bin`)** — defined in [`drivers/soc/frametrace/FrameTrace.h`](../../../drivers/soc/frametrace/FrameTrace.h):
   - 48-byte `ErhaiTraceHeader` (`<IIIIIIIIQQ`: magic `0x31525445`, version `1`, `entryBytes=24`, `capacity`, `on`, `numer`, `denom`, `reserved`, `next`, `now`).
   - 24-byte `ErhaiTraceEntry` slots (`<QIIII`: `t`, `kind`, `a`, `b`, `c`) indexed modulo `capacity`.
   - GPU kinds `1..11` (`GpuSubmit`, `GpuRetire`, `GpuFreq`, `GpuIrq`, `GpuRetireWork`, `GpuSubmitState`, `GpuDeadline`, `GpuIdleExit`, `GpuDisplayHold`, `GpuHwSpan`, `GpuCap`).
   - Display kinds `16..28` (`SwapSubmit`, `SwapProgram`, `FenceDone`, `FlipRequest`, `FlipDone`, `Shown`, `SwapStart`, `SwapWait`, `Vsync`, `Unfinished`, `CopyWake`, `ComposeDone`, `FlipWork`).
   - Real captures verified locally at `~/muyu-build/winV-cache-12g/bench/winV-drag-t30-r1/` (`16384` wrapped display events, `10753` GPU events, `1109` shown frames, `8` long frames).
2. **`thermal-series.txt`** — produced by [`tools/bench/run-auto-drag.sh`](../../../tools/bench/run-auto-drag.sh), whitespace-separated `key=value` lines carrying `ms`, `soc`, `cpu`, `gpu`, `band`, `gpuCap`, `load_mW`, `busy_pct`, `live_MHz`, `request_MHz`, `clamp_episodes`, `gov`.
3. **`ktrace` / `kdebug` text** — standard `timestamp` + class/subclass/code or free-form event lines (optional input for scheduler preemption and syscall stalls).
4. **CoreAnimation / `os_signpost` text** — optional signpost interval lines (`begin`/`end`/`event` with timestamp, subsystem/name) to align WindowServer/AppKit frames with kernel `SwapSubmit`.

Perfetto UI natively imports Chrome Trace Event JSON (`{"traceEvents": [...]}`), so v1 emits Chrome Trace JSON with zero external dependencies (stdlib only). Optional protobuf output via `perfetto.protos` can be added later if multi-hundred-MB traces need streaming compression.

## Jank Classifier Heuristic (v1)

For each consecutive `Shown` interval `dt_ms` strictly exceeding `threshold_ms` (default `2000.0 / refresh_hz`, i.e., `16.667 ms` at `120 Hz`):

1. **`thermal`**: any `GpuCap` event overlapping the frame has nonzero `tcap`/`pcap`/`ecap`, OR nearest `thermal-series.txt` sample has `band > 0` or `gpuCap > 0`.
2. **`gpu-bound`**: matched `gpu_hw_exec_ms` or `gpu_render_ms` >= `0.75 * period_ms` (or >= `6.25 ms` at `120 Hz`).
3. **`dpu-latch-bound`**: `dpu_work_us >= 500` or `flip_latch_ms >= 1.5 * period_ms` while GPU work is short.
4. **`sync-wait`**: `fence_wait_ms >= 0.5 * period_ms` or `swap_wait_ms >= 1.5 * period_ms` while `gpu_hw_exec_ms < 0.5 * period_ms`.
5. **`preemption`**: `copy_wake_ms >= 1.0`, `submit_to_program_ms >= 2.0`, OR a `ktrace`/`kdebug` preemption/stall event overlaps the frame window.
6. **`cpu-bound`**: `compose_ms >= 0.5 * period_ms` or `submit_to_program_ms` dominates without explicit wait/preemption markers.
7. **`unknown`**: none of the above thresholds fired (e.g., dropped upstream commit with idle GPU/DPU).

## v1 Deliverable

- Tool: [`tools/trace/to_perfetto.py`](../../../tools/trace/to_perfetto.py)
- Tests: [`tests/tools/test_to_perfetto.py`](../../../tests/tools/test_to_perfetto.py)

Usage:

```sh
python3 tools/trace/to_perfetto.py \
  --run-dir ~/muyu-build/winV-cache-12g/bench/winV-drag-t30-r1 \
  --out /tmp/winV-r1.perfetto.json \
  --report /tmp/winV-r1.jank.json
```

Optional inputs: `--ktrace path`, `--signposts path`, `--refresh-hz 120`, `--threshold-ms <ms>`.
