<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Mesa `ir3` Compiler Optimization Evaluation (UX4)

Evaluation of the UniXNU Mesa `ir3` optimization patches against our pinned Mesa commit `85fda3b36405bcaea8bffc64aa4f2651dc90770d` (tree `b72ff1eb2138026ed6aba524770899faabf7d7c8`) and target GPU **Adreno 735 / FD735** (`chip_id = 0x43030B00`, `a7xx_gen2`, `load_shader_consts_via_preamble = true`, `has_early_preamble = false`, `max_const_geom = 256`, `max_const_frag = 480`, `max_const_pipeline = 512`, `max_const_safe = 100`).

> [!NOTE]
> All three ported patches were verified with both `git apply --check` (jointly) and arm64e `clang -fsyntax-only` using the cached `mesa-arm64e/compile_commands.json` flags (0 warnings, 0 errors). No on-device benchmark or tablet re-seed has been performed yet.

## Summary Matrix

| UniXNU Patch | Target File | Verdict | A735 / FD735 Safe | Queue Location | Kill Switch |
| --- | --- | --- | --- | --- | --- |
| `ir3-dedup-preamble-slots.patch` | `src/freedreno/ir3/ir3_nir_opt_preamble.c` | **PORTED** | Yes | `mesa-patches/0001-ir3-dedup-preamble-slots.patch` | `NM_IR3_DEDUP_PREAMBLE=0` |
| `ir3-fuse-subgroup-reduce-clusters.patch` | `src/freedreno/ir3/ir3_lower_subgroups.c` | **PORTED** | Yes | `mesa-patches/0002-ir3-fuse-subgroup-reduce-clusters.patch` | `NM_IR3_FUSE_REDUCE_CLUSTERS=0` |
| `ir3-opt-hoist-simplify-imul.patch` | `src/freedreno/ir3/ir3_nir.c` | **PORTED** | Yes | `mesa-patches/0003-ir3-opt-hoist-simplify-imul.patch` | `NM_IR3_OPT_IMUL_HOIST=0` |
| `ir3-fragment-consts-leave-pipeline-space.patch` | `src/freedreno/ir3/ir3_shader.h` | **DEFERRED** | No-op / regresses if `0002` removed | Not ported | N/A |
| `ir3-darwin-build-id.patch` | `src/freedreno/ir3/ir3_disk_cache.c` | **NA** | N/A (`disable_cache = true`) | Not ported | N/A |
| `ir3-portable-asm-roundtrip.patch` | `src/freedreno/ir3/ir3_shader.c` | **NA** | N/A (debug-only helper) | Not ported | N/A |

Other files in `UniXNU/patches/mesa/` are Turnip/Darwin-KMD/build-glue patches outside `ir3` and are out of scope for NativeMetal V2 (zero-Vulkan).

## Per-Patch Evaluation

### 1. `ir3-dedup-preamble-slots.patch` — **PORTED**

- **Mechanism:** After `nir_opt_preamble()` runs on non-binning variants, runs `nir_opt_copy_prop` / `nir_opt_cse` / `nir_opt_dce`, then deduplicates top-level single-write 32-bit/64-bit `nir_preamble_class_general` `store_preamble` entries with identical SSA definitions. When all stores are top-level single-write general stores and every `load_preamble` matches exactly (base, `num_components`, `bit_size`), compacts remaining bases with a monotonicity guard (`cursor <= *size_inout`).
- **Correctness audit on `85fda3b`:**
  - `nm_span_single_write` prevents deduplicating or compacting overlapping multi-slot spans.
  - Single-hop remap resolution (`stores[i].new_base` → `stores[tidx].new_base`) is exact because `j < i` guarantees `stores[j].keep == true`.
  - Runs only when `progress && !v->binning_pass`, preserving the `nir_progress` invariant even if CSE returns without deduplicating.
  - All APIs (`nir_opt_copy_prop`, `nir_opt_cse`, `nir_opt_dce`, `nir_instr_free`, `nir_progress`, `ALIGN_POT`) verified present in `85fda3b`.
- **A735 / FD735 safety:** Safe. Compacts `IR3_CONST_ALLOC_PREAMBLE` *before* `ir3_imm_const_to_preamble()` lowers shader immediates into the preamble under `load_shader_consts_via_preamble = true` (enabled in NativeMetal patches `0001`/`0005`). Does not rely on `has_early_preamble` (kept `false` on A735).
- **Expected gain:** Fewer `stsc` preamble stores and smaller `constlen` on shaders with duplicated uniform/address calculations across branches, freeing const-file headroom inside the 480/512 vec4 graphics budget.

