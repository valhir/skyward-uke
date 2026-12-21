<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Ideas Master Index (`muyu` / Xiaomi Pad 7 Pro)

Master index tracking feasibility evaluations for ideas **#1–#10** and **UX7**.

> **Merge note**: Entries marked *pending merge* are being authored in parallel worktrees (`wt/ideas-a`, `wt/ideas-b`, `wt/ux7-unixnu-eval`) and will be filled in by the coordinator after merge.

| ID | Topic | Doc | Feasibility / Status | Effort | Risk | Verdict |
| :---: | --- | --- | --- | :---: | :---: | :---: |
| **#1** | *pending merge from `wt/ideas-a`* | — | pending merge from `wt/ideas-a` | — | — | TBD |
| **#2** | *pending merge from `wt/ideas-a`* | — | pending merge from `wt/ideas-a` | — | — | TBD |
| **#3** | *pending merge from `wt/ideas-a`* | — | pending merge from `wt/ideas-a` | — | — | TBD |
| **#4** | *pending merge from `wt/ideas-b`* | — | pending merge from `wt/ideas-b` | — | — | TBD |
| **#5** | *pending merge from `wt/ideas-b`* | — | pending merge from `wt/ideas-b` | — | — | TBD |
| **#6** | *pending merge from `wt/ideas-b`* | — | pending merge from `wt/ideas-b` | — | — | TBD |
| **#7** | Hardware layer composition (direct scanout, YUV ViG + QSEED4, multi-layer) | [07-hw-layer-composition.md](07-hw-layer-composition.md) | Merged into V3 DPU refactor; gated on cross-LM cursor DMA underrun fix | — | — | **MERGED → V3** |
| **#8** | 144 Hz + dynamic VRR (7 modes confirmed on live Android `dumpsys display`) | [08-144hz-vrr.md](08-144hz-vrr.md) | High (Stage 1 fixed 144 Hz) / Med–High (Stage 2 VRR) | Small (S1) / Med (S2) | Low (S1) / Med (S2) | **GO (staged)** |
| **#9** | MiCode `muyu` clean-room hardware metadata extraction pipeline | [09-micode-extraction-pipeline.md](09-micode-extraction-pipeline.md) | High (metadata-only → W7 DevProxy → BSD skeleton; no GPL code copy) | Small–Med | Low | **GO** |
| **#10** | Runtime driver loading (AuxKC vs `kextload` vs DriverKit vs KDK-free) | [10-runtime-driver-loading.md](10-runtime-driver-loading.md) | AuxKC: High / `kextload`: Poor / DriverKit (SoC): Poor | Med (AuxKC) / High (others) | Low–Med (AuxKC) / High (`kextload`) | **GO (AuxKC W6-3)** / **NO-GO (`kextload`, DriverKit SoC)** |
| **UX7** | *pending merge from `wt/ux7-unixnu-eval`* | — | pending merge from `wt/ux7-unixnu-eval` | — | — | TBD |
