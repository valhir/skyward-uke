<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeMetal V2 Mesa `ir3` Patch Queue

Applied on top of pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d` (`[mesa]` in [`pins/native-metal-v2.lock.toml`](../../../pins/native-metal-v2.lock.toml)) by [`tools/build`](../../../tools/build).

`series` defines application order and must match `[mesa].patches` in `pins/native-metal-v2.lock.toml` (enforced by [`tools/check-patch-series.py`](../../../tools/check-patch-series.py)).

| # | Patch | Target | Kill switch |
| --- | --- | --- | --- |
| 0001 | `0001-ir3-dedup-preamble-slots.patch` | `src/freedreno/ir3/ir3_nir_opt_preamble.c` | `NM_IR3_DEDUP_PREAMBLE=0` |
| 0002 | `0002-ir3-fuse-subgroup-reduce-clusters.patch` | `src/freedreno/ir3/ir3_lower_subgroups.c` | `NM_IR3_FUSE_REDUCE_CLUSTERS=0` |
| 0003 | `0003-ir3-opt-hoist-simplify-imul.patch` | `src/freedreno/ir3/ir3_nir.c` | `NM_IR3_OPT_IMUL_HOIST=0` (`NM_IR3_HOIST_MUL=0`, `NM_IR3_SIMPLIFY_CONST_MUL=0`) |

Evaluation notes and A735/FD735 safety audit: [`docs/MESA-IR3-OPT-EVAL.md`](../../../docs/MESA-IR3-OPT-EVAL.md).
