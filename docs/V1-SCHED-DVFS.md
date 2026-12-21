<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# V1: Android-Inspired DVFS & Scheduling Mechanisms (Clean-Room on XNU)

All mechanisms in this document are **clean-room reimplementations** written strictly from public mechanism descriptions (zero GPL code copied from Android, ACK, KGSL, WALT, or Linux). Every switch is **default `0` (OFF)** and preserves existing hardware/thermal safety ceilings.

- **Worktree / branch**: `wt/v1-sched-dvfs`
- **Prerequisite**: Idea #1 (`machdep.muyu_cpu_deadline_dvfs`, commit `6cb4ff0`)
- **Primary references**:
  - `LLM-Docs/native-metal/SHENG_120FPS_ROADMAP.md`
  - `LLM-Docs/native-metal/reviews/LIMIT_OPTIMIZATION_PLAYBOOK.md`
  - `LLM-Docs/reports/SHENG_MC120_OPTIMIZATION_REPORT.md`

---

## 1. Summary of Default-OFF Switches

| Mechanism | Sysctl Name | Default | Type | Kext / Source | Reference Mechanism |
| --- | --- | :---: | --- | --- | --- |
| **`gpu-frame-dcvs`** | `machdep.muyu_gpu_frame_dcvs` | `0` | RW int (`0`/`1`) | `MuyuGpu` (`MuyuGpuDcvsPolicy.h`, `GpuPowerProbe.cpp`, `MuyuGpu.cpp`) + `MuyuThermal` snapshot | `参考机制：KGSL frame-deadline DCVS（共享 Idea #1 work_interval 遥测），未复制代码` |
| `gpu-frame-dcvs` hits | `machdep.muyu_gpu_frame_dcvs_hits` | `0` | RD quad | `MuyuGpu` | Read-only counter of deadline-floor activations |
| **`edge-frame-role`** | `machdep.muyu_edge_frame_role` | `0` | RW int (`0`/`1`) | `MuyuThermal` (`SchedGovernor.h`, `SchedulerCallbacks.inc`, `MuyuThermal.cpp`) | `参考机制：WALT pipeline/colocation + uclamp 语义（短租约角色地板），未复制代码` |
| **`edge-three-pset`** (merged w/ PW2 Q3) | `machdep.muyu_edge_three_pset` | `0` | RW int (`0`/`1`) | `MuyuThermal` (`SchedGovernor.h`, `SchedulerCallbacks.inc`, `MuyuThermal.cpp`) | `参考机制：EAS 3-cluster 容量/能效放置与单次计费热压力回馈（合并 PW2 Q3 后台 E 核固定），未复制代码` |
| **PW2 Q3 standalone** | `machdep.muyu_bg_qos_ecore_pin` | `0` | RW int (`0`/`1`) | `MuyuThermal` (`SchedGovernor.h`, `SchedulerCallbacks.inc`, `MuyuThermal.cpp`) | `参考机制：background/utility/idle QoS 固定到 E 核 (cpu 0..2)，未复制代码` |
| **`gpu-ring-budget`** | `machdep.muyu_gpu_ring_budget` | `0` | RW int (`0`/`1`) | `MuyuGpu` (`NativeAdrenoSubmit.{h,cpp}`, `NativeAdrenoPublish.cpp`, `MuyuGpu.cpp`) | `参考机制：KGSL ring 抢占预算与 Adreno740 PR #37 / 1b48524 Ring 1 1.2 ms 最小时间片，未复制代码` |
| `gpu-ring-budget` slice | `machdep.muyu_gpu_ring_budget_slice_us` | `1200` | RW int (`0`..`4000`) | `MuyuGpu` | Ring 1 minimum time slice (us) when `gpu-ring-budget=1` |
| `gpu-ring-budget` deferrals | `machdep.muyu_gpu_ring_budget_deferrals` | `0` | RD quad | `MuyuGpu` | Ring 1 preemption switches deferred by min slice |
| **`gpu-submit-pack`** (shadow eval) | `machdep.muyu_gpu_submit_pack` | `0` | RW int (`0`/`1`) | `MuyuGpu` (`MuyuGpuSubmitPack.h`, `NativeAdrenoSubmit.{h,cpp}`, `NativeAdrenoUserClient.cpp`, `MuyuGpu.cpp`) | `参考机制：提交合批与逻辑 CB 边界分类评估，未复制代码` |
| `gpu-submit-pack` est. % | `machdep.muyu_gpu_submit_pack_est_pct` | `0` | RD int | `MuyuGpu` | Shadow-estimated physical submit reduction % |

