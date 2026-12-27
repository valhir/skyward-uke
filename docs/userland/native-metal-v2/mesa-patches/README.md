<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeMetal V2 Mesa `ir3` Patch Queue

Applied on top of pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d` (`[mesa]` in [`pins/native-metal-v2.lock.toml`](../../../../pins/native-metal-v2.lock.toml)) by [`tools/build`](../../../../tools/build).

`series` defines application order and must match `[mesa].patches` in `pins/native-metal-v2.lock.toml` (enforced by [`tools/checks/check-patch-series.py`](../../../../tools/checks/check-patch-series.py)).

| # | Patch | Target | Source / Kill switch |
| --- | --- | --- | --- |
| 0001 | `0001-ir3-dedup-preamble-slots.patch` | `src/freedreno/ir3/ir3_nir_opt_preamble.c` | `NM_IR3_DEDUP_PREAMBLE=0` |
| 0002 | `0002-ir3-fuse-subgroup-reduce-clusters.patch` | `src/freedreno/ir3/ir3_lower_subgroups.c` | `NM_IR3_FUSE_REDUCE_CLUSTERS=0` |
| 0003 | `0003-ir3-opt-hoist-simplify-imul.patch` | `src/freedreno/ir3/ir3_nir.c` | `NM_IR3_OPT_IMUL_HOIST=0` (`NM_IR3_HOIST_MUL=0`, `NM_IR3_SIMPLIFY_CONST_MUL=0`) |
| 0004 | `0004-ir3-ra-predicates-match-reloaded-def.patch` | `src/freedreno/ir3/ir3_ra_predicates.c` | `Snapintosh/air2ir3` `patches/0001` (`55865cc`, MIT); fixes `fixed_frag_lph_cpf` RA validation failure |
| 0005 | `0005-ir3-legalize-opt-jump-flow-lists-built-once.patch` | `src/freedreno/ir3/ir3_legalize.c` | `Snapintosh/air2ir3` `patches/0003` (`55865cc`, MIT); eliminates quadratic `opt_jump` walk |
| 0006 | `0006-ir3-round-default-rne.patch` | `src/freedreno/ir3/ir3_compiler_nir.c` | `ry-diffusion/Chlorophyll` `patches/ir3-round-default.patch` (`1217483`, MIT); restores IEEE-754 RNE default on `cov` |
| 0007 | `0007-ir3-add-prefetch_sam_helpers_quirk-for-a7xx_gen2.patch` | `src/freedreno/common/freedreno_dev_info.h`, `src/freedreno/common/freedreno_devices.py`, `src/freedreno/ir3/ir3_legalize.c` | MIT; keeps helper invocations live across dummy-dst `sam.s2en` prefetches on `a7xx_gen2` / `FD735` (`FD_DEV_FEATURES=prefetch_sam_helpers_quirk=0`) |
| 0008 | `0008-ir3-legalize-dummy-bary.f-ei-when-last-input-is-flat.patch` | `src/freedreno/common/freedreno_dev_info.h`, `src/freedreno/common/freedreno_devices.py`, `src/freedreno/ir3/ir3_legalize.c` | MIT; `QCTDD10204462` dummy `bary.f (ei)r63.x, 0, r0.x` when last FS input is `OPC_FLAT_B` (`FD_DEV_FEATURES=flat_ei_quirk=0`) |
| 0009 | `0009-ir3-alias-disable-alias.tex-in-pred-sequences.patch` | `src/freedreno/common/freedreno_dev_info.h`, `src/freedreno/common/freedreno_devices.py`, `src/freedreno/ir3/ir3_alias.c` | MIT; `QCTDD11183148` disables `alias.tex` inside `predt`/`predf`/`prede` sequences (`FD_DEV_FEATURES=alias_pred_quirk=0`) |

## FD735 (`a7xx_gen2` / `0x43030B00`) Silicon Errata Audit on `85fda3b`

| Item | Status | Notes |
| --- | --- | --- |
| `Chlorophyll/ir3-shift-split.patch` | already-in-85fda3b | `create_shift()` removed upstream; `lower_offset_for_ssbo()` (`ir3_nir_lower_io_offsets.c:238-242`) emits `nir_ushr_imm`/`nir_ishl_imm` directly; `ir3_nir_try_propagate_bit_shift()` (`:89-127`) only propagates across `ishl`/`ishr`/`ushr`. |
| `prefetch_sam_helpers_quirk` | backported (`0007`) | Marks `IR3_INSTR_NEEDS_HELPERS` on dummy-dst `OPC_SAM` in `instr_mark_helpers()` without inserting dummy shared coord `regid(48, 0)` into `needs_helpers`. |
| `QCTDD10204462_flat_ei` | backported (`0008`) | Inserts dummy `bary.f (ei)r63.x, 0, r0.x` when last FS input is `OPC_FLAT_B` (matching existing `OPC_LDLV` path at `ir3_legalize.c:877`). |
| `QCTDD08901551_stsc_ss` | already-in-85fda3b | `a7xx_gen2` enables `stsc_duplication_quirk = True` (`freedreno_devices.py:818`); `apply_push_consts_load_macro()` (`ir3_legalize.c:988-993`) emits `stsc` → `(ss)nop` → `stsc`, and `needs_ss_for_const` (`:276`) guards subsequent const reads. |
| `QCTDD11168486_ep_ldc_k_sync` | deferred | NativeMetal V2 forces `has_early_preamble = false` on A735 (`0x43030B00`, patches `0001`/`0019`); `ir3_legalize.c:80,281-285` already sets `SS|SY` on `OPC_SHPE` and `needs_sy_for_const` on `OPC_LDC_K`. Exact upstream diff not available in `85fda3b` tree or local caches. |
| `QCTDD08049535_numnonposvar_alignment` | deferred | `numnonposvar` (`VPC_PS_CNTL`) lives solely in Turnip (`src/freedreno/vulkan/tu_shader.cc:2512`), not `ir3`. NativeMetal V2 is zero-Vulkan and emits `VPC_PS_CNTL` in its C++ PM4 backend (`cpp/pm4-a740/`). |
| `QCTDD11147232_alias_mova` | deferred | Upstream forbids scheduling aliasing tex instructions between `mova` and `(ul)` on `a7xx`. In `85fda3b`, `ir3_create_alias_tex_regs()` runs pre-RA (before scheduling/relative legalization) while `ir3_insert_alias_tex()` runs post-`ir3_legalize_relative()` after collect sources are already flattened, so avoiding this cleanly requires pre-RA/scheduler integration not safely fabricated without the upstream commit diff and test suite. |
| `QCTDD11183148_alias_pred` | backported (`0009`) | Skips `alias_srcs()` in `ir3_create_alias_tex_regs()` for blocks whose sole predecessor terminates in `OPC_PREDT`/`OPC_PREDF` (flat single-level diamonds ensured by `nif_can_be_predicated()`). |
| `gmem_ccu_depth_cache_fraction = EIGHTH` | deferred | In `85fda3b`, `fd6_calc_gmem_cache_offsets()` (`fd6_gmem_cache.h:79-114`) only reads `gmem_ccu_depth_cache_fraction` when `info->chip == 8`; on `chip == 7` (`FD735`) only `gmem_ccu_color_cache_fraction` (`EIGHTH` in `a7xx_base`) is read, and NativeMetal does not consume `gmem_ccu_depth_cache_fraction`. |

> [!NOTE]
> `ry-diffusion/Chlorophyll` `patches/ir3-shift-split.patch` is **already obsolete / fixed** in pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d`: `create_shift()` was removed upstream, `lower_offset_for_ssbo()` now emits `nir_ushr_imm(b, offset, extra_shift)` directly without splitting `iadd`, and `ir3_nir_try_propagate_bit_shift()` only propagates across `ishl`/`ishr`/`ushr`. No patch is needed for it.

Compiler cache invalidation: `NativeMetal` patch `0021` bumps `nm_air_compiler_revision()` from `air-to-nir-v122-*` to `air-to-nir-v123-*`.

Evaluation notes and A735/FD735 safety audit: [`docs/MESA-IR3-OPT-EVAL.md`](../../../archive/MESA-IR3-OPT-EVAL.md).
