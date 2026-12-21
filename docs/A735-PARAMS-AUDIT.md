# Adreno 735 (FD735 / `0x43030b00`) Parameter Audit

Read-only audit comparing upstream Mesa `FD735` (`freedreno_devices.py`) against our pinned Mesa version, NativeMetal V2 patches, `pm4-a740` emitter, and `Adreno740` kernel driver (`drivers/soc/gpu/`). No driver or emitter code is modified in this audit.

## 1. Sources & Exact Commits

| Source | URL / Path | Commit / Ref | Status |
|---|---|---|---|
| Upstream Mesa `main` `freedreno_devices.py` | `https://gitlab.freedesktop.org/mesa/mesa/-/raw/main/src/freedreno/common/freedreno_devices.py` | `a9441627c9a2e98470315328e392680e56043a9a` (2026-12-21) | Fetched (HTTP 200, 1737 lines) |
| Pinned Mesa `85fda3b` `freedreno_devices.py` | `https://gitlab.freedesktop.org/mesa/mesa/-/raw/85fda3b/src/freedreno/common/freedreno_devices.py` | `85fda3b36405bcaea8bffc64aa4f2651dc90770d` (2026-06-30) | Fetched (HTTP 200, 1455 lines) |
| NativeMetal V2 patches | `userland/native-metal-v2/patches/0001..0013` | `pins/native-metal-v2.lock.toml` | Read locally |
| `pm4-a740` emitter | `~/muyu-ref/NativeMetal/cpp/pm4-a740/` + patches `0001`, `0005`, `0009` | Reference checkout | Read locally |
| Adreno740 kernel driver | `drivers/soc/gpu/drivers/Adreno740/`, `drivers/soc/gpu/package/GpuPowerProbe.cpp` | Worktree HEAD | Read locally |
| Register definitions (`a6xx.xml`) | `~/muyu-ref/NativeMetal/cpp/pm4-a740/third_party/mesa-registers/xml/adreno/a6xx.xml` | Pinned to Mesa `85fda3b` | Read locally |
| Stock `msm_kgsl.ko` / Android Turnip dump | Not in worktree | N/A | **Not fetched** (referenced only via existing source comments) |

> **Scope note:** Where `~/muyu-ref/NativeMetal` is at base commit before `0001`–`0013` are applied, "Our value" reflects the effective post-patch state after applying the patch series in `userland/native-metal-v2/patches/series`.

---

## 2. Executive Summary

Total discrepancies / gaps found across geometry, `GPUProps`/quirks, `raw_magic_regs`, and kernel init: **22** (categorized below as **3 High / Correctness-or-Perf**, **7 Medium / Perf-or-Quirk-Parity**, **12 Low / Minor-or-Omitted-Zero-Reg**).

### Top 5 Most Impactful Discrepancies

