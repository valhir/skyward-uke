<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #2: Android-vs-macOS Register Diff (`tools/regdiff/`)

- **Verdict**: **GO**
- **Reference mechanism**: Read-only MMIO / logical-state manifest diffing (no vendor/GPL code copied).

## Feasibility

High. This repo already maps and documents verified SM8635 (cliffs / muyu) hardware windows for LLCC v50 (`MuyuGpuLlcc.h`), DPU 10.x (`DpuHw.h`, `DpuCursor.h`), Adreno 735 GBIF/ACD (`MuyuGpuLlcc.h`, `ShengGmuVotesSource.h`), RPMh/BCM bus tiers (`MuyuThermalGuard.h`), EPSS 3-domain cpufreq-hw (`MuyuThermal.cpp`), and `apps_smmu` (`DpuHw.h`, `ArmSmmu4K`).

## Evidence

- `drivers/soc/display/PianoDpu/DpuCursor.h` explicitly marks DPU 10.x QoS LUT values (`danger_lut` `0x60`, `safe_lut` `0x64`, `creq0` `0x74`, `creq1` `0x78`, `cdp_cntl` `0x134`) as `kQosLutVerified = false`.
- `MuyuGpuLlcc.h` encodes LLCC v50 slice configs (`scid1`/`9`/`11`/`12`) and GBIF SCACHE routing (`CNTL0`/`CNTL1`) derived from stock inspection.
- Comparing live Android stock readback directly against macOS W7 `devproxy` readback eliminates manual guesswork and catches silent drift across OS/firmware updates.

## Expected Gain

- Directly unblocks verification of DPU 10.x QoS/CDP/prefetch registers, reducing underrun/bandwidth risk at `3200x2136@120Hz`.
- Quickly exposes missing LLCC write-SCID enables, suboptimal GBIF routing, EPSS SRB/DCVS mismatches, and SMMU attribute divergence.

## Effort & Risk

- **Effort**: Low-to-medium (tooling built on this branch; one rooted Android capture + W7 `devproxy` wiring remains).
- **Risk**: Low when strictly read-only. Unverified MMIO entries are skipped by default (`ALLOW_UNVERIFIED=0`), forbidden `0x17d90000` EPSS global page is excluded from the manifest, raw TCS registers are never touched (`icc_bcm` uses logical debugfs/status entries), and emitted MuyuCore overrides default to `safe_to_override: false` for manual review.

## First Version Implemented on This Branch

- `tools/regdiff/manifest.json`: read-only SM8635 manifest covering `llcc`, `dpu_qos`, `gpu_gmu_acd`, `icc_bcm`, `epss_lut`, and `smmu_attrs`.
- `tools/regdiff/collect_android.sh`: POSIX root read-only collector (`devmem <addr> 32` only; never executed via `adb` by host tooling).
- `tools/regdiff/macos_adapter.py`: W7 `devproxy` reader adapter enforcing the manifest allowlist and exporting `android.tsv`.
- `tools/regdiff/diff.py`: masked diff engine, Markdown/JSON report generator, and candidate MuyuCore config override emitter.
- `tests/tools/test_regdiff.py`: host unit tests with synthetic dumps covering allowlist enforcement, unverified skipping, masked comparisons, override generation, and CLI round-trip.
