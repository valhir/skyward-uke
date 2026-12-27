# `muyu-rotate` (4-Way Auto-Rotation)

4-way auto-rotation daemon and CLI for Xiaomi Pad 7 Pro (`muyu`), adapted from
`TongHuaQWQ/macOS-ForUke` `tools/rotationsync/uke-rotationsync.m` (BSD-2-Clause-Patent).

## Behavior

- Polls `MuyuSensors` (`muyu-sensors-orient`, `muyu-sensors-orient-seq`) in the `Aqua` session.
- Applies `0` / `90` / `180` / `270` display rotation via `MonitorPanel.framework` (`MPDisplayMgr`).
- Debounces transitions (`--dwell-ms`, default `100` ms) and rate-limits rotations (`--cooldown-ms`, default `600` ms).
- Supports temporary rotation lock via either user-domain `CFPreferences` (`org.muyu.rotate`, boolean key `Locked`, re-read immediately on distributed notification `org.muyu.rotate.prefs`) or root lockfile `/var/run/muyu-autorotate-lock` (`--lock-file`), plus calibration offset (`--offset <0|90|180|270>` / `MUYU_ROTATE_OFFSET`).
- SM8635 accelerometer axis polarity and mounting offset 待对照 muyu 实时 FDT/厂商模块核实.

## Build & Host Tests

```bash
bash userland/rotationsync/build.sh
# Host tests only:
TEST_ONLY=1 bash userland/rotationsync/build.sh
```

## Staged Artifacts (for `tools/project_overlay.py`)

- Binary: `install/usr/local/libexec/muyu-rotate` -> `Library/Application Support/Muyu/libexec/muyu-rotate` (symlink `/usr/local/libexec/muyu-rotate`)
- LaunchAgent: `install/Library/LaunchAgents/org.muyu.rotate.plist` -> `Library/Application Support/Muyu/LaunchAgents/org.muyu.rotate.plist` (symlink `/Library/LaunchAgents/org.muyu.rotate.plist`)
