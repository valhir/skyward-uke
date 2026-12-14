# SM8635 (`muyu`) Native USB Host (`drivers/soc/usb/host/`)

Native macOS 27 USB Host support for Xiaomi Pad 7 Pro (`muyu`, SM8635) on Qualcomm DWC3 (`usb@a600000`) + QMP USB3/DP combo PHY (`0x88e8000`) + PMIC7550BA / ADSP `pmic_glink` UCSI.

## Architecture Overview

| Component | Path | Responsibility |
|---|---|---|
| Core host & Type-C manager | `PianoUsbHost/` | SMMU S1 WB identity map (`SID 0x40`), DWC3 host switch & No-Op probe, eUSB2 repeater host tuning, QMP Type-C CC polarity muxing, `PianoUsbHostNub`, multi-interrupter (`ir0`/`ir1`/`ir2`) delivery |
| `AppleUSBXHCI` A2 subclass | `PianoXhciHost/` | 3-slot vtable override over collection `AppleUSBXHCI` (`desiredPower=3`, 64-bit lo-hi read, DWC3 64-bit hi-lo write quirk) |
| ADSP + PMIC GLINK + UCSI | `adsp/` | Loads & authenticates ADSP firmware from UFS `modem_a`/`modem_b` via SCM PAS, brings up SMP2P + IPCC + GLINK (`PMIC_RTR_ADSP_APPS`), drives UCSI (`v1.10`) and PAN orientation/VBUS policy |
| Hardware constants & helpers | `PianoDwc3/`, `spmi/`, `include/`, `common/` | Shared DWC3/SMMU/SPMI/UCSI contract definitions |
| ABI & host verification | `tooling/`, `tests/`, `PianoUsbHost/tests/`, `PianoXhciHost/tests/`, `adsp/tests/` | `AppleUSBXHCI` ABI verification + 11 ASan/UBSan offline C++ host tests |

## How Multi-Interrupter & Type-C Bring-up Works

1. **ADSP owns Type-C DRP & VBUS**: Direct EE0 SPMI writes to `SCHG_TYPE_C@2b00` are kept disabled (`piano-usbhost-drp=0`); ADSP `pmic_glink` negotiates `Type-C 1.5 A` source VBUS (`partner=UFP`) on device attach and restores `sink` mode on unplug.
2. **QMP SuperSpeed Orientation Mux**: `syncQmpOrientation` reads resolved CC polarity (`UCSI -> PAN -> PMIC CC`) and updates `QMP DP_COM_TYPEC_CTRL` (`0x02020202` normal / `0x03030303` reverse) so USB 3.x works in both plug orientations.
3. **Multi-Source xHCI Interrupts (`ir0` / `ir1` / `ir2`)**:
   - `source 0` (`ir0` / primary events): `SPI 133` (`INTID 165`) via `ArmCpu`, with poll fallback.
   - `source 1` (`ir1` / normal Control/Bulk/Interrupt transfers) and `source 2` (`ir2` / isochronous transfers): polled on `piano-usbhost-ir12` when `IMAN.IP` or `ERDP.EHB` is pending, delivered with interrupts masked via `NubInterrupt.h`.

## Boot Arguments (`MUYU_USBHOST_STANDALONE`)

With a standalone build, enabling host mode only requires:

- `piano-usbhost=6` (defaults applied automatically for level 6: `adsp=2`, `a2=1`, `probe=1`, `smmu=2`, `delay=10`, `utmi=0`, `repeater=1`, `drp=0`, `qmp-mux=1`, `back=0`, `diag=0`)

Optional tuning / debug overrides:

- `piano-usbhost-delay=15` — wait N seconds before ADSP/xHCI takeover so early boot & UFS NVRAM settle
- `piano-usbhost-period=500` — Type-C / xHCI status poll interval in ms
- `piano-usbhost-adsp=0|1|2` — override ADSP mode (`2` = start ADSP + PMIC GLINK, default on level 6)
- `piano-usbhost-diag=1` — enable verbose `xHCI diag` / `ir0..ir2` / `xHCI tree` / transfer-ring NVRAM dumps (default `0`; SMMU faults always log if non-zero)

## Offline Verification

Run all 11 host tests (compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined`) plus `xhci-abi.py self-test`:

```bash
drivers/soc/usb/host/tests/run-host-tests.sh
```

## Real-Device Verification (Stage 6, Xiaomi Pad 7 Pro `117cdd7a`)

Verified across 4 consecutive hot-plug cycles in `usb-stage6-ir12-fix` (0 kernel panics, 0 DriverKit crashes, 0 SMMU Bank 69 faults):

- **USB 3.0 Mass Storage (`0781:55a9` SanDisk 3.2Gen1)**: Enumerated and mounted (`disk6s1` via `IOUSBMassStorageDriver` + FSKit) on both **CC2 (reverse)** and **CC1 (normal)** orientations.
- **USB 2.0 HID Mouse (`24ae:1462` Rapoo Gaming Device)**: Enumerated on `CC1`, bound by both kernel `IOUSBHostHIDDevice` and DriverKit `AppleUserUSBHostHIDDevice`, interactive cursor & clicks verified.
- **Secondary Interrupters & ADSP GLINK**: `ir1` delivered 9,029+ transfer completions with 0 strays; ADSP GLINK initialized in ~247 ms and tracked every attach/detach cleanly.
