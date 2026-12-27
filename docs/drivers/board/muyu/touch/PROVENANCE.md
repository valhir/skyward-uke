<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Provenance and Per-File License Boundaries (`MuyuTouch`)

Mixed-origin touch driver stack assembled for Xiaomi Pad 7 Pro (`muyu`, SM8635, NT36532E).

## 1. MuyuTouch macOS driver, GENI SPI, SMMU, HID, and tests
- **License**: `BSD-2-Clause-Patent`
- **Sources**:
  - `yehua123-oos/UniXNU-muyu` (`NativeNovatekTouch` / `GeniSpi`)
  - `lenzhang/UniXNU-xiaomipad8pro@ba3f4c833e93e47a319d8a6668f6b2baf06d4311` (`package/PianoTouch/TouchNative.h`)
  - `onepluspad-2pro-macos` (`TouchScreenHid.h`)
  - `PianoDwc3` / `Sm8750Platform` (`SmmuStream.h`)
- **Paths**:
  - `.clang-format`
  - `GeniSpi.c`, `GeniSpi.h`
  - `MuyuTouch.cpp`, `MuyuTouch.json`
  - `SmmuStream.h`, `TouchHelpers.h`, `TouchNative.h`, `TouchScreenHid.h`
  - `tests/muyu-touch-adversarial.cpp`

## 2. Novatek NT36532E protocol and THP matrix core
- **License**: `Apache-2.0`
- **Sources**:
  - `ianchb/xiaomi-sheng-thp` (`Apache-2.0`; constants, axis tables, frame layout)
  - Linux `drivers/input/touchscreen/nt36532e` (register/protocol facts only; no code copied)
- **Paths**:
  - `NvtProtocol.c`, `NvtProtocol.h`
  - `NvtTouchCore.c`, `NvtTouchCore.h`
  - `LICENSE`, `NOTICE`

## 3. `muyu` board constants
- **License**: `MIT`
- **Sources**:
  - `MiCode/Xiaomi_Kernel_OpenSource` (`muyu-v-oss`: `gcc-cliffs.c`, `pinctrl-cliffs.c`, `pinctrl-msm.c`) + device live DTB
- **Paths**:
  - `TouchBoardMuyu.h`
