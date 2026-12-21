<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# B1: MuyuBus Bandwidth Arbiter & `gpu_idle_ddr_level` Root-Cause Investigation

> **Status**: Root-cause audit complete + pure freestanding C11/C++17 arbiter header (`drivers/common/power/MuyuBusArbiter.h`) and host unit tests (`tests/kernel/test_muyubus_arbiter.c`) verified under ASan/UBSan. **Not yet wired into kernel/driver vote paths** (pending Phase 3 integration & CP2/winZ hardware validation).

---

## 1. Root-Cause Investigation: Why `gpu_idle_ddr_level=1/3/6` Increased Power Monotonically

### Observed Live Hardware Data (`docs/POWER-BASELINE.md:78-88`)

Wave 2 Round 2 (`winZ` CP1, `Balanced` profile, `uptime 7..9 min`):

| Setting | `load_mW` | `ΔmW` | `soc °C` |
| --- | ---: | ---: | ---: |
| `base_0` | `5228` | `0` | `40.2` |
| `gpu_idle_ddr_level=1` | `5263` | **`+35`** | `41.2` |
| `gpu_idle_ddr_level=3` | `5288` | **`+60`** | `40.0` |
| `gpu_idle_ddr_level=6` | `5326` | **`+98`** | `40.4` |
| `gpu_idle_mode=1` | `5121` | `-107` | `40.1` |
| `gpu_idle_mode=1 + ddr=1` | `5206` | `-22` | `40.2` |
| `gpu_idle_mode=1 + ddr=6` | `5226` | `-2` | `40.4` |

### Exact `file:line` Code Truth

#### A. Higher index = strictly higher bandwidth floor (inverted mental model)

1. **`drivers/soc/gpu/generated/ShengGmuVotesSource.h:28-31`** defines `SHENG_GPU_BANDWIDTHS = 7u` as a **strictly ascending** KB/s table:
   ```c
   static const uint32_t sheng_gpu_bandwidths[] = {
       0, 2136718, 6074218, 6671875, 12449218, 14398437, 16500000
   };
   ```
   - `0` = unset / off
   - `1` = `2,136,718 KB/s` (2.14 GB/s) — GPU L1 (`255 MHz`)
   - `2` = `6,074,218 KB/s` (6.07 GB/s) — GPU L2 (`353 MHz`)
   - `3` = `6,671,875 KB/s` (6.67 GB/s) — GPU L3 (`500 MHz`, **3.12×** L1)
   - `4` = `12,449,218 KB/s` (12.45 GB/s) — GPU L4..L6 (`633–736 MHz`)
   - `5` = `14,398,437 KB/s` (14.40 GB/s) — GPU L7 (`835 MHz`)
   - `6` = `16,500,000 KB/s` (16.50 GB/s) — GPU L8..L11 (`900–1100 MHz`, **7.72×** L1)

2. **`drivers/soc/gpu/package/GpuPowerProbe.cpp:2346-2359`** enforces a **floor (`max`)**, never a cap (`min`) and never an idle-release:
   ```cpp
   bool gpuVote(unsigned level) {
       unsigned bw = 1;
       level = ShengGmuPerfVote ? ShengGmuPerfVote(level, &bw) : level;
       const unsigned idleMode = __atomic_load_n(&gGpuIdleMode, __ATOMIC_RELAXED);
       const unsigned idleDdr = __atomic_load_n(&gGpuIdleDdrLevel, __ATOMIC_RELAXED);
       if (idleMode >= 1u && idleDdr >= 1u && bw < idleDdr) bw = idleDdr;
       if (bw > kGpuMaxBwIndex) bw = kGpuMaxBwIndex;
       const uint32_t vote[3] = {1, level, bw};
       ...
       if (AdrenoHfiExchange(&gColdDevice.hfi, 30, vote, 3, 1000, hfiWait, out, 16, &count, &error) || error) return false;
       native_gpu_perf_vote[0] = level; native_gpu_perf_vote[1] = bw;
       return true;
   }
   ```
   When the GPU is idle at L1 (`255 MHz`), `ShengGmuPerfVote(1, &bw)` (`drivers/soc/gpu/package/ShengGmuVotes.c:38-46`) selects `bw = 1`. Setting `idle_ddr_level` to `3` or `6` **raises** the HFI `GX_BW_PERF_VOTE` bandwidth index from `1` to `3` (`6.67 GB/s`) or `6` (`16.50 GB/s`) even while idle.

   Note: `drivers/soc/gpu/macos/MuyuGpu.cpp:367` accurately describes the sysctl as *"Minimum GPU HFI BW/DDR index when muyu_gpu_idle_mode >= 1 (0=off, 1..6: 2136718..16500000 KB/s)"* — the knob was modeled on Erhai PR #81's `idle_ddr_level = 8` (`docs/POWER-Q4-DDR-GPU-LLCC.md:11,22`), which is a **minimum floor to prevent DPU underruns**, not a power-saving level.

