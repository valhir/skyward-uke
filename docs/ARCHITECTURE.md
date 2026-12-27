<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Architecture

`xiaomipad7pro-macos` targets **Xiaomi Pad 7 Pro (`muyu`, Qualcomm SM8635 / `cliffs`, Adreno 735)** running macOS 27.3 / XNU `12377.121.6` (default **`mixed16k` / 16 KiB** CPU page size with 4 KiB peripheral SMMU/DMA granules; `--page-profile 4k` remains available as an explicit fallback). Unverified SM8635 hardware details remain marked `待对照 muyu 实时 FDT/厂商模块核实`.

## Three-Layer Ownership (`layers.toml`)

Every git-tracked file belongs to exactly one layer validated by `python3 -B tools/checks/check-layers.py --strict` against [`layers.toml`](../layers.toml):

| Layer | Responsibility | Key Paths |
| --- | --- | --- |
| **L0** | Upstream-derived code pinned to specific commits, with optional local patch queues | `kernel/patches/`, `kernel/config/`, `boot/patches/`, `image/patches/`, `drivers/common/{crypto,network,platform,block-io,boot-mailbox,include,log,policy,privilege,ramblock,smmu}/`, `drivers/soc/gpu/{drivers/Adreno740,core,kits/ArmSmmu4K,gpu_abi.h,GpuFrame.h}/`, `drivers/soc/usb/host/PianoDwc3/`, `userland/metal/`, `userland/native-metal-v2/`, `tools/{k27,k273}/`, `pins/` |
| **L1** | SM8635 SoC shared layer (drivers, boot handoff, UEFI/firmware glue) | `drivers/soc/`, `drivers/common/{hid,power}/`, `boot/{adt,darwin,diagnostic,guard,menu,stage0}/`, `firmware/{boot-manager,diagnostic,ufs-loader}/` |
| **L2** | `muyu` device-specific layer, board configs, volume builders, docs, tests, and CI tools | `boards/muyu/`, `drivers/board/muyu/`, `drivers/common/{MuyuDevProxy,config}/`, `firmware/muyu/`, `image/`, `userland/` (other services), `tools/`, `tests/`, `docs/`, `LICENSES/`, root metadata |

Reference-only upstreams tracked in `layers.toml` (`Ath12kWifi`, `QcaBluetooth`, `UniXNU-sheng`) are used strictly for design comparison and selective cherry-picking, never as drop-in replacements.

## Graphics Stacks

The repository maintains two userland Metal implementations alongside the shared Adreno 735 kernel stack — see [`GRAPHICS.md`](GRAPHICS.md) for full details:

- **TurnipMetal (`userland/metal/`, default)**: Ported from `erhai` (`v0.15.0` `c5dee36`), built natively via [`userland/metal/build-macos.py`](../userland/metal/build-macos.py) against pinned Mesa `410402205e` (`31` MIT patches) and LLVM `21.1.8`, paired with `drivers/soc/gpu/core/` and `drivers/soc/gpu/package/MuyuGpuTurnipBridge.{h,cpp}`.
- **NativeMetal V2 (`userland/native-metal-v2/`, fallback / comparison)**: Patch queue (`23` NativeMetal patches + `9` Mesa `ir3` patches) built via [`tools/build-native-metal-v2.py`](../tools/build-native-metal-v2.py) for `AIR -> NIR -> IR3 -> PM4` zero-Vulkan comparison and historical validation; see [`plans/GPU-NATIVEMETAL-V2.md`](plans/GPU-NATIVEMETAL-V2.md).

## Historical Naming Prefixes

Several driver directories and headers retain upstream origin prefixes intentionally so source file paths and build descriptors remain stable (no mass renames):

| Prefix | Origin | Examples in This Tree |
| --- | --- | --- |
| `Piano*` | Imported from `lenzhang/UniXNU-xiaomipad8pro` (SM8750, codename `piano`) | `PianoDwc3`, `PianoUsbHost`, `PianoXhciHost`, `PianoWifi`, `PianoVideo`, `PianoInput`, `PianoNullEthernet`, `PianoGpuQualificationDisplay.h` |
| `Sm8750*` | Shared SM8750/SM8635 platform contracts & drivers from `erhai` / `piano` lineage | `Sm8750Policy`, `Sm8750Bluetooth`, `Sm8750PowerContract.h`, `Sm8750ScmLock.h`, `Sm8750Spmi.h`, `Sm8750SmmuLock.*` |
| `Sheng*` | Derived from `UniXNU/UniXNU-sheng` (SM8550, codename `sheng`) | `ShengGmu.*`, `ShengGmuCommandDb.*`, `ShengGmuVotes.*` |
| `Erhai*` | Ported from `yzddmr6/onepluspad-2pro-macos` (codename `erhai`) | `ErhaiBootMailbox`, `ErhaiBtHciShim.h`, `ErhaiBtUartIrq.h` |
| `Muyu*` | Native Xiaomi Pad 7 Pro (`muyu` / SM8635) implementations and board glue | `MuyuAudio`, `MuyuBacklight`, `MuyuKeyboard`, `MuyuSensors`, `MuyuTouch`, `MuyuDevProxy`, `MuyuGpuGovernor.h`, `MuyuGpuTurnipBridge.*` |

## Active Board Profiles (`boards/muyu/profiles/`)

| Profile | Boot-args Size | Console | `piano-sleep-max` | Notes |
| --- | --- | --- | --- | --- |
| `winZ38-16k-daily.plist` | 924 B | verbose | `3600` | `gdsc-sleep=0`, perf |
| `winZ38-16k-ufs-gdsc-m5.plist` | 967 B | verbose | `45` | `gdsc-sleep=1 mask=5`, perf |
| `winZ39-16k-daily-quiet.plist` | 738 B | quiet | `3600` | perf; checked by `tools/checks/check-bootargs-len.py` |
| `winZ40-16k-daily-quiet.plist` | 699 B | quiet | `3600` | perf; checked by `tools/checks/check-bootargs-len.py` |
| `winZ53-16k-daily-quiet.plist` | 723 B | quiet | `86400` | perf; checked by `check-bootargs-len.py` & `test_project_links.py` |

Older profiles live under `boards/muyu/profiles/archive/`.

## Related Documents

- [`BOOT-CHAIN.md`](BOOT-CHAIN.md) — UEFI, Stage 0 mailbox, and Darwin handoff
- [`GRAPHICS.md`](GRAPHICS.md) — TurnipMetal vs NativeMetal V2 and GPU/display boundaries
- [`BUILDING.md`](BUILDING.md) / [`INSTALL.md`](INSTALL.md) — Offline build and pure-RAM boot workflow
- [`drivers/README.md`](drivers/README.md) — Driver directory layout
- [`plans/UPSTREAM-SYNC.md`](plans/UPSTREAM-SYNC.md) — Upstream fork points and sync policy
- [`plans/DRIVER-REFACTOR-PLAN.md`](plans/DRIVER-REFACTOR-PLAN.md) — Staged driver refactor plan
