# SM8635 (`muyu`) Battery Telemetry & Charging Management (`drivers/soc/power/`)

Native macOS 27 battery telemetry and charging management for Xiaomi Pad 7 Pro (`muyu`, SM8635 `cliffs`, PM7550BA + ADSP `charger_pd`).

## Architecture

`MuyuPower` matches `IOPlatformExpertDevice` independently of USB. It owns the PMIC multiplexer, battery policy and `AppleSmartBattery`. [MuyuAdspCore](../../../../drivers/soc/adsp/) owns the DSP, GLINK and the audio transport. Both the new service and the legacy `PianoUsbHost` provider expose `muyu-power-status` when power is enabled.

For a RAM-only comparison keep the same KC, seed, trust cache and `muyu-power=2`. Change only `piano-usbhost=6` to `piano-usbhost=0`. The compatibility provider may still exist for audio and legacy properties. Check that no USB host worker or xHCI controller starts. After the power delay check for `AppleSmartBattery` under `MuyuPower`, changing adapter status on cable insertion/removal, and valid capacity/current samples. Use `muyu-power=1` for read-only telemetry and `0` to disable BATTMGR. Earlier device results below predate this split.


| Component | Path | Responsibility |
|---|---|---|
| BATTMGR GLINK codec | `protocol/BatteryBattmgr.c`, `BatteryBattmgr.h`, `BatteryText.h` | Owner `0x800a` (`32778`) codec, `PbmLayoutQti` / `PbmLayoutOplus` probe detection, safe QTI-only write gating |
| Telemetry & Reserve | `MuyuPowerValues.h` | 1S2P dual-parallel pack (~8850 mAh combined, single-cell 2.5 V - 4.8 V) validation, current-sign auto-detection, `AdapterDetails` classification, `PowerTelemetryData`, low-battery / weak-adapter `Reserve` policy |
| Charging Policy | `MuyuChargePolicy.h` | Opt-in SoC charge limit with 5% hysteresis (`20..99%`), charge current cap (`500..12300 mA`), USB input suspend, Xiaomi OEM fast-charge unlock (`0x50`/`0x51`), UCSI DR_SWAP, SVID `0x2717` PD VDM handshake, baseline capture & graceful stop cleanup |
| Protocol Client | `MuyuBattmgrClient.h` | Bridges `PmicGlinkUcsi` (`PMIC_RTR_ADSP_APPS`) with `PbmState`, UCSI port hints, and `MuyuChargePolicy` |
| IOKit Publisher | `MuyuPowerSource.cpp`, `MuyuPowerSource.h` | Publishes `AppleSmartBattery` (`IOPMPowerSource`) for `powerd` and menu-bar battery status |
| Host Tests | `tests/` | 4 standalone ASan/UBSan C++20 offline test suites |

## Hardware Facts (`live-fdt.dts`, `dumpsys-battery.txt`, Stage 1 `device-verified`)

- **PMIC / GLINK**: `qcom,pmic_glink` on `PMIC_RTR_ADSP_APPS` (`msm/adsp/charger_pd`), `pm7550ba@7`, parallel charge pumps `smb1393@34` / `@35`.
- **Battery Pack**: 1S2P dual-parallel Li-poly pack (~8850 mAh combined, single-cell 2.5 V - 4.8 V, `4.41 V` / `7963 mAh` @ 99% observed, `mi,cycle_volt` up to `4530 mV`, `qcom,shutdown-voltage = 3150 mV`, `mi,thermal` 16-level table `12300..500 mA`).
- **Stage 1 Live Verification (`muyu-power=1`, 2026-12-14, RAM boot on `<target-unit>`)**:
  - ADSP ready in `218 ms`, `PbmLayoutQti` auto-detected on cycle 1 (`err=0`, `to=0` across 333+ replies).
  - Live BATTMGR properties matched Android `/sys/class/power_supply/{battery,usb}/uevent` 1:1 (`st`, `cap=4300`, `vbat=3852..3834 mV`, `ibat` DischargePositive, `temp=3030..3040` centi-°C, `cc=3381 mAh`, `des=8850 mAh`, `full=8221 mAh`, `bcyc=70`, `uon=1`, `icl=1200000 uA`, `uadap=6` USB PD).
  - Confirmed `PbmChargeLimit` (`prop 10`) = `0` and `PbmChargeLimitMax` (`prop 11`) = `15` (thermal mitigation level index `0..15` mapping to `mi,thermal`, not raw uA); `MuyuChargePolicy` auto-detects `clmax <= 64` as thermal-index mode (`15` for hold, `mi,thermal` index for `muyu-charge-ma`, `0` to unthrottle) while `USB_INPUT_CURR_LIMIT` (`prop 5`) operates in microamperes (`0` suspend / `0xffffffff` unrestricted).

