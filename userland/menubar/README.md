<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `MuyuControl` Menu-Bar Utility

Lightweight, clean-room BSD-2-Clause-Patent menu-bar utility for Xiaomi Pad 7 Pro (`muyu` / SM8635).
Uses a zero-polling default (refreshes on menu open and `IOPS` power-source events; optional coalesced timer via `--interval <sec>`).

## Telemetry Readout
- **SoC temp (°C)**: `machdep.muyu_thermal` (`soc`, deci-°C)
- **SystemLoad (mW)**: `AppleSmartBattery` `PowerTelemetryData.SystemLoad` (fallback: `machdep.muyu_thermal` `load_mW`)
- **Battery (%/mV/AC)**: `AppleSmartBattery` `CurrentCapacity`, `Voltage`, `ExternalConnected` (fallback: `percent`/`ac` from `machdep.muyu_thermal`)
- **l3-off%**: `machdep.piano_cpuidle_raw` delta (fallback: `machdep.piano_cpuidle` text residency)
- **Wi-Fi MBI**: `machdep.piano_wifi_irq_stats` (`irqs`, `empty`, `msi_mode`)
- **Active profile**: `machdep.muyu_thermal` `profile` (`Performance` / `Balanced` / `Battery`)

## One-Click Actions
- **Reboot to Android**: `ErhaiBootMailbox` `request-next=android` (`STAGE0_ID_ANDROID=1`, pair `0x01,0xfe`) + `loginwindow` restart (confirmed via modal alert)
- **Reboot to Fastboot**: `ErhaiBootMailbox` `request-next=fastboot` (`STAGE0_ID_FASTBOOT=5`, pair `0x05,0xfa`, cf. Stage 0 mailbox mechanism) + `loginwindow` restart (confirmed via modal alert)
- **Sleep Now (`s2idle`)**: `/usr/bin/pmset sleepnow`
- **Switch Profile**: `muyu-config profile <Performance|Balanced|Battery>`

## CLI Modes & Verification
- `MuyuControl --self-test` — run deterministic built-in parser/formatter/mailbox checks
- `MuyuControl --dump` — print one telemetry snapshot and exit
- `MuyuControl --dry-run <android|fastboot|sleep|profile:Name>` — print exact mailbox/argv plan without executing
- `sh userland/menubar/run-host-tests.sh` — build pure C11 tests + host binary and run all smoke checks
