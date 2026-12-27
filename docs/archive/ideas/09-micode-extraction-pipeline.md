<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #9 — MiCode `muyu` Hardware Metadata Extraction Pipeline (Clean-Room)

> **Status**: Research & architecture design. **No kernel/driver code or GPL source copied.**

## Verdict

**GO** — Highest leverage, lowest risk enabler for all remaining unported `muyu` peripherals and display/panel tuning. Strictly clean-room: extract **facts/metadata only** (addresses, GPIOs, clock offsets, DCS command bytes, timing tables), never GPL C code.

---

## 1. Current Local State (`boards/muyu/`)

Checked local files in [`boards/muyu/`](../../../boards/muyu/):
- `muyu.dts` (39 lines): minimal reserved-memory + CPU E/P hints only.
- `sm8635.dtsi` (102 lines): GICv3, CPUs, PSCI, disabled `ufshc@1d84000` anchor only.
- `board.toml` (685 lines): manually verified subset of panel, backlight, UFS, touch, GPU, thermal, SPMI, input, Wi-Fi, USB, power, audio, video facts.
- **No MiCode kernel tree or full vendor DTS is locally present in this repository.**

## 2. Unported / Incomplete Hardware Inventory on `muyu`

Derived from [`docs/UPGRADE-PLAN.md`](../../plans/UPGRADE-PLAN.md), [`boards/muyu/board.toml`](../../../boards/muyu/board.toml), and `drivers/soc/display/PianoDpu/`:

