<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wave 3 UFS Evaluation: Auto-Hibern8, Hardware-Coherent DMA, and ASID Verification

Date: 2026-12-21  
Branch: `wt/w3-ufs`  
Upstream reference: `erhai-full` commits `af3d273` (Auto-Hibern8 + `UHES`/`UHXS`), `21140f7` (hardware-coherent DMA), and `a1ee076` (per-bank SMMU ASID).

## Summary & Gate Matrix

All Wave 3 runtime behavior changes are **strictly default-OFF** behind `MuyuConfig::get()` gates under `/arm-io/ufs` (boot-arg or DeviceProperties), preserving the existing CP3 baseline (quarantine-only, `AHIT=0`, `CBAR=0x10000`, software cache maintenance) until A/B validated on hardware.

| Feature | Gate | Default | Prerequisite | Upstream ref | Status |
| --- | --- | --- | --- | --- | --- |
| Host reset/restore recovery (`UfsReset.h`) | `native-ufs-recover=1` | `0` (quarantine-only) | — | erhai `UfsReset.h` / `RootRecover.h` | Implemented, host-tested |
| 150 ms Auto-Hibern8 (`AHIT=0xc96`) + `IS.UHES`/`IS.UHXS` recovery | `native-ufs-ah8=1` | `0` (OFF) | **`native-ufs-recover=1`** | erhai `af3d273` | Implemented, host-tested; **hardware caveat below** |
| Hardware-coherent DMA (`CBAR=0x1f300`, `dmb oshst`/`oshld`) | `native-ufs-coherent-dma=1` | `0` (OFF) | Live DT check (passed) | erhai `21140f7` | Implemented, host-tested |
| Per-bank SMMU ASID + collision check (`SmmuAsid.h`) | Always on (merged in U2) | ON | — | erhai `a1ee076` | Verified + dedicated host test added |

> **Legacy override note:** Explicit `native-ufs-ahit=MS` remains supported for manual timer experiments when `native-ufs-ah8=0` (without `UHES`/`UHXS` error monitoring). When `native-ufs-ah8=1` is passed **without** `native-ufs-recover=1`, `NativeUfs` refuses to enable Auto-Hibern8 and leaves `AHIT=0`.

---

## 1. SM8635 (`muyu`) Live Device Tree Verification

Source: target unit live FDT dump (`os4040/live-fdt.dts`, compared against our minimal anchor in [`boards/muyu/sm8635.dtsi`](../../boards/muyu/sm8635.dtsi)):

1. **`ufshc_mem: ufshc@1d84000` (lines 14516–14562)**
   - `compatible = "qcom,ufshc";`
   - `iommus = <0x129 0x60 0x00>;` → `apps_smmu` stream `0x60`
   - **`dma-coherent;` (line 14542)** — CONFIRMED hardware-coherent on SM8635.
   - **`qcom,broken-ahit-wa;` (line 14548)** — **CRITICAL WARNING**: stock SM8635 Linux DT carries a broken Auto-Hibern8 timer workaround flag! Because of this, `native-ufs-ah8=1` MUST remain strictly default-OFF and must only be tested with `native-ufs-recover=1` enabled during CP3 A/B soak testing.
   - `qcom,bypass-pbl-rst-wa;` (line 14543)
2. **`apps_smmu: apps-smmu@15000000` (lines 15221–15236)**
   - `compatible = "qcom,qsmmu-v500";`
   - **`dma-coherent;` (line 15232)** — CONFIRMED coherent page-table walks on SM8635.
3. **`boards/muyu/sm8635.dtsi` (lines 123–129)**
   - Currently holds a minimal disabled anchor node without `dma-coherent;` or `qcom,broken-ahit-wa;`. Update the DT node only after CP3 hardware A/B sign-off.

### Live DT Verification Steps (on target device)

To re-verify before promoting `native-ufs-coherent-dma` or `native-ufs-ah8` to default-ON:

```sh
# On stock Android/Linux shell (read-only):
ls /sys/firmware/devicetree/base/soc/ufshc@1d84000/dma-coherent
ls /sys/firmware/devicetree/base/soc/apps-smmu@15000000/dma-coherent
ls /sys/firmware/devicetree/base/soc/ufshc@1d84000/qcom,broken-ahit-wa
# Also inspect runtime AHIT / CBAR under macOS boot log:
# NativeUfs: stage-1 active SID=60 slot=... bank=... asid=... cbar=1f300 sctlr=67 coherent-dma=1
# NativeUfs: UTRL upgrade phys=... cache=0 uncached=0 coherent-dma=1
```

