<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# P2 Power Profile Prep & Regression Documentation

This document records the exact results of the live `winZ` Wave 2 isolated A/B power sweeps ([POWER-BASELINE.md](POWER-BASELINE.md) @ `96b5fb4`), maps every winning toggle and regression guard to its exact boot-arg and runtime `sysctl` interface, documents the missing boot-arg persistence gaps, and defines the ready-to-deploy `config.plist` profiles under `boards/muyu/profiles/`.

> [!IMPORTANT]
> [Sample.plist](../../boards/muyu/Sample.plist) remains **untouched** at the golden `winN-final-12g-27ff` / `winW` baseline until live `P1`/`P2` drag tests hold `>= 118 fps` and a 10-minute soak passes cleanly.

## 1. Ready-to-Deploy Profiles (`boards/muyu/profiles/`)

| Profile | Purpose | Diff vs `Sample.plist` | Validation |
| --- | --- | --- | --- |
| [winZ2-vbl2.plist](../../boards/muyu/profiles/archive/winZ2-vbl2.plist) | Isolated **A1** test | `+ native-gop-display-vbl=2` | `python3 -B tools/muyu-validate boards/muyu/profiles/archive/winZ2-vbl2.plist` |
| [winZ2-power-combo.plist](../../boards/muyu/profiles/archive/winZ2-power-combo.plist) | **P2** power combo (`PowerCombo` profile) | `Balanced` CPU clocks + `native-gop-display-vbl=2` + `muyu-gpu-idle=1` + `muyu-gpu-idle-ddr=0` + `piano-wifi-ps=1` | `python3 -B tools/muyu-validate boards/muyu/profiles/archive/winZ2-power-combo.plist` |
| [winW-bisect-base.plist](../../boards/muyu/profiles/archive/winW-bisect-base.plist) | **C1** comparison baseline (`winW` normal `118.589 fps`) | Identical `boot-args` to `Sample.plist` (`Performance`, no Wave 2 power toggles) | `python3 -B tools/muyu-validate boards/muyu/profiles/archive/winW-bisect-base.plist` |

## 2. Live `winZ` Wave 2 Isolated A/B Sweep Results (`96b5fb4`)

Measured on `winZ` (CP1, `Balanced` profile, static lit 120 Hz desktop). Source: [POWER-BASELINE.md](POWER-BASELINE.md) Section 5.

### Round 1 (`uptime 4..7 min`, with `wakes/s` and `E rail-pc%`)