### 2. `ir3-fuse-subgroup-reduce-clusters.patch` — **PORTED**

- **Mechanism:** In post-RA `ir3_lower_subgroups.c::lower_instr()`, fuses 2–4 adjacent independent inclusive `OPC_SCAN_CLUSTERS_MACRO` instructions (`srcs_count == 2`, `dsts_count` 2–3) into a single `body` (`GETLAST`) / `store` (`GETONE`) loop, hoisting up to 2 non-shared skippable ALU ops (or 4 `OPC_NOP`) before the fused loop when register ranges are disjoint.
- **Correctness audit on `85fda3b`:**
  - Rejects macros/ALU ops with forbidden flags (`SS`, `SY`, `JP`, `EQ`, `UL`, `EOLM`, `EOGM`, `EOSTSC`), relative/array/const/immed registers, or `REG_A0`/`REG_P0`.
  - Enforces zero RAW/WAW/WAR overlap across `all_rds`/`all_wrs` (including half-vs-full 16-bit register aliasing and shared-vs-private namespaces).
  - Note: skipped ALU ops are not appended to `all_rds`/`all_wrs`; this remains safe because `list_addtail(&skips[k]->node, &instr->node)` keeps `skips[]` in original relative order *ahead* of every later macro while being disjoint from all earlier macros.
  - Works with 32-bit `REDUCE_OP_MUL_U` because each macro uses its own disjoint explicit `scratch` register (`dsts[dsts_count - 1]`).
  - Only fuses inclusive scans (`srcs_count == 2`); exclusive scans (`srcs_count == 3`) fall through to stock lowering.
- **A735 / FD735 safety:** Safe. `a7xx_gen2` uses the identical `OPC_SCAN_CLUSTERS_MACRO` lowering (`ir3_compiler_nir.c:6125`), and `stsc_duplication_quirk` only affects `stsc`, not `GETLAST`/`GETONE` subgroup loops.
- **Expected gain:** Up to 4× fewer divergent `GETLAST`/`GETONE` reconvergence loops for clustered inclusive subgroup reductions (compute blurs, tile/histogram reductions, parallel scans).

### 3. `ir3-opt-hoist-simplify-imul.patch` — **PORTED**

- **Mechanism:** Runs `ir3_opt_hoist_and_simplify_imul()` at the end of `ir3_nir_lower_variant()` (re-running `ir3_optimize_loop()` when progress is made):
  1. Groups 32-bit scalar `nir_op_imul` expressions (including affine `(b + k) * s` for `-8 <= k <= 8` under mod-$2^{32}$ arithmetic) and shares/hoists a common `b * s` multiply per dominance LCA.
  2. Strength-reduces remaining small-constant 32-bit multiplies (`{3, 5, 6, 7, 9, 10, 12}`) into `ishl` + `iadd`/`isub` sequences.
- **Correctness audit on `85fda3b`:**
  - Skips preamble functions and `preamble_if` blocks completely; redirects pre-preamble LCAs to `post_preamble_blk` (`nir_before_block_after_phis`) only when all uses are dominated by `post_preamble_blk`.
  - Guards `k == INT32_MIN` to avoid signed negation UB.
  - Gates newly hoisted `imul` ops with `same_loop_depth && !crosses_if` to avoid speculative execution or loop-depth changes.
  - All APIs (`nir_def_block`, `nir_block_is_unreachable`, `nir_dominance_lca`, `nir_metadata_dominance_lca`, `nir_ishl_imm`, `nir_imul_imm`, `nir_load_const_ir3`, `nir_progress`) verified present in `85fda3b`.
  - Minor note: `nm_simplify_small_const_mul_impl` assigns `b.cursor = nir_before_instr(instr)` twice (harmless).
- **A735 / FD735 safety:** Safe. Hardware-agnostic NIR pass; leaves preamble layout and `load_shader_consts_via_preamble` untouched; reduces instruction count without expanding `ir3_spill` block×def matrix pressure.
- **Expected gain:** Eliminates redundant 32-bit `imul` instructions from GEP/array indexing and replaces 3-instruction `mull.u + 2× madsh.m16` (with `cat3_src2_read` delay on A7xx) with 2–3 lower-latency cat2 shift/add ops.

### 4. `ir3-fragment-consts-leave-pipeline-space.patch` — **DEFERRED**