#### B. BCM/RPMh Vote Encoding Multiplies the Cost of Every Raised Index

3. **`drivers/soc/gpu/kits/AdrenoFirmware/AdrenoHfiVotes.c:69-83`** + **`drivers/soc/gpu/generated/ShengGmuVotesSource.h:32-36`**:
   ```c
   if (b->fixed) {
       if (b->perfmode_kbps && kbps[i] >= b->perfmode_kbps) data |= b->perfmode;
   } else {
       uint64_t peak = (uint64_t)kbps[i] * b->width / b->buswidth;
       peak = peak * 1000 / b->unit;
       uint32_t vote = peak > 0x3fff ? 0x3fff : peak ? (uint32_t)peak : 1;
       data |= vote << 14 | vote;
   }
   ```
   - For **`SH0`** (`buswidth = 16`, `fixed = 0`) and **`MC0`** (`buswidth = 4`, `fixed = 0`), **both** the `x` (avg, bits 13:0) and `y` (peak, bits 27:14) BCM command fields are filled with the **peak** vote value (`vote << 14 | vote`), with valid bit `0x20000000` (and commit bit `0x40000000` on VCD boundary). There is no lower idle average vote.
   - For **`ACV`** (`fixed = 1`, `perfmode = 8`, `perfmode_kbps = 16500000`), index **`6`** specifically asserts **`perfmode = 8`**, keeping the ACV perfmode rail elevated whenever `idle_ddr_level = 6`.

#### C. Sticky Vote & Missing Re-Vote on Sysctl Updates

4. **`drivers/soc/gpu/package/GpuPowerProbe.cpp:2329-2342`** (`muyu_gpu_set_idle_mode` / `muyu_gpu_set_idle_ddr_level`) only store into `gGpuIdleMode` / `gGpuIdleDdrLevel`. They do **not**:
   - call `gpuVote()`,
   - wake `gDcvsLock` / `gDcvsWake` (contrast `muyu_gpu_set_ceiling_slot()` at `:2452-2461`).
   As a result:
   - A raised floor only fires on the next `dec.voteChanged` (`:2660-2662`).
   - Once HFI msg 30 (`GX_BW_PERF_VOTE`) raises the BCM floor, resetting `idle_ddr_level` back to `0` **never releases** the active vote until the GPU subsequently transitions OPP levels.
   - Initial boot vote `gpuOn()` (`:2858-2866`) also ignores both globals.

#### D. Critical Forensic Note on the `winZ` Sweep (`gGpuIdleMode` Has No Other Reader)

A repository-wide grep confirms that `gGpuIdleMode` is **read at exactly one location**: `GpuPowerProbe.cpp:2349` (inside `gpuVote()`). Full GMU slumber (`idle_mode = 2` on Erhai) is **not yet implemented** on SM8635 (`docs/POWER-Q4-DDR-GPU-LLCC.md:26`).

Therefore:
- Under `gpu_idle_mode=1`, increasing `ddr` from `0 → 1 → 6` raises `gpuVote()`'s `MC0`/`SH0` peak votes (and `ACV perfmode=8` at `6`), directly explaining the measured **`5121 → 5206 (+85) → 5226 (+105) mW`** progression.
- For the standalone `ddr=1/3/6` sweep, `gGpuIdleDdrLevel` cannot affect `gpuVote()` unless `gGpuIdleMode` was already `>= 1` at the time of the test — note that **`boards/muyu/profiles/winZ2-power-combo.plist:157`** passes `muyu-gpu-idle=1 muyu-gpu-idle-ddr=0`. Even when `idle_mode >= 1`, `bw=1` (`2.14 GB/s`) equals GPU L1's own default `bw=1`, so the `+35 mW` delta at `ddr=1` (vs `+60`/`+98` at `3`/`6`) likely reflects a combination of sticky high-BW voting from prior transitions and run-to-run variance/drift rather than an L1-vs-L1 table difference.
- Similarly, the apparent `-223 mW` (Round 1) / `-107 mW` (Round 2) win for `gpu_idle_mode=1` alone cannot originate from GMU slumber in `HEAD`; Round 1 shows `wakes/s` simultaneously dropped `3464 → 3092` and `E rail-pc` rose `38.7% → 54.4%` (`docs/POWER-BASELINE.md:67-68`). Re-verify with explicit `sysctl machdep.muyu_gpu_idle_mode` and `native_gpu_perf_vote[1]` readback on CP2/winZ.

