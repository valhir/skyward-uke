<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# D2: Trial-Boot Slot (`BOOT.NEXT.BIN`) & Unified `macos_nvram` Layout

> Hardware status: Offline design, freestanding headers, `NativeUfs` boundary
> alignment, and ASan/UBSan host tests only. `muyu` remains in RAM-only
> temporary boot until explicitly authorized.

## 1. Problem Statement

Previously, `boot/guard/boot_guard.h` claimed LBAs `0..1` (8 KiB) for `"BGRD"`
dual-slot boot-guard counters while `drivers/soc/ufs/NativeUfs.cpp` hardcoded
`guardBlocks = 2ULL` for `DBGC` logging. Without a single authoritative layout
header:

- Adding a second metadata record risked `DBGC` silently overwriting `"BGRD"`
  dual-slot state.
- Relying on consecutive-failure counters alone meant a new bundle replaced
  `BOOT.BIN` in place before proving desktop health.

## 2. Unified `macos_nvram` Layout Table

Single authoritative header: [boot/guard/nvram_layout.h](../../boot/guard/nvram_layout.h)
(`8 MiB = 0x800000 B = 2048 × 4 KiB` LBAs on UFS 4.0 LUN 0, matching
`boards/muyu/board.toml` `macos_nvram_mib = 8`).

| Region | Relative LBAs (inclusive) | LBA Count | Byte Offset Range | Size | Owner / Magic | Write Policy |
|---|---|---|---|---|---|---|
| `boot_guard` | `0..1` | `2` | `0x000000..0x001FFF` | `8 KiB` | `boot/guard/boot_guard.h` (`"BGRD"`) | Alternating single-LBA (`blocks == 1`) FUA write |
| `trial_boot` | `2..3` | `2` | `0x002000..0x003FFF` | `8 KiB` | `boot/guard/trial_boot.h` (`"TRLB"`) | Alternating single-LBA (`blocks == 1`) FUA write (future wiring) |
| `dbgc_log` | `4..1027` | `1024` | `0x004000..0x403FFF` | `4 MiB` | `NativeUfs` `nvramLogThread` (`"DBGC"`) | Bounded to `[4, 1028)`; matches `pstore-console-size` max `0x400000` |
| `reserved` | `1028..2047` | `1020` | `0x404000..0x7FFFFF` | `4080 KiB` | Unallocated | Strictly write-denied by `hostWriteRangeAllowed()` |

Compile-time `_Static_assert` / `static_assert` invariants in `nvram_layout.h`
prove:
- `2048 * 4096 == 8 MiB`
- Every region is non-empty and fits within `macos_nvram`
- All byte offsets and byte sizes match LBA ranges
- All 6 region pairs are strictly disjoint (zero overlaps)
- Complete partition accounting with no unowned gaps and no overhang
- `NVRAM_LAYOUT_DBGC_LBA_START >= 4` (protecting both `boot_guard` and `trial_boot`)
- Cross-header agreement with `BOOT_GUARD_SLOT_BYTES` and `BOOT_GUARD_SLOTS` when both headers are included

## 3. Trial-Boot Metadata Record (`"TRLB"`)

Each of the two 4 KiB slots (LBAs `2` and `3`) holds a 64-byte little-endian
record followed by zero padding, written in alternation with FUA (`WRITE(10)`
`FUA=1`):

| Offset | Size | Field | Description |
|---|---|---|---|
| `0` | `4` | `magic` | `"TRLB"` (`0x424C5254` LE) |
| `4` | `4` | `version` | `1` |
| `8` | `4` | `sequence` | Monotonic `u32` (wrap-safe signed delta comparison) |
| `12` | `1` | `state` | `0=IDLE`, `1=PENDING`, `2=CONSUMED`, `3=PROMOTED`, `4=ABORTED` |
| `13` | `1` | `pending` | One-shot flag (`1` iff `state == PENDING`, enforced on decode & store) |
| `14` | `1` | `flags` | Reserved (`0` in v1) |
| `15` | `1` | `reserved0` | Reserved (`0` in v1) |
| `16` | `8` | `sha256_prefix` | First 8 bytes of `BOOT.NEXT.BIN` SHA-256 digest |
| `24` | `4` | `bundle_bytes` | Expected `BOOT.NEXT.BIN` length in bytes |
| `28` | `32` | `reserved` | Must be all zeros in v1 |
| `60` | `4` | `crc32` | IEEE 802.3 CRC-32 (`0xEDB88320`) over bytes `0..59` |

