<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuCamera — SM8635 (`muyu`, `cliffs`) Camera & Virtual UVC 1.1 Bridge

Clean-room BSD-2-Clause-Patent camera subsystem skeleton, RAW10 → 720p30 YUY2 software ISP,
pure-kernel Virtual UVC 1.1 host controller bridge, and hardened sleep/power controller for
Xiaomi Pad 7 Pro (SM8635 / `muyu`).

## Boot-arg Gating

- Strictly **opt-in**: `muyu-camera=1` (default **`0`**).
- When `muyu-camera=0`, `MuyuCamera::start()` touches no MMIO, casts no RPMh votes,
  probes no buses, and publishes no virtual UVC devices.

## Files & Classes

| File | Purpose |
| --- | --- |
| `MuyuCameraBoard.h` | Verbatim SM8635 (`muyu`, `cliffs`) constants from `live-fdt.dts`: `cam_cc`, `camcc_crmc`, all 8 GDSCs, `cam_cci0`, `qupv3_se8_i2c`, `csiphy1/4`, `csid0/1/2`, `vfe0/1/2`, `csid_lite0/1`, `vfe_lite0/1`, `cam_cpas`, and SMMU SIDs (`0x800` mask `0x20`). |
| `MuyuCameraIsp.h` | Freestanding RAW10 → BT.601 limited-range YUY2/NV12 software ISP with black-level subtraction, 30×16 grid gray-world AWB/AE gain clamping, and 2.2 sRGB gamma LUT. |
| `MuyuCameraCore.h` | State machine (`kOff`/`kPoweringUp`/`kReady`/`kStreaming`/`kSuspended`/`kError`), CCI v2 encoder & timing tables, unified CCI/GENI-I2C `ControlBusOps`, explicit fail-closed sensor ID probe table, CSIPHY/VFE/SMMU helpers, and `CameraPowerController` with sleep GDSC collapse + vote withdrawal + reverse-order error rollback. |
| `MuyuCamera.cpp` | `IOService` class `MuyuCamera` joined to `IOPMrootDomain` via `Sm8750PowerContract`; handles `setPowerState(kOff/kOn)` and exports C bridge APIs. |
| `MuyuUvcProto.h` | Pure-kernel UVC 1.1 Bulk-IN descriptors (182 B config), `computePortAssignments()` (**Port 1 = Rear, Port 2 = Front** for IOKit LIFO default selection), control request handler, and chunk packetizer. |
| `MuyuVirtualUvc.cpp` | Subclasses `AppleUSBHostController` (`MuyuVirtualUvcController`) and `AppleUSBHostPort` (`MuyuVirtualUvcPort`) against generated `OriginalUsbUvcABI.h` (`usb-uvc-26C5035r.json`). |
| `Info.plist` / `MuyuCamera.json` | Kext bundle descriptor (`com.unixnu.driver.MuyuCamera`). |
| `tests/` | ASan/UBSan host unit tests (`camera_isp_host.cpp`, `camera_uvc_host.cpp`, `camera_core_host.cpp`, `run-host-tests.sh`). |

## Verified SM8635 Hardware Facts (`android-live-fdt.dtb` + ODM `sensormodule` metadata)

- `cam_cc`: `0x0ADE0000` (`0x20000`), `camcc_crmc`: `0x0ADDA000` (`0x2000`), `cam_cc_titan_top_gdsc`: `0x0ADF32BC` (`+0x132BC`).
- Active sub-GDSCs: `bps` `+0x10004`, `ipe_0` `+0x10080`, `ife_0` `+0x11004`, `ife_1` `+0x12004`, `ife_2` `+0x12054`, `sfe_0` `+0x13058`, `sfe_1` `+0x130A8`.
- Optional FDT GDSCs (`status = "disabled"`, excluded from active `kGdscTable`): `cam_cc_sbi_gdsc` `0x0ADF00E4` (`+0x100E4`), `cam_cc_sfe_2_gdsc` `0x0ADF30F8` (`+0x130F8`).
- Rear `qcom,cam-sensor0` (`yaw=180, roll=90`): Samsung **`S5KJN1SQ03`** (Qtech wide, actuator `GT9764`, EEPROM `GT24O128E`, flash phandle `0x5db`); `cam_cci0` (`0x0AC15000`, SPI `0x1AA`, master 1, GPIO72/73), `csiphy1` (`0x0ACE6000`, SPI `0x1DE`), MCLK0 GPIO64 (19.2 MHz, `camcc 0x69`), RST GPIO14.
  - Supplies: `vana=2.8V/90mA (pm8010n_l3)`, `vio=1.8V/3mA (pm8010n_l4)`, `vdig=1.05V/290mA (pm8010n_l1)`, `vaf=2.8V/120mA (pm8010n_l7)`, `v_custom1=1.256V/454mA (pmxr2230_s2)`, `bob=3.296V/103mA (pmxr2230_bob)`.
