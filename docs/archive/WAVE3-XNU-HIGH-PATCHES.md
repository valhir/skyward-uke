<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wave 3: High-Reward XNU Patches Evaluation & Port

> **Branch:** `wt/w3-xnu-high`
> **Base:** `09df3d7` (`series` = **175** patches on XNU `ac9718fb1af6`)
> **Result:** `series` = **179** patches (**4** newly ported/rebased under `APSL-2.0`, all risky paths strictly gated **default OFF**).
> **Upstream references inspected:** `~/muyu-ref/erhai-full` (`190aa67f`, v0.14.0), `~/muyu-ref/UniXNU` (`733ec93`).

---

## 1. Status Legend

| Status | Meaning |
| :--- | :--- |
| `ALREADY_HAVE` | Byte-identical or functionally complete in our 175-patch base `series` |
| `EQUIVALENT` | Different implementation/name with equal or safer behavior |
| `PORTED_GATED` | Newly ported & rebased onto the 175-patch tree; risky behavior gated **default OFF** behind a boot-arg |
| `PORTED_TELEMETRY` | Read-only observability with zero behavior change |
| `NA` | Not applicable (`CONFIG_JETSAM=0`, license incompatibility, or redundant) |

---

## 2. Full Wave 3 Evaluation Matrix

### 2a. erhai (`~/muyu-ref/erhai-full`) VM/Swap + Persona Patches

All 5 patches were diffed byte-for-byte against `kernel/patches/xnu-12377.121.6/local/` — **every single one is identical**.

| Upstream Patch | Local `series` Position | Status | Risk | Gate / Notes |
| :--- | :--- | :---: | :---: | :--- |
| `config-adopt-macos-vm-options-and-encrypted-swap.patch` | `#160` | `ALREADY_HAVE` | Low | `CONFIG_JETSAM=0`, `CONFIG_FREEZE=0`, `ENCRYPTED_SWAP=1` (byte-identical) |
| `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch` | `#161` | `ALREADY_HAVE` | Low | `VM_MAX_SWAP_FILE_NUM=100`, `vm_compressor_fit_kva()` 50% KVA split (byte-identical) |
| `vm-scale-compressor-free-reserved-limit-4k-parity.patch` | `#162` | `ALREADY_HAVE` | Low | `512` pages on 4 KiB = 2 MiB parity (byte-identical) |
| `vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch` | `#146` | `ALREADY_HAVE` | Low | 4× scaling of `RESERVED`/`MIN`/`TARGET` caps (byte-identical) |
| `persona-serve-pidinfo-by-audit-token.patch` | `#163` | `ALREADY_HAVE` | Low | `PERSONA_OP_PIDINFO_AUDIT_TOKEN = 10` (byte-identical) |

*(Also verified byte-identical: `vm-align-64-bit-user-VA-placements-and-image-slides-to-16-Ki.patch`, `vm-bound-opt-in-shared-region-unnest-backtraces.patch`, `vm-share-authenticated-cache-mappings-with-fixed-native-PAC-.patch`, `vm-probe-every-page-in-loader-listed-outside-memory.patch`, `config-strip-DEVELOPMENT-sanitizer-and-debug-tracking-overhe.patch`.)*

### 2b. UniXNU Code-Signing, Scheduler & Compressor Candidates

