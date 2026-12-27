<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Graphics Stack Overview

Xiaomi Pad 7 Pro (`muyu`) pairs a Qualcomm **Adreno 735** GPU (`chip_id = 0x43030b00`, `gen7_11_0`) with a dual-DSI DSC **DPU** display pipeline (`3200×2136`, [`drivers/display`](drivers/soc/display/README.md)). Unverified SM8635 hardware details remain marked `待对照 muyu 实时 FDT/厂商模块核实`.

## Userland Metal Implementations

| Stack | Path | Role | Pinned Inputs & Patches | Build Entry |
| --- | --- | --- | --- | --- |
| **TurnipMetal** | [`userland/metal/`](../userland/metal/) | **Default** userland Metal driver (`TurnipMetal.bundle` + `libAdrenoCompiler.dylib`), ported from `erhai` `v0.15.0` (`c5dee36`) | Mesa `410402205e` ([`pins/mesa.lock.toml`](../pins/mesa.lock.toml), `31` MIT patches in `userland/metal/mesa/series`) + LLVM `21.1.8` ([`pins/metal-compiler.lock.toml`](../pins/metal-compiler.lock.toml)) | [`userland/metal/build-macos.py`](../userland/metal/build-macos.py) |
| **NativeMetal V2** | [`userland/native-metal-v2/`](../userland/native-metal-v2/) | **Fallback / comparison** zero-Vulkan `AIR -> NIR -> IR3 -> PM4` patch queue | `UniXNU/NativeMetal` `7b8620cb` + Mesa `85fda3b3` ([`pins/native-metal-v2.lock.toml`](../pins/native-metal-v2.lock.toml), `23` NativeMetal patches + `9` Mesa `ir3` patches) | [`tools/build-native-metal-v2.py`](../tools/build-native-metal-v2.py) |

See [`userland/native-metal-v2/README.md`](userland/native-metal-v2/README.md) for the NativeMetal V2 patch inventory and [`plans/GPU-NATIVEMETAL-V2.md`](plans/GPU-NATIVEMETAL-V2.md) for full adaptation history, A735 parameters, and validation notes.

## Kernel & Shared Contracts

- **Shared ABI contracts (L0, frozen from `erhai` `c5dee36`)**: [`drivers/soc/gpu/gpu_abi.h`](../drivers/soc/gpu/gpu_abi.h), [`drivers/soc/gpu/GpuFrame.h`](../drivers/soc/gpu/GpuFrame.h), and [`drivers/common/include/SurfacePixels.h`](../drivers/common/include/SurfacePixels.h).
- **TurnipMetal kernel bridge & core**: `drivers/soc/gpu/core/`, `drivers/soc/gpu/kits/ArmSmmu4K/`, `drivers/soc/gpu/package/MuyuGpuGovernor.h`, and `drivers/soc/gpu/package/MuyuGpuTurnipBridge.{h,cpp}` (plus `MuyuGpuTurnipRings.h`).
- **Adreno740 KMD fork (for NativeMetal V2 / dual-ring sync)**: `drivers/soc/gpu/drivers/Adreno740/` (upstream provenance in [`ORIGIN.toml`](../drivers/soc/gpu/drivers/Adreno740/ORIGIN.toml)).
- **Display & scanout**: `drivers/soc/display/NativeGopDisplay/` and `drivers/soc/display/PianoDpu/` (documented in [`drivers/soc/display/README.md`](drivers/soc/display/README.md)).

## Related Documents

- [`ARCHITECTURE.md`](ARCHITECTURE.md) — Three-layer repo map and naming prefixes
- [`plans/GPU-NATIVEMETAL-V2.md`](plans/GPU-NATIVEMETAL-V2.md) — NativeMetal V2 bring-up and regression record
- [`userland/native-metal-v2/README.md`](userland/native-metal-v2/README.md) — NativeMetal V2 patch queue index
- [`known-issues.md`](known-issues.md) — Current display, UBWC4, and cursor caveats
