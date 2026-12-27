<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuDevProxy

Gated, root-only development register proxy kext (conceptually modeled on Asahi Linux `m1n1`'s minimal register proxy) for Xiaomi Pad 7 Pro (`muyu`).

## Activation Gate

`MuyuDevProxy::probe()` returns `nullptr` unless explicitly enabled by at least one of:

- `Misc.Debug.DevProxy=true` (config placeholder hook until W6-2 wires `MuyuConfig::get`, plus boot-arg form `Misc.Debug.DevProxy=true`)
- Boot-arg alias: `muyu-devproxy=1`
- ADT `/chosen` property: `devproxy=1` (number, boolean, string, or data)

## Security & Safety Model

- **Root-only `IOUserClient`**: `openClient()` and `externalMethod()` enforce `IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator)`.
- **MMIO read/write (`8/16/32/64-bit`)**:
  - Address + width must be aligned and overflow-safe.
  - Must be strictly inside a device-tree declared `reg` range.
  - Excludes ALL DRAM / system memory / reserved-memory ranges (fail-closed: deny always wins even if an allow range overlaps).
  - Every MMIO write attempt is audit-logged with `pid`, `uid`, `addr`, `width`, `value`, and `status`.
- **SPMI read** (read-only):
  - Uses the arbiter v7 observer channel (`0x20` stride) under the shared `Sm8750Spmi` lock.
  - Validates `slaveId` (`0..15`), `periph` (`0x00..0xFF`), `reg + byteCount <= 0x100`, `byteCount` (`1..8`), and rejects DRAM-overlapping arbiter windows.
- **RPMh read** (read-only):
  - Writes are always rejected with `Status::ReadOnly`.
  - DT-declared RPMh TCS ranges require 32-bit aligned access and exclude DRAM/reserved-memory.
  - DT-declared AOP `cmd-db` reserved-memory region is readable strictly through `kSelRpmhRead` (never via general MMIO R/W).

## Host Tests

```bash
bash drivers/common/MuyuDevProxy/tests/run-host-tests.sh
```