- **Stage 2 Live Verification (`muyu-power=2`, 2026-12-14, RAM boot on `<target-unit>`)**:
  - Booted `muyu-power=2 muyu-power-delay=10 muyu-charge-ma=3000 muyu-power-selftest=1` (`power-stage2-xnu.log`, 118,023 B, `0` panics, `0` ADSP FATAL, `NativeRamBlock` state `7` kept): ADSP ready in `223 ms`, `PbmLayoutQti`, `thermalIndexMode=1` (`clmax=15`), `41` cycles (`err=0`, `to=0` across `784+` replies).
  - Verified `7/7` BATTMGR SET writes (`res=0`, `ref=0`) with automatic post-write GET readback: `muyu-charge-ma=3000` -> index `10` (`clim=10`), `set_charge_cap_ma(5000)` -> index `7` (`clim=7`), `set_input_suspend(true/false)` -> `USB_INPUT_CURR_LIMIT` `0` / `0xffffffff` (`res=0`; `rawIcl` stays `0` while UCSI acts as PD DFP provider and `uon=0`), `set_charge_cap_ma(0)` -> `0` (`clim=0`), `set_charge_cap_ma(1500)` -> index `13` (`clim=13`), and `beginStop()` restored baseline `0` (`pending=0`).
  - Post-boot Android `_a` confirmed `POWER_SUPPLY_CHARGE_CONTROL_LIMIT=0`, `POWER_SUPPLY_STATUS=Charging`, `POWER_SUPPLY_ONLINE=1`, `POWER_SUPPLY_INPUT_CURRENT_LIMIT=1200000`.
- **Stage 3 Live Verification (Xiaomi Fast-Charge Unlock & VDM, `muyu-power=2`, 2026-12-14, RAM boot on `<target-unit>`)**:
  - Verified Xiaomi OEM `0x50`/`0x51` unlock (`authentic=1`, `slave_authentic=1`), automatic UCSI `SET_UOR(DFP)` data-role swap, and 10-step Xiaomi SVID `0x2717` PD VDM handshake (`15/15` SETs `res=0`, `err=0`, `to=0` across `3499+` GLINK replies in `macos_nvram` DBGC log).
  - Charge-pump direct charging unlocked `imax=6100 mA` / `icl=6100 mA` (`vbus=8.813 V`, `vbat=4.155 V`, net battery `ibat=9540 mA` at 50% SoC, ~40W battery / ~48W input; sustained `8.663 V` / `6685 mA` at 51% SoC).

## Boot Arguments (Default Active: `muyu-power=2`)

- `muyu-power=0|1|2`:
  - `0`: Disabled (inert; preserves non-power behavior).
  - `1`: Read-only battery telemetry + `AppleSmartBattery` publication (no charger writes). Works standalone (`piano-usbhost=0 muyu-power=1`) or alongside USB host (`piano-usbhost=6 muyu-power=1`).
  - `2` (default): Telemetry + active charging management + Xiaomi OEM fast-charge unlock (`0x50`/`0x51` + SVID `0x2717` PD VDM handshake).
- `muyu-power-delay=S` (default `10`, max `600`): Delay before ADSP startup in power-only mode (`piano-usbhost=0`).
- `muyu-charge-limit=N` (`0` or `20..99`, default `0`): Stop charging at `N%` and resume at `(N - 5)%` (requires `muyu-power=2`).
- `muyu-charge-ma=N` (`0` or `500..12300`, default `0`): Cap charge current to `N mA` (requires `muyu-power=2`).
- `muyu-power-current-sign=0|1|2` (default `1`): raw GLINK `PbmCurrent` polarity (same as Linux `power_supply` sysfs on `muyu`; `muyu-power-status` prints converted `AppleSmartBattery` polarity, `+` charging / `-` discharging). `0` auto-detect from `PbmStatus` + `>=50 mA` current, `1` discharge-positive (QTI standard, verified on `muyu` `winZ6` & stock Android `current_now`), `2` charge-positive.
- `muyu-power-emergency=0|1` (default `0`): Opt-in `kIOPMPowerEmergency` notification at critical level (`<=2%`).
- `muyu-power-selftest=0|1` (default `0`): Opt-in Stage 2 active charging write/readback/restore verification sequence (requires `muyu-power=2`).

## Runtime Properties (`MuyuPower` and legacy `PianoUsbHost::setProperties`)

- `muyu-charge-limit` (`0` or `20..99`, requires `muyu-power=2`)
- `muyu-charge-ma` (`0` or `500..12300`, requires `muyu-power=2`)
- `muyu-input-suspend` (`0|1`, requires `muyu-power=2`)
- `muyu-power-refresh` (`1`, triggers immediate refresh)

## Offline Verification

```sh
drivers/soc/power/tests/run-host-tests.sh
drivers/soc/usb/host/tests/run-host-tests.sh
python3 tools/build collection --output ../muyu-build --inputs ../muyu-inputs
```

PMIC die temperature remains unavailable to MuyuPowerSource. The device-tree ADC labels are discovery leads only. Follow [the read-only probe plan](PMIC-DIE-READONLY-PROBE.md) before adding a provider. Never guess SPMI addresses or reuse battery temperature as die telemetry.
