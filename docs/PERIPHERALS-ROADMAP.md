<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SM8635 (`muyu`) Peripherals Roadmap

Audit against live `muyu-live-fdt.dtb`, `boards/muyu/board.toml`, and reference `erhai-full` (SM8750, mechanism only — zero GPL code copied).

## 1. ALS (Auto-Brightness) & Accelerometer (Auto-Rotate)

On both `muyu` (SM8635 `cliffs`) and `erhai` (SM8750), **neither ALS nor accelerometer is attached to AP GENI I2C**. All four `status = "ok"` AP GENI I2C buses on `muyu` are already assigned:

| Bus | `reg` | Child device | Role |
|-----|-------|--------------|------|
| `i2c@a80000` | `0xa80000` | `wcd939x_i2c@e` | Audio/USB-C mux |
| `i2c@a8c000` | `0xa8c000` | `nanosic@4c` (`nanosic,803`) | Pogo keyboard MCU (IRQ GPIO116, RST 127, STS 128, SLP 98) |
| `i2c@88c000` | `0x88c000` | `aw882xx_smartpa@34` | Speaker amp |
| `i2c@890000` | `0x890000` | `ntag@57` (`fm,fm19511`) | NFC/tag |

Physical ALS and IMU therefore sit behind the **ADSP/SSC SLPI hub** (QMI/SNS service 400 over GLINK/QRTR, requiring a sensor pack + FastRPC/compute-cb listener like `erhai`'s `Sm8750Sensors` + `Sm8750Rotate`):

| Entry | `muyu` (SM8635 `cliffs` live FDT) | `erhai` (SM8750 `board.toml`) |
|-------|----------------------------------|-------------------------------|
| ADSP remoteproc | `remoteproc-adsp@03000000` (`qcom,cliffs-adsp-pas`) | SM8750 ADSP PAS |
| GLINK edge | `glink-edge` (`lpass`, `remote-pid=2`, `transport="smem"`, `mboxes=<0x17b 3 0>`) | same transport class |
| `adspslpi_region` | `0x9d400000` (69 MiB) | `0x9ee00000` (80.5 MiB) |
| `q6_adsp_dtb_region` | `0xa1900000` (512 KiB) | `0x9ed80000` (512 KiB) |
| `adsp_mhi_region` | `0x81f00000` (128 KiB) | `0x82380000` (128 KiB) |
| `llcc_lpi_region` | `0xff800000` (3.5 MiB) | `0xff800000` (8 MiB) |
| FastRPC `compute_cb3` | `iommus = <0x129 0xc03 0x00>` (SID `0xc03`) | `context_bank=3`, `stream_groups=[[0x1003,0x80],[0x1043,0x20]]` |
| Hall / lid sensors | `xiaomi_hall`: `lid_hall` GPIO99 (`0x63`), `table_hall` GPIO100 (`0x64`) | separate Hall/cover GPIO |
| SPMI / SDAM | `qcom,spmi@c42d000`, `c432000`; `pmk8550@0/sdam@7100` (PPID `0x071`, `restart@48`, Stage 0 `+0x4a`, stage `+0x70`) | `pmk8550` SDAM2 |

**Next steps**:
1. Extract sensor pack & verify `sensors.qti` / `bmi*`/`stk*`/`ltr*` SUIDs and mount matrix from Android vendor dump (never reuse `erhai`'s `bmi3x0`/`stk3b6x`/`mxg4300` matrix blindly).
2. Port clean-room QMI/SNS client bound to `muyu` reserved-memory bases and `compute_cb3` SID `0xc03` (gated behind boot-arg, zero polling).
3. Wire ALS lux → `PianoBacklight` curve (with user override) and accel orientation → `IOMFB`/display rotation daemon.

## 2. OSK (On-Screen Keyboard)

- Reference mechanism (`erhai` `userland/osk/OskPolicy.h`): LaunchAgent watches `IOHIDDevice` external keyboards (`PrimaryUsagePage=0x01`, `PrimaryUsage=0x06`, ignoring `Built-In` and `Virtual` transports) plus pogo-cover attach state; automatically enables/hides macOS Accessibility Keyboard unless Switch Control is active.
- **`muyu` gap & plan**:
  - `muyu` uses `nanosic,803` on `i2c@a8c000` (`nanosic@4c`) rather than OnePlus `0x22d9:0x3869` Serial cover.
  - Exclude built-in/virtual HID keyboards and `nanosic@4c` cover-detached state; read `lid_hall` (GPIO99) / `table_hall` (GPIO100) only once a Hall/cover kext publishes attach state.
  - Reuse the exact state-machine policy in a clean-room `userland/osk/` LaunchAgent (zero polling, pure event notifications + C host tests).

## 3. SMC `CHLS` Charge Limit & macOS Low Power Mode

- **Charge limit status**:
  - `drivers/soc/power/MuyuChargePolicy.h` already implements pure C++20 QTI BATTMGR charge policy (`chargeLimitPct` 20–99%, 5% hysteresis, `chargeCapMa` 500–12300 mA from live-fdt `mi,thermal`, `inputSuspend`, `MuyuPowerSource` exports `MuyuChargeLimit`/`MuyuChargeHold`/`MuyuInputSuspend`).
  - **Missing**: `AppleSMC` / `AppleSMCClient` endpoint serving `CHLS` (selector 2, `READ_KEYINFO`/`READ_BYTES`/`WRITE_BYTES`, entitlement-gated to platform binaries holding `com.apple.private.iokit.soc-limit` and `com.apple.private.applesmc.user-access`, matching `erhai` `AppleSMCBridge.cpp`).
  - **Action**: Add clean-room `AppleSMC` `CHLS` bridge routing writes directly to `MuyuChargePolicy` (`chargeLimitPct` 0 or 55–100%, clamping/validating `MuyuChargePolicy`'s 20–99% contract), exposing `CHLS` to `powerd` and macOS Battery settings.
- **Low Power Mode status**:
  - `userland/power-bridge/muyu-power-bridge.m` already listens zero-poll on `com.apple.system.lowpowermode`, `highpowermode`, `IOPS`, and `Misc.Boot.Profile`, targeting `kern.muyu_power_mode` (`0=auto, 1=low, 2=high`).
  - **Missing**: kernel/kext handler registering `kern.muyu_power_mode` (`status=enoent` today) and connecting it to `MuyuThermal` governor caps + `MuyuControl` profile readout.
  - **Action**: Register `kern.muyu_power_mode` in `MuyuThermal` so macOS Low Power Mode immediately shifts CPU/GPU/display budgets without rebooting; keep `muyu-config profile` for boot-time persistence.
