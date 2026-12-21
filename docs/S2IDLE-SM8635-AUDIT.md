# SM8635 (`muyu`) `s2idle` / PM Hardware Base Audit

Status: **On-device read-only readback completed on `winZ11` (`adf160bc...`, `muyu-devproxy=1`, `DevProxyAllowRanges=19`, `DevProxyRpmhRanges=1`).**  
Zero GPL source code was copied. All exposed windows enforce `kFlagReadOnly`, overflow-safe `rangesOverlap`, write rejection (`Status::ReadOnly`) before allow-list lookup, and fail-closed DRAM exclusion (`!isDenyReady()` denies everything).

## 0. Live `winZ11` Readback Values

| Block | Phys Addr | Live Value (Hex) | Result |
|---|---|---:|---|
| `apps-rsc-drv2` (`kSelRpmhRead`) | `0x17a20000` / `+4` / `+0xc` | `0x00030200` / `0x04010100` / `0x800c0004` | RSC v3.0.2 & TCS config verified |
| `aoss-qmp` | `0x0c300000` | `0x4d41494c` (`"MAIL"`) | Live & verified |
| `tlmm-wake-gpio80/95/97/99/100` | `0x0f150000..0x0f164000` | `1 / 0 / 0 / 0 / 1` | Readable |
| `tlmm-wake-gpio80/95/97/99/100 INTR_CFG` | `+0x08` | `0x742 / 0x742 / 0x702 / 0x742 / 0x742` | **`GPIO 97` has `WAKEUP_PRESENT(bit6)=0` (not Hall wake!); 80/95/99/100 = 1** |
| `apps-rsc-drv2 TCS` | `0x17a20d00/+4/+8/+0x10` | `0x1 / 0x0 / 0x0 / 0x0` | TCS0 base verified |
| `SMEM` / `PDC` / `apps-rsc-drv2` MMIO | `0x81d00000` / `0x0b220000` / `0x17a20000` | `status=8` (`out-of-range`) | Fail-closed enforced |
| DPU write self-test | `0x0ae00360` | `status=9` (`read-only`) | Fail-closed RO enforced |

## 1. Repo / DT Verified vs Pending Bases Table

| Block | Base PA | Size | Repo / DT Source | `MuyuDevProxy` Access | Readback Status |
|---|---|---:|---|---|---|
| `apps_rsc` `drv-2` | `0x17a20000` | `0x10000` | `muyu-sm8635-rpmh-drv2-pa.patch` (live DT `rsc@17a00000`, `reg-names drv-0/1/2`, `tcs-offset 0xd00`), `MuyuAdspHw.h`, `BtHw.h`, `VideoHw.h`, `WifiHw.h` | **RO via `kSelRpmhRead`** (`kFlagRpmhTcs \| kFlagReadOnly`, 32-bit only; MMIO writes return `Status::ReadOnly`) | Pending on-device TCS readback |
| `aoss-qmp` | `0x0c300000` | `0x00400` | `drivers/soc/adsp/MuyuAdspHw.h` (`MUYU_ADSP_AOSS` / `MUYU_ADSP_AOSS_SIZE`) | **RO MMIO** (`kFlagReadOnly`) | Pending on-device readback |
| `ipcc` | `0x00406000` | `0x01000` | `drivers/soc/adsp/MuyuAdspHw.h` (`MUYU_ADSP_IPCC`), `arm64-drain-IPCC-doorbell-in-s2idle-without-waking-and-count.patch` | **RO MMIO** (`kFlagReadOnly`) | Pending on-device readback |
| `tlmm-wake-gpio80` | `0x0f150000` | `0x01000` | `boards/muyu/board.toml` (`tlmm = 0x0f100000`, `sw_ctrl = 80`), `PianoIrq.h` | **RO MMIO** (`kFlagReadOnly`) | Pending — confirm WLAN `SW_CTRL` (not Hall) |
| `tlmm-wake-gpio95` | `0x0f15f000` | `0x01000` | `muyu-sm8635-pm-audit-fixes.patch` (`KBD_STATUS`), `PianoIrq.h` | **RO MMIO** (`kFlagReadOnly`) | Pending — read `INTR_CFG` (`+0x08`) |
| `tlmm-wake-gpio97` | `0x0f161000` | `0x01000` | `muyu-sm8635-pm-audit-fixes.patch` (`PIANO_PDC_HALL_GPIO` candidate), `PianoIrq.h` | **RO MMIO** (`kFlagReadOnly`) | Pending — verify `WAKEUP_PRESENT` (bit 6) |
| `tlmm-wake-gpio99` | `0x0f163000` | `0x01000` | `drivers/common/policy/MuyuSleep.h` (`lidGpio` candidate) | **RO MMIO** (`kFlagReadOnly`) | Pending — verify `WAKEUP_PRESENT` (bit 6) |
| `tlmm-wake-gpio100` | `0x0f164000` | `0x01000` | `drivers/common/policy/MuyuSleep.h` (`tableGpio` candidate) | **RO MMIO** (`kFlagReadOnly`) | Pending — verify `WAKEUP_PRESENT` (bit 6) |
| `llcc-bank0-common` | `0x25034000` | `0x01000` | `MuyuGpuLlcc.h`, `boards/muyu/muyu.dts` | **RO MMIO** (`kFlagReadOnly`) | **VERIFIED** (`docs/LLCC-SM8635-AUDIT.md`) |
| `llcc-broadcast` | `0x25800000` | `0x22000` | `MuyuGpuLlcc.h`, `boards/muyu/muyu.dts` | **RO MMIO** (`kFlagReadOnly`) | **VERIFIED** (`docs/LLCC-SM8635-AUDIT.md`) |
| `PMK8550` `PON`/`RTC`/`SDAM2` | SPMI SID 0 (`0x013`, `0x061`, `0x062`, `0x071`) | — | `boards/muyu/board.toml` `[spmi]`/`[input]`/`[boot.uefi]`/`[boot.stage0]` | **Not MMIO** — use `kSelSpmiRead` observer (`spmi@c400000`) | `PON` (`0x013`) verified by `PianoInput`; `RTC`/`SDAM2` pending |
| `SMEM` | `0x81d00000` | `0x200000` | `drivers/soc/adsp/MuyuAdspHw.h` (`MUYU_ADSP_SMEM` / `MUYU_ADSP_SMEM_SIZE`) | **NOT EXPOSED** (`Status::DramExcluded`) | Excluded — see Section 2 |
| `aop_cmd_db` | `0x81c60000` | `0x20000` | `MuyuAdspHw.h`, `BtHw.h`, `VideoHw.h`, `WifiHw.h` | **NOT EXPOSED via MMIO** (`Status::DramExcluded`); `kSelRpmhRead` only if DT declares `compatible = "qcom,cmd-db"` | Pending DT / live readback |
| `PDC` (`pdc-drv` / `spi_cfg`) | `0x0b220000` / *conflict* | `0x10000` / `0x64` | `MuyuSleep.h` (`0x174000f0`) vs `PianoIrq.h` / `piano_pdc.h` (`0x164400f0`) | **NOT EXPOSED** (`Status::OutOfRange`) | Blocked — unverified on live SM8635 FDT |
| `RPMH_STATS` | `0x0c3f0000` | `0x01000` | `muyu-sm8635-rpmh-drv2-pa.patch` (inherited from SM8750) | **NOT EXPOSED** (`Status::OutOfRange`) | Blocked — unverified on live SM8635 FDT |
| `TLMM` reserved GPIOs | `8..11`, `56..60` | — | `PianoIrq.h` (`qcom,gpios-reserved = <8 9 10 11 56 57 58 59 60>`) | **NOT EXPOSED** (`Status::OutOfRange`) | Never read or touched |

