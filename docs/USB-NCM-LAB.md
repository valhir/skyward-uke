# USB-NCM Wired Lab Link (`D1`)

Direct USB-C Ethernet link between the Mac host (`169.254.77.1/24`) and Xiaomi Pad 7 Pro (`muyu`, `169.254.77.2/24`) using CDC-NCM 1.0 over the existing DWC3 gadget stack. Eliminates Wi-Fi/proxy flakiness for SSH, deploy, and benchmarking while keeping automatic USB host switching when a flash drive or dock is plugged in.

## 1. Existing Capability Inventory

| Component | Path | Status Before D1 |
|---|---|---|
| DWC3 device-mode gadget core | `drivers/soc/usb/host/PianoDwc3/Dwc3Gadget.h` | Complete CDC-ACM + optional CDC-NCM (NTB16 TX/RX, class requests, alt 0/1, `ConnectionSpeedChange` + `NetworkConnection` notifications, ZLP handling) |
| CDC-NCM framing & queue | `drivers/soc/usb/host/PianoDwc3/Ncm.h` | Complete `NtbWriter`, `parseNtb16`, `ntbParameters`, `FrameRing`, `NetStats` (host-tested in `tests/ncm_host.cpp`) |
| USB descriptors & MACs | `drivers/soc/usb/host/PianoDwc3/UsbDescriptors.h` | Composite USB 2.0 IAD (VID `1209:0001`), fixed locally administered MACs: tablet `kNetDeviceMac` (`025049414E02`), Mac `kNetHostMac` (`025049414E03`) |
| Tablet `IOEthernetController` | `drivers/soc/usb/host/PianoDwc3/PianoUsbNet.cpp` | Complete non-built-in, non-primary Ethernet interface (`en1` or next free unit) compiled into `PianoDwc3` (`IONetworkingFamily` vtable checked) |
| Device kext | `drivers/soc/usb/host/PianoDwc3/PianoDwc3.cpp` | Already wired `piano-usb-net=1` to `pianonet::init` / `startThread` / `planTxFifos` / `gadget.bind(..., net)` |
| Role policy & switch | `drivers/soc/usb/host/PianoUsbHost/UsbHostSurvey.h`, `PortRole.h` | `decideRole()` + `RoleSwitch` (1 s debounce to host, immediate return to device) |
| UCSI / PAN owner | `drivers/soc/power/MuyuPower.cpp`, `PmicGlinkUcsi.h` | Owns `PMIC_RTR_ADSP_APPS` GLINK (`0x800c` PAN, `0x800b` UCSI, `0x800a` BATTMGR); exposes `muyu_power_port_snapshot`, `muyu_power_set_usb_role_monitor`, `sm8750_port_events`, `sm8750_usbc_wake_attach` |

## 2. Gaps Found and Fixed

1. **No `piano-usb-ncm=0/1/auto` policy or runtime override**: `PianoDwc3.cpp` only checked legacy integer `piano-usb-net=1`, had no `sysctl` override, and `PianoUsbHost.cpp` had no awareness of a forced-NCM override.
   - **Fixed**: Added portable `drivers/soc/usb/host/PianoUsbHost/NcmLab.h` (`NcmMode`, `parseNcmMode`, `decideNcmRole`, `NcmRoleMachine`, IPv4/MAC/frame helpers).
   - Wired `piano-usb-ncm=0|1|auto` (with legacy `piano-usb-net=1` fallback) and runtime `kern.piano_usb_ncm` RW `sysctl` (`0`=off, `1`=force-on, `2`=auto) into `PianoDwc3.cpp` (publishing `piano-usb-ncm`, `piano-usb-ncm-ip`, `piano-usb-ncm-mac`) and `PianoUsbHost.cpp` (publishing `piano-usbhost-ncm` and refusing/returning from host mode when `piano-usb-ncm=1`).
2. **No fixed link-local setup scripts or LaunchDaemon**:
   - **Fixed**: Added `tools/macos-lab/setup-ncm-host.sh` (`169.254.77.1/24`, auto-detects Mac `kNetHostMac` `025049414E03` or `networksetup` port name), `tools/macos-lab/setup-ncm-tablet.sh` (`169.254.77.2/24`, auto-detects tablet `kNetDeviceMac` `025049414E02` or `PianoUsbNet` IORegistry entry, checks `sshd` listener), and optional `tools/macos-lab/com.muyu.ncm.plist` (installed via `install.sh --with-ncm`).
3. **Lab tooling hardcoded Wi-Fi `10.66.255.43`**:
   - **Fixed**: Added `muyu-lab select-host`, `muyu-lab ncm-up`, and `ncm` status in `muyu-lab health`. Updated `tools/iterate.sh` (including re-probing in the post-reboot `health` wait loop) and `tools/bench/run.sh` to probe `169.254.77.2:22` first and fall back to `MUYU_HOST` (`10.66.255.43`).
4. **No unit tests for role override, IP/framing helpers, or endpoint selection**:
   - **Fixed**: Added `drivers/soc/usb/host/PianoUsbHost/tests/ncm_lab_host.cpp` (wired into `drivers/soc/usb/host/tests/run-host-tests.sh`) and `UsbNcmLabTests` in `tests/tools/test_macos_lab.py`.
5. **Stale note in `drivers/soc/usb/host/README.md`**: Line 76 claimed `PianoDwc3` did not enable NCM callbacks, even though `PianoDwc3.cpp` already wired `piano-usb-net=1`. Updated that line.

## 3. Role Selection & Override Semantics

