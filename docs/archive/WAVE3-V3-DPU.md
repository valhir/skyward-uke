<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wave 3: V3 DPU Structural Refactor (Direct Scanout, YUV ViG + QSEED4, Multi-layer Composition)

> **Status**: Design complete + **default-OFF** modular building blocks landed with ASan+UBSan host tests. Live flip wiring and hardware A/B promotion occur in CP3 after the verification gates listed below are closed on SM8635 (`muyu`).

This document incorporates **Idea #7** ([`docs/ideas/07-hw-layer-composition.md`](ideas/07-hw-layer-composition.md)) into the V3 DPU track for Xiaomi Pad 7 Pro (`muyu`, SM8635 `cliffs`, dual-DSI CSOT O81 `3200×2136`).

---

## 1. SM8635 DPU 10.x Hardware Version & Deltas vs SM8550 DPU 9.0

Sources cross-checked:
- `drivers/soc/display/PianoDpu/DpuHw.h` (live FDT `live-fdt.dts` + stock `gcc-cliffs.ko`, `dispcc-pineapple.ko`, `msm_drm.ko`)
- `~/muyu-ref/UniXNU-sm8550-common/kits/Sm8550Platform/dpu/Sm8550Dpu9Catalog.h` & `Sm8550Dpu9Planes.h`
- `~/muyu-ref/GopFramebuffer/NativeDpuBackend.h` (board-agnostic backend ABI concepts)
- `~/muyu-ref/erhai-full` commits `48a2484` & `9a63df6` (QSEED exact split spans & QSEED3LITE separable LUT format)

| Subsystem | SM8635 (`muyu`, DPU 10.x) | SM8550 (`kalama`, DPU 9.0) | Impact on V3 Design |
| :--- | :--- | :--- | :--- |
| **MDSS HW_VERSION** | `0xa0020000` (modeled in `muyu_dpu_host.cpp`; verify minor/step via live survey) | `9.0` (`kDpuMajorVersion=9, kDpuMinorVersion=0`) | Gate QSEED/CSC10 blocks behind live readback flags |
| **MDSS / MDP base** | `0x0ae00000` / `0x0ae01000` (`len 0x83000`) | `0x0ae00000` / `0x0ae01000` (`len 0x8f000`) | Bounded MMIO guard matches `kMdpBytes = 0x83000` |
| **MDSS UBWC decoder** | **UBWC 4.3** (`0x40030001`), `MDSS + 0x144`, `ctrl2=3`, `pred=1`, `swizzle=6`, `hbb=16` (code `3` at `[6:4]`), `macrotile=1` → `0x0000103e` | **UBWC 4.0** (`0x40000000`), `MDSS + 0x58`, `hbb` at `[10:8]` | **Do not mix offsets or bitfields** (`0x144` vs `0x58`) |
| **SSPP pipes** | **2 ViG + 5 DMA = 7** (`VIG0..1`, `DMA0..4`) | **4 ViG + 6 DMA = 10** (`VIG0..3`, `DMA0..5`) | **No 4-ViG split** on SM8635 (`scaleReady = path.count == 4` is always `false`). Dual-LM scaling uses `VIG0`+`VIG1` |
| **SSPP flush / active bits** | `VIG0..1`: flush `0,1`, active `16,17`; `DMA0..4`: flush `11,12,24,25,13`, active `0..4` | Adds `VIG2,3` (`2,18` / `18,19`) and `DMA5` (`14` / `5`) | Allocator strictly iterates `DpuHw.h::kPipes` |
| **CTL staging** | `CTL0..3` @ `0x15000 + 0x1000*n`; `CTL_LAYER*`, **`EXT4 = 0x0b8`** | `CTL0..3` @ `0x15000 + 0x1000*n`; `CTL_LAYER*`, **`EXT4 = 0x0b0`** | **Offset delta**: `DpuCompose.h` matches `DpuSurvey.h` (`0x0b8`). Unlike DPU 12.0 (`FG_SRC_SEL` / `0x130`), staging is in `CTL_LAYER*` |
| **Layer Mixers** | **4 LMs** (`0x44000 + 0x1000*n`), **11 blend stages** (`0x20 + 0x18*s`, `BLEND_OP +0x0`, `CONST_ALPHA +0x4`) | **6 LMs** (`0x44000 + 0x1000*n`) | Dual-LM panel splits `3200×2136` into `1600+1600` (`LM0`+`LM1`); CTL stages `2..12` |
| **DSPP** | **3 DSPPs** @ `0x54000 + 0x2000*n` (stride `0x2000`), PCC `+0x1700`, GC `+0x17c0` | **4 DSPPs** @ `0x54000 + 0x1000*n` (stride `0x1000`) | **Stride delta** (`0x2000` vs `0x1000`) |
| **DSC** | **2 blocks** (`0x80000`, `0x81000`), 3 encoders (block 0 enc0/1, block 1 enc0) | 4 encoders / 2 blocks | Survey skips block 1 enc1 (`0xf`) |
| **INTF** | `INTF0..3` @ `0x34000 + 0x1000*n` (`INTF1` DSI0, `INTF2` DSI1) | Same bases | Identical |
| **DSI Host / PHY** | `dsi-ctrl-hw-v2.8`, `dsi-phy-v5.2` (4 nm) @ `0x0ae95000`/`0x0ae97000`, PLL @ `+0x500` | `dsi-phy-v4.3` @ `0x0ae94400`/`0x0ae96400` | Separate cold/mode paths |
| **DISPCC** | `gdsc=0x9000`, `ahb=0x80a4`, `mdp=0x800c`, `pclk0/1=0x8004/0x8008`, `byte0/1=0x8028/0x8030`, `mdp_rcg=0x80d8` | `gdsc=0x80c0`, `ahb=0x8078`, `mdp=0x8050`, `pclk0/1=0x8018/0x801c`, `byte0/1=0x8028/0x8044`, `mdp_rcg=0x802c` | Never share DISPCC offsets |
| **QSEED (`SSPP+0xa00`)** | **Pending live SM8635 readback** (`kQseedVersionVerifiedOnSm8635 = false`) | QSEED4 v3.2 (`0x3002`) | SM8750 uses `0x3004`; `libqseed3.so` tags `QSEED3_V1_10_LITE` |
| **Writeback** | Not assumed in scanout path | Single `WB_2 @ 0x65000` | Out of scope for V3 scanout |

