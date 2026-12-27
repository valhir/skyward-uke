<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `userland/storage-appex`

Offline patcher and 16K ad-hoc re-signer for macOS 27.3 (`26C5035r`) `Storage.appex` (System Settings -> Storage).

> **No Apple binaries included.** Supply your own `Storage` Mach-O extracted from the pinned macOS 27.3 (`26C5035r`) restore image listed in [`pins/apple.lock.toml`](../../../pins/apple.lock.toml).

## Upstream Attribution & License

- Source: `mccding/UniXNU-xiaomipad6spro` `patches/board/08-board-storage-appex.patch`
- Commit: `242116d15b6a59a606b51a2c4f05ef2c7b4d0ddd`
- License: `BSD-2-Clause-Patent`

## Why

Whole-disk APFS physical stores on tablet ports lack MBR/GPT `partitionChildren`. As a result, `DisksController.fetchDisks()` omits `userVolume` (returning `[]` or only mounted `.dmg` volumes) and overwrites the valid `/System/Volumes/Data` placeholder. Replacing the 4 weak-delegate `bl` call sites in each `arm64e` slice with `mov x0, #0` (`000080d2` LE) preserves the `/System/Volumes/Data` display in System Settings -> Storage.

## `mixed16k` Signing Rule

All binaries patched for the `mixed16k` kernel profile **must** be signed with `--pagesize 16384`. `build-storage-appex.py` defaults to `--pagesize 16384` (overridable via `--pagesize 4096` or `MUYU_PAGE_SIZE=4096`) and verifies the resulting `Page size=` and `CDHash=` with `codesign --verify --strict` and `codesign --display --verbose=4`.

## Usage

Run host unit tests:
```sh
python3 userland/storage-appex/test_storage_appex.py
```

Dry-run against a user-extracted `Storage` binary (fail-closed if any byte differs):
```sh
python3 userland/storage-appex/build-storage-appex.py \
  --input /path/to/Storage.appex/Contents/MacOS/Storage \
  --output /tmp/Storage.patched \
  --dry-run
```

Patch and sign for `mixed16k` (16K page size, preserving entitlements):
```sh
python3 userland/storage-appex/build-storage-appex.py \
  --input /path/to/Storage.appex/Contents/MacOS/Storage \
  --output /tmp/Storage.patched \
  --pagesize 16384 \
  --preserve-entitlements \
  --report /tmp/storage-report.json
```

## Verification Caveat & Coordinator Wiring

- **Hardware / build check required**: Verify all 8 original byte sequences against `muyu`'s exact extracted `26C5035r` `Storage.appex` before staging. `build-storage-appex.py` fails closed on any mismatch or partial patch state.
- **Coordinator wiring**: If enabled, integrate the patched binary and its new `CDHash` into the image overlay and trust cache (`image/trust_gate.py` / `image/apple_trust.py`) for the matching page profile (`4096` vs `16384`). Note that `boards/muyu/board.toml` currently has no `text_fixups` section; do not assume automatic board-file patching without wiring it explicitly.
