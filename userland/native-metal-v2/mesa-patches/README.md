<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeMetal V2 Mesa `ir3` Patch Queue

Applied on top of pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d` (`[mesa]` in [`pins/native-metal-v2.lock.toml`](../../../pins/native-metal-v2.lock.toml)) by [`tools/build`](../../../tools/build).

`series` defines application order and must match `[mesa].patches` in `pins/native-metal-v2.lock.toml` (enforced by [`tools/check-patch-series.py`](../../../tools/check-patch-series.py)).

| # | Patch | Target | Source / Kill switch |
| --- | --- | --- | --- |
| 0001 | `0001-ir3-dedup-preamble-slots.patch` | `src/freedreno/ir3/ir3_nir_opt_preamble.c` | `NM_IR3_DEDUP_PREAMBLE=0` |
| 0002 | `0002-ir3-fuse-subgroup-reduce-clusters.patch` | `src/freedreno/ir3/ir3_lower_subgroups.c` | `NM_IR3_FUSE_REDUCE_CLUSTERS=0` |
| 0003 | `0003-ir3-opt-hoist-simplify-imul.patch` | `src/freedreno/ir3/ir3_nir.c` | `NM_IR3_OPT_IMUL_HOIST=0` (`NM_IR3_HOIST_MUL=0`, `NM_IR3_SIMPLIFY_CONST_MUL=0`) |
| 0004 | `0004-ir3-ra-predicates-match-reloaded-def.patch` | `src/freedreno/ir3/ir3_ra_predicates.c` | `Snapintosh/air2ir3` `patches/0001` (`55865cc`, MIT); fixes `fixed_frag_lph_cpf` RA validation failure |
| 0005 | `0005-ir3-legalize-opt-jump-flow-lists-built-once.patch` | `src/freedreno/ir3/ir3_legalize.c` | `Snapintosh/air2ir3` `patches/0003` (`55865cc`, MIT); eliminates quadratic `opt_jump` walk |
| 0006 | `0006-ir3-round-default-rne.patch` | `src/freedreno/ir3/ir3_compiler_nir.c` | `ry-diffusion/Chlorophyll` `patches/ir3-round-default.patch` (`1217483`, MIT); restores IEEE-754 RNE default on `cov` |

> [!NOTE]
> `ry-diffusion/Chlorophyll` `patches/ir3-shift-split.patch` is **already obsolete / fixed** in pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d`: `create_shift()` was removed upstream, `lower_offset_for_ssbo()` now emits `nir_ushr_imm(b, offset, extra_shift)` directly without splitting `iadd`, and `ir3_nir_try_propagate_bit_shift()` only propagates across `ishl`/`ishr`/`ushr`. No patch is needed for it.

Compiler cache invalidation: `NativeMetal` patch `0021` bumps `nm_air_compiler_revision()` from `air-to-nir-v122-*` to `air-to-nir-v123-*`.

Evaluation notes and A735/FD735 safety audit: [`docs/MESA-IR3-OPT-EVAL.md`](../../../docs/MESA-IR3-OPT-EVAL.md).