---

## 2. Historical Root-Cause Analysis (Idea #7 / `docs/known-issues.md`)

Prior on-device hardware cursor experiments (`piano-dpu-cursor=1`, `DMA0`/`DMA1`) recorded two reproducible failure signatures in `docs/known-issues.md` and `round0-live.log` / `round-a-first-fault.log`:

1. **Cross-LM DMA cursor underrun `0x14000000` (`intf1=1 intf2=1`, `fsr=0x400`)**:
   - Observed both at `ubwc=0` (`cursor-fault-ubwc0-294c13e4.txt`), `rewrite-ctl=1` (`round-a-first-fault.log`, `split=1`), and in `round0-live.log` (`dst=3072,1590`, `split=0`, `ubwc=0`).
   - Every fault snapshot showed `DMA0` / `DMA1` programmed with **`op=0` and `pixext c0=0/0/0 c1c2=0/0/0 c3=0/0/0`** — matching the unverified gates explicitly documented in `DpuCursor.h`: `kOpModePeOverrideVerified=false`, `kSwPixExtVerified=false`, `kBlendModeVerified=false`, and `kQosLutVerified=false`.
   - Note: `fsr=0x400` (`CB_FSR FORMAT AArch64`, bits `9..10`) is **not** a translation fault (`kFsrFaultMask = 0xc00001fe`).