---

## 2. Feature Details

### 2.1 Reset/Restore Recovery Engine (`native-ufs-recover=1`)
- Ported [`drivers/soc/ufs/UfsReset.h`](../../drivers/soc/ufs/UfsReset.h) (`ufs_reset::take`, `hostReset`, `resetAndRestore`, `linkRestore`).
- Captures vendor registers (`0xc0..0xfc`, `0x284c`) and UniPro local/peer attributes at bring-up while the link is in the boot firmware's active mode.
- Uses the reserved recovery slot (`gSlotPool.allocPanic()`, outside normal `poolMask`) so recovery can run even when all 31 data slots are held.
- `UfsAsyncEngine` gains `recoveryEnabled` (default `false`):
  - When `false`: exact prior quarantine-only behavior (`poisoned = true`, fail all in-flight with `live = true`, mask IE, never requeue).
  - When `true`: fatal IRQ / timeout holds active commands (`held = true`, `takenBack = true`), masks IE while preserving `IS` bits, schedules `hostRecoverCall`, runs up to 5 `resetAndRestore` attempts, calls `prepareRequeue()` for taken-back slots (capped at `kUfsRequeueMax = 5`), and re-rings doorbells with fresh deadlines. If recovery fails, sets `down = true` and marks taken-back commands `live = !stopped`.
- Host tests: [`drivers/soc/ufs/tests/reset.cpp`](../../drivers/soc/ufs/tests/reset.cpp), [`drivers/soc/ufs/tests/auto_hibern8.cpp`](../../drivers/soc/ufs/tests/auto_hibern8.cpp).

### 2.2 Auto-Hibern8 + `UHES`/`UHXS` Recovery (`native-ufs-ah8=1`)
- Matches erhai `af3d273` / Linux `ufshcd.c`: 150 ms runtime Auto-Hibern8 timer (`kAhitDefaultMs = 150`, `AHIT = 0xc96U`).
- Enables `kUfsIrqHibern8` (`0x60U`: `IS.UHXS` bit 5 | `IS.UHES` bit 6) in `IE` (`0x24`) whenever Auto-Hibern8 is active and no manual `DME_HIBERNATE_ENTER` (`0x17`) / `DME_HIBERNATE_EXIT` (`0x18`) command is running.
- Unexpected `IS.UHES`/`IS.UHXS` is treated as fatal in:
  - `UfsAsyncEngine::handleInterrupt()`
  - `pollUfsTransfer()` (via `hostFatalStatusMask()`)
  - `hostPrepareTransfer()` / `hostClearUcd()` slot pre-checks
  - `hostSuspend()` precondition
- `ManualHibern8Guard` in `RootQueue.h` suppresses `UHES`/`UHXS` error handling during manual Hibern8 transitions and clears any latched completion bit on error before unmasking.
- **Safety note:** Given `qcom,broken-ahit-wa;` in live SM8635 DT, watch specifically for spurious `IS.UHES`/`IS.UHXS` interrupts, stalled doorbell wakes from Hibern8, or `resetAndRestore` loops during CP3 A/B testing.

### 2.3 Hardware-Coherent DMA (`native-ufs-coherent-dma=1`)
- Matches erhai `21140f7` / ARM SMMUv2 `arm_smmu_write_context_bank`:
  - `prepareUfsCoherentCbar()` in [`drivers/soc/ufs/SmmuTakeover.h`](../../drivers/soc/ufs/SmmuTakeover.h) upgrades `CBAR` from `0x10000` (stage-2 bypass `MemAttr=0` Device-nGnRnE) to `0x1f300` (stage-1 + stage-2 bypass `MemAttr=0xf` Normal WB, `BPSHCFG=3` NSH) while `SCTLR.M == 0`, with readback verification.
  - Allocates `gListDma` as plain Normal WB cacheable memory (avoiding `kIOMapWriteCombineCache` dual-mapping mismatched attributes).
  - Replaces per-I/O software cache maintenance (`dc cvac`/`civac`/`ivac`, `dcache_incoherent_io_*`) with `ufsDmaWmb()` (`dmb oshst`) before ringing the doorbell and `ufsDmaRmb()` (`dmb oshld`) after observing completion.
  - Retains one-time `cacheClean(entry, 8192)` for the SMMU identity page table itself at bring-up.