## 4. Trial-Boot State Machine

Implementation: [boot/guard/trial_boot.h](../../boot/guard/trial_boot.h)

```mermaid
stateDiagram-v2
    [*] --> IDLE : Erased / dual corrupt / dual unreadable
    IDLE --> PENDING : trial_boot_arm(sha256_prefix, bundle_bytes)
    PENDING --> CONSUMED : trial_boot_consume_on_boot() [FUA clear pending=0 before XNU]
    PENDING --> ABORTED : trial_boot_abort() [SHA-256 mismatch or cancel]
    CONSUMED --> PROMOTED : trial_boot_promote(sha256_prefix) [after boot-healthy]
    CONSUMED --> ABORTED : trial_boot_abort() [explicit rollback]
    PROMOTED --> PENDING : trial_boot_arm() [next deploy]
    ABORTED --> PENDING : trial_boot_arm() [next deploy]
```

### Failure-Mode Guarantees

- **Consume-before-handoff:** `trial_boot_consume_on_boot()` writes `state=CONSUMED, pending=0` to the alternate slot with FUA **before** returning `TRIAL_BOOT_USE_NEXT`.
- **Fail-closed on I/O error:** If the FUA clear fails, `trial_boot_consume_on_boot()` returns `TRIAL_BOOT_USE_PRIMARY` (`BOOT.BIN`). It never jumps into `BOOT.NEXT.BIN` with `pending=1` still armed.
- **Crash / hang / panic before `boot-healthy`:** Because `pending` is already `0`, the next cold boot automatically selects `BOOT.BIN`. No boot loop is possible.
- **Single-slot corruption:** `trial_boot_load()` falls back to the alternate valid slot; the next write cleanly replaces the corrupt slot.
- **Dual-slot corruption / unreadable:** Falls back safely to `TRIAL_BOOT_USE_PRIMARY` (`BOOT.BIN`) without modifying storage.
- **Defense in depth:** Existing `boot_guard` (`"BGRD"`) consecutive failure counters (`LBAs 0..1`) remain intact as the last-resort fallback.

## 5. `NativeUfs` Boundary Protection

In [drivers/soc/ufs/NativeUfs.cpp](../../drivers/soc/ufs/NativeUfs.cpp) and
[drivers/soc/ufs/RootCommands.h](../../drivers/soc/ufs/RootCommands.h):

- `nvramSlot()` derives `boot_guard` LBAs from `NVRAM_LAYOUT_GUARD_LBA_START`.
- `nvramLogThread()` derives `guardBlocks` from `NVRAM_LAYOUT_DBGC_LBA_START` (`4`),
  caps `totalBlocks <= NVRAM_LAYOUT_DBGC_LBA_COUNT` (`1024`), and refuses to arm
  if `macos_nvram` is too small.
- `hostWriteRangeAllowed()` strictly checks:
  - `dbgc_log` writes lie inside `[gAllowedLog.first + 4, gAllowedLog.first + 1028)`
    AND inside the armed `[gLogRegionFirst, gLogRegionFirst + gLogRegionBlocks)` range.
  - `boot_guard` writes are single-LBA (`blocks == 1`) inside `[gAllowedLog.first + 0, gAllowedLog.first + 2)`.
  - `trial_boot` (LBAs `2..3`) and `reserved` (LBAs `1028..2047`) are **not**
    writable by `DBGC` or arbitrary multi-block writes.