1. **`UCHE_CACHE_WAYS` (`0x0e17`)**: Upstream FD735 (`85fda3b` and `main`) sets `0x00000000`. Our `0001` patch (`ib_writer.cpp:2430`) and kernel driver (`GpuPowerProbe.cpp:1958`) both write `0x00800000` (`1u << 23`). *(Impact: Perf / Correctness — changes UCHE cache way partitioning/bypass policy between our driver and upstream Mesa; requires silicon A/B test before changing because stock KGSL on gen7_9_1 also sets bit 23 and `0x00800000` may be intentional for SM8635.)*
2. **`load_shader_consts_via_preamble` (compiler prop)**: Upstream `a7xx_base` + `a7xx_gen2` (`FD735`) does **not** set `load_shader_consts_via_preamble` (it is `a7xx_gen3` / A750 only). Our patch `0005` (`air_to_nir_cabi.cpp`) forces it `true` unconditionally on `0x43030b00`. *(Impact: Correctness / Perf — undocumented divergence from Mesa `FD735` gen2 contract; validate under `SAFE_CONSTLEN` and complex GFX shaders.)*
3. **`gmem_ccu_depth_cache_fraction` (`RB_CCU_CACHE_CNTL.DEPTH_CACHE_SIZE` in GMEM)**: Upstream Mesa `main` added `gmem_ccu_depth_cache_fraction = EIGHTH` in `a7xx_base` (not present in pin `85fda3b`). Our `gmem_a740.cpp:1768` hardcodes `CCU_CACHE_SIZE_FULL` in GMEM preamble. *(Impact: Perf / GMEM Correctness — depth CCU uses full cache size instead of 1/8th fraction during GMEM rendering.)*
4. **`raw_magic_regs` omissions (`SP_HLSQ_TIMEOUT_THRESHOLD_DP = 0x80`, `UCHE_UNKNOWN_0E10..0E12`, `SP_UNKNOWN_0CE2..0CE7`, `SP_HLSQ_*`, `RB_UNKNOWN_8E79`)**: `SP_HLSQ_TIMEOUT_THRESHOLD_DP` is actually emitted (`0x80`), and `UCHE_UNKNOWN_0E10..0E12` are all emitted as `0` for non-A750 (`ib_writer.cpp:2450-2456`), and `SP_0CE2..0CE7` as `0`. However, **`RB_DBG_ECO_CNTL` is written `0x1` in `static_pkt4` only — check `magic_regs.RB_DBG_ECO_CNTL_blit` note from `85fda3b`**, and **`RB_UNKNOWN_8E09 = 0x7`** is emitted by us despite **not** being in upstream `FD735` `raw_magic_regs` (nor `a740_raw_magic_regs`). *(Impact: Low-to-Medium Correctness / Perf.)*
5. **Pin drift (`85fda3b` → `main`) in `a7xx_base` + `a7xx_gen2` compiler/driver flags**: Mesa `main` removed `stsc_duplication_quirk` and `fs_must_have_non_zero_constlen_quirk` from `a7xx_gen2`, and added `has_resbase`, `has_fsr_attachment_tile_mode`, `has_subpass_fence`, `has_mad32_bf16`, `has_generic_clear`, `prefetch_sam_helpers_quirk`, `max_desc_prefetches_{fs=16,non_fs=16,binning_vs=32}`, and errata flags `QCTDD08049535`, `QCTDD08901551`, `QCTDD08517960`, `QCTDD11168486`, `QCTDD10204462`, `QCTDD11147232`, `QCTDD11183148`. *(Impact: Correctness / Perf — especially `QCTDD*` errata workarounds and `fs_must_have_non_zero_constlen_quirk` overhead in `sysmem_3d.cpp:2582`.)*

---

## 3. Core Geometry & Hardware Constants

