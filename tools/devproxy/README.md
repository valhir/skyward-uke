<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `tools/devproxy` — MuyuDevProxy Client & Protocol

Python client library and CLI for `MuyuDevProxy` (`drivers/common/MuyuDevProxy/`).

## Transport & Security

- **`SshTransport`** (recommended for device access): spawns `ssh -o BatchMode=yes <host> <remote_cmd>` and exchanges newline-delimited JSON frames over stdin/stdout. No listening TCP port is exposed.
- The remote helper runs as `root`, opens the `MuyuDevProxyUserClient` (`kIOClientPrivilegeAdministrator` enforced in the kernel), and forwards validated requests.
- **`MockTransport`**: offline in-memory backend mirroring the exact kernel validation policy (DT allow ranges, DRAM/reserved-memory exclusion, alignment, overflow, SPMI/RPMh read-only rules).
- **`--dry-run`**: performs optional local policy validation and logs actions to `client.dry_run_log` without executing I/O.

## Wire Protocol (ABI v1)

One UTF-8 JSON object per line (`\n`-terminated). Every response includes integer `"status"` matching `muyu::devproxy::Status` in `DevProxyPolicy.h`.

| `op` | Request fields | Response fields |
|---|---|---|
| `info` | `{}` | `abi_version`, `gate_sources`, `allow_count`, `deny_count`, `rpmh_count`, `spmi_count`, `spmi_ready` |
| `ranges` | optional `kind` (`0..3`) | `ranges`: list of `{kind, base, size, flags, name}` |
| `mmio_read` | `addr`, `width` (`1\|2\|4\|8`) | `value` |
| `mmio_write` | `addr`, `width` (`1\|2\|4\|8`), `value` | `value` (audit-logged in kernel) |
| `spmi_read` | `sid` (`0..15`), `periph` (`0..255`), `reg` (`0..255`), `count` (`1..8`) | `spmi_status`, `data` (list of byte ints) |
| `rpmh_read` | `addr`, `width` (`1\|2\|4\|8`; TCS requires `4`) | `value` |
| `audit_stats` | `{}` | `mmio_reads`, `mmio_writes`, `spmi_reads`, `rpmh_reads`, `denied_count` |

### Status Codes

| Code | Name | Meaning |
|---|---|---|
| 0 | `OK` | Success |
| 1 | `DISABLED` | DevProxy gate is off |
| 2 | `PERMISSION_DENIED` | Caller lacks administrator privilege |
| 3 | `INVALID_ARG` | Invalid argument |
| 4 | `BAD_WIDTH` | Unsupported access width |
| 5 | `UNALIGNED` | Address not aligned to access width |
| 6 | `OVERFLOW` | `addr + len` wraps 64-bit unsigned integer space |
| 7 | `DRAM_EXCLUDED` | Overlaps DRAM / system memory / reserved-memory |
| 8 | `OUT_OF_RANGE` | Not strictly inside any allowed DT range |
| 9 | `READ_ONLY` | Attempted write to read-only range/subsystem |
| 10 | `NOT_SUPPORTED` | Subsystem unavailable |
| 11 | `IO_ERROR` | Mapping/transport/bus error |
| 12 | `TIMEOUT` | Bus transaction timeout |

## Remote Helper (`muyu-devproxy-helper`)

Build on macOS (links `IOKit` + `CoreFoundation`):

```bash
make -C tools/devproxy
# Cross-build for target arm64e macOS 14+:
clang++ -target arm64e-apple-macos14.0 -isysroot "$MACOS_SDK" \
  -std=c++20 -O2 -Wall -Wextra -Werror \
  -I drivers/common/MuyuDevProxy \
  tools/devproxy/muyu-devproxy-helper.cpp \
  -framework IOKit -framework CoreFoundation -o muyu-devproxy-helper
rcodesign sign --config-file /dev/null --binary-identifier org.muyu.devproxy-helper muyu-devproxy-helper
```

Host dry-run self-test (ASan/UBSan, zero IOKit access):

```bash
make -C tools/devproxy host-test
```

## Examples

```bash
# Offline mock check
python3 -m tools.devproxy --mock info
python3 -m tools.devproxy --mock --dry-run mmio-write 0x0c400000 0x1234 --width 4

# Over SSH tunnel to a dev-enabled device (muyu-devproxy=1)
python3 -m tools.devproxy --ssh root@<device> ranges
python3 -m tools.devproxy --ssh root@<device> spmi-read 0 0x01 0x04 --count 2
python3 -m tools.devproxy --ssh root@<device> rpmh-read 0x17a20000 --width 4

# Read-only SM8635 LLCC registers
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x25034000 --width 4  # COMMON_HW_INFO
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x2503400c --width 4  # COMMON_STATUS0
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x2580c004 --width 4  # SCID 12 TRP_STATUS
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x25821060 --width 4  # SCID 12 TRP_ATTR0
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x25821064 --width 4  # SCID 12 TRP_ATTR1
python3 -m tools.devproxy --ssh root@<device> mmio-read 0x25821130 --width 4  # SCID 12 TRP_ATTR2
# Read-only SM8635 s2idle round-2 audit helpers
# rpmh-stats-sram (0x0c3f0000, 0x400 bytes; scans ASCII tags + DDR_STATS 0xA1157A75):
python3 -m tools.devproxy --ssh root@<device> audit-s2idle --rpmh-stats
# PCIe0 DBI/ELBI+0x04 (0x60000f24) + PARF LTSSM (0x01c001b0) — ONLY while en0 is enabled:
python3 -m tools.devproxy --ssh root@<device> audit-s2idle --pcie0-elbi
# DISP_RSC DRV-0 (0x0af20000..0x0af23fff) — ONLY while display is lit:
python3 -m tools.devproxy --ssh root@<device> audit-s2idle --disp-rsc
```

## Tests

```bash
python3 -B -m unittest discover -s tools/devproxy/tests -v
```
