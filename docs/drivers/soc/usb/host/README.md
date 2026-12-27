# SM8635 (`muyu`) Native USB Host (`drivers/soc/usb/host/`)

Native macOS 27 USB Host support for Xiaomi Pad 7 Pro (`muyu`, SM8635) on Qualcomm DWC3 (`usb@a600000`) + QMP USB3/DP combo PHY (`0x88e8000`) + PMIC7550BA / ADSP `pmic_glink` UCSI.

## Architecture Overview

| Component | Path | Responsibility |
|---|---|---|
| Device-mode gadget & lease owner | `PianoDwc3/` | CDC ACM gadget, pinned stream `0x40` S1 owner and explicit controller release/reclaim service (`piano-usb-handoff=1`) |
| Core host & Type-C manager | `PianoUsbHost/` | SMMU S1 WB identity map (`SID 0x40`), DWC3 host switch & No-Op probe, eUSB2 repeater host tuning, QMP Type-C CC polarity muxing, `PianoUsbHostNub`, multi-interrupter (`ir0`/`ir1`/`ir2`) delivery |
| `AppleUSBXHCI` A2 subclass | `PianoXhciHost/` | 3-slot vtable override over collection `AppleUSBXHCI` (`desiredPower=3`, 64-bit lo-hi read, DWC3 64-bit hi-lo write quirk) |
| ADSP + PMIC GLINK + UCSI | [`../../adsp/`](../../../../../drivers/soc/adsp/) | Loads & authenticates ADSP firmware from UFS `modem_a`/`modem_b` via SCM PAS, brings up SMP2P + IPCC + GLINK (`PMIC_RTR_ADSP_APPS`), drives UCSI (`v1.10`) and PAN orientation/VBUS policy |
| Hardware constants & helpers | `PianoDwc3/`, `spmi/`, `include/`, `common/` | Shared DWC3/SMMU/SPMI/UCSI contract definitions |
| ABI data & host verification | `data/usb-xhci/`, `tooling/`, `tests/` and the component `tests/` directories | `AppleUSBXHCI` ABI verification + 11 ASan/UBSan offline C++ host tests |

## Directory and Build Map

The kext descriptors stay beside the USB Host build entry points: `PianoDwc3/PianoDwc3.json`, `PianoUsbHost.json`, `PianoXhciHost.json` and `tooling/k27/kext/PianoUsbHostStackA2.json`. Their implementation is split by runtime responsibility:

- `PianoUsbHost/` contains the core host service and portable policy helpers.
- `PianoXhciHost/` contains the A2 `AppleUSBXHCI` subclass.
- `PianoDwc3/` contains the independent device-mode kext, DWC3 hardware definitions and handoff contracts. Host borrowing requires a confirmed parked state and the same pinned S1 domain.
- [`../../adsp/`](../../../../../drivers/soc/adsp/) contains the DSP transport and UCSI headers. [MuyuPower](../../../../../drivers/soc/power/) owns the PMIC multiplexer; `spmi/` and `common/` hold USB-host shared helpers, while shared cross-subsystem contracts (`Sm8750UsbcContract.h`, `PianoIrq.h`, etc.) live in [`../../../common/include/`](../../../../../drivers/common/include/).
- `data/usb-xhci/` stores derived ABI facts; `tooling/k27/` validates the ABI and builds the kexts. Generated headers and objects go under `out/`.
- `tests/` contains host tests for shared host lifecycle behavior. Component-specific tests remain beside `PianoUsbHost/`, `PianoXhciHost/` and the shared host test directory; the parent `tests/run-host-tests.sh` compiles and runs all of them.

The descriptors are intentionally kept at the host package root because build tooling consumes them by path. Shared headers stay in the USB Host tree when they define USB-specific contracts; cross-subsystem interfaces belong in the subsystem include directories.

## How Multi-Interrupter & Type-C Bring-up Works

1. **ADSP owns Type-C DRP & VBUS**: Direct EE0 SPMI writes to `SCHG_TYPE_C@2b00` are excluded from the driver; ADSP `pmic_glink` negotiates `Type-C 1.5 A` source VBUS (`partner=UFP`) on device attach and restores `sink` mode on unplug.
2. **QMP SuperSpeed Orientation Mux**: `syncQmpOrientation` reads resolved CC polarity (`UCSI -> PAN -> PMIC CC`) and updates `QMP DP_COM_TYPEC_CTRL` (`0x02020202` normal / `0x03030303` reverse) so USB 3.x works in both plug orientations.
3. **Multi-Source xHCI Interrupts (`ir0` / `ir1` / `ir2`)**:
   - `source 0` (`ir0` / primary events): `SPI 133` (`INTID 165`) via `ArmCpu`, with poll fallback.
   - `source 1` (`ir1` / normal Control/Bulk/Interrupt transfers) and `source 2` (`ir2` / isochronous transfers): polled on `piano-usbhost-ir12` when `IMAN.IP` or `ERDP.EHB` is pending, delivered with interrupts masked via `NubInterrupt.h`.

## Boot Arguments

