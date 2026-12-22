<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `userland/osk` (`muyu-osk`)

Event-driven `LaunchAgent` that automatically shows macOS's native Accessibility Keyboard when neither the magnetic keyboard cover (`MuyuKeyboard`) nor an external physical keyboard is attached, and hides it when a physical keyboard is attached.

Runs in both `LoginWindow` and `Aqua` sessions with **zero polling**.

## Upstream Attribution & License

- Source: `yzddmr6/onepluspad-2pro-macos` `userland/osk/`
- Commit: `619a2d3b81c0f02ed9cee28880305500d4e489d9`
- License: `BSD-2-Clause-Patent`

## `muyu` Adaptations

- Renamed `erhai-osk` / `org.erhai.osk` -> `muyu-osk` / `org.muyu.osk`.
- Watches IOKit service `MuyuKeyboard` property `muyu-keyboard-attached` (matching `drivers/board/muyu/keyboard/MuyuKeyboard.cpp`).
- External keyboard classification excludes `Built-In` and `Virtual` HID devices, and requires `PrimaryUsage` = `(Generic Desktop 0x01, Keyboard 0x06)` so BLE styluses/mice/gamepads never suppress OSK.
- Removed OnePlus-specific pogo VID/PID (`0x22d9:0x3869`) hardcode; optional `MUYU_OSK_COVER_VID` / `MUYU_OSK_COVER_PID` env overrides allow filtering a `Serial` pogo cover once verified on `muyu` hardware while still allowing Bluetooth mode.
- Defaults to `--pagesize 16384` for `mixed16k` codesigning (override via `--pagesize 4096` or `MUYU_PAGE_SIZE=4096`).

## Build & Test

```sh
sh userland/osk/run-host-tests.sh
python3 userland/osk/build.py /tmp/muyu-osk-out macos27 --pagesize 16384
```

Diagnostics on device:
```sh
/usr/local/libexec/muyu-osk --probe --stderr
/usr/local/libexec/muyu-osk --once --stderr
```

## Coordinator Wiring Note

Stage into the macOS image:
- `/usr/local/libexec/muyu-osk` (`0755`, signed with `com.apple.private.accessibility.visuals` and matching page size: `16384` for `mixed16k`, `4096` for 4K)
- `/Library/LaunchAgents/org.muyu.osk.plist` (`0644`)
- Add the signed `CDHash` from `report.json` to the trust cache.