2. **UBWC error `0x00ff0001` & residual `VIG0`/`VIG1` register mismatch**:
   - Under `ubwc=2` (`cursor-ubwc2-c3387327.txt`), `UBWC error 00ff0001` triggered auto-revert.
   - Fault snapshots showed **residual `VIG0`/`VIG1` state** after UBWC→linear/off transitions:
     - Residual: `static=0xc0000101`, `src2=0`, `op=0x80000000`, `fetch=0x87`
     - Active UBWC4: `static=0x40000000`, `op=0x80000001`, `fetch=0xc0087`
   - Any UBWC→linear transition, disable, or revert must scrub all UBWC-related registers deterministically and clear `SSPP_UBWC_ERROR_STATUS` (`1u << 31`).

---

## 3. V3 Three-Stage Modular Architecture (Default OFF)

All three stages ship as pure, freestanding, zero-STL header modules in `drivers/soc/display/PianoDpu/` with zero behavior change when gates are `0`.

### Stage a — Fullscreen Unoccluded Direct Scanout (`DpuDirectScanout.h`)
- **Goal**: Bypass WindowServer GPU composition whenever a single opaque fullscreen `BGRA` surface (linear or 2-plane UBWC4) covers `[0, 0, 3200, 2136]`.
- **Checks**:
  - Default-OFF gate (`Config::enabled == false`).
  - Rejects occlusion, alpha blending, cursor conflict (unless `allowWithHwCursor=true`), non-fullscreen geometry, scaled rects (routed to Stage b), non-`BGRA` FourCC, and UBWC4 when `allowUbwc4=false` or `pipeMultirect=true`.
  - Linear alignment: `64 B` row/offset; UBWC4 alignment: `256 B` data row, `64 B` meta row, `4 KiB` plane offset, disjoint spans within SMMU slot minus 4 guard pages (`kDefaultSlotLimit`).
- **Fast-flip signature (`DirectLayout`)**: Mirrors `NativeDpuBackend.h::FetchLayout`; matching consecutive layouts reuse pipe configuration and update only source/meta addresses + `CTL_FLUSH`. Any rejection invalidates the cached layout.

### Stage b — YUV (`NV12`/`P010`) ViG Pipe Scanout + QSEED4/QSEED3LITE (`DpuYuvQseed.h`)
- **Goal**: Zero-copy hardware video overlay on `VIG0`/`VIG1` (the only SM8635 pipes with CSC10 + QSEED) and seam-free split-pipe scaling.
- **YUV / CSC10**:
  - Supports `'420v'`, `'420f'` (NV12 8-bit) and `'x420'`, `'xf20'` (P010 10-bit).
  - Enforces even source origin/dimensions, `BT.601`/`BT.709`/`BT.2020`, `16 B` row / `64 B` offset alignment, non-overlapping planes, `≤ 64 MiB` total.
  - S4.9 inverse Y′CbCr→RGB `CSC10` encoder (`kCsc10VerifiedOnSm8635 = false` gate pending live verification of `+0x1a00`).
- **Exact Whole-Pixel Split Spans (referencing erhai `48a2484`)**:
  - Replaces legacy `needed + 2` fractional-phase overlap (`DpuScale.h`) with exact whole-pixel spans per ViG pipe:
    - `first = floor(begin * source / panel)`
    - `end = floor((begin + count) * source / panel)`
    - `src_count = end - first`, `step = (src_count << 21) / dst_count`, **`init_phase = 0`**
  - Eliminates duplicate-column vertical seams across split boundaries (`verifySplitPartition()` proves zero overlap and zero gaps across dual-LM `1600+1600` and quad-pipe `4×848` partitions at 150%/175%/200%/225%/250%).
