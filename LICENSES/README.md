<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# LICENSES Index

This directory collects verbatim copies of license texts already present in this repository, corresponding to the component index in [`NOTICE`](../NOTICE). The repository's default license remains [`LICENSE`](../LICENSE) (`BSD-2-Clause-Patent`).

## Verbatim License Texts Copied from In-Tree Files

| File | SPDX Identifier | Source In-Tree File |
| --- | --- | --- |
| [`BSD-2-Clause-Patent.txt`](BSD-2-Clause-Patent.txt) | `BSD-2-Clause-Patent` | [`LICENSE`](../LICENSE) |
| [`BSD-2-Clause.txt`](BSD-2-Clause.txt) | `BSD-2-Clause` | [`drivers/soc/ufs/LICENSE`](../drivers/soc/ufs/LICENSE) |
| [`BSD-3-Clause.txt`](BSD-3-Clause.txt) | `BSD-3-Clause` | [`userland/audio-mic-ns/third_party/rnnoise/COPYING`](../userland/audio-mic-ns/third_party/rnnoise/COPYING) |
| [`MIT.txt`](MIT.txt) | `MIT` | [`tools/bench/metal-probes/LICENSE`](../tools/bench/metal-probes/LICENSE) |
| [`Apache-2.0.txt`](Apache-2.0.txt) | `Apache-2.0` | [`drivers/board/muyu/touch/LICENSE`](../drivers/board/muyu/touch/LICENSE) |

## Licenses Referenced by `NOTICE` Without a Standalone In-Tree Full Text

Per-component notices and `.license` sidecars remain authoritative. Full texts are not synthesized here:

- **`GPL-2.0-only` / `GPL-2.0-or-later`**: see [`NOTICE`](../NOTICE), `image/packed_ramdisk.py.license`, `image/apfs_vm.py`, `image/patches/*.license`, and `drivers/board/muyu/audio/capture/Wcd9395.cpp`.
- **`OFL-1.1`**: embedded font glyph data in `firmware/boot-manager/generated/PickerAssets.h` (see [`NOTICE`](../NOTICE)).
- **`APSL-1.1` / `APSL-2.0`**: headers under `drivers/common/network/include/` and matching `.license` sidecars (see [`NOTICE`](../NOTICE)).
- **Component-specific exception notices**: `drivers/soc/adsp/LICENSE`, `drivers/soc/usb/host/spmi/LICENSE`, `drivers/soc/video/PianoVideo/LICENSE`, `drivers/soc/video/PianoVideo/vt/LICENSE`, `drivers/soc/display/NativeGopDisplay/LICENSE`, and `userland/battery-limit/LICENSE`.
- **External build-time inputs (not vendored)**: pinned in [`pins/mesa.lock.toml`](../pins/mesa.lock.toml) (`MIT`), [`pins/metal-compiler.lock.toml`](../pins/metal-compiler.lock.toml) (`Apache-2.0 WITH LLVM-exception`), and [`pins/native-metal-v2.lock.toml`](../pins/native-metal-v2.lock.toml).