| Upstream Patch | Local Patch / Position | Status | Risk | Gate Flag | Notes |
| :--- | :--- | :---: | :---: | :--- | :--- |
| `cshash-native4k-parallel.patch` | `sm8750/k27/0067` + `0070` | `EQUIVALENT` | Med | `cs-native4k-threads=N` (default `1`), `cs-native4k-read-kib=K` (default `0` → 1024 KiB) | Already implemented with `cs4k_policy.h` host-tested split, `cs-native4k-log=MiB`, and `cs-native4k-skip=1` (0070 hardened). |
| `cshash-native4k-stats.patch` | `local/cshash-native4k-stats.patch` (`#176`) | `PORTED_TELEMETRY` | Low | Always-on read-only `sysctl vm.cs_native4k_stats` | Rebased onto `0067`/`0070`. Measures both sequential & parallel read/hash ticks, adds `csb_native4k_touched` bitmap, and excludes `cs-native4k-skip=1` blobs from `refused`. Zero behavior change. |
| `cshash-native4k-lazy.patch` + `memwired-cs-lazy-page-chunks.patch` | `local/cshash-native4k-lazy.patch` (`#177`) | `PORTED_GATED` | High | `cs-lazy=0` (**default OFF**; enable with `cs-lazy=1`) | Combined with 1-page (31-block) chunks directly (saves ~80% unused wired chunk memory vs 127-block chunks). `cs-native4k-skip=1` retains precedence if set. Zero behavior change when `cs-lazy=0`. |
| `xnuconfig-macos-idle-compressor.patch` | Part 1: `#146`; Part 2: `local/xnuconfig-macos-idle-compressor.patch` (`#179`) | `PORTED_GATED` | Med | `vm-idle-compress=0` (**default OFF**; enable with `vm-idle-compress=1`) | Part 1 (4× free-page reserve scaling) is already in `#146` and omitted. Part 2 (`VM_idle_compress` thread) targets zero-swap; gated strictly OFF so no thread spawns with `ENCRYPTED_SWAP=1` unless opted in. |
| `arm64-ui-critical-tg-ageout.patch` | `local/sched-keep-the-compositor-s-thread-groups-critical-and-fix-c.patch` (`#156`) | `EQUIVALENT` | Low | Always-on | Local `#156` is **safer**: keys on privileged `PRIV_WORK_INTERVAL` (`CA_RENDER_SERVER` / `FRAME_COMPOSITOR`) instead of unprivileged `coalition_info()` name. |

### 2c. UniXNU Memory & VM Policy Group

*(All 5 `CONFIG_JETSAM=1` workaround patches are skipped as `NA` because `#160` sets `CONFIG_JETSAM=0`, `CONFIG_FREEZE=0`, `ENCRYPTED_SWAP=1`.)*