| Toggle | `load_mW` | `ΔmW` | `soc °C` | `wakes/s` | `timer/s` | `ipi/s` | `E rail-pc%` | Verdict |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `baseline_balanced` | `5318` | `0` | `41.1` | `3464` | `2190` | `1273` | `38.7%` | Baseline |
| `gpu_idle_mode=1` (Q4) | **`5095`** | **`-223`** | `40.6` | `3092` | `2105` | `988` | `54.4%` | **Strong win** (reproduced in round 2) |
| `gpu_idle_ddr_level=1` (Q4) | `5110` | `-208` | `40.6` | `3028` | `2020` | `1008` | `54.7%` | Superseded by Round 2 isolation below |
| `cpu_deadline_dvfs=1` (#1) | **`5138`** | **`-180`** | `40.5` | `3260` | `1918` | `1342` | `52.0%` | **Strong win** |
| `edge_three_pset=1` (V1) | **`5145`** | **`-173`** | `40.9` | `4160` | `2400` | `1760` | `42.2%` | **Win** |
| `cpu_governor=1` (V1) | `5238` | `-80` | `41.0` | `3721` | `2133` | `1588` | `49.8%` | Small win (also gates `cpu_deadline_dvfs`) |
| `cabc=1` (Q5) | `5247` | `-71` | `40.9` | `3314` | `2191` | `1123` | `53.1%` | **Win** |
| `wifi_ps=1` (Q1) | `5277` | `-41` | `41.2` | `3822` | `2262` | `1560` | `45.6%` | Small win (RTT re-check pending) |
| `bg_qos_ecore_pin=1` (Q3) | `5423` | **`+105`** | `41.6` | `4730` | `2049` | **`2681`** | `37.4%` | **REGRESSION — KEEP OFF** |
| `combo(Q1+Q5+Q3+V1)` | **`4920`** | **`-398`** | **`40.4`** | **`2991`** | **`1821`** | **`1170`** | **`52.6%`** | **First drop below 5.0 W** |

### Round 2 (`uptime 7..9 min`, Q4 DDR level isolation)

| Toggle | `load_mW` | `ΔmW` | `soc °C` | Verdict |
| --- | --- | --- | --- | --- |
| `base_0` | `5228` | `0` | `40.2` | Baseline |
| `gpu_idle_ddr_level=1` | `5263` | **`+35`** | `41.2` | Monotonic power increase vs `0` |
| `gpu_idle_ddr_level=3` | `5288` | **`+60`** | `40.0` | Monotonic power increase vs `0` |
| `gpu_idle_ddr_level=6` | `5326` | **`+98`** | `40.4` | Monotonic power increase vs `0` |
| `gpu_idle_mode=1` | **`5121`** | **`-107`** | `40.1` | **Confirmed win** |
| `gpu_idle_mode=1 + ddr=1` | `5206` | `-22` | `40.2` | Worse than `ddr=0` |
| `gpu_idle_mode=1 + ddr=6` | `5226` | `-2` | `40.4` | Cancels `gpu_idle_mode=1` savings |

## 3. Regressions That MUST Stay OFF

> [!CAUTION]
> Neither toggle below may be enabled in `Sample.plist`, `winZ2-power-combo.plist`, or any default profile.

1. **`machdep.muyu_bg_qos_ecore_pin=1` (Q3)** — **MUST STAY `0`**
   - Live Round 1 delta: **`+105 mW`** (`5318 -> 5423 mW`), `soc +0.5 °C` (`41.1 -> 41.6 °C`).
   - Root cause signature: **`ipi/s` spiked to `2,681/s`** (more than `2.1×` baseline `1,273/s`), driving total wakes up to `4,730/s` and dropping `E rail-pc%` from `38.7%` to `37.4%`.
   - Driver location: `drivers/soc/thermal/MuyuThermal.cpp:93,1583` (runtime sysctl only; default `0`).

2. **`gpu_idle_ddr_level=1 / 3 / 6` (Q4)** — **MUST STAY `0`**
   - Live Round 2 isolated delta: **`+35 / +60 / +98 mW`** monotonic increase vs `0` (`5228 -> 5263 / 5288 / 5326 mW`).
   - Combined with `gpu_idle_mode=1`, `ddr=1` reduces the win from `-107 mW` to `-22 mW`, and `ddr=6` completely cancels it (`-2 mW`).
   - Driver location: `drivers/soc/gpu/package/GpuPowerProbe.cpp:3103` (`muyu-gpu-idle-ddr`), `drivers/soc/gpu/macos/MuyuGpu.cpp:353` (`machdep.muyu_gpu_idle_ddr_level`).
   - Pinned explicitly to `muyu-gpu-idle-ddr=0` in `winZ2-power-combo.plist`.

## 4. Boot-Arg vs Runtime `sysctl` Mapping (5 Winners + `vbl=2` + `cpu_governor`)

| Toggle | Driver Source | Boot-arg | Runtime `sysctl` | Default | Persistence Gap & Required Fix |
| --- | --- | --- | --- | --- | --- |
| `native-gop-display-vbl=2` | `drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:1194-1197` | `native-gop-display-vbl=2` | *(none — boot-arg only)* | `fDamageMode ? 2 : 1` | None for boot persistence. |
| `gpu_idle_mode=1` (Q4) | `drivers/soc/gpu/package/GpuPowerProbe.cpp:3102`, `drivers/soc/gpu/macos/MuyuGpu.cpp:331` | `muyu-gpu-idle=1` | `machdep.muyu_gpu_idle_mode` | `0` | None — wired in `probeThread()`. |
| `gpu_idle_ddr_level=0` (Q4) | `drivers/soc/gpu/package/GpuPowerProbe.cpp:3103`, `drivers/soc/gpu/macos/MuyuGpu.cpp:353` | `muyu-gpu-idle-ddr=0` | `machdep.muyu_gpu_idle_ddr_level` | `0` | None — wired in `probeThread()`. Keep `0`. |
| `wifi_ps=1` (Q1) | `drivers/soc/wifi/PianoWifi/PianoWifi.cpp:375,5359` | `piano-wifi-ps=1` | `machdep.piano_wifi_ps` | `0` | None — optional `piano-wifi-psidle=200`, `piano-wifi-ps-txexit=0`. |
| `cpu_deadline_dvfs=1` (#1) | `drivers/soc/thermal/MuyuThermal.cpp:90,1523` | **MISSING** | `machdep.muyu_cpu_deadline_dvfs` | `0` | **Runtime sysctl-only.** Add `bootArg("muyu-cpu-deadline-dvfs", 0)` in `MuyuThermal::start()` (gated on `gov=1` in `SchedulerCallbacks.inc:207`). |
| `cpu_governor=1` (V1) | `drivers/soc/thermal/MuyuThermal.cpp:89,1498` | **MISSING** | `machdep.muyu_cpu_governor` | `0` | **Runtime sysctl-only.** Add `bootArg("muyu-cpu-governor", 0)` in `MuyuThermal::start()` to persist `gov=1` across boots. |
| `edge_three_pset=1` (V1) | `drivers/soc/thermal/MuyuThermal.cpp:92,1571` | **MISSING** | `machdep.muyu_edge_three_pset` | `0` | **Runtime sysctl-only.** Add `bootArg("muyu-edge-three-pset", 0)` in `MuyuThermal::start()`. |
| `cabc=1` (Q5) | `drivers/board/muyu/backlight/MuyuBacklight.cpp:47,85` | **MISSING** | `machdep.muyu_backlight_cabc` | `0` (`Off`) | **Runtime sysctl-only.** Parse `MuyuConfig::get("muyu-backlight-cabc", 0u, opts)` (or `PE_parse_boot_argn`) once live MIPI DCS `0x55` dispatch on CSOT O81 is hardware-verified. |

## 5. Applying Runtime-Only Winners After Boot

When testing `winZ2-power-combo.plist` on `winZ2` before the 4 missing boot-args above are wired in driver startup:

```sh
sudo sysctl -w \
  machdep.muyu_cpu_governor=1 \
  machdep.muyu_cpu_deadline_dvfs=1 \
  machdep.muyu_edge_three_pset=1 \
  machdep.muyu_backlight_cabc=1
```

Confirm regression guards remain `0`:

```sh
sysctl machdep.muyu_bg_qos_ecore_pin machdep.muyu_gpu_idle_ddr_level
# expected: 0 and 0
```