- **QSEED3LITE Separable LUT Format (referencing erhai `9a63df6`)**:
  - 10-row × 33-phase × 4-tap coefficient format at `SSPP + 0xb00` (`kQseedLutY`), swap via `SSPP + 0xa4c = 1`, separable filter via `SSPP + 0xa04 = (1<<31)|(2<<16)|(1<<14)|1`.
  - Phase-step thresholds match erhai `9a63df6`: `[1+ε, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0, 3.5, 4.0] × 2^21`.
  - Tap packing: `t_m1` signed `int8` (`[31:24]`), `t_0` unsigned `uint8` (`[23:16]`, `0x00` encodes lone `+256`), `t_p1` unsigned `uint8` (`[15:8]`), `t_p2` signed `int8` (`[7:0]`).
  - **Clean-room provenance**: **No proprietary Qualcomm/OnePlus `libqseed3.so` bytes are copied.** `buildCleanSeparableLuts()` computes fixed-point Q16 Keys cubic (`a = -0.5`) for row 0 (sharp/upscale), exact bilinear for row 1 (`0x00808000` at midpoint), and progressive low-pass tent kernels for rows 2..9, normalized so **every single one of the 330 words sums to exactly `256`**.
  - `programExact()` stays silent unless `cfg.qseedExactEnabled == true` **and** `kQseedVersionVerifiedOnSm8635 || cfg.allowUnverifiedHw` **and** `SSPP+0xa00` matches a supported version.

### Stage c — Multi-Layer HW Composition & SSPP/LM Arbitration Invariants (`DpuCompose.h`)
- Models SM8635's 7 pipes (`VIG0..1`, `DMA0..4`), dual-LM `1600+1600`, and 11 blend stages (`CTL stage 2..12`).
- Allocation priority:
  1. Reserve `VIG0..1` for YUV / scaled layers.
  2. Assign cursor strictly to spare non-ViG DMA pipes.
  3. Assign unscaled RGB content layers to local ViG (if free), then DMA.
  4. Optional SmartDMA multi-rect folding (default OFF; linear, unscaled, non-YUV, non-UBWC only; `TIME_MX` requires `≥ 2`-line vertical guard band; `PARALLEL` requires horizontal disjointness and combined width `≤ 5120`).
- **Hard SSPP/LM Arbitration Invariants** (`validateArbitration()` returns violation bitmask):
  1. `kVioDuplicatePipeRect`: Each `(pipe, rect)` appears in at most one `(lm, stage)` slot.
  2. `kVioFetchActiveMismatch`: `CTL_FETCH_ACTIVE` equals exact union of staged pipes, and `CTL_LAYER*` round-trips cleanly via `DpuSurvey.h::ctlPipeStage()`.
  3. `kVioStageOutOfRange`: Every CTL stage is strictly in `[2, 12]`.
  4. `kVioCursorNotTopmost`: Cursor stage exceeds all content stages on its LM.
  5. `kVioSplitFlushIncomplete`: Atomic `CTL_FLUSH` covers **every** modified pipe flush bit, LM flush bit, and `CTL` self bit (`1u << 17`).
  6. `kVioUnverifiedDmaCursorRegs`: Blocks DMA cursor / cross-LM `x=1600` straddle while `DpuCursor.h` verification flags are `false`.
  7. `kVioMultiRectIneligible`: Rejects UBWC4 or YUV in `REC1`.
  8. `kVioResidualUbwcState`: Enforces `scrubPipeToLinear()` + `isPipeStateCleanLinear()` on every UBWC→linear transition, disable, and revert (clearing `UBWC_STATIC`, `SRC2_ADDR`, `YSTRIDE1`, `SRC_XY`, `FETCH_CONFIG` HBB bits `[20:18]`, `BWC_EN` bit 0, and `UBWC_ERROR_STATUS`).

---

## 4. Default-OFF Gates (MuyuConfig / boot-args / sysctl)

Wired in `DpuFlip.h` and `DpuFlip.cpp` (registered only at `piano-dpu-flip=4`, root-only `0|1`, zero active flip switch until CP3 live wiring):

| Stage | MuyuConfig / boot-arg | Default | Runtime sysctl | Current Effect |
| :--- | :--- | :---: | :--- | :--- |
| a | `piano-dpu-direct-scanout` | `0` | `machdep.piano_dpu_direct_scanout` | Gate word only (module ready) |
| b (YUV) | `piano-dpu-yuv` | `0` | `machdep.piano_dpu_yuv` | Gate word only (module ready; needs live CSC10 check) |
| b (QSEED) | `piano-dpu-qseed-exact` | `0` | `machdep.piano_dpu_qseed_exact` | Gate word only (module ready; needs live `SSPP+0xa00` readback) |
| c | `piano-dpu-multilayer` | `0` | `machdep.piano_dpu_multilayer` | Gate word only (module ready; needs `DpuCursor.h` verification) |