| Upstream Patch | Local Patch / Position | Status | Risk | Gate Flag | Notes |
| :--- | :--- | :---: | :---: | :--- | :--- |
| `memwired-booter-size-accounting.patch` | `local/perf-macos-return-the-kernel-collection-s-boot-segments-and-.patch` (`#86`) | `ALREADY_HAVE` | Low | Always-on | Exact `ml_get_booter_memory_size()` wrap guard is already verbatim inside `#86` (misnamed commit subject). |
| `memwired-kc-segment-release.patch` (+ `payload-radix-root-at-startup.patch`) | `local/memwired-kc-segment-release.patch` (`#178`) | `PORTED_GATED` | Med | `kc-segment-release=0` (**default OFF**; enable with `kc-segment-release=1`) | Reclaims ~40 MiB wired KC `__LINKEDIT`/`__BOOTDATA`/`__KLD`/`__KLDDATA` segments (all already mapped granule `0` in `arm_vm_init.c`). Includes `vm_pages_radix_startup()`, which runs pre-lockdown unconditionally (safer than faulting on a read-only radix root; no segments are released when `kc-segment-release=0`). |
| `macos-4k-zone-va-budget.patch` | `veil/0052` + `sm8750/k27/0053` | `EQUIVALENT` | Low | — | `kernel.py` passes `-DXNU_VM_GUEST=0`, so `defined(XNU_VM_GUEST)` selects `ZONE_MAP_VA_SIZE = 12 GiB`. Bumping `12 → 16 GiB` is **not** ported because it consumes 4 GiB of tight 48 GiB KVA headroom reserved for `vm_compressor_fit_kva()`. |
| `macos-perf-strip-dev-overhead.patch` | `local/config-strip-DEVELOPMENT-sanitizer-and-debug-tracking-overhe.patch` (`#145`) | `ALREADY_HAVE` | Low | Always-on | Already strips `iokitstats`, `iotracking`, `lock_stats`, `config_iotrace`, `config_memory_microstackshot`, `ubsan_minimal`, and enables `config_skip_precise_user_kernel_time`. |
| `host-vm-stats-count-ratelimit.patch` | `local/host-vm-stats-newer-revision.patch` (`#151`) | `EQUIVALENT` | Low | Always-on | Accepts macOS 27.3 `HOST_VM_INFO64` count `104` cleanly instead of merely rate-limiting warnings. |
| `arm64-pmap-remove-batch.patch` | `local/arm64-pmap-remove-batch.patch` (`#150`) | `ALREADY_HAVE` | Low | Always-on | Present verbatim. |
| `macos-swapin-io-priority.patch` | `local/macos-swapin-io-priority.patch` (`#164`) | `ALREADY_HAVE` | Low | `vm-swapin-io=1` | Present verbatim. |
| `switch-dyld-shared-region-lazy-cow.patch` | — | `NA` (License Blocked) | High | — | **Cannot port verbatim under `APSL-2.0`**: new files `osfmk/vm/vm_lazy_cow.h`, `vm_lazy_cow_bounds.h`, and its host test carry `// SPDX-License-Identifier: GPL-2.0-only` (from `brunostjohn/ios-on-switch-lmao`), which is incompatible with `APSL-2.0` kernel patches. High payoff (~114 MiB/process without TPRO) — track as a future **clean-room `APSL-2.0` reimplementation**. |
| `macos-jetsam-swap-policy.patch` | — | `NA` | — | — | `CONFIG_JETSAM=1` only (`CONFIG_JETSAM=0` in `#160`) |
| `xnuconfig-macos-memorystatus-policy.patch` | — | `NA` | — | — | `CONFIG_JETSAM=1` only (`CONFIG_JETSAM=0` in `#160`) |
| `xnuconfig-macos-pageout-balance.patch` | — | `NA` | — | — | `CONFIG_JETSAM=1` only (`CONFIG_JETSAM=0` in `#160`) |
| `switch-memorystatus-clean-warn.patch` | — | `NA` | — | — | `CONFIG_JETSAM=1` only (`CONFIG_JETSAM=0` in `#160`) |
| `arm64-memorystatus-idle-warn.patch` | — | `NA` | — | — | `CONFIG_JETSAM=1` only (`CONFIG_JETSAM=0` in `#160`) |

---

## 3. Summary Counts

- **Total evaluated:** 23 items (5 erhai + 5 UniXNU CS/sched/comp + 13 UniXNU memory/VM policy incl. 5 jetsam)
- `ALREADY_HAVE`: **9** (5 erhai + 4 UniXNU)
- `EQUIVALENT`: **4** (`cshash-native4k-parallel`, `arm64-ui-critical-tg-ageout`, `macos-4k-zone-va-budget`, `host-vm-stats-count-ratelimit`)
- `PORTED_TELEMETRY`: **1** (`#176 cshash-native4k-stats.patch`)
- `PORTED_GATED`: **3** (`#177 cshash-native4k-lazy.patch`, `#178 memwired-kc-segment-release.patch`, `#179 xnuconfig-macos-idle-compressor.patch`)
- `NA`: **6** (5 `CONFIG_JETSAM=1` + 1 `GPL-2.0-only` license block `switch-dyld-shared-region-lazy-cow.patch`)
- *(Note: `memwired-cs-lazy-page-chunks.patch` is folded directly into `#177`.)*

---

## 4. Clean-Room Verification & Build Status

- Sequential clean-room `git apply --check --whitespace=error` verified against raw `xnu-12377.121.6` (`ac9718fb1af6`) + all 175 prior patches + 4 new patches (**179/179**; note pre-existing `droidvm/0002` whitespace warnings are unchanged, new patches `#176`–`#179` pass `--whitespace=error` strictly).
- `python3 tools/checks/check-patch-series.py` and `tools/pr-check --quick` pass on `wt/w3-xnu-high`.
- **Hardware / XNU compile status:** Not yet compiled in `colima` XNU builder (both 4K and `mixed16k` configs required before enabling any gate on-device).

