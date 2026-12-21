# PW2 Q4 Audit: DDR Floor, GPU Idle Mode, and LLCC Slices

> Status: Audit + default-safe runtime sysctl hooks added. Hardware A/B pending CP2.

## 1. Comparison: Erhai PR #81 (`eb1b431e`) vs. Muyu (SM8635 / Adreno 735)

| Knob / Mechanism | Erhai PR #81 (`boards/erhai/board.toml`) | Muyu (Before Q4) | Muyu (After Q4) |
| --- | --- | --- | --- |
| Panel | 3392×2400 @ 120 Hz dual-DSI | 3200×2136 @ 120 Hz dual-DSI (`CSOT O81`) | unchanged |
| GPU idle mode | `idle_mode = 2` (`piano-gpu-idle=2`, GMU slumber) | IFPC only (`sheng-gpu-ifpc=1`), no `idle_mode` knob | `muyu-gpu-idle` boot-arg + `machdep.muyu_gpu_idle_mode` (default `0` safe) |
| Idle DDR floor | `idle_ddr_level = 8` (`piano-gpu-idle-ddr=8`) | DCVS floor `sheng-gpu-dcvs-min=1` (255 MHz, BW 1 = 2.14 GB/s) | `muyu-gpu-idle-ddr` boot-arg + `machdep.muyu_gpu_idle_ddr_level` (`0..6`, default `0` = off; HFI BW indices `1..6`) |
| LLCC mode | N/A | `llcc_mode = 3` (`muyu-gpu-llcc=3`, default ON) | `machdep.muyu_gpu_llcc_mode` (RD) added for runtime telemetry |
| Reported Erhai result | 0 DPU underruns, battery 35 °C → 28 °C, ~95% GMU slumber, ~55% CPU6/7 cl5, 14–20 ms wake | — | Pending live SM8635 measurement at CP2 |

## 2. Current Muyu DDR / GPU Idle Audit

1. **GPU DCVS & Bandwidth Voting (`drivers/soc/gpu/package/GpuPowerProbe.cpp`, `MuyuGpuDcvsPolicy.h`)**:
   - DCVS defaults to ON (`sheng-gpu-dcvs=1`) with `floor = 1` (L1 = 255 MHz, BW = 2.14 GB/s) and `top = 11` (L11 = 1100 MHz, BW = 16.50 GB/s).
   - Nominal top is L9 (950 MHz, 16.50 GB/s). Display frame-hold defaults to L6 (736 MHz, 12.45 GB/s).
   - Every frequency change issues HFI `GX_BW_PERF_VOTE` (msg 30) with `{1, level, bw}`.
   - **Finding**: No `idle_mode` or `idle_ddr_level` knob existed prior to Q4. With `machdep.muyu_gpu_idle_mode` defaulting to `0` and `machdep.muyu_gpu_idle_ddr_level` defaulting to `0`, existing boots are unchanged.
   - **CP2 safety**: When `idle_mode >= 1` and `idle_ddr_level >= 1`, `gpuVote()` enforces `bw = max(bw, idle_ddr_level)`. Do **not** drop DDR below a verified floor while the 120 Hz dual-DSI panel is lit without checking DPU underrun counters.

2. **IFPC (`drivers/soc/gpu/package/MuyuGpuIfpc.h`)**:
   - Enabled by default (`sheng-gpu-ifpc=1`), allowing GX collapse while GMU remains awake.
   - Full GMU slumber (equivalent to erhai `piano-gpu-idle=2`) is **not yet implemented** on SM8635 and must be validated separately against `gen71100_gmu.bin` warm-boot / wake latency before enabling by default.

3. **LLCC GPU & Display Slices (`drivers/soc/gpu/package/MuyuGpuLlcc.h`, `drivers/soc/display/PianoDpu/`)**:
   - `muyu-gpu-llcc` defaults to mode `3` (`v50-init`, matching `boards/muyu/board.toml` `llcc_mode = 3`), configuring 4 SM8635 `qcom,llcc-v50` slices:
     - **SCID 1 (CPUSS)**: 3200 KiB, prio 0, fixed 0, `bonusWays=0x3fff`, `resWays=0x0000`, `wrScid=0`, `wrCache=0`, activated.
     - **SCID 9 (GPU)**: 3200 KiB, prio 1, fixed 0, `bonusWays=0x3fff`, `resWays=0x0000`, `wrScid=1`, `wrCache=1`, activated, plus `GBIF_SCACHE_CNTL0=0x2500`, `CNTL1=0x1294a529`.
     - **SCID 11 (GPUHTW)**: 256 KiB, prio 1, fixed 1, `bonusWays=0x3fff`, `resWays=0x0000`, `wrScid=0`, `wrCache=0`, activated.
     - **SCID 12 (ISLAND1 attrs)**: 3328 KiB, prio 7, fixed 1, `bonusWays=0x0000`, `resWays=0x1fff`, `wrScid=0`, `wrCache=0`, not activated.
   - **Display LLCC finding**: `drivers/soc/display/PianoDpu/` contains **zero** LLCC/SCID/system-cache programming. Display scanout relies on whatever slice/bypass state the bootloader/firmware leaves.

## 3. New Runtime Controls & Boot Args

- Boot args (in `GpuPowerProbe.cpp` `probeThread`):
  - `muyu-gpu-idle=<0..2>` (default `0`)
  - `muyu-gpu-idle-ddr=<0..6>` (default `0`; SM8635 `SHENG_GPU_BANDWIDTHS = 7u`, valid HFI BW indices `1..6`: `2136718, 6074218, 6671875, 12449218, 14398437, 16500000` KB/s)
- Sysctls (registered in `MuyuGpu.cpp`):
  - `machdep.muyu_gpu_idle_mode` (RW, `0..2`, default `0`)
  - `machdep.muyu_gpu_idle_ddr_level` (RW, `0..6`, default `0`)
  - `machdep.muyu_gpu_llcc_mode` (RD, active `native_gpu_llcc[0]`)

## 4. CP2 Hardware Verification Checklist

1. Read `sysctl machdep.muyu_gpu_idle_mode machdep.muyu_gpu_idle_ddr_level machdep.muyu_gpu_llcc_mode`.
2. Capture `tools/regdiff` LLCC slice dump on stock Android / OS4.0.4.0 to confirm whether MDSS/display uses a dedicated SCID before adding one to `MuyuGpuLlcc.h`.
3. A/B test `muyu_gpu_idle_mode=1` with `muyu_gpu_idle_ddr_level=6` down to `1` (HFI BW indices `1..6`; erhai's `8` does not exist in SM8635's 7-entry table) while monitoring DPU underruns, idle battery temperature, and wake latency.
4. Confirm SM8635 `gen71100_gmu.bin` slumber HFI/OOB behavior before promoting `idle_mode=2` above default `0`.