| UCSI Partner (remote end) | Tablet Data Role | `piano-usb-ncm=0` | `piano-usb-ncm=1` | `piano-usb-ncm=auto` |
|---|---|---|---|---|
| `DFP` (Mac host) | `UFP` | Device (ACM only) | Device + CDC-NCM | Device + CDC-NCM |
| Disconnected / `none` / `debug` | — | Device (ACM only) | Device + CDC-NCM | Device + CDC-NCM (armed) |
| `UFP` / `cable+UFP` (flash drive / dock) | `DFP` | Host (handoff if enabled) | Device + CDC-NCM (blocks host) | Host (1 s debounce; instant return on unplug) |
| `audio` | — | `none` | Device + CDC-NCM | `none` |

- **Default**: Safe opt-in `0` when neither `piano-usb-ncm` nor legacy `piano-usb-net` is present, because live CDC-NCM enumeration and dynamic role handoff on `muyu` are not yet hardware-verified. Once verified on device, pass `piano-usb-ncm=auto` (or `piano-usb-ncm=1` to pin device/NCM).
- **Candidate boot-args**:
  - Automatic UCSI role switching + NCM:
    `piano-usb=2 piano-usb-handoff=1 piano-usb-smmu=2 piano-usb-ncm=auto piano-usbhost=4 piano-usbhost-handoff=6 piano-usbhost-smmu=2 piano-usbhost-qmp-init=1`
  - Pinned Mac lab NCM (no host handoff):
    `piano-usb=2 piano-usb-smmu=2 piano-usb-ncm=1 piano-usbhost=1`
- **Runtime `sysctl` override**:
  - `sudo sysctl -w kern.piano_usb_ncm=1` — forces device/NCM (immediately returns controller from host mode if `PianoUsbHost` holds a loan).
  - `sudo sysctl -w kern.piano_usb_ncm=2` — restores `auto` UCSI role selection.
  - `sudo sysctl -w kern.piano_usb_ncm=0` — disables NCM (USB descriptor enable/disable takes effect on next reboot/reload).

## 4. Setup

### Tablet (muyu)

1. Boot with `piano-usb-ncm=auto` or `piano-usb-ncm=1` (and `piano-usb=2 piano-usb-smmu=2`).
2. Confirm `PianoUsbNet` interface and MAC `025049414E02` (`kNetDeviceMac`):
   ```sh
   ioreg -r -c PianoUsbNet -l | grep -E 'BSD Name|IOMACAddress'
   ```
3. Configure `169.254.77.2/24` and verify `sshd` is listening (on all interfaces `*.22` or specifically `169.254.77.2:22`):
   ```sh
   sudo ./tools/macos-lab/setup-ncm-tablet.sh
   sudo ./tools/macos-lab/setup-ncm-tablet.sh --check-sshd
   ```
   Optional LaunchDaemon persistence (runs at load and re-checks every 30 s for replug):
   ```sh
   sudo ./tools/macos-lab/install.sh --with-ncm
   ```
   If `sshd` is restricted via `ListenAddress` in `/etc/ssh/sshd_config`, ensure either default all-interfaces listening or add `ListenAddress 169.254.77.2` and reload Remote Login.

### Mac Host

1. Plug USB-C cable between Mac and tablet.
2. Auto-detect the CDC-NCM interface (`025049414E03` / `piano network`) and assign `169.254.77.1/24`:
   ```sh
   ./tools/macos-lab/setup-ncm-host.sh
   ./tools/macos-lab/setup-ncm-host.sh --check
   ```
   Pass `--interface enX` if macOS assigns an unexpected port name, or `--dry-run` to preview.

### Automatic Endpoint Selection

`tools/iterate.sh` and `tools/bench/run.sh` automatically call `tools/macos-lab/muyu-lab select-host`:
- Probes `MUYU_NCM_HOST` (`169.254.77.2`) TCP port `22` (timeout `MUYU_PROBE_TIMEOUT_S`, default `1.0` s).
- Uses `169.254.77.2` when reachable, otherwise falls back to `MUYU_HOST` (`10.66.255.43`).
- Explicit `--host` (`iterate.sh`) or `MUYU_HOST` (`bench/run.sh`) bypasses probing.
- Set `MUYU_LAB_DISABLE_NCM=1` to force Wi-Fi fallback.

## 5. Hardware Acceptance Test

1. Boot tablet with `piano-usb-ncm=1` (or `piano-usb-ncm=auto`) and run `setup-ncm-tablet.sh --check-sshd`.
2. On Mac, run `./tools/macos-lab/setup-ncm-host.sh --check` and verify `peer_reachable: true`.
3. **Disable Mac Wi-Fi** (`networksetup -setairportpower en0 off`).
4. Verify SSH over the wired link:
   ```sh
   ssh muyu@169.254.77.2 'uname -a && ifconfig | grep 169.254.77.2'
   ```
5. Run 1 benchmark round over the wired link (no Wi-Fi):
   ```sh
   MUYU_ROUNDS=1 ./tools/bench/run.sh ncm-accept-r1
   ```
6. (For `piano-usb-ncm=auto` only) Unplug Mac, attach a USB flash drive or dock, confirm `PianoUsbHost` transitions to host mode after ~1 s debounce, unplug it, replug Mac, and confirm `169.254.77.2:22` returns cleanly with zero SMMU Bank 69 faults.

## 6. Offline Verification

```sh
drivers/soc/usb/host/PianoDwc3/tests/run-host-tests.sh
drivers/soc/usb/host/tests/run-host-tests.sh
python3 -B -m unittest tests/tools/test_macos_lab.py
python3 -B tools/pr-check --quick
python3 -B tools/pr-check --kext-compile --kext-name PianoDwc3,PianoUsbHost,PianoXhciHost
```