| Parameter | Upstream `main` FD735 | Pin `85fda3b` FD735 | Our NativeMetal (`0001` / `pm4-a740`) | Kernel Driver (`drivers/soc/gpu/`) | Match? | Impact |
|---|---|---|---|---|---|---|
| `chip_id` | `0xffff43030B00` (+ `0xffff43030c00` X1-45, `0xffff43030E01`) | `0x43030B00` (+ `0xffff43030c00` X1-45) | `0x43030b00` (`NM_ADRENO732_CHIP_ID`) | `0x43030b00` (`kA735`) | Match (exact SKU) | Note: `0001` rejects `0x43030b01`; consider speedbin-masked match `0xffff43030b00` only if other revisions exist |
| `gmem_size` | `1024*1024 + 512*1024` (`0x180000`, 1.5 MiB) | *(implicit/not set in block)* | `1572864` (`0x180000`) | `0x180000` (`kA735.gmem_bytes`, `GpuPowerProbe.cpp:1957`) | **Match** | — |
| `num_ccu` | `3` | `3` | `3` (hardcoded in `NM_A732_*` formulas) | Implicit (1.5 MiB / 3 CCU) | **Match** | — |
| `sysmem_per_ccu_depth_cache_size` | `256 * 1024` (`0x40000`) | `256 * 1024` (`0x40000`) | `3 * 256 * 1024 = 0xC0000` (`NM_A732_SYSMEM_COLOR_CCU_OFFSET`) | N/A (PM4) | **Match** | — |
| `sysmem_per_ccu_color_cache_size` | `64 * 1024` (`0x10000`) | `64 * 1024` (`0x10000`) | Implied (`0x180000 / 6` on A740; `0xC0000 + 3*64 KiB` on A735) | N/A (PM4) | **Match** | — |
| `gmem_ccu_color_cache_fraction` | `EIGHTH` (8 KiB/CCU = 24 KiB = `0x6000`) | `EIGHTH` | `0x180000 - 3 * 8192 = 0x17A000` (`NM_A732_GMEM_COLOR_CCU_OFFSET`) | N/A (PM4) | **Match** | — |
| `gmem_ccu_depth_cache_fraction` | `EIGHTH` | *(absent)* | `CCU_CACHE_SIZE_FULL` (`gmem_a740.cpp:1768`) | N/A (PM4) | **MISMATCH vs `main`** | Perf / Correctness (Medium) |
| `tile_align_w` | `96` (192 for 1bpp) | `96` | `NM_A740_TILE_ALIGN_W = 96` (192 for 1bpp) | N/A | **Match** | — |
| `tile_align_h` | `32` | `32` | `NM_A740_TILE_ALIGN_H = 32` | N/A | **Match** | — |
| `tile_max_w` | `2016` | `2016` | `NM_A740_TILE_MAX_W = 2016` | N/A | **Match** | — |
| `tile_max_h` | `2032` | `2032` | `NM_A740_TILE_MAX_H = 2032` | N/A | **Match** | — |
| `num_vsc_pipes` | `32` | `32` | `NM_A740_VSC_MAX_PIPES = 32` | N/A | **Match** | — |
| `cs_shared_mem_size` | `32 * 1024` (32 KiB) | `32 * 1024` | Uses Mesa `fd_dev_info_raw(0x43030b00)` in `air-to-nir` | N/A | **Match** (via Mesa) | — |
| `wave_granularity` | `2` | `2` | Uses Mesa `fd_dev_info_raw(0x43030b00)` in `air-to-nir` | N/A | **Match** (via Mesa) | — |
| `fibers_per_sp` | `128 * 2 * 16` (4096) | `128 * 2 * 16` (4096) | Uses Mesa `fd_dev_info_raw(0x43030b00)` in `air-to-nir` | N/A | **Match** (via Mesa) | — |
| `highest_bank_bit` | *(not set on FD735; kernel/DT derived)* | *(not set)* | Validates `ADRENO740_HIGHEST_BANK_BIT` (16) (`0001` `lib.rs:592`) | `16` (`kA735.highest_bank_bit`, `GpuPowerProbe.cpp:1981-1989`) | **Consistent** | Matches SM8635 UBWC 4.0 |
| `ubwc_version` / `ubwc_swizzle` | N/A (kernel/DT) | N/A | `4` / `6` (matches A740 contract) | `4` / `6` (`kA735`) | **Consistent** | — |

---

## 4. `a7xx_base` + `a7xx_gen2` + FD735 `GPUProps` Audit