---

## 2. Mechanism Details

### 2.1 `gpu-frame-dcvs` (Frame-Deadline GPU Floor)
- **Shared telemetry**: `drivers/common/include/MuyuFrameDeadline.h` defines the 56-byte `MuyuFrameDeadlineSnapshot` ABI passed from `MuyuThermal` (`callPlatformFunction("muyu-thermal-deadline-snapshot", ...)`) to `MuyuGpu` (`progressLoggerThread`, polled only while `machdep.muyu_gpu_frame_dcvs=1`).
- **Fallback**: When no active `work_interval` window is available, `GpuPowerProbe.cpp` falls back to swap-deadline telemetry (`dlFence` / `dlAbs`) paired with live ring backlog (`dSub - dRet`).
- **Policy (`MuyuGpuDcvsPolicy.h`)**:
  - `reqMhz = ceil(predWorkNs * curMhz / remainingNs)`, mapped via `gpuLevelFor()` and clamped strictly to `[floor, top]`.
  - Queue backlog (`queueDepth >= 2`) or missed deadline (`remainingNs == 0`) bumps `curLevel + 1` immediately.
  - Four consecutive slack frames (`predWorkNs / remainingNs <= 0.85`) allow stepping down 1 level.
  - **Safety**: `thermalLimit(..., effectiveCap)` is always applied last; thermal protection strictly overrides both explicit floor and deadline requests.
- **Target A/B metrics**:
  - CPU-bound scenarios: GPU top-OPP residency **down >= 25%**.
  - Desktop 120 Hz drag / Stage Manager / Control Center: **0 new dropped frames**.

### 2.2 `edge-frame-role` (Thread-Role Floor & Clean-Room uclamp)
- **Classification (`SchedGovernor.h`)**: Matches real XNU `sys/work_interval.h` type nibbles (`CA_RENDER_SERVER = 0x2<<28`, `FRAME_COMPOSITOR = 0x7<<28`, `CA_CLIENT = 0x3<<28`, `HID_DELIVERY = 0x4<<28`, `COREAUDIO/COREMEDIA`, and `DEFAULT` with `QOS_CLASS_USER_INTERACTIVE=0x21` / `QOS_CLASS_USER_INITIATED=0x19`).
- **Short leases (zero permanent boosts)**: Leases last `halfLife` (~32 ms), are revoked immediately on `finish` without `next_start`, and automatically expire if stale. Disabled sysctl clears all active leases.
- **Role floors & clamps**:
  - `Compositor`: `uclampMin = 50%`, P/X4 preferred, floor `1344 / 1593.6 / 1651.2 MHz`.
  - `CaRender`: `uclampMin = 37.5%`, P preferred, floor `1344 / 1593.6 / 1324.8 MHz`.
  - `AppMain`: `uclampMin = 25%`, P preferred, floor `0 / 1593.6 / 1324.8 MHz`.
  - `Background`: `uclampMax = 75%`, E preferred, **never holds a floor lease**.
- **IORegistry telemetry** (`MuyuThermal`): `EdgeFrameRole`, `FrameRoleLeases`, `FrameRoleFloorHits`.
- **Target A/B metrics**:
  - Per-role runnable P95 **down >= 25%**, zero starvation across window switches.

