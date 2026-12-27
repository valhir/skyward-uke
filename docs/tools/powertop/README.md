# SPDX-License-Identifier: BSD-2-Clause-Patent
# `tools/powertop` — Muyu Power Measurement & Attribution Tooling

Stdlib-only Python 3 tooling for measuring, attributing, and comparing Xiaomi Pad 7 Pro (`muyu`, SM8635) power consumption across macOS and stock Android.

## Components

- [muyu-powertop](../../../tools/powertop/muyu-powertop) — executable CLI entry point (`sample`, `diff`, `analyze`).
- [models.py](../../../tools/powertop/models.py) — pure data models, per-core delta residency math (`wfi`, `pc`, `rail-pc`, `l3-off`), wake-source ranking, SM8635 OPP voltage-anchored energy model, and differential toggle delta math.
- [parsers.py](../../../tools/powertop/parsers.py) — parsers for `machdep.muyu_thermal`, `AppleSmartBattery`, backlight brightness, `machdep.piano_cpuidle_raw` (and legacy `machdep.piano_cpuidle` fallback), `dmesg` wakeup/SIGP lines, `ioreg` interrupt properties, `top` `IDLEW`/`CSW`, and `ps` CPU times.
- [collectors.py](../../../tools/powertop/collectors.py) — live macOS telemetry collector, offline fixture loader, and guarded differential subsystem toggler (dry-run by default; requires `--apply` to execute toggle/restore commands).
- [android_baseline.py](../../../tools/powertop/android_baseline.py) — strictly **read-only** Android M1 baseline collector via `adb shell` (asserts a read-only allowlist/denylist before every probe).
- [tests/test_powertop.py](../../../tools/powertop/tests/test_powertop.py) — offline host unit tests covering every parser, calculation, ranking, energy model, diff logic, output format, and Android read-only guard.

## Usage

### macOS live sampling
```sh
tools/powertop/muyu-powertop sample --duration 10 --interval 1
tools/powertop/muyu-powertop sample --duration 10 --json --output /tmp/cp1-macos.json
```

### Offline fixture replay
```sh
tools/powertop/muyu-powertop sample --from-fixture /path/to/fixtures
tools/powertop/muyu-powertop analyze /tmp/cp1-macos.json
```

### Differential mode (dry-run by default)
```sh
tools/powertop/muyu-powertop diff --toggle wifi,bt,refresh_rate,gpu_min_freq
tools/powertop/muyu-powertop diff --toggle wifi --settle 5 --duration 10 --apply
```

### Android M1 baseline (read-only)
```sh
# Inspect exact read-only commands without touching adb:
python3 tools/powertop/android_baseline.py --print-commands

# Run against a connected stock Android tablet:
python3 tools/powertop/android_baseline.py --window 15 --output /tmp/m1-android.json --markdown
```

### Run unit tests
```sh
python3 -m unittest discover -s tools/powertop/tests -v
```

## Notes

- Per-core raw residency counters require the kernel patch `kernel/patches/xnu-12377.121.6/local/muyu-cpuidle-raw-residency-sysctl.patch` (`machdep.piano_cpuidle_raw`). On older kernels without it, `muyu-powertop` automatically falls back to `machdep.piano_cpuidle` (boot-cumulative percentages, clearly noted in output).
- SM8635 OPP dynamic capacitance and leakage coefficients in `models.py` are explicitly tagged as **estimates** anchored to the documented VLUT knees in `drivers/soc/thermal/MuyuThermalGuard.h` and `SchedGovernor.h`, pending M1/CP1 live calibration.