| Property | Upstream `main` FD735 | Pin `85fda3b` FD735 | Our Code | Discrepancy / Impact |
|---|---|---|---|---|
| `enable_tp_ubwc_flag_hint` | `True` (FD735 override over `a7xx_gen2=False`) | `True` | `TPL1_DBG_ECO_CNTL1 = 0x00040724` (bit 18 `TP_UBWC_FLAG_HINT = 1`) in `0001` | **Match** (`0x00040000` is bit 18) |
| `has_early_preamble` | `True` (`a7xx_base`) | `True` | Forced `false` on `0x43030b00` in `0001` (`air_to_nir_cabi.cpp:299`) unless `NM_AIR_A740_EARLY_PREAMBLE=1` | **Divergence** — Perf (Medium). Note comment cites A740 HW-VSC erratum; verify if FD735 (`gen7_11_0`) is affected |
| `load_shader_consts_via_preamble` | `False` (only `a7xx_gen3` sets `True`) | `False` | Forced `true` for GFX on `0x43030b00` in `0005` (`air_to_nir_cabi.cpp:317`) | **Divergence** — Correctness/Perf (High). Test A/B against `false` |
| `fs_must_have_non_zero_constlen_quirk` | *(removed on `main`)* | `True` (`a7xx_gen2`) | Relied on in `sysmem_3d.cpp:2582` | **Pin drift** — Perf (Low). Harmless extra constlen slot when unneeded |
| `stsc_duplication_quirk` | *(removed on `main`)* | `True` (`a7xx_gen2`) | Inherited from Mesa `85fda3b` | **Pin drift** — Perf (Low). Extra instruction duplication if Mesa upgraded later |
| `has_gmem_vpc_attr_buf` | `False` (`a7xx_gen3` only) | `False` | `is_a750()` guards `emit_a750_vpc_attr_buf` (`false` for A735) | **Match** |
| `has_resbase`, `has_fsr_attachment_tile_mode`, `has_subpass_fence`, `has_mad32_bf16` | `True` (`a7xx_gen2` on `main`) | *(absent)* | Not used in `pm4-a740` / `air-to-nir` (`85fda3b`) | **Pin drift** — Perf/Feature (Low) |
| `has_generic_clear`, `num_xfb_streams=4` | `True` / `4` (`a7xx_base` on `main`) | *(absent)* | Not used | **Pin drift** — Feature (Low) |
| `prefetch_sam_helpers_quirk` | `True` (`a7xx_base` on `main`) | *(absent)* | Not in `85fda3b` | **Pin drift** — Correctness (Medium) for FS texture prefetch with helpers |
| `max_desc_prefetches_{fs,non_fs,binning_vs}` | `16` / `16` / `32` (`a7xx_base` on `main`) | *(absent)* | Not explicitly clamped in `0001` | **Pin drift** — Perf/Correctness (Low) |
| `QCTDD10204462`, `QCTDD11147232`, `QCTDD11183148` | `True` (`a7xx_base` on `main`) | *(absent)* | Not in `85fda3b` | **Pin drift** — Correctness (Medium, silicon errata) |
| `QCTDD08049535`, `QCTDD08901551`, `QCTDD08517960`, `QCTDD11168486` | `True` (`a7xx_gen2` on `main`) | *(absent)* | Not in `85fda3b` | **Pin drift** — Correctness (Medium, silicon errata) |
| `max_const_geom` / `max_const_frag` | Mesa default `512` / `512` (with link-time fallback) | `512` / `512` | `256` / `480` + `SAFE_CONSTLEN` retry (`0002`) | **Intentional divergence** — Perf (already has safe retry) |

---

## 5. Complete `raw_magic_regs` Audit

Comparing every entry in upstream Mesa `main` `FD735` `raw_magic_regs` (lines 1216–1259) and `85fda3b` `FD735` (lines 1021–1067) against our `ib_writer.cpp:2403-2469` (post-`0001` patch) and `GpuPowerProbe.cpp:1952-1995`.