#### E. Root Architectural Gap: Two Uncoordinated Voters

5. `drivers/soc/thermal/MuyuThermal.cpp:984` (`muyu-bus-dcvs=1`) independently votes `MC0`, `SH1`, `SH0` via RPMh (`drivers/soc/thermal/MuyuThermalGuard.h:470-480`) based only on CPU activity heuristics, with zero awareness of GPU HFI `GX_BW_PERF_VOTE`, display scanout bandwidth, video, UFS, or USB.

---

## 2. MuyuBus Arbiter Design (`drivers/common/power/MuyuBusArbiter.h`)

A single, pure freestanding C11/C++17 header (`zero malloc`, `zero float`, `zero libc headers`, spinlock-protected fixed client table):

- **Clients** (`enum muyu_bus_client`): `DISPLAY`, `GPU`, `CPU`, `VIDEO`, `UFS`, `USB` (`MUYU_BUS_CLIENT_COUNT = 6`).
- **Vote struct**: `{ uint64_t avg_bw_kbps; uint64_t peak_bw_kbps; bool llcc_needed; bool active; }`.
- **Aggregation** (ICC/BCM semantics):
  - `total_avg_kbps = sat_sum(active.avg_bw_kbps)`
  - `max_peak_kbps = max(active.peak_bw_kbps)`
  - `total_kbps = max(total_avg_kbps, max_peak_kbps)`
  - Same rule restricted to active clients with `llcc_needed == true` for `llcc_kbps`.
  - Releasing a client (or submitting `active = false`) immediately drops the aggregated floor — no sticky votes.
- **Exact overflow-safe display scanout formula**:
  - `bw_kbps = ceil((w * h * bpp * hz) / (10 * ubwc_ratio_x100))`
  - Equivalent to `(w * h * bpp * hz) / (1000 * ubwc_ratio_x100 / 100)` without intermediate integer truncation on fractional ratios (e.g. `2.5×` = `250`).
  - Implemented with portable ISO C11 64×64→128 multiplication and 128÷64 long division (no `__uint128_t` / `__udivti3` kernel link dependency, saturates cleanly to `UINT64_MAX`).
  - Reference `3200×2136×4 Bpp` panel values:
    - `120 Hz` linear (`100`): `3,280,896 KB/s`
    - `120 Hz` UBWC `2.0×` (`200`): `1,640,448 KB/s`
    - `120 Hz` UBWC `2.5×` (`250`): `1,312,359 KB/s` (ceil of `1,312,358.4`)
    - `60 Hz` linear (`100`): `1,640,448 KB/s`
    - `60 Hz` UBWC `2.0×` (`200`): `820,224 KB/s`
    - `60 Hz` UBWC `2.5×` (`250`): `656,180 KB/s` (ceil of `656,179.2`)
- **SM8635 Live Frequency Tables** (Android devfreq, `16 B/clk` = 4×16-bit LPDDR5X):
  - DDR (`MHz`): `547, 768, 1555, 1708, 2092, 2736, 3187, 3686, 4224` (zero-client floor: **`547 MHz`**)
  - LLCC (`tenths of MHz`): `3000 (300), 4665 (466.5), 6000 (600), 8060 (806), 9330 (933), 10660 (1066)` (zero-client floor: **`300 MHz`**)
- **Powertop Telemetry Formatter** (`muyu_bus_format_telemetry`):
  - Emits `ddr_mhz=...,llcc_mhz=...,disp_kbps=...,gpu_kbps=...,total_kbps=...` (e.g. `ddr_mhz=768,llcc_mhz=466.5,disp_kbps=3280896,gpu_kbps=2136718,total_kbps=9280896`).

---

## 3. Verification

- Host unit tests: `tests/kernel/test_muyubus_arbiter.c` compiled with `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined` and C++17 compatibility check (`-std=c++17 -Wall -Wextra -Werror`).
- Repo gate: `python3 -B tools/pr-check --quick`.
- Next step (separate integration PR): wire `MuyuBusArbiter` into `MuyuThermal` (RPMh `MC0`/`SH0`/`SH1`), `GpuPowerProbe` (replacing raw `idle_ddr_level` clamp and triggering re-vote on sysctl change), and `PianoDpu` scanout updates, while exposing the formatted telemetry string via sysctl for `muyu-powertop`.
