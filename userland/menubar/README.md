<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `MuyuControl` Menu-Bar Utility

Lightweight, clean-room BSD-2-Clause-Patent menu-bar utility for Xiaomi Pad 7 Pro (`muyu` / SM8635).
Uses a zero-polling default (refreshes on menu open and `IOPS` power-source events; optional coalesced timer via `--interval <sec>`).

## Telemetry Readout
- **SoC / CPU / GPU / DDR / PMIC temp (°C)**: `machdep.muyu_thermal` (`soc`, `cpu`, `gpu`, `ddr`, `pmic`, deci-°C)
- **CPU 3E/4P/1S clocks & busy**: `machdep.muyu_thermal` (`live_MHz`, `request_MHz`, `busy_valid`, `busy_pct`)
- **GPU Adreno 735 ceiling**: `machdep.muyu_gpu_max_mhz` (`0` = uncapped `1100 MHz`) + `gpuCap`
- **Display refresh & brightness**: `PianoDpu` (`piano-dpu-refresh-hz` / `piano-dpu-refresh-mhz`) + `ErhaiBacklight` (`IODisplayParameters/brightness`, codes `17..2047`)
- **Persistence status**: `NativeRamBlock` (`DataStoreDirect`, `DataStoreState`, `DataStoreRequiredBlocks`, `DataStoreUnavailable`); shows `[RAM]` in menu-bar title on volatile RAM fallback
- **SystemLoad (mW)**: `AppleSmartBattery` `PowerTelemetryData.SystemLoad` (fallback: `machdep.muyu_thermal` `load_mW`)
- **Battery (%/mV/AC)**: `AppleSmartBattery` `CurrentCapacity`, `Voltage`, `ExternalConnected` (fallback: `percent`/`ac` from `machdep.muyu_thermal`)
- **l3-off%**: `machdep.piano_cpuidle_raw` delta (fallback: `machdep.piano_cpuidle` text residency)
- **Wi-Fi MBI**: `machdep.piano_wifi_irq_stats` (`irqs`, `empty`, `msi_mode`)
- **Active profile**: `machdep.muyu_thermal` `profile` (`Performance` / `Balanced` / `Battery`)

## One-Click Actions
- **GPU Freq Cap**: set `machdep.muyu_gpu_max_mhz` (`0` uncapped `1100 MHz`, `1000`, `900`, `835`, `684`, `500`, `353` MHz)
- **Lock Auto-Rotation**: toggle user-domain `CFPreferences` `org.muyu.rotate` key `Locked` and post distributed notification `org.muyu.rotate.prefs` (observed by `muyu-rotate`)
- **Rotate Manually**: `/usr/local/libexec/muyu-rotate --rotate <0|90|180|270>`
- **Toggle Touch Keyboard**: post distributed notification `org.muyu.touchkeyboard.toggle`
- **Reboot to Boot Menu**: `ErhaiBootMailbox` `request-next=menu` (`STAGE0_ID_MENU=4`, pair `0x04,0xfb`) + `loginwindow` restart (confirmed via modal alert)
- **Reboot to Android**: `ErhaiBootMailbox` `request-next=android` (`STAGE0_ID_ANDROID=1`, pair `0x01,0xfe`) + `loginwindow` restart (confirmed via modal alert)
- **Reboot to Fastboot**: `ErhaiBootMailbox` `request-next=fastboot` (`STAGE0_ID_FASTBOOT=5`, pair `0x05,0xfa`, cf. Stage 0 mailbox mechanism) + `loginwindow` restart (confirmed via modal alert)
- **Sleep Now (`s2idle`)**: `/usr/bin/pmset sleepnow`
- **Switch Profile**: `muyu-config profile <Performance|Balanced|Battery>`

## SM8635 Verification Notes
- PMIC thermal zone calibration, Adreno 735 live OPP clamping behavior, CSOT O81 backlight curve, and `PianoDpu` shadow refresh semantics 待对照 muyu 实时 FDT/厂商模块核实.

## CLI Modes & Verification
- `MuyuControl --self-test` — run deterministic built-in parser/formatter/mailbox checks
- `MuyuControl --dump` — print one telemetry snapshot and exit
- `MuyuControl --dry-run <android|fastboot|menu|osk|sleep|gpu-cap:MHz|profile:Name>` — print exact mailbox/notification/argv plan without executing
- `sh userland/menubar/run-host-tests.sh` — build pure C11 tests + host binary and run all smoke checks