---

## 5. CP3 Verification & A/B Plan

### Prerequisites before flipping any gate ON in live `DpuFlip.h`
1. Record SM8635 live `SSPP+0xa00` (QSEED version) and `MDSS+0x00` (`HW_VERSION`) via read-only `PianoDpu` survey.
2. Dump stock `msm_drm.ko` / reg-diff snapshots for DMA `op_mode` (`PE_OVERRIDE`), `SW_PIX_EXT` (`0x100/0x110/0x120`), LM blend/alpha, and QoS LUTs (`0x60/0x64/0x74/0x78/0x134`) + `CSC10` (`0x1a00`).
3. Confirm `scrubPipeToLinear()` eliminates residual `static=0xc0000101` / `fetch=0xc0087` on UBWC→linear toggle and revert.
4. Wire live `DpuFlip.h` dispatch behind the 4 gates above and verify `NativeGopDisplay` `IOMFBYUVSupportKey` / `IOMFBNumLayers.MaxNumLayers` remain unchanged when gates are `0`.

### CP3 A/B Matrix (same boot where possible via sysctl, fixed brightness, 120 Hz)

| Workload | Baseline (`all V3 gates = 0`, `cursor=0`, `ubwc=2`) | Candidate | Metrics | Pass Criteria |
| :--- | :--- | :--- | :--- | :--- |
| **Fullscreen static / game** | GPU-composited UBWC4 flip | Stage a (`direct_scanout=1`) | Package power (W), `gpu_busy %`, `cadence`, underruns | Lower GPU busy & package power; `≥ 118 fps`; `0` underrun / `0` tearing |
| **1080p NV12 & 4K P010 video** | GPU CSC + scale → BGRA/UBWC4 | Stage b (`yuv=1`, `qseed_exact=1`) | Video power (W), SoC temp (°C), dropped frames, visual seam check at `x=1600` | Measurable power drop; `0` vertical seam at `x=1600`; `0` green/purple tint; `0` underrun |
| **HiDPI 150/175/225/250% text** | Legacy bilinear `DpuScale.h` | Stage b (`qseed_exact=1`, separable LUT) | Boundary photo at `x=1600`, sharpness/ringing inspection | `0` duplicate column; sharper text at 150%/225%/250%; `0` halos |
| **Desktop window drag + USB mouse** | `cursor=0`, `ubwc=2` (LKG `118.589 fps`) | Stage c (`multilayer=1`, verified DMA cursor regs) | 3-run drag FPS, `%` long frames, `underrun` count, `UBWC error` count | Match or beat `118.59 fps`; **`0` `0x14000000` underrun**; **`0` `UBWC 00ff0001`**; clean revert readback |
| **Failure injection / revert** | — | Disable gate mid-session | Register readback on `VIG0/1` & `DMA0/1` | `isPipeStateCleanLinear() == true`; `0` readback mismatch; `0` corruption |

---

## 6. Host Verification Summary

- `drivers/soc/display/PianoDpu/tests/v3_dpu_host.cpp`: ASan+UBSan unit & adversarial tests covering Stage a (default-OFF, linear/UBWC4, fast-flip invalidation, overlap/overflow/alignment), Stage b (NV12/P010 CSC10, exact split partitions at dual-LM & quad-pipe HiDPI scales, LUT row thresholds, all 330 clean-room LUT words summing to `256`, `programExact()` gating & write ordering), and Stage c (default-OFF multi-layer gate, ViG reservation for YUV, DMA cursor gate + cross-LM straddle block, adversarial flush/fetch/topmost violations, SmartDMA `TIME_MX`/`PARALLEL` guards, `scrubPipeToLinear()` on exact `0xc0000101` / `0xc0087` snapshots).
- Existing `drivers/soc/display/PianoDpu/tests/muyu_dpu_host.cpp` remains green.
- `python3 tools/checks/check-kext-compile.py --kext-name PianoDpu` verifies clean freestanding kernel compilation.