### 2.3 `edge-three-pset` (Merged w/ PW2 Q3 Background QoS E-Core Pin)
- **SM8635 (cliffs) 3-cluster model**:
  - Cluster `0`: `E` (`3×Cortex-A520`, `rawCapacity = 360`, `energyWeight = 1`)
  - Cluster `1`: `P` (`4×Cortex-A720`, `rawCapacity = 760`, `energyWeight = 3`)
  - Cluster `2`: `X4` (`1×Cortex-X4`, `rawCapacity = 1024`, `energyWeight = 7`)
- **Single-counted thermal pressure feedback**: `effectiveClusterCapacity()` scales `rawCapacity * deliverableKhz / maxKhz` **once** so LMh/thermal clipping is never double-counted. When throttled X4 drops below P's effective capacity (`effCap[2] < effCap[1]`), heavy work automatically sheds to P (`reason = 3`).
- **PW2 Q3 merged rule**: `PERFCONTROL_CLASS_IDLE` / `BACKGROUND` / `UTILITY` (and `FrameRole::Background`) are strictly pinned to E-cores (`cluster = 0`, `bgPinnedToE = true`) whenever **either** `machdep.muyu_edge_three_pset=1` **or** standalone `machdep.muyu_bg_qos_ecore_pin=1`.
- **Note on XNU `sched_edge` kernel integration (next step)**: `MuyuThermal` is a kext and does not directly alter XNU's pset table. XNU 12377.121.6 exports `sched_perfcontrol_thread_group_preferred_psets_set()` and `sched_perfcontrol_edge_matrix_by_qos_{get,set}()` in `osfmk/arm/machine_routines.h`. Before enabling real 3-pset migration in XNU, verify at CP2 whether the active kernel exposes 2 or 3 psets and validate `sched_edge_config_verify_non_decreasing_qos_strictness` across all 6 directed edges per timeshare bucket.
- **IORegistry telemetry** (`MuyuThermal`): `EdgeThreePset`, `BgQosEcorePin`, `ClusterBgEcorePins`, `ClusterThermalSheds`, `ClusterPicks0`, `ClusterPicks1`, `ClusterPicks2`.
- **Target A/B metrics**:
  - Render runnable P95 **down >= 15%** vs 2-pset baseline under thermal steady state.
  - Background QoS power / idle package residency improvement under PW2 Q3 standalone A/B.

### 2.4 `gpu-ring-budget` (Preemption Switch Telemetry & 1.2 ms Ring 1 Min Slice)
- **What already existed in `NativeAdrenoSubmit`**:
  - `PreemptSwitchTimeoutUs = 1000000` (1 s watchdog — **never lengthened**)
  - `PreemptStrandedUs = 2000000` (2 s stranded rescue)
  - `PreemptAgingUs = 24000` (24 ms Ring 1 aging wait)
  - `PreemptAgingSliceUs = 4000` (4 ms aging grant slice)
