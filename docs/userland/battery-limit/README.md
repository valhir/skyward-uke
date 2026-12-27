<!-- SPDX-License-Identifier: MIT -->
# `userland/battery-limit` (`muyu-battery-limit`)

CLI tool for setting and querying the charge limit on Xiaomi Pad 7 Pro (`muyu` / SM8635 `battmgr`).

## Upstream Attribution & License

- Source: `Snapdragon-Hackintosh/tools/macos/x1e-battery-set.c`
- Commit: `c0d3d9870e02ab16f64d8cd9a497426002b2ec89`
- License: `MIT` (see [LICENSE](../../../userland/battery-limit/LICENSE))

## Backend Mapping on `muyu`

Upstream `x1e-battery-set.c` writes `ShipChargeLimitData` on `AppleSmartBattery`. On `muyu`, `drivers/soc/power/MuyuPower.cpp` exposes runtime charging limits on the **`MuyuPower`** service via **`muyu-charge-limit`** (boot-arg `muyu-power=2` required; `MuyuPowerSource.cpp` publishes read-only telemetry on `AppleSmartBattery` without overriding `setProperties`).

- Default backend (`--backend muyu`): `MuyuPower` / `muyu-charge-limit`. Safety bounds enforced by CLI: **`0`** (disable) or **`50..100`**. Because `MuyuPower` caps `kMaxChargeLimitPct = 99` and uses `0` for unlimited charging, requesting `100` sends wire value `0`.
- Legacy backend (`--backend legacy` or `--legacy-ship-limit`): `AppleSmartBattery` / `ShipChargeLimitData`, preserved for upstream compatibility diagnostics.

## Build, Sign (`mixed16k` 16K), and Test

```sh
sh userland/battery-limit/run-host-tests.sh
python3 userland/battery-limit/build.py /tmp/muyu-battery-limit-out macos27 --pagesize 16384
# or via Make:
make -C userland/battery-limit test
make -C userland/battery-limit arm64e
```

## Usage on Device

```sh
muyu-battery-limit --status
muyu-battery-limit --default-80
muyu-battery-limit 80
muyu-battery-limit 100   # sends muyu-charge-limit=0 (unlimited)
muyu-battery-limit 0     # disable limit
```

## Coordinator Wiring Note

Stage `/usr/local/bin/muyu-battery-limit` (`0755`, signed with `--pagesize 16384` for `mixed16k` or `4096` for 4K) into the image and add its `CDHash` from `report.json` to the trust cache.