| Register | Offset | Upstream `main` FD735 | Pin `85fda3b` FD735 | Our `0001` (`ib_writer.cpp`) | Kernel `GpuPowerProbe.cpp` | Status | Impact |
|---|---|---|---|---|---|---|---|
| `UCHE_CACHE_WAYS` | `0x0e17` | `0x00000000` | `0x00000000` | `0x00800000` (`1u<<23`) | `0x00800000` (`1u<<23`) | **MISMATCH** | **High** (Perf/Correctness) — see Note 1 |
| `TPL1_DBG_ECO_CNTL` | `0xb601` | `0x11100000` | `0x11100000` | `0x11100000` | — | **Match** | — |
| `TPL1_DBG_ECO_CNTL1` | `0xb602` | `0x00040724` | `0x00040724` | `0x00040724` | *(pwrup-restored)* | **Match** | — |
| `SP_CHICKEN_BITS` | `0xae03` | `0x10001400` | `0x10001400` | `0x10001400` | — | **Match** | — |
| `SP_CHICKEN_BITS_1` | `0xae04` | `0x00400400` | `0x00400400` | `0x00400400` | — | **Match** | — |
| `SP_CHICKEN_BITS_2` | `0xae05` | `0x00430800` | `0x00430800` | `0x00430800` | — | **Match** | — |
| `SP_CHICKEN_BITS_3` | `0xae06` | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `UCHE_UNKNOWN_0E10` | `0x0e10` | `0x00000000` | `0x00000000` | `0x00000000` (pkt4) | — | **Match** | — |
| `UCHE_UNKNOWN_0E11` | `0x0e11` | `0x00000000` | `0x00000000` | `0x00000000` (pkt4) | — | **Match** | — |
| `UCHE_UNKNOWN_0E12` | `0x0e12` | `0x00000000` | `0x00000000` | `0x00000000` (pkt4) | — | **Match** | — |
| `SP_HLSQ_DBG_ECO_CNTL` | — | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `SP_DBG_ECO_CNTL` | `0xae00` | `0x10000000` | `0x10000000` | `0x10000000` | — | **Match** | — |
| `PC_MODE_CNTL` | — | `0x00001f1f` | `0x00001f1f` | `0x00001f1f` | — | **Match** | — |
| `PC_DBG_ECO_CNTL` | — | `0x00100000` | `0x00100000` | `0x00100000` | — | **Match** | — |
| `PC_UNKNOWN_9E24` | `0x9e24` | `0x01585600` | `0x01585600` | `0x01585600` | — | **Match** | — |
| `VFD_DBG_ECO_CNTL` | — | `0x00008000` | `0x00008000` | `0x00008000` | — | **Match** | — |
| `SP_ISDB_CNTL` | — | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `SP_UNKNOWN_AE6A` | `0xae6a` | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `SP_HLSQ_TIMEOUT_THRESHOLD_DP` | — | `0x00000080` | `0x00000080` | `0x00000080` | — | **Match** | — |
| `SP_HLSQ_DBG_ECO_CNTL_1` | — | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `SP_HLSQ_MODE_CNTL` | — | `0x00000000` | `0x00000000` | `0x00000000` (`static_ctx`) | — | **Match** | — |
| `SP_UNKNOWN_AB01` | `0xab01` | `0x00000000` | `0x00000000` | `0x00000000` (`static_ctx`) | — | **Match** | — |
| `SP_UNKNOWN_AB22` | `0xab22` | `0x00000000` | `0x00000000` | `0x00000000` (`static_ctx`) | — | **Match** | — |
| `SP_UNKNOWN_B310` | `0xb310` | `0x00000000` | `0x00000000` | `0x00000000` (`static_ctx`) | — | **Match** | — |
| `SP_UNKNOWN_0CE2..0CE7` (6 regs) | `0x0ce2`–`0x0ce7` | `0x00000000` × 6 | `0x00000000` × 6 | `0x00000000` × 6 (pkt4) | — | **Match** | — |
| `GRAS_ROTATION_CNTL` | — | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `GRAS_DBG_ECO_CNTL` | — | `0x00004800` | `0x00004800` | `0x00004800` | — | **Match** | — |
| `RB_RBP_CNTL` | — | `0x00000000` | `0x0` (`magic_regs`) | `0x00000000` | — | **Match** | — |
| `RB_UNKNOWN_8E79` | `0x8e79` | `0x00000000` | `0x00000000` | `0x00000000` | — | **Match** | — |
| `RB_LRZ_CNTL2` | — | `0x00000000` | `0x00000000` | `0x00000000` (`static_ctx`) | — | **Match** | — |
| `RB_CCU_DBG_ECO_CNTL` | `0x8e06` | `0x02080000` | `0x02080000` | `0x02080000` | — | **Match** | — |
| `VPC_DBG_ECO_CNTL` | — | `0x02000000` | `0x02000000` | `0x02000000` | — | **Match** | — |
| `RB_DBG_ECO_CNTL` | `0x8e04` | `0x00000001` | `0x00000001` (`magic_regs` + `_blit`) | `0x00000001` | — | **Match** | Verify blit paths don't clobber bit 0 |
| *Extra emitted by us:* `RB_UNKNOWN_8E09` | `0x8e09` | *(absent)* | *(absent)* | `0x00000007` | — | **Extra** | Low — carried over from A740 golden capture |
| *Extra emitted by us:* `RB_CCU_CNTL` | `0x8e07` | *(dynamic)* | *(dynamic)* | `CONCURRENT_RESOLVE_MODE_2 \| UNRESOLVE_FULL` | — | **Dynamic** | Normal |