## 2. SMEM DRAM-Carveout Exclusion Note

`SMEM` (`0x81d00000`, size `0x200000`) sits inside the physical DRAM address space (`>= 0x80000000`) and reserved-memory carveout. Per `MuyuDevProxy`'s strict fail-closed security contract:
- **The DRAM `deny[]` rule is NOT weakened or bypassed for `SMEM`.**
- Any MMIO read or write targeting `0x81d00000..0x81efffff` (even if an overlapping allow entry were added) ALWAYS returns `Status::DramExcluded`.
- `aop_cmd_db` (`0x81c60000`, size `0x20000`) likewise remains strictly excluded from general MMIO R/W; it is only readable through `kSelRpmhRead` when explicitly declared in DT with `compatible = "qcom,cmd-db"`.
- Auditing `SMEM` `sleep_stats` must continue through read-only kernel instrumentation (`piano_pm` / `muyu-sm8635-pm-audit-fixes.patch`) or offline capture rather than relaxing `MuyuDevProxy` DRAM exclusions.

## 3. On-Device Verification Slots (Pending)

After booting a build with `muyu-devproxy=1` (read-only audit only, keeping `sleep-disabled = 1`):
1. `rpmh_read` `0x17a20d00` (`apps_rsc` `DRV-2` TCS base, `tcs-offset = 0xd00`) and adjacent TCS control words (32-bit only) — record TCS slot count / `NCPT` layout.
2. `mmio_read` `0x0f150008`, `0x0f15f008`, `0x0f161008`, `0x0f163008`, `0x0f164008` (`TLMM INTR_CFG` for GPIOs 80/95/97/99/100) — check `WAKEUP_PRESENT` (bit 6), `WAKEUP_ENABLE` (bit 7), `TARGET` (bits 10:8).
3. `mmio_read` `0x0c300000` (`aoss-qmp`) and `0x00406000` (`ipcc`) — verify readable non-`0xffffffff` values.
4. Security self-test: confirm `mmio_write` to `0x0c300000`, `0x17a20000`, `0x0f161000` returns `status=9` (`read-only`), and `mmio_read` to `0x80000000` / `0x81d00000` returns `status=7` (`dram-excluded`).
