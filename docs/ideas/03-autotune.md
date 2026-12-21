<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #3: Overnight Auto-tuner (`tools/autotune/`)

- **Verdict**: **GO**
- **Reference mechanism**: `参考机制：TPE (Tree-structured Parzen Estimator, Bergstra et al.) constrained Bayesian optimization，未复制代码`

## Feasibility

High. Multiple key performance/power knobs are already runtime-writable sysctls with strict kernel validation (`MuyuThermal.cpp`, `MuyuGpu.cpp`), and `tools/bench/` already provides automated 120 fps window-drag benchmarking. Using `optuna` when installed with a clean zero-dependency stdlib TPE fallback ensures deterministic offline testing and zero new hard dependencies.

## Evidence

- Manual sweeps (e.g., `machdep.muyu_gpu_turbo_busy_pct` from `30%` to `70%` in `1fdeb33`, and `gov1` tuning in `be489bb`) already delivered major power/thermal wins (`74.5–76.5 °C`, `9.26–9.30 W`, `0/30 band>0` at 120 fps).
- Verified RW sysctl whitelist:
  - `machdep.muyu_cpu_governor` (`{0, 1}`)
  - `machdep.muyu_cpu_deadline_dvfs` (`{0, 1}`, added by Idea #1)
  - `machdep.muyu_cpu_cap_perf` (`50..95`, step `5`)
  - `machdep.muyu_cpu_cap_prime` (`50..95`, step `5`)
  - `machdep.muyu_gpu_turbo_busy_pct` (`40..90`, step `5`)
  - `machdep.muyu_gpu_mailbox_backoff_max_ms` (`{1, 2, 4, 8, 16}`)

## Expected Gain

- Automatically maps the feasible `(jank_pct, power_mw)` Pareto front under `fps >= 118` and `soc_temp < 77 °C`, replacing slow ad-hoc single-knob sweeps.
- Exports ready-to-review `Misc.Profiles` XML plist snippets (`Enabled: false` by default).

## Effort & Risk

- **Effort**: Low (optimizer, safety guard, plist exporter, and unit tests built on this branch; live device loop plugs into W4 lab-agent + `tools/bench/`).
- **Risk**: Low with strict guardrails:
  - Whitelist validation blocks any non-approved sysctl or out-of-range value.
  - Hard thermal pause/abort triggers immediately if `soc_temp >= 78 °C` (stopping after `max_thermal_pauses`).
  - Exported profiles default to `Enabled: false` so no unreviewed setting activates automatically.
  - CLI requires `--dry-run` until wired to the W4 lab-agent runner.

## First Version Implemented on This Branch

- `tools/autotune/search_space.py`: validated runtime sysctl whitelist (`SYSCTL_WHITELIST`, `validate_params()`).
- `tools/autotune/optimizer.py`: constrained Bayesian optimizer (`optuna` auto-detect + zero-dep `ZeroDepTPESampler` fallback), hard `soc_temp >= 78 °C` pause/cooldown guard, Pareto-front extractor, `Misc.Profiles` XML plist exporter, and synthetic `--dry-run` CLI.
- `tests/tools/test_autotune.py`: host unit tests covering whitelist rejection, synthetic feasible Pareto search, thermal pause abort, dominated-point pruning, and XML plist round-trip.
