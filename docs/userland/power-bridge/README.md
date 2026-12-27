<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `muyu-power-bridge` (Wave 3 PW3-S4)

Event-driven, **zero-polling** LaunchDaemon for Xiaomi Pad 7 Pro (`muyu` / SM8635) on macOS 27.

- **Upstream attribution**: Directly ported from `UniXNU/scripts/power-bridge/` at commit `UniXNU@733ec93` (`733ec93c4b6e41e9b08eef71c7062a9f4758418f`).
- **Status**: Offline port + host-verified; target sysctl `kern.muyu_power_mode` (`0=auto, 1=low, 2=high`) is now registered in `drivers/soc/thermal/MuyuThermal.cpp` (bounds-validated). Not yet wired into `image/` or trustcache (daemon logs `status=enoent` once and remains idle without polling on older kernels that omit the sysctl).

## Design

- **Zero polling**: No timers (`DISPATCH_SOURCE_TYPE_TIMER` / `CFRunLoopTimer` / `NSTimer`) and no `sleep`/`usleep` loops. Wakes strictly on:
  - `com.apple.system.lowpowermode` (`powerd` Low Power Mode)
  - `com.apple.system.highpowermode` (`powerd` High Power Mode)
  - `com.apple.system.powermanagement.powermode`
  - `kIOPSNotifyPowerSource` / `kIOPSNotifyAttach` / `IOPSNotificationCreateRunLoopSource`
  - `SCPreferences` + `DISPATCH_SOURCE_TYPE_VNODE` watchers on `com.apple.PowerManagement*.plist`
  - Optional `DISPATCH_SOURCE_TYPE_VNODE` watcher on `--muyu-config-plist <path>`
  - IOKit `kIOFirstPublishNotification` + `kIOGeneralInterest` (`kIOMessageServicePropertyChange`) on `MuyuThermal` `thermal-state` (0=Nominal / 1=Moderate / 2=Trapping / 3=Sleeping), broadcast to `com.apple.system.thermalpressurelevel` (`OSThermalPressureLevel`) via `notify_set_state` + `notify_post` strictly on transitions.
- **Target sysctl**: `kern.muyu_power_mode` (`int32_t`: `0` = auto, `1` = low power, `2` = high power).

## Build (4K / 16K Codesign)

```sh
python3 userland/power-bridge/build.py /path/to/out macos27 --codesign-pagesize 16384
```

## Resolution Precedence

1. `--mode-override <0|1|2>`
2. Live `powerd` Darwin notifications (`notify:lowpowermode` → `1`, `notify:highpowermode` → `2`)
3. Active power-source `PowerManagement` plist fallback (`AC Power` / `Battery Power`: `LowPowerMode`, `HighPowerMode`, or `PowerMode`)
4. **MuyuCore profile coordination** (`Misc.Boot.Profile` from `--muyu-config-plist` or boot-time `/chosen/muyucore-applied` `profile=<name>`):
   - `Battery` (`续航`) → `1` (low)
   - `Balanced` (`平衡`) → `0` (auto)
   - `Performance` (`性能`) → `2` (high)
5. Default: `0` (auto)

To coordinate with `tools/muyu-config` without polling or mounting the ESP from a background daemon:
- Boot-time profile changes written by `tools/muyu-config profile <Performance|Balanced|Battery>` are picked up automatically on the next boot via `/chosen/muyucore-applied`.
- For live testing against an already-mounted config file, pass `--muyu-config-plist <path>` (watched via `DISPATCH_SOURCE_TYPE_VNODE`).

## Host Verification

```sh
sh userland/power-bridge/run-host-tests.sh
```