- Host test: [`drivers/soc/ufs/tests/coherent_dma.cpp`](../../drivers/soc/ufs/tests/coherent_dma.cpp).

### 2.4 Per-Bank SMMU ASID Verification (`a1ee076`)
- Verified already merged in commit `06974cc` (U2):
  - [`drivers/common/smmu/SmmuAsid.h`](../../drivers/common/smmu/SmmuAsid.h) matches erhai `a1ee076` line for line (freestanding EDK2/kext/host header, `SCTLR.M=1 && CBAR.TYPE!=0` filter, `TTBR0_HI`/`TTBR1_HI` high 16-bit comparison, `mix` callback).
  - `drivers/soc/ufs/SmmuTakeover.h` packs `bank & 0xff` into `TTBR0_HI`/`TTBR1_HI`, checks `smmuAsidInUse()`, and retries up to 8 banks downward on collision.
  - `drivers/soc/ufs/NativeUfs.cpp` programs and reads back `TTBR0_LO`, `TTBR0_HI`, and `TTBR1_HI` alongside `SCTLR`/`TCR`.
  - `firmware/ufs-loader/Stream.cpp` programs `ufsSmmuTtbr0Hi()`/`ufsSmmuTtbr1Hi()`.
  - `tools/uefi-ufs-stage.py` and `tools/build` both stage and hash `SmmuAsid.h`.
- Added dedicated standalone host test [`drivers/common/smmu/tests/smmu_asid.cpp`](../../drivers/common/smmu/tests/smmu_asid.cpp) (per U2 review note).

---

## 3. CP3 A/B Sequential R/W & Soak Benchmark Plan

Execute on target hardware (Xiaomi Pad 7 Pro, `muyu`) with identical root image and thermal baseline. Measure at least 3 runs per matrix point after cold boot + 30 s settle.

| Case | Boot Args (delta over golden) | What it verifies |
| --- | --- | --- |
| **A (baseline)** | *(none)* | Quarantine-only, `AHIT=0`, `CBAR=0x10000`, SW cache maint |
| **B (coherent)** | `native-ufs-coherent-dma=1` | `CBAR=0x1f300`, Normal WB `gListDma`, `dmb oshst`/`oshld` throughput & data integrity |
| **C (recover)** | `native-ufs-recover=1` | Snapshot capture at bring-up + zero regressions under steady load |
| **D (coherent+recover)** | `native-ufs-coherent-dma=1 native-ufs-recover=1` | Combined safe performance + recovery candidate |
| **E (ah8+recover)** | `native-ufs-recover=1 native-ufs-ah8=1` | 150 ms Auto-Hibern8 power win vs `qcom,broken-ahit-wa` stability |

### Metrics to Collect
1. **Sequential read throughput (MiB/s)** & **CPU overhead**: `dd` / `fio` 1 MiB and 128 KiB blocks, QD=1 and QD=8 (also via `native-ufs-perf=1 native-ufs-iolog=120`).
2. **Sequential write throughput (MiB/s)** (on `macos_data` test region with `data-persist=2`): verify SHA-256 readback match across all cases (especially **B** and **D** to prove hardware coherency with zero stale cache lines!).
3. **Random 4 KiB read/write latency** (p50 / p99 µs): especially Case **E** idle→active wake latency after >200 ms idle gaps.
4. **Error/recovery counters**:
   - `native_ufs_recoveries`, `native_ufs_recover_failures`
   - Any `IS.UHES` / `IS.UHXS` (`0x60`) fatal log lines or `qcom,broken-ahit-wa` symptoms in Case **E**
   - SMMU global/context fault registers (`sGFSR=0`, `CB.FSR=0`)
5. **Idle power draw (mW)**: compare Case **A** vs **E** after 60 s idle.

### Promotion Criteria
- Promote `native-ufs-coherent-dma=1` to default-ON only if Cases **B**/**D** pass full SHA-256 write/readback soak (≥10 GiB), show `sGFSR=0`/`CB.FSR=0`, and demonstrate measurable throughput or CPU reduction (`kUfsPerfFlush` → 0).
- Promote `native-ufs-recover=1` after Case **C**/**D** soak passes with zero regressions.
- Promote `native-ufs-ah8=1` **only** if Case **E** shows zero spurious `UHES`/`UHXS` faults or stuck Hibern8 exits across ≥1000 idle→active cycles (otherwise keep strictly OFF honoring `qcom,broken-ahit-wa;`).