- When `native_ufs_trial_read()` / `native_ufs_trial_write()` are wired in a
  follow-up step, `hostWriteRangeAllowed()` should add an explicit
  `nvram_layout_is_trial_write(lba - gAllowedLog.first, blocks)` clause (single-LBA
  FUA only, never multi-block).

## 6. Design: Bounded BSD Block Devices for `macos_esp` and `macos_nvram`

Future `deploy` and `boot-switch` tooling on macOS needs safe access to
`macos_esp` (to stage `BOOT.NEXT.BIN` and promote it to `BOOT.BIN`) and
`macos_nvram` metadata (to arm/promote/inspect `TRLB` and `BGRD`).

> [!CAUTION]
> **Never expose whole UFS LUN 0 (`/dev/diskN` covering partitions 1..31) as a
> writable BSD block device.** All 31 stock Android partitions (including
> bootloader, modem, calibration, and `super`) must remain unreachable from
> macOS userspace.

### Recommended Architecture

1. **Strict GPT Discovery (`RootLayout.h`)**
   - Look up `macos_esp` by exact GPT label (`"macos_esp"`) and expected EFI
     System Partition type GUID (`C12A7328-F81F-11D2-BA4B-00A0C93EC93B`).
   - Verify non-overlap with all other GPT entries and enforce a maximum
     expected partition size sanity cap.
   - Record immutable `PartitionRange esp` alongside `data` and `nvram`.

2. **Two Separate Bounded `IOBlockStorageDevice` Subclasses (or `NativeUfsBlock` instances)**
   - **`macos_esp` (`NativeUfsEspBlock`)**:
     - Publishes a bounded block device covering **only** `[esp.first, esp.last]`.
     - Read-only by default; writable only when an explicit boot-arg / config
       gate (e.g. `native-ufs-esp-write=1` **and** `NATIVE_UFS_DATA_WRITES=1`)
       is set, with root-only entitlement/BSD permissions.
     - Enforces `hostWriteRangeAllowed()` check: `gAllowedEsp.contains(lba, blocks)`
       using the **physical** LUN 0 LBA translated from the device-relative offset.
     - Rejects `UNMAP` (`0x42`) and any command crossing `[esp.first, esp.last]`.
   - **`macos_nvram` (Prefer IOKit Mailbox over Raw Block Device)**:
     - Prefer extending `ErhaiBootMailbox` with typed properties/selectors for
       `trial-boot` (`arm`, `promote`, `abort`, `status`) backed by
       `native_ufs_trial_read()` / `native_ufs_trial_write()` (single-LBA FUA
       writes only, strictly inside LBAs `2..3`).
     - If a read-only BSD device is desired for `DBGC` log extraction, publish a
       **read-only** `macos_nvram_log` device bounded strictly to
       `[nvram.first + 4, nvram.first + 1027]`, never exposing LBAs `0..3` or
       `1028..2047` for raw userspace writes.

3. **Defense-in-Depth Gating Checklist**
   - Every `WRITE(10)` passes through `hostPrepareTransfer()` -> `hostWriteRangeAllowed()`
     at the lowest UFS UPIU layer (after CDB assembly, before doorbell ring).
   - `gAllowedEsp` and `gAllowedLog` are populated once during GPT validation
     under CRC-32 verification and never mutated afterwards.
   - Runtime GPT CRC re-check (`native_ufs_store_gpt_check()`) runs before
     enabling writes to confirm partition boundaries have not shifted.
   - `docs/PERSIST-SAFETY-CONTRACT.md` invariants remain honored: stock
     partitions 1..31 and `_b` slots are unconditionally denied.

## 7. Verification

Run the ASan/UBSan host unit tests:

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/boot/test_trial_boot.c -o /tmp/test_trial_boot && /tmp/test_trial_boot
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/boot/test_boot_guard.c -o /tmp/test_boot_guard && /tmp/test_boot_guard
```
