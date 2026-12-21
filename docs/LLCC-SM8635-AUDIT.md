# SM8635 LLCC v50 Hardware Register Audit (`muyu`)

Date: 2026-12-21  
Method: Read-only hardware telemetry via `MuyuDevProxy` (`wt/devproxy-llcc-ro` + `wt/devproxy-kc-wire`) and `tools/devproxy/muyu-devproxy-helper` on `winZ10` (`BOOT.BIN` `35d8ad03b593049d63376e97e8d1c39dc120bf9ec8c9a2131ff08d0466419526`), `muyu-devproxy=1`, `muyu_gpu_llcc_mode=3`.

No GPL source code was copied. Android stock kernel has `CONFIG_DEVMEM=n`, so hardware values were captured directly from macOS via `MuyuDevProxy`'s fail-closed read-only policy (`DevProxyAllowRanges=2`, `DevProxyDenyRanges=3`, `DevProxyDenyIncomplete=No`).

## 1. Security Enforcement Self-Test (On-Device)

| Operation | Target Address | Kernel Result | Expected |
|---|---|---|---|
| `mmio_write` (4 B) | `0x25821060` (SCID 12 `ATTR0`) | `status=9` (`read-only`) | Fail-closed RO |
| `mmio_read` (4 B) | `0x80000000` (DRAM) | `status=8` (`out-of-range`) | Fail-closed deny |
| `audit_stats` | — | `mmio_reads=21, mmio_writes=0, denied_count=2` | Exact match |

## 2. Live Register Readback vs Software Tables

Windows exposed read-only:
- `llcc-bank0-common`: `0x25034000` (`+0x1000`)
- `llcc-broadcast`: `0x25800000` (`+0x22000`)

| Register | Phys Addr | Live Value | Expected (`MuyuGpuLlcc.h` / `muyu-sm8635-pm-audit-fixes.patch`) | Status |
|---|---|---:|---|:---:|
| `COMMON_HW_INFO` | `0x25034000` | `0x05000000` | LLCC v5.0 (`>> 24 == 5`) | EXACT |
| `COMMON_STATUS0` | `0x2503400c` | `0x404004e9` | `numBanks = 4` (`>> 28 == 4`) | EXACT |
| `DIS_CAP` | `0x25821f00` | `0x00000000` | `0` disabled | EXACT |
| `WR_SCID_EN` | `0x25821f20` | `0x00000200` | bit 9 (`SCID 9` GPU) | EXACT |
| `WR_SCID_CACHE_EN` | `0x25821f2c` | `0x00000200` | bit 9 (`SCID 9` GPU) | EXACT |
| SCID 1 (CPUSS) `ACT_STATUS` | `0x25801004` | `0x347f0001` | `ACTIVE=1, IDLE=0` | EXACT |
| SCID 1 `ATTR0` (`resWays`) | `0x25821008` | `0x00000000` | `0x0000` | EXACT |
| SCID 1 `ATTR1` (`cfg`) | `0x2582100c` | `0x32000000` | `3200 KiB, prio=0, fixed=0` | EXACT |
| SCID 1 `ATTR2` (`bonusWays`) | `0x25821104` | `0x00003fff` | `0x3fff` | EXACT |
| SCID 9 (GPU) `ACT_STATUS` | `0x25809004` | `0x00000001` | `ACTIVE=1, IDLE=0` | EXACT |
| SCID 9 `ATTR0` (`resWays`) | `0x25821048` | `0x00000000` | `0x0000` | EXACT |
| SCID 9 `ATTR1` (`cfg`) | `0x2582104c` | `0x32000010` | `3200 KiB, prio=1, fixed=0` | EXACT |
| SCID 9 `ATTR2` (`bonusWays`) | `0x25821124` | `0x00003fff` | `0x3fff` | EXACT |
| SCID 11 (GPUHTW) `ACT_STATUS` | `0x2580b004` | `0x00000001` | `ACTIVE=1, IDLE=0` | EXACT |
| SCID 11 `ATTR0` (`resWays`) | `0x25821058` | `0x00000000` | `0x0000` | EXACT |
| SCID 11 `ATTR1` (`cfg`) | `0x2582105c` | `0x04000018` | `256 KiB, prio=1, fixed=1` | EXACT |
| SCID 11 `ATTR2` (`bonusWays`) | `0x2582112c` | `0x00003fff` | `0x3fff` | EXACT |
| **SCID 12 (ISLAND1) `ACT_STATUS`** | `0x2580c004` | `0x00000002` | `IDLE=1, ACTIVE=0` (`(stat & 3) == 2`) | EXACT |
| **SCID 12 (ISLAND1) `ATTR0` (`resWays`)** | `0x25821060` | **`0x00001fff`** | `PIANO_LLCC_ISLAND1_RES = 0x1fff` | **EXACT** |
| **SCID 12 (ISLAND1) `ATTR1` (`cfg`)** | `0x25821064` | **`0x34000078`** | `3328 KiB, prio=7, fixed=1` | **EXACT** |
| **SCID 12 (ISLAND1) `ATTR2` (`bonusWays`)** | `0x25821130` | **`0x00000000`** | `PIANO_LLCC_ISLAND1_BONUS = 0` | **EXACT** |

## 3. Root Cause of `l3-off = 0.0%` (`LLCC island not reserved`)

Every SM8635 LLCC v50 register offset, capacity, priority, and way mask matches `MuyuGpuLlcc.h` and `muyu-sm8635-pm-audit-fixes.patch` bit-for-bit.

The sole reason `machdep.piano_cpuidle` and `machdep.piano_sleep` stayed stuck on `LLCC island not reserved` (locking out `l3-off` / `ss3`) is **probe ordering**:
1. `piano_pm` defaults to `piano_llcc_early=0` and `piano_llcc_live=0`.
2. At `EARLY_BOOT`, before `MuyuGpu` runs `MuyuGpuLlcc.h` mode 3, `piano_pm` reads `SCID 12` once, sees it unreserved, and caches `piano_llcc_island = 0` permanently.
3. Later, `MuyuGpu` (`machdep.muyu_gpu_llcc_mode=3`) programs `SCID 12` to `ATTR0=0x1fff`, `ATTR1=0x34000078`, `ATTR2=0x0000`, which `piano_pm` never re-reads without `piano-llcc-island-live=1` (or `piano-llcc-early=1`).

## 4. Next Action

Test `piano-llcc-island-live=1` (read-only re-check on each `ss3` decision, zero kernel writes) first, then evaluate `piano-llcc-early=1` if needed for early suspend/boot telemetry. Record `l3-off%`, screen-off/lit power, drag 3R, and 10-min soak before making it default.
