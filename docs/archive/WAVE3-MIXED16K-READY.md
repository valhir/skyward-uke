# Wave 3: Hybrid 16 KiB CPU + 4 KiB GPU Pages (`mixed16k`) Readiness

> **Status**: `host-only` audit + fixes verified with host unit tests, `check-page-assumptions.py`, `check-kext-compile.py` (MuyuGpu + PianoDpu, 49/49 objects), and `tools/pr-check --quick`. Default build profile **remains `4k`** until CP3 on-device A/B + soak proves **>= 10% WindowServer CPU drop**. No device boot or partition write performed; does not upgrade `porting.toml` verification levels.

## 1. Reference Baseline

| Reference | Key Settings / Facts | Mapping to This Tree |
|---|---|---|
| `UniXNU-sheng/configs/sheng_macos_defconfig` | `CONFIG_XNU_ARM64_16K_PAGES=y`, `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n` | [tools/build-support/kernel.py](../../tools/build-support/kernel.py#L292-L297) passes `-DXNU_ARM64_16K_PAGES=1 -DXNU_NATIVE_CS_HASH_CACHE=0` when `--page-profile mixed16k` (default `4k` unchanged). |
| `sheng` compression budget | `vm_compression_limit=163840` @ 16 KiB (2.5 GiB) | [tools/build](../../tools/build#L739-L808) sets `VM_COMPRESSION_LIMIT_4K = 655360` and `VM_COMPRESSION_LIMIT_16K = 163840`; enforced by [tools/checks/check-page-assumptions.py](../../tools/checks/check-page-assumptions.py#L109-L171). |
| `Adreno740` commit `29ae992` | 16K/4K hybrid `NativeAdrenoTablePages` (full CPU backing page ownership, `overlaps()` span, `backing_bytes_` budget, quarantine on refusal `complete()` failure) | Ported to [NativeAdrenoSmmuMemory.h](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuMemory.h) and [NativeAdrenoSmmuMemory.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuMemory.cpp) (keeping `mappingOf()` and default `backing_byte_budget = SIZE_MAX`). |
| `LLM-Docs/native-metal/HYBRID_PAGE_TABLE_AND_DPU.md` | 16 KiB CPU `pmap` / native 16K CS + 4 KiB GPU/UFS SMMU (`ArmSmmu4K`), atomic subpage consistency, no relaxing hardware row-pitch | Confirmed across `ArmSmmu4K`, `PianoDpu`, `NativeUfs`, and `Adreno740`. |
| Prior audits | [HYBRID-16K-STAGE-M1.md](HYBRID-16K-STAGE-M1.md), [MIXED-PAGES-AUDIT.md](MIXED-PAGES-AUDIT.md) | All M1 specs now verified; note `NativeUfs.cpp` `cs_native4k_*` symbols are already `weak_import` (superseding M1 §3 link-blocker note). |

## 2. Five-Subsystem 4K Assumption Audit

| Subsystem | Files Audited | Status | Findings / Actions |
|---|---|---|---|
| `drivers/soc/ufs/` (`NativeUfs`) | `NativeUfs.cpp`, `SmmuTakeover.h` | **Ready (verified)** | `kUfsIommuGranule = 4096u` and `kUfsSmmuTcrFlags` (`TG0=0`, 4 KiB) are `static_assert`-locked to device granule. Line 1741 uses `PAGE_SIZE` / `round_page()` for `verifiedStorageBytes` (CPU VM). Lines 2427-2429 declare `cs_native4k_{full_blocks,page_checks,ready_blobs}` as `__attribute__((weak_import))` with null checks in `perfCsLoad()`, so `-DXNU_NATIVE_CS_HASH_CACHE=0` links cleanly. |
| `drivers/soc/display/PianoDpu/` | `DpuFlip.h`, `DpuFlip.cpp`, `DpuSmmu.h`, `tests/muyu_dpu_host.cpp` | **Fixed & Ready** | `DpuFlip.cpp` `aperturePage()` and `surfaceAttributes()` already handle 16 KiB CPU pages with 4 KiB SMMU subpages (`+0/+4K/+8K/+12K` → same `ppnum_t(pa / ps)`). `tableMemory` and `guardMemory` already allocate with 16 KiB alignment (`kGuardPages = 4`). `DpuSmmu.h` uses release stores, coalesced dirty-line cleans, `mapL3RangeBbm`, and conservative default `TLBIALL`. **Wave 3 fix**: extracted `kDpuSmmuPageBytes`, `validCpuPageSize`, `aperturePageForSize`, and new `aperturePageCachedForSize` into `DpuFlip.h` so `surfaceCleanPhysical()` deduplicates `pmap_valid_page()` per `ppnum_t` (4× fewer lookups on 16K) while still checking `arm_aperture_contains_pa()` per 4K subpage; `muyu_dpu_host.cpp` now tests the real production helpers instead of a duplicate lambda. |
| `boot/darwin/` | `MuyuMemoryFdt.{h,c}`, `MuyuMemoryHandoff.c`, `DarwinLoader.c`, `WindowSize.h`, `Entry.S` | **Ready (verified)** | `DARWINBOOT_BLOCK_SIZE = 0x2000000ULL` (32 MiB = 16 KiB L2 block, `STATIC_ASSERT` with `SIZE_32MB` in `DarwinLoader.c:430`). `args_pa`, `AddonAddress`, `PolicyAddress`, and `top` are 16 KiB-aligned. `MuyuMemoryFdt` keeps `MM_PAGE_SIZE = 4096ULL` (golden contract matching `tools/muyu_memory_dynamic.py`); `MM_MAIN_ALIGN` is 2 MiB and `MM_MUYU_12G_TOP_RESERVE_START` is 1 MiB-aligned (both 16 KiB multiples). XNU's `feat-macos-DRAM-outside-the-kernel-s-window-becomes-VM-memor.patch` rounds `outside` runs inward using `PAGE_MASK`, so 4 KiB-granule FDT entries are safe on 16 KiB XNU. |
| `kernel/patches/` | `local/arm64-bcm2837-16k-option.patch`, `vm-scale-*`, `vm-align-*`, `vm-restore-*`, `feat-macos-DRAM-outside-*`, `series` | **Ready (verified)** | `arm64-bcm2837-16k-option.patch` is in `series:160`: forwards `-DXNU_ARM64_16K_PAGES=1` in `SFLAGS_GEN`, defines `__ARM_16K_PG__`, `HAS_ARM_INDEPENDENT_TNSZ`, `__ARM64_PMAP_KERN_SUBPAGE_L1__`, guards `ARM_PARAMETERIZED_PMAP`, skips the three 4K-only `droidvm/0010` L0 shim sites in `start.s`, defines `bcm2837_16k_kernel_pt_attr` with `_Static_assert(T0SZ_BOOT == 17 && T1SZ_BOOT == 25)`, and guards `piano_uva_max_offset` and `hw_tte` shim paths with `!__ARM_16K_PG__`. Both `vm-scale-*` patches guard scaling with `PAGE_SHIFT == 12`; `vm-align-*` guards with `!__ARM_16K_PG__`; `vm-restore-*` uses `PAGE_SIZE` and `VM_MAP_PAGE_SIZE(kernel_map)`. |
| `drivers/soc/gpu/` (`ArmSmmu4K` / `NativeAdreno*`) | `NativeAdrenoSmmuMemory.{h,cpp}`, `NativeAdrenoMemory.cpp`, `NativeAdrenoCpu.cpp`, `GpuPowerProbe.cpp`, `MuyuGpu.cpp`, `ArmSmmu4K/*` | **Fixed & Ready** | `NativeAdrenoCpu.cpp` already supports `page_size == 4096` (`TG0=0, TG1=2`) and `16384` (`TG0=2, TG1=1`), deduplicating cache-attribute updates per `cpuPage(pa)`. `GpuPowerProbe.cpp` `ioUnmap()` already rounds to `page_size`. `ArmSmmu4K` stays fixed 4 KiB device granule with optional `ArmSmmu4KLiveFlagContiguous` / `ArmSmmu4KLiveFlagGroup16K`. **Wave 3 fixes** (3 concrete 16K bugs fixed — see §3). |

## 3. Concrete 4K-Only Bugs Fixed in Wave 3

All fixes generalize cleanly for **both `4k` and `mixed16k`** (zero behavioral regression on `4k`):

1. **`NativeAdrenoTablePages` 16K backing ownership & overlap bug** ([NativeAdrenoSmmuMemory.h](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuMemory.h), [NativeAdrenoSmmuMemory.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuMemory.cpp)):
   - **Bug A**: `overlaps()` hardcoded `4095` in `lowerBound(physical > 4095 ? physical - 4095 : 0)`. On a 16 KiB CPU kernel, queries for `+4K/+8K/+12K` subpages of a table's CPU backing page missed the entry and falsely returned `false` (allowing GPU mappings to alias the SMMU table's own 16 KiB CPU page).
   - **Bug B**: `begin()` / `allocatePage()` requested `4096` bytes instead of `NativeAdrenoCpuPageBytes()`, used `findPage(self, at)` instead of `self->overlaps(at, bytes)`, did not validate `page->getLength() == bytes` / `(at & (bytes - 1))` / `((uintptr_t)virt & (bytes - 1))`, did not track or budget `backing_bytes_`, and did not quarantine `refused_descriptor_` if `complete()` failed on a rejected descriptor.
   - **Fix**: Aligned with `Adreno740` commit `29ae992` — allocates full CPU page (`4096` or `16384`), checks full alignment/length/overlap, tracks `backing_page_bytes_`/`backing_bytes_`/`backing_budget_`, quarantines `refused_descriptor_` on cleanup failure, and keeps `publishTable()` strictly at 4 KiB (`bytes == 4096`). Updated stub signature in [muyu_submit_manifest_host.cpp](../../drivers/soc/gpu/macos/tests/muyu_submit_manifest_host.cpp#L389).
2. **`NativeAdrenoMemory::prepareSystem()` partial zero-fill clean on 16K** ([NativeAdrenoMemory.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.cpp)):
   - **Bug**: `prepareSystem()` allocates `whole = NativeAdrenoRoundCpuPage(bytes)` (16 KiB for a 4 KiB BO under `mixed16k`), verifies `descriptor->getLength() == whole`, yet only cleaned/invalidated `[0, bytes)`, leaving `[bytes, whole)` with potentially dirty zero-fill lines in CPU cache.
   - **Fix**: Added overflow check on `whole` and looped cache maintenance over `[0, whole)`.
3. **`noteOwned()` partial subpage tracking on 16K** ([NativeAdrenoMemory.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.cpp)):
   - **Bug**: `allocate()` and `allocateSystem()` exclusively own full CPU pages (`NativeAdrenoRoundCpuPage(bytes)`), but `noteOwned()` only set/cleared bits for `[physical, physical + bytes)`. On 16 KiB, trailing `+4K/+8K/+12K` subpages were omitted from `ownedBits`/`ownedOutsideBits`, so `ownsAnyPage()` could falsely miss an alias.
   - **Fix**: Round each owned span outward to `NativeAdrenoCpuPageBytes()` in `noteOwned()`.
4. **`DpuFlip.cpp::surfaceCleanPhysical()` redundant `pmap_valid_page()` calls on 16K** ([DpuFlip.h](../../drivers/soc/display/PianoDpu/DpuFlip.h), [DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp)):
   - Extracted `flip::kDpuSmmuPageBytes`, `flip::validCpuPageSize`, `flip::aperturePageForSize`, and `flip::aperturePageCachedForSize` so `surfaceCleanPhysical()` checks `pmap_valid_page()` once per 16 KiB `ppnum_t` while continuing to check `arm_aperture_contains_pa()` on every 4 KiB subpage.

### Host Unit Tests Added / Updated

- **New**: [muyu_smmu_table_pages_host.cpp](../../drivers/soc/gpu/macos/tests/muyu_smmu_table_pages_host.cpp) (wired into [run-host-tests.sh](../../drivers/soc/gpu/macos/tests/run-host-tests.sh), linked against real `ArmSmmu4KLive.c`, `ArmSmmu4KProgram.c`, `ArmSmmu4KContext.c`): tests 16K & 4K `begin()`, budget enforcement, full backing page zeroing, `+0/+4K/+8K/+12K` overlap detection vs `+16K` non-overlap, strict 4K `publish_table_page()`, duplicate/wrong-length refusal, quarantine on `complete()` failure, and end-to-end `NativeAdrenoPrepareSmmuMemory()`.
- **Updated**: [muyu_memory_reassert_host.cpp](../../drivers/soc/gpu/macos/tests/muyu_memory_reassert_host.cpp) (Case 8): verifies `prepareSystem(4096, true, ...)` on 16K cleans all 16384 bytes and `allocateSystem(4096, ...)` marks/clears all four 4K subpages in `ownsAnyPage()`.
- **Updated**: [muyu_dpu_host.cpp](../../drivers/soc/display/PianoDpu/tests/muyu_dpu_host.cpp) (`testPageGranularity4kAnd16k`): exercises real `flip::` production helpers including `aperturePageCachedForSize()` deduplication (4 `contains` calls, 1 `valid` call per 16K page) and intra-16K 4K aperture-hole rejection.

## 4. `tools/build --page-profile mixed16k` Checklist

Default build profile stays `4k`. To produce an isolated `mixed16k` artifact (suffixed `-16k` in kernel/fakeroot/kext outputs):

- [ ] Confirm clean `4k` baseline artifact and SHA recorded for A/B comparison.
- [ ] Run `python3 tools/checks/check-page-assumptions.py` (verifies `655360 @ 4K = 163840 @ 16K = 2.5 GiB` and rejects `PAGE_SIZE` in device-IOMMU code).
- [ ] Build `mixed16k` kernel, kexts, and RAM boot image with `tools/build --page-profile mixed16k ...` (first build refreshes `fakeroot-16k` headers with `-DXNU_ARM64_16K_PAGES=1` and builds with `-DXNU_NATIVE_CS_HASH_CACHE=0`).
- [ ] Verify generated boot-args contain `vm_compression_limit=163840` (NOT `655360`) and `data-persist=0` / `piano-nvram-log=0` for RAM-only bring-up.
- [ ] Verify `NativeMetal V2` plugin signing compatibility under 16 KiB AMFI/`dyld` (`tools/build-native-metal-v2.py` currently signs with `--pagesize 4096`; if rejected on 16K, add a `--pagesize 16384` build/resign path).
- [ ] On first RAM boot, confirm:
  - `MuyuTGran16=1`, `page_size == 16384`, `vm_map_page_size(kernel_map) == 16384`;
  - `NativeAdrenoQueryCpu4K()` succeeds (`TG0=2, TG1=1`);
  - `NativeUfs`, `PianoDpu` SMMU flips, `MuyuGpu`, `PianoVideo`, `PianoWifi` probe with zero SMMU context faults;
  - No `cs_native4k_*` pre-hash overhead and `dyld` shared cache / Mach-O launch normally.

## 5. CP3 Acceptance Criteria (Before Changing Default from `4k` → `mixed16k`)

Do **not** switch the default `--page-profile` from `4k` to `mixed16k` until **all** of the following pass on the same 12 GB `muyu` device with matched workloads and boot-args (except `page_profile` and `vm_compression_limit`):

1. **Performance gate**: A/B steady-state measurement shows **>= 10% lower WindowServer CPU usage** on `mixed16k` vs `4k` baseline (same refresh rate, display scale, and workload), with no regression in 120 Hz frame pacing / missed-flip rate.
2. **Stability / soak gate**: Extended RAM soak passes with zero kernel panics, zero SMMU context faults (DPU/GPU/UFS/Video/Wi-Fi), zero `NativeAdreno` line-audit dirty/corruption flags, and zero OOM/compressor-limit regressions (`vm_compression_limit=163840` = 2.5 GiB).
3. **Functional parity**: Display direct scanout + HW cursor + UBWC4 flips, Metal rendering (including `newBufferWithBytesNoCopy:` and `IOSurface` imports), UFS verified root reads, video decode, Wi-Fi, input, and rollback (`--page-profile 4k`) all verified.
4. **Memory footprint check**: Record 16 KiB backing overhead for `NativeAdrenoTablePages` (`backingBytes() == pageCount() * 16384`) and small BOs, confirming total wired RAM remains comfortably bounded within 12 GB.