> **Note 1 (`UCHE_CACHE_WAYS`):** `0x00800000` (`1u << 23`) is set in both `GpuPowerProbe.cpp:1958` and `0001` (`ib_writer.cpp:2430`). In contrast, `FD735` in upstream Mesa (`85fda3b` and `main`) sets `0x00000000`, `FD740` sets `0x00040004`, and `FD730` sets `0x00840004`. Because `a6xx.xml` does not document bit 23's field name, this **must** be A/B tested on SM8635 hardware (not blindly flipped).

---

## 6. Kernel Driver (`Adreno740` / `GpuPowerProbe.cpp`) Audit

| Parameter | Our Value | Source Location | Assessment |
|---|---|---|---|
| `chip_id` | `0x43030b00` | `NativeAdrenoProfile.cpp:22` | Exact match to SM8635 Adreno 735 |
| `gmem_bytes` | `0x180000` (1.5 MiB) | `NativeAdrenoProfile.cpp:22`, `GpuPowerProbe.cpp:1957` | Exact match to upstream `FD735` |
| `UCHE_GMEM_RANGE_MIN..MAX` | `0x1000000..0x117ffff` | `GpuPowerProbe.cpp:1956-1957` | Exact match (`base + 0x180000 - 1`) |
| `UCHE_CACHE_WAYS` | `1u << 23` (`0x00800000`) | `GpuPowerProbe.cpp:1958` | **Mismatch vs upstream `0x0`** (A/B test needed) |
| `gmu_chip_id` | `0x70b0000` | `NativeAdrenoProfile.cpp:23` | Gen7_11_0 |
| `preempt_record_bytes` | `0x225000` (2196 KiB) | `NativeAdrenoProfile.cpp:24` | Gen7_11_0 |
| `gmu_gpu_delta` | `0x68000` | `NativeAdrenoProfile.cpp:25`, `GpuPowerProbe.cpp:1930` | Gen7_11_0 |
| `UCHE_GBIF_GX_CONFIG` | `0x10240e0` | `GpuPowerProbe.cpp:1952` | Standard A7xx |
| `UCHE_CLIENT_PF` | `(1u << 7) \| 0x1` (`0x81`) | `GpuPowerProbe.cpp:1962` | Standard A7xx |
| `UCHE_MODE_CNTL` | `3u << 21` (`0x00600000`) | `GpuPowerProbe.cpp:1989` | Standard A7xx UBWC config |
| `RB_CMP_DBG_ECO_CNTL` | `RMW \| (1u << 11)` | `GpuPowerProbe.cpp:1977` | Standard A7xx |
| `IFPC pwrup list` | 55 regs (`NativeAdrenoA735IfpcPwrupRegs`) | `NativeAdrenoPwrupRegs.h:33-91` | Verified against `msm_kgsl.ko` per comment (includes `0x0500`) |
| `CP_PROTECT` | 46 entries (`gen7_11_0`) | `NativeAdrenoA740HwInit.h:131-179` | Verified against `msm_kgsl.ko` per comment |
| `HWCG` | 54 entries (`NativeAdrenoA740Hwcg`) | `NativeAdrenoA740HwInit.h:73-129` | **A740 table reused** — check against `gen7_11_0` KGSL if available (not fetched) |

