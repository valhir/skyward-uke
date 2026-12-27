<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoDp — SM8635 (`muyu` / `cliffs`) USB-C DisplayPort Alt-Mode Driver

Clean-room `BSD-2-Clause-Patent` DisplayPort 1.4 Alt-Mode driver, `WCD939x` SBU/AUX switch controller, QMP DP PHY v6.0.0 (`4nm-v1.1`) state-machine interface, and `/arm-io/dispext0` `IOMobileFramebuffer` bridge for Xiaomi Pad 7 Pro (`muyu`).

> **License Firewall**: This directory contains **zero** GPL-2.0 code or vendor analog register tables. The QMP DP PHY v6.0.0 layer (`QmpDpPhyDriver` in `PianoDpCore.h`) exposes a parameterized clean-room state machine and calibration interface (`QmpDpPhyCalParams` / `QmpDpPhyOps`).

## Opt-In Boot-Arg Gating (`piano-dp`, default `0`)

| Value | Behavior |
|-------|----------|
| `0` (default) | Completely inert. `probe()` returns `nullptr`; zero MMIO maps, I2C, GPIO, PMIC, or threads. |
| `1` | PMIC GLINK AltMode (`0x800c` PAN) + `Wcd939xAuxSwitch` + AUX/DPCD/EDID discovery. |
| `2` | Level 1 + QMP DP PHY v6.0.0 PLL + CR+EQ link training + MSA/TU/MVID + P0 TPG. |
| `3` | Level 2 + DPU 10.0.1 `CTL_1`/`INTF_0` scanout + `/arm-io/dispext0` `PianoExternalDisplay` hotplug. |

`DpFake.h` preserves the existing `piano-dp-fake*` D6 configuration API used by `NativeGopDisplay` and adds an opt-in offline hardware fixture (`#define PIANO_DP_FAKE_HW`) for host unit tests.

## Verified SM8635 Hardware Facts (`live-fdt.dts`)

- **QMP Combo PHY**: `ssphy@88e8000` (`0x088e8000`, size `0x3000`), `vdd=pmxr2230_l3`, `core=pmxr2230_l4`, `gdsc=gcc_usb3_phy_gdsc (0x00150018)`, `portselect` GPIO **122** (`usb0_phy_ps`), GCC resets `0x14`/`0x16`.
- **`sde_dp`** (DT node name typo `@ae154000`; actual `reg` base is **`0x0af54000`**):
  - `dp_ahb`: `0x0af54000` (`0x104`), `dp_aux`: `0x0af54200` (`0xc0`), `dp_link`: `0x0af55000` (`0x770`)
  - `dp_p0`: `0x0af56000` (`0x9c`), `dp_p1`: `0x0af57000` (`0x9c`)
  - `dp_pll`: `0x088ea000` (`0x200`), `dp_ln_tx0`: `0x088ea200` (`0x200`), `dp_ln_tx1`: `0x088ea600` (`0x200`), `dp_phy`: `0x088eaa00` (`0x200`), `usb3_dp_com`: `0x088e8000` (`0x20`)
  - `hdcp_physical`: `0x0aee1000` (`0x34`), `gdsc`: `0x0af09000` (`0x14`, `disp_cc_mdss_core_gdsc`)
  - IRQ: `mdss_mdp` GIC SPI `0x53` (83), child IRQ `0x0c` (12)
  - Capabilities: `phy-version=0x600`, `pll-revision="4nm-v1.1"`, `max-pclk=675000 kHz`, `max-lclk=540000 kHz` (HBR2), widebus/DSC/FEC supported
  - Verbatim `aux-cfg0..9`: `[0x20,0x00], [0x24,0x13], [0x28,0xa4], [0x2c,0x00], [0x30,0x0a], [0x34,0x26], [0x38,0x0a], [0x3c,0x03], [0x40,0xb7], [0x44,0x03]`
- **`dispcc`**: `0x0af00000` (`0x20000`), clock IDs: `aux=0x0c`, `link=0x0f`, `link_src=0x10`, `link_iface=0x12`, `strm0_pclk=0x13`, `pclk_rcg=0x14`, `strm1_pclk=0x15`, `pclk1_rcg=0x16`.
- **`wcd_usbss`**: `wcd939x_i2c@e` under `qupv3_se0_i2c` (`0x00a80000`, SPI `0x161`), addr `0x0e`, `vdd-usb-cp=pmxr2230_l7` (1.8 V), `reset-gpios` = GPIO **119**, SPMI IRQ `0x00 0xb6 0x01 0x03`, nvmem `sdam@b600` (`0x51`, covering `usb-mode@50`).
- **Display SMMU**: `smmu_sde_unsec` SID `0x1c00` mask `0x02`.
- **DPU 10.0.1 (`cliffs`)**: On SM8635 cliffs, `LM_4`/`LM_5` are dummy (`0xf0f`), so external DP plans `CTL_1` + `INTF_0` with `LM_2`/`LM_3` and `DMA3`/`DMA4` (`MERGE_3D_2` @ MDP `0x66700`). Matches `drivers/soc/display/PianoDpu/DpuHw.h`.
- **PMIC GLINK**: AltMode owner `0x800c` (PAN) + UCSI owner `0x800b` (`SET_UOR(DFP)` builder).

## Hardware Bring-Up Calibration Checklist

1. **QMP DP PHY v6.0.0 (`4nm-v1.1`)**: Bind `muyu_qmp_dp_phy_cal_ops` to populate board-calibrated PLL divider and TX swing/pre-emphasis tables from live measurements or vendor-authorized documentation.
2. **`WCD939x` USB-SS I2C**: Confirm exact register offsets/bitfields of `wcd939x_i2c@e` via read-only probe over `qupv3_se0_i2c @ 0x00a80000` before enabling active switching.
3. **`dispcc` clock offsets**: Bind `muyu_dp_vote_*` using exact `dispcc-cliffs` CBCR/RCG byte offsets corresponding to clock IDs `0x0c..0x16`.
4. **DPU 10.0.1 pipe ownership**: Wire `piano_dpu_release_dp_pipes()` in `PianoDpu` so internal DSI (`CTL_0`) never contends with external DP (`CTL_1`) on `DMA3`/`DMA4`/`LM_2`/`LM_3`.
5. **External framebuffer ABI**: Link `PianoExternalDisplay.cpp` against the macOS 27.3 `IOMobileFramebufferLegacy` support library (`NativeLegacyRequest.h`, `OriginalLegacyFramebufferABI.h`, `native_legacy_*` symbols).

## Build Registration Notes (Not Modified in This Track)

Per Track Z41-2 scope isolation, shared build files were **not** edited. To integrate `PianoDp` into the kernel collection build:

1. Create a descriptor manifest (e.g. `drivers/soc/display/dp/PianoDp.json`) matching `drivers/soc/display/dpu/PianoDpu.json`, with bundle `com.unixnu.driver.PianoDp` and `IOClass` `PianoDp`.
2. In `tools/build-support/drivers.py`:
   - Add a `dp_driver` builder compiling `drivers/soc/display/PianoDp/PianoDp.cpp` (and `PianoExternalDisplay.cpp` once `NativeLegacyRequest.h` / `OriginalLegacyFramebufferABI.h` are exposed on the include path).
   - Register `'PianoDp'` in the native kext list **after** `PianoDpu` and `ARMPlatformStandIn`.
3. Add `PianoDp` to the KC kext list and link `PianoDp`'s `Info.plist` personality.

## Host Unit Tests

Run all standalone ASan/UBSan tests offline:

```sh
sh drivers/soc/display/PianoDp/tests/run-host-tests.sh
```