| Subsystem | Current Repo Status | Key Missing Hardware Facts |
| --- | --- | --- |
| **Panel CABC / Dimming DCS** | [`DpuPanel.h`](../../../drivers/soc/display/PianoDpu/DpuPanel.h#L83) allowlists only `0x28/0x10/0x11/0x29` | Exact DCS sequences for `0x55` (CABC / content adaptive brightness), `0x51` (DBV brightness if used), `0x53` (control display / dimming), and whether CSOT O81 uses DCS dimming alongside KTZ8866 I2C backlight |
| **Refresh-rate switch DCS & 7-mode table** | [`DpuModes.h`](../../../drivers/soc/display/PianoDpu/DpuModes.h#L251-L252) returns `{}`; `dpu_board.py` has only 120/60/144 | Exact porch values (`hfp`, `vfp`) and any `qcom,mdss-dsi-timing-switch-command` DCS tables for `90 / 50 / 48 / 30 Hz` and `144 Hz` |
| **Sensors (`MuyuSensors` + `MuyuAuto`)** | Unported | ADSP SSC sensor roster, ALS/accel/gyro orientations, `persist` calibration keys |
| **Camera (`PianoCamera`)** | Unported | Front/rear sensor compatible strings, CSI/CCI/I2C bases, clocks, regulators, reset/power GPIOs, MCLK |
| **Stylus (Focus Pen / Digitizer)** | Unported | Pen charge/hall/BLE/I2C or Novatek NT36532E active-stylus protocol & report descriptors |
| **Fingerprint sensor** | Unported | Side-button sensor vendor/SPI bus/IRQ/reset GPIO/trustzone dependency (confirm whether hardware path is accessible at EL1 or TEE-locked) |
| **Keyboard cover & Hall sensor** | Probed as `IICKeyboard (XM_O81_V209-0729)`; Hall GPIO97 marked `TODO` ([`board.toml`](../../../boards/muyu/board.toml#L431)) | Exact I2C bus/addr, IRQ/power GPIOs, Hall sensor GPIO vs `piano_pdc.h` |
| **External DisplayPort (`PianoDp`)** | Stub header [`DpFake.h`](../../../drivers/soc/display/PianoDp/DpFake.h) | QMP ComboPHY DP mode regs, AUX/HPD/SBU mux sequences for `sm8635` |
| **Known conflicts to resolve** | [`UPGRADE-PLAN.md`](../../plans/UPGRADE-PLAN.md#L72) | `VIDEO_CC` `mvs0_shift`/`mvs0c_shift`: `0x8128/0x812c` (`board.toml`) vs `0x8144/0x8148` (`VideoHw.h`); `kDsiShadow` offsets in `DpuRefresh.h` |

## 3. Clean-Room Extraction Pipeline

```mermaid
flowchart LR
    A["1. Upstream MiCode<br/>(external, read-only, never committed)"] --> B["2. Automated Metadata Extractor<br/>(DTS / binding JSON/TOML only;<br/>NO GPL C code copied)"]
    B --> C["3. Privacy & Compliance Gate<br/>(tools/privacy-scan.py + license header)"]
    C --> D["4. W7 DevProxy Validation<br/>(read-only MMIO/I2C/SPI/DCS probe on live muyu)"]
    D --> E["5. Clean Driver Skeleton<br/>(BSD-2-Clause-Patent / local repo conventions)"]
```

### Pipeline Stages

1. **Source acquisition (external workspace, never checked into this repo)**
   - Repository to inspect: **`MiCode/Xiaomi_Kernel_OpenSource`** (SM8635 / `cliffs` / `muyu` branch — verify exact branch name against GitHub when fetching, as Xiaomi publishes per-SoC/device branches such as `muyu-v-oss` / `cliffs-*`).
   - Target artifacts (read-only reference):
     - Device tree overlays: `arch/arm64/boot/dts/vendor/qcom/` (`cliffs*.dtsi`, `muyu*.dtsi`, `display/o81*` panel DTSI files for CSOT `42_02_0b`).
     - Vendor techpack bindings (display, camera, sensors, input, fingerprint).
   - **Rule**: Never commit raw DTS dumps, vendor binaries, or GPL C snippets into `xiaomipad7pro-macos`.

2. **Structured metadata extraction (scripted, non-copyrightable hardware facts)**
   - Emit deterministic TOML/JSON schemas (matching [`boards/muyu/board.toml`](../../../boards/muyu/board.toml) style):
     - `reg` base/size, `interrupts` (GIC SPI), `iommus` (SMMU stream IDs)
     - Clock/GDSC register names and offsets
     - GPIOs (pin number, active polarity, pull)
     - Panel mode timings (`hfp`, `hsync`, `hbp`, `vfp`, `vsync`, `vbp`, `pixel_clock_hz`) and DCS byte arrays (`cmd`, `payload[]`, `delay_ms`)
   - Record provenance (repo URL, branch/tag/commit hash, file path) in metadata comments — zero GPL prose or code copied.

3. **Compliance check**
   - Pass extracted metadata through [`tools/privacy-scan.py`](../../../tools/privacy-scan.py) (ensure no serials, MACs, calibration blobs, or firmware binaries leak).

4. **Validation via W7 DevProxy (live hardware truth)**
   - Cross-check extracted register bases, IDs, and read-only states against live `muyu` via the W7 DevProxy probe layer before enabling any write paths.
   - Reconcile conflicts automatically (e.g., `VIDEO_CC` shift offsets, `kDsiShadow` DB mode/flush).

5. **Clean driver skeleton generation**
   - Generate BSD-2-Clause-Patent header/skeleton stubs containing:
     - `constexpr` hardware fact header (`<Subsys>Hw.h`)
     - Host unit test stub wired into `tools/host-tests.py`
     - Feature-gated boot-arg default-off (`=0`) until pure-RAM verified

## 4. Feasibility, Gain, Effort & Risk

| Dimension | Assessment |
| --- | --- |
| **Feasibility** | **High** — `dtsi` / `panel.dtsi` parsing is straightforward Python (`dtc`/regex AST); W7 DevProxy handles validation |
| **Gain** | Unblocks 144/90/50/48/30 Hz tables, CABC, sensors, camera, Hall/keyboard cover, and resolves existing register conflicts systematically |
| **Effort** | **Small–Medium** (3–5 days for extractor CLI + schema + first target: display panel DCS/modes + `VIDEO_CC` conflict) |
| **Legal / Compliance Risk** | **Low** if strictly limited to hardware facts (addresses, bitfields, protocol bytes) with provenance recorded and zero GPL source copying |
| **Technical Risk** | **Low** (read-only metadata extraction + W7 probe validation) |