- **Mechanism:** In `src/freedreno/ir3/ir3_shader.h::_ir3_max_const()`, when `compiler->max_const_frag == compiler->max_const_pipeline`, subtracts `compiler->max_const_safe - safe_shared_consts_size` from the fragment shader's constant budget to leave headroom for other stages and avoid Turnip's link-time `ir3_trim_constlen()` fallback.
- **Why deferred for NativeMetal V2 / A735:**
  1. **No-op with patch `0002`:** [`0002-perf-a735-adaptive-max_const_frag-480-with-SAFE_CONS.patch`](../../userland/native-metal-v2/patches/0002-perf-a735-adaptive-max_const_frag-480-with-SAFE_CONS.patch) sets `compiler->max_const_geom = 256` and `compiler->max_const_frag = 480`, while Mesa keeps `compiler->max_const_pipeline = 512` (`ir3_compiler.c:269`). Thus `max_const_frag == max_const_pipeline` is `false` (`480 != 512`), making the patch evaluate `others = 0`.
  2. **Regresses large FS if `0002` were removed:** On `gen >= 6` (including A735), Mesa sets `compiler->max_const_safe = 100` (`ir3_compiler.c:272`). With `max_const_frag = 512`, this patch would statically cap FS to `512 - 100 = 412` vec4s instead of `0002`'s adaptive 480 vec4s (with `NM_AIR_FLAG_SAFE_CONSTLEN` retry only when `effVsCl + effFsCl > 512`).
  3. **Turnip-only path + `load_shader_consts_via_preamble` interaction:** NativeMetal does not call `ir3_trim_constlen()`—it compiles VS and FS independently via `ir3_shader_get_variant()`. On A735 with `load_shader_consts_via_preamble = true`, shader immediates share the preamble/const budget, so shrinking the default FS cap from 480 to 412 pushes more heavy QuartzCore/Metal fragment shaders onto slower fallback paths. `0001-ir3-dedup-preamble-slots.patch` is the proper way to reclaim const headroom.
- **Side finding during audit:** Patch `0002`'s header comment describes `NM_AIR_FLAG_SAFE_CONSTLEN` as capping to `256 vec4s`, whereas Mesa `85fda3b` `ir3_compiler.c:272` actually sets `compiler->max_const_safe = 100` for `gen >= 6` (`256` is only in the `else` branch for `gen < 6` at line 330). Tracked here as a follow-up doc/behavior audit item (not modified in UX4).

### 5. Other `ir3-*` Patches in `UniXNU/patches/mesa/` — **NA**

- **`ir3-darwin-build-id.patch`:** Adjusts `ir3_disk_cache_init()` build-id length assert for Mach-O 16-byte `LC_UUID`. NativeMetal sets `opts.disable_cache = true` and uses its own `nm_air_cache` / `nmpack`.
- **`ir3-portable-asm-roundtrip.patch`:** Replaces `fseek` on `open_memstream` with `fmemopen` in `create_roundtrip_variant()`. Debug-only test helper unused in release builds (`-Dbuild-tests=false`).

## Build Integration & Shader Cache Invalidation

1. **Separate Mesa patch queue:** Added [`userland/native-metal-v2/mesa-patches/`](../userland/native-metal-v2/mesa-patches/README.md) with `series` so Mesa patches are never confused with NativeMetal patches in `userland/native-metal-v2/patches/`.
2. **Pin locking & integrity checks:** Added `[mesa].patches` and SHA-256 digests in [`pins/native-metal-v2.lock.toml`](../../pins/native-metal-v2.lock.toml). Updated [`tools/checks/check-patch-series.py`](../../tools/checks/check-patch-series.py) to enforce equality between `mesa-patches/series`, disk files, and `[mesa].patches`.
3. **Build wiring:** Updated [`tools/build`](../../tools/build) to hash `mesa-patches/*`, track `nmv2-work/mesa-patches.sha256`, reset/apply `[mesa].patches` on `nmv2-work/mesa-src`, and remove stale `mesa-arm64e` static archives so `ninja` recompiles the patched objects cleanly.
4. **Cache revision bump:** Added [`0014-feat-air-bump-cache-revision-tag-for-Mesa-ir3-opt-pa.patch`](../../userland/native-metal-v2/patches/0014-feat-air-bump-cache-revision-tag-for-Mesa-ir3-opt-pa.patch), updating the default `nm_air_compiler_revision()` tag from `air-to-nir-v121-nospill2-tpcap...` to `air-to-nir-v121-nospill2-ir3opt1-tpcap...` so stale `nmpack` / `air_cache` entries are automatically invalidated.
5. **Pre-existing doc note:** `userland/native-metal-v2/README.md` still reflects an older 18-patch Wave 18 series (`9ab2d5af`) rather than the current 14-patch `24d15979` queue; left untouched to keep this diff scoped to UX4.