- Front `qcom,cam-sensor1` (`yaw=0, roll=270`, `aon-camera-id=0`): OmniVision **`OV32D40`** (AAC front, `0x20`, EEPROM `P24C64E` at `0x51`, fixed-focus); **`qupv3_se8_i2c`** (`0x00880000`, SPI `0x175`, SDA=GPIO0, SCL=GPIO1), `csiphy4` (`0x0ACEC000`, SPI `0x7A`), MCLK4 GPIO68 (19.2 MHz, `camcc 0x71`), RST GPIO3.
  - Supplies: `vana=2.8V/42mA (pm8010n_l6)`, `vio=1.8V/2mA (pm8010n_l5)`, `vdig=1.2V/67mA (pm8010n_l2)`, `v_custom1=1.256V/454mA (pmxr2230_s2)`, `v_custom2=1.856V/6.34A (pmxr2230_s1)`, `bob=3.296V/103mA (pmxr2230_bob)`.
- `kDefaultProbeTable` remains intentionally empty (`nullptr`) so probing **fails closed** until verified SM8635 chip IDs are confirmed against live register reads.
- SMMU `msm_cam_smmu_ife` (`"ife","sfe"`): `apps_smmu` SID `0x800` mask `0x20`.

## Coordinator Build Registration Notes

Do **not** enable by default. To register `MuyuCamera` in the main build:

1. In `tools/build-support/drivers.py`:
   - Add `'MuyuCamera'` to `MVP_KEXTS` (optional/opt-in).
   - Add a `camera_driver()` builder calling `compile_driver('MuyuCamera', ...)` with sources:
     - `drivers/soc/camera/MuyuCamera.cpp`
     - `drivers/soc/camera/MuyuVirtualUvc.cpp` (requires generating `OriginalUsbUvcABI.h` from `usb-uvc-26C5035r.json` and PAC-verifying vtable slots against the target `IOUSBHostFamily` kernelcache, then stripping `__DATA,__mod_init_func` and globalizing `__GLOBAL__sub_I_MuyuVirtualUvc.cpp`).
   - Include paths: `drivers/soc/camera`, `drivers/common/include`, and the generated ABI header directory.
   - Defines: `U:TARGET_OS_OSX`, `TARGET_OS_OSX=1`.
   - Descriptor: `drivers/soc/camera/MuyuCamera.json`.
2. Wire the weak symbol `int muyu_camera_mm_vote(uint32_t voteBit, uint32_t levelOrOn)` to `Sm8750MmVotes` (`SM8750_MM_CAMERA`, tag `0x43414D31` / `"CAM1"`) for `MMCX`/`MXC`/`MM1` plus the board's `MM0` BCM vote.
3. Add `MuyuCamera` to the KC build list in `tools/boot/boot-build-kc.py` when ready for opt-in device bring-up with `muyu-camera=1`.

## Sleep / Power Hardening

- On `setPowerState(kOff)` (`Sm8750PowerContract`):
  1. Quiesce Bulk-IN streaming (`muyu_uvc_suspend()`), abort pending pipe requests.
  2. Stop active camera sensors, assert `RESET_N` low, gate MCLK0/MCLK4.
  3. Collapse sub-GDSCs in reverse dependency order (`sfe_1` → `sfe_0` → `ife_2` → `ife_1` → `ife_0` → `ipe_0` → `bps`).
  4. Collapse `cam_cc_titan_top_gdsc` (`+0x132BC`).
  5. Withdraw `MM1`, `MM0`, `MXC`, `MMCX` votes in reverse order (leaving sibling clients such as `SM8750_MM_VIDEO` untouched via `Sm8750MmVotes`).
- On any failure during power-up or sleep, `CameraPowerController` rolls back in reverse order and **never** drops rail votes while any GDSC remains uncollapsed.

## Running Offline Host Tests

```sh
./drivers/soc/camera/tests/run-host-tests.sh
```