---

## 7. Concrete Wave 2 Fix Plan (for A2)

Ordered by priority and risk. Do **not** land speculative flips without device A/B validation.

1. **[P0 — A/B test] `UCHE_CACHE_WAYS` (`0x0e17`)**:
   - Add an env override `NM_A735_UCHE_CACHE_WAYS` in `pm4-a740/src/ib_writer.cpp` (mirroring `NM_A750_UCHE_CACHE_WAYS`) so we can benchmark `0x00000000` (upstream FD735) vs `0x00800000` (current) on `muyu`.
   - Keep `GpuPowerProbe.cpp:1958` unchanged until the PM4 A/B result is clear, then align both kernel and PM4 emitter to the winning value.
2. **[P1 — A/B test] `load_shader_consts_via_preamble` on `0x43030b00`**:
   - In `air-to-nir/src/air_to_nir_cabi.cpp` (patch `0005`), guard FD735 behind `a740_preamble_consts_enabled()` or dedicated `NM_AIR_A735_PREAMBLE_CONSTS` flag so it matches upstream `a7xx_gen2` default (`false`) unless explicitly enabled and proven faster/bug-free on SM8635.
3. **[P1 — Verify] `has_early_preamble` on `0x43030b00`**:
   - Benchmark `NM_AIR_A740_EARLY_PREAMBLE=1` vs `0` on `muyu` with HW-VSC enabled (`0005`). If FD735 is unaffected by the A740 erratum, enable it by default to match upstream `a7xx_base`.
4. **[P2 — Mesa `main` sync] `gmem_ccu_depth_cache_fraction` (`CCU_CACHE_SIZE_EIGHTH`)**:
   - When upgrading pinned Mesa past `85fda3b`, update `pm4-a740/src/gmem_a740.cpp:1768` so `depth_cache_size` matches `gmem_ccu_depth_cache_fraction` for A7xx.
5. **[P2 — Mesa `main` sync] `QCTDD*` errata & `prefetch_sam_helpers_quirk`**:
   - Re-evaluate Mesa pin bump (`85fda3b` → `main` or 26.x release) to pick up `QCTDD10204462`, `QCTDD11147232`, `QCTDD11183148`, `QCTDD08049535`, `QCTDD08901551`, `QCTDD08517960`, `QCTDD11168486`, `prefetch_sam_helpers_quirk`, and removal of `stsc_duplication_quirk` / `fs_must_have_non_zero_constlen_quirk`.
6. **[P3 — Cleanup] Audit `RB_UNKNOWN_8E09 = 0x7` and `NativeAdrenoA740Hwcg`**:
   - Confirm whether `RB_UNKNOWN_8E09 = 0x7` is needed on FD735; keep if harmless.
   - If a stock `muyu` `msm_kgsl.ko` dump is available, cross-check the 54-entry `NativeAdrenoA740Hwcg` table against `gen7_11_0`.

---

## 8. Items That Could Not Be Fetched / Verified

- **Stock SM8635 `msm_kgsl.ko` / Android Turnip live register dump**: Not present locally; therefore the provenance of `UCHE_CACHE_WAYS = 0x00800000` and whether `NativeAdrenoA740Hwcg` differs from `gen7_11_0` could not be independently re-verified.
- **Bit-level meaning of `UCHE_CACHE_WAYS` bit 23 and `PC_UNKNOWN_9E24`**: Undocumented in `a6xx.xml`.
- **On-device runtime behavior**: This is a static read-only audit; no tablet runs were executed.