With a standalone build, USB Host is **enabled by default** (`piano-usbhost=6`, opt-out with `piano-usbhost=0`):

- Automatic level-6 defaults: `adsp=2`, `a2=1`, `probe=0`, `smmu=2`, `delay=3`, `utmi=0`, `repeater=1`, `qmp-mux=1`, `back=0`, `diag=0` (`ir1/ir2` adaptive polling: `200 us` active I/O, `1 ms` connected idle, `20 ms` unplugged idle)

Optional tuning / debug overrides:

- `piano-usbhost=0` — disable USB Host (keeps ADSP power/audio active if requested)
- `piano-usbhost-delay=N` — wait N seconds before ADSP/xHCI takeover (default `3`)
- `piano-usbhost-probe=1` — run legacy H5 No-Op probe before handing off to `AppleUSBXHCI` (default `0`)
- `piano-usbhost-period=500` — Type-C / xHCI status poll interval in ms
- `piano-usbhost-adsp=0|1|2` — override ADSP mode (`2` = start ADSP + PMIC GLINK, default on level 6)
- `piano-usbhost-diag=1` — enable verbose `xHCI diag` / `ir0..ir2` / `xHCI tree` / transfer-ring NVRAM dumps (default `0`; SMMU faults always log if non-zero)

## Offline Verification

Run all 11 host tests (compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined`) plus `xhci-abi.py self-test`:

```bash
drivers/soc/usb/host/tests/run-host-tests.sh
```

## Real-Device Verification (Stage 6, Xiaomi Pad 7 Pro `<target-unit>`)

`PianoDwc3` gadget and handoff host tests run separately with AddressSanitizer and UndefinedBehaviorSanitizer via `drivers/soc/usb/host/PianoDwc3/tests/run-host-tests.sh`. Host tests do not establish physical device-mode enumeration or safe live Type-C handoff.

Verified across 4 consecutive hot-plug cycles in `usb-stage6-ir12-fix` (0 kernel panics, 0 DriverKit crashes, 0 SMMU Bank 69 faults):

- **USB 3.0 Mass Storage (`0781:55a9` SanDisk 3.2Gen1)**: Enumerated and mounted (`disk6s1` via `IOUSBMassStorageDriver` + FSKit) on both **CC2 (reverse)** and **CC1 (normal)** orientations.
- **USB 2.0 HID Mouse (`24ae:1462` Rapoo Gaming Device)**: Enumerated on `CC1`, bound by both kernel `IOUSBHostHIDDevice` and DriverKit `AppleUserUSBHostHIDDevice`, interactive cursor & clicks verified.
- **Secondary Interrupters & ADSP GLINK**: `ir1` delivered 9,029+ transfer completions with 0 strays; ADSP GLINK initialized in ~247 ms and tracked every attach/detach cleanly.

## Role-Handoff Status (2026-12-18)

The default `piano-usbhost=6` Host configuration is unchanged. Dynamic role management remains opt-in. The current candidate configuration is `piano-usbhost=4 piano-usbhost-handoff=6 piano-usb=2 piano-usb-handoff=1 piano-usb-smmu=2`. It uses MuyuPower's UCSI status snapshot, waits for PianoDwc3 to park before lending DWC3, and returns the controller through the same service token. Offline UCSI, lease, gadget, and shared-S1 tests pass. Keep handoff disabled for normal use until a complete role transition and fault-free return are verified.

On 2026-12-18 the candidate RAM image booted twice via `fastboot boot`. On each boot the Mac enumerated `piano macOS debug` (1209:0001) at 480 Mbit/s. CDC ACM echoed 64 random payloads byte-for-byte (32, 63, 64, 65, 511, 512, 513 and 1024 bytes repeated eight times, 22,272 bytes each way). After a cable disconnect and reconnect during the second boot, the Mac created a new USB registry entry and all 64 echo checks passed again. This covers device-mode reconnect without a Host session. The echo endpoint does not expose kernel logs. Check the tablet’s `piano-usbhost-handoff` counters, parked/reclaim logs, Bank 69 faults and panic records separately.

`PianoDwc3` wires the CDC-NCM callbacks behind `piano-usb-ncm=1|auto` (or legacy `piano-usb-net=1`; safe default `0` until live hardware verification — see [`docs/USB-NCM-LAB.md`](../../../../plans/USB-NCM-LAB.md)). CDC-NCM device-mode hardware validation, Type-C PD hub simultaneous power-sink and multi-device hotplug, plus USB audio/video isochronous `ir2` traffic remain real-device coverage items. No matching device was connected for this verification pass.

The current offline verification passed `bash tools/test-host.sh --all`, `drivers/soc/usb/host/PianoDwc3/tests/run-host-tests.sh`, `drivers/soc/usb/host/tests/run-host-tests.sh`, `python3 tools/checks/check-porting.py`, and `python3 tools/privacy-scan.py --staged`. A local collection and boot/RAM image build also completed. The images were not sent to a device.

See [muyu USB validation](MUYU-USB-VALIDATION.md) for native PHY training, CDC-NCM, role handoff, sleep gates and the KC dependency analysis.