- **Added (default OFF, gated by `machdep.muyu_gpu_ring_budget`)**:
  - `PreemptMinSliceDefaultUs = 1200` (1.2 ms Ring 1 minimum slice, matching Adreno740 PR #37 / `1b48524`), configurable `0..4000 us` via `machdep.muyu_gpu_ring_budget_slice_us`.
  - When `ring_budget=1` and Ring 1 is entered while Ring 0 is idle (`!aging_grant_`), sets `low_slice_until_ = now + ring_min_slice_us_` to avoid ping-pong preemption thrashing.
  - Telemetry counters exported via `native_adreno_ring_budget_stats(out[7])`: `budget_enabled`, `min_slice_us`, `high_preempts`, `aging_grants`, `idle_drains`, `slice_deferrals`, `last_switch_us`.
- **Target A/B metrics**:
  - Preemption switches per frame **down >= 25%**.
  - WindowServer P99 and audio/video playback: **0 regression**, hang/reset recovery preserved.

### 2.5 `gpu-submit-pack` (Evaluation & Design Hook)
- **Existing KMD capability**: `NativeAdrenoSubmitMaxBuffers = 128` IBs per physical submit; `NativeAdrenoMethodSubmitManifestFlex` already carries variable-length `(buffer_count, access_count)`.
- **Why shadow-evaluate before mutating submit ordering**:
  - Logical command buffers (`MTLCommandBuffer`) carry distinct `scheduled` / `completed` / `error` handlers and resource-lifetime retirement fences.
  - Packing **must immediately flush** on any of these boundaries (`MuyuGpuSubmitPack.h`):
    1. `QueueChange`: different queue ID
    2. `WaitFence`: explicit `wait_fence` barrier
    3. `Readback`: CPU-visible readback
    4. `Present`: display present / swap boundary
    5. `ExplicitFlush`: explicit flush / `waitUntilSubmitted`
    6. `Capacity`: exceeding `128` IBs in one physical submit
    7. `Error`: error / recovery state
  - If the GL frontend / `NativeMetal` client emits a visible boundary on every flush, kernel-side packing cannot safely coalesce submits without changing client semantics; in that case the right leverage point is client-side multi-draw / persistent vertex ring / coarse `CommandPlan` batching (see `LIMIT_OPTIMIZATION_PLAYBOOK.md` OPT-NM8).
- **Hook implemented**: `machdep.muyu_gpu_submit_pack=1` enables zero-risk shadow tracking in `NativeAdrenoUserClient::submitCommon` via `NativeAdrenoSubmit::noteSubmitPackShadow()`, reporting estimated physical-submit reduction `%` in `machdep.muyu_gpu_submit_pack_est_pct`. Actual submission ordering and fence numbers remain 100% unchanged.
- **Target A/B metrics**:
  - Shadow `est_pct >= 30%` justifies advancing to full `NativeMetal` + `Adreno740` CB coalescing; otherwise focus on client-side OPT-NM8.

---

## 3. Exact CP2 Test Plan (RAM Boot Only)

1. **Baseline (all V1 switches `0`)**:
   - RAM-boot (`fastboot boot`, never flash UFS) with `machdep.muyu_cpu_governor=1` and verify all V1 sysctls read default `0`.
   - Record 30 s idle + 30 s desktop drag (Stage Manager / Control Center / window drag) + heavy 3D/browser workload: frame P50/P95/P99, GPU top-OPP %, preempt switches/frame, `ioreg -l -c MuyuThermal` counters, power draw & skin/SoC temps.
2. **Single-variable A/B (randomized AB/BA, 3 pairs per switch)**:
   - `machdep.muyu_gpu_frame_dcvs=1` (compare `muyu_gpu_frame_dcvs_hits`, GPU top residency, dropped frames).
   - `machdep.muyu_edge_frame_role=1` (compare `FrameRoleLeases`, `FrameRoleFloorHits`, UI/WindowServer latency).
   - `machdep.muyu_bg_qos_ecore_pin=1` standalone (PW2 Q3: compare `ClusterBgEcorePins`, idle/bg power & CPU0..2 residency).
   - `machdep.muyu_edge_three_pset=1` (compare `ClusterBgEcorePins`, `ClusterThermalSheds`, `ClusterPicks0/1/2`, Render latency under thermal load).
   - `machdep.muyu_gpu_ring_budget=1` (test `slice_us=1200`; compare `muyu_gpu_ring_budget_deferrals`, switches/frame, WS P99).
   - `machdep.muyu_gpu_submit_pack=1` (record `muyu_gpu_submit_pack_est_pct` across desktop, browser, and 3D workloads).
3. **Hard veto / rollback conditions**:
   - Any panic, SError, GPU hang regression, thermal protection weakening, audio glitch, or UI starvation reverts that switch to `0`.
   - Never promote any switch from default `0` to `1` without passing CP2 3-pair AB/BA gates and thermal steady-state checks.