---

## 5. CP3 A/B Test & Overnight Soak Plan

> All new gates (`cs-lazy`, `kc-segment-release`, `vm-idle-compress`) default to **`0`**. Test **one variable per boot** and record exact `sysctl vm.cs_native4k_stats`, `vm_stat`, `zprint`, and boot-to-WindowServer timestamps.

### Step 0 — Baseline Build & Telemetry Capture (all new gates OFF)
- Boot-args: unchanged production defaults (`cs-native4k-threads=1`, `cs-lazy=0`, `kc-segment-release=0`, `vm-idle-compress=0`).
- Verify `sysctl vm.cs_native4k_stats` prints valid `exec/lib/large/read/hash/blocks/touched/table/peak/skipped/longest` counters with `lazy 0`.
- Record ratio `touched / blocks` for `large` (dyld shared cache) — quantifies exact upside of `cs-lazy=1` vs `cs-native4k-threads=8`.

### Step 1 — `kc-segment-release=1` A/B
- Boot-arg delta: add `kc-segment-release=1`.
- Pass criteria:
  - Console logs `[kc-segment-release] freed ... pages` for `__LINKEDIT`, `__BOOTDATA`, `__KLD`, `__KLDDATA` (~40 MiB / ~10,256 pages).
  - No panic in `vm_pages_radix_insert` or `ml_static_protect` during boot or shutdown.
  - `vm_stat` / `zprint` wired memory drops by ~40 MiB.

### Step 2 — `cs-native4k-threads=8` vs `cs-lazy=1` A/B
- **Arm A:** `cs-native4k-threads=8 cs-native4k-read-kib=1024 cs-lazy=0` (with `cs-native4k-skip=0`).
- **Arm B:** `cs-native4k-threads=1 cs-lazy=1` (with `cs-native4k-skip=0`).
- Measure: boot time to `dyld cache mapped` & WindowServer, `vm.cs_native4k_stats` (`read ms`, `hash ms`, `auth`, `table`/`peak`, `bad`, `err`, `unready`).
- Hard pass criteria for Arm B (`cs-lazy=1`):
  - `bad 0`, `err 0`, and **`unready 0 map 0 pager 0 reval 0 range 0`** across full desktop boot + Safari/Xcode/Metal app launch.
  - Wired `table` peak substantially below eager table size.

### Step 3 — `vm-idle-compress=1` A/B (only if desktop RAM pressure warrants it)
- Boot-arg delta: add `vm-idle-compress=1` (uses safe >8 GiB defaults: target 70% RAM, interval 10s, batch 8192, delay 180s).
- Pass criteria:
  - Confirm console prints `[vm-idle-compress] started ...`.
  - Under idle + browser multi-tab load, verify `ENCRYPTED_SWAP=1` swapfile growth does not accelerate and WindowServer frame pacing does not regress.

### Step 4 — Overnight Soak (≥ 8 hours)
- Run winning gate combination (each promoted gate independently validated first) under mixed desktop load:
  - Periodic Safari/Metal shader workloads + repeated app launches (exercises `cs-lazy=1` chunk alloc/free and `vm_fault` retry paths).
  - Repeated idle/active cycles (exercises `vm-idle-compress=1` if promoted).
  - Capture `sysctl vm.cs_native4k_stats`, `vm_stat`, `zprint`, and panic/watchdog counters every 30 min.
- Exit criteria: zero panics, zero `unready`/`bad`/`err` CS events, zero KVA/wired leaks (flat trend after hour 1), clean orderly reboot.

### Future Follow-Up (Out of Scope Here)
- **Clean-room `APSL-2.0` lazy-COW design** for nested shared-region submaps (replacing GPL-2.0-only `switch-dyld-shared-region-lazy-cow.patch`) to recover ~114 MiB/process without hardware TPRO, gated behind `vm-lazy-cow=0`.
