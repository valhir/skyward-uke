# SM8635 (`muyu`) DPU 10.x Hardware Cursor & Pipe Readback Audit

Status: **On-device read-only readback completed on `winZ11` (`adf160bc...`, `muyu-devproxy=1`, display lit, `27` reads, `0` writes, `4` denied).**  
Zero GPL source code was copied. Keep all four `DpuCursor.h` verification flags `false` until a separate reviewed patch updates the constants and runs DMA cursor bring-up tests without underrun `0x14000000`.

## 0. Live `winZ11` DPU 10.0.1 Readback Summary

| Register | Phys Addr | Live Value (Hex) | Meaning / Next Action |
|---|---|---:|---|
| `MDSS HW_VERSION` | `0x0ae00000` | `0xa0010000` | SM8635 DPU 10.0.1 confirmed |
| `TOP0 DANGER/SAFE` | `0x0ae00360` / `0x364` | `0x0` / `0x0` | Note: `kTopDanger`/`kTopSafe` sit at `kMdp + 0x360/0x364` (`0x0ae01360/0x364`) |
| `VIG0 OP_MODE` | `0x0ae05038` | **`0x80000001`** | **Bit 31 (`PE_OVERRIDE`) SET on SM8635 DPU 10.0.1** |
| `VIG0 FETCH_CONFIG` | `0x0ae05048` | `0x000c0087` | Active primary pipe fetch cfg |
| `VIG0 DANGER/SAFE` | `0x0ae05060` / `0x64` | **`0x0000ffff` / `0x0000ff00`** | Reference QoS LUTs |
| `VIG0 CREQ0/CREQ1` | `0x0ae05074` / `0x78` | **`0x44556666` / `0x00112233`** | Reference CREQ LUTs |
| `VIG0 SW_PIX_EXT` | `0x0ae05100/10/20` | `0x0 / 0x0 / 0x0` | Zeroed on boot-active VIG0 |
| `DMA0 OP_MODE` | `0x0ae25038` | **`0x80000000`** | **Bit 31 (`PE_OVERRIDE`) SET on DMA0** |
| `DMA0 DANGER/SAFE` | `0x0ae25060` / `0x64` | **`0x0055aaff` / `0x0000f000`** | Active DMA0 QoS LUTs |
| `DMA0 CDP_CNTL` | `0x0ae25134` | `0x00000000` | CDP disabled |
| `DMA1 OP_MODE` | `0x0ae27038` | **`0x80000000`** | **Bit 31 (`PE_OVERRIDE`) SET on DMA1** |
| `LM0 blend0..` | `0x0ae45020/2c/38` | `0x400 / 0x0 / 0x400` | Live stage blend cfg (read full `+0x0/+0x4` pairs before flipping `kBlendModeVerified`) |
| Write self-test | `0x0ae00360` | `status=9` (`read-only`) | Fail-closed RO verified |
| Deny self-test | `0x81d00000` / `0x0b220000` | `status=8` (`out-of-range`) | SMEM & PDC remain blocked |
| `TOP0 DANGER/SAFE` (correct MDP off) | `0x0ae01360` / `0x364` | `0x0 / 0x0` | Zeroed on boot-active TOP0 |
| `DMA0 FETCH_CONFIG / QOS_CTRL` | `0x0ae25048` / `0x6c` | **`0x00000087` / `0x00000001`** | Live SM8635 DMA0 fetch & QoS ctrl |
| `DMA0 CREQ0 / CREQ1` | `0x0ae25074` / `0x78` | **`0x44556677` / `0x00112233`** | Live SM8635 DMA0 CREQ LUTs |
| `DMA0 SW_PIX_EXT` | `0x0ae25100/10/20` | `0x0 / 0x0 / 0x0` | Zeroed (unscaled `PE_OVERRIDE=1`) |
| `DMA1 FETCH_CONFIG / QOS_CTRL` | `0x0ae27048` / `0x6c` | **`0x00000087` / `0x00000001`** | Matches DMA0 |
| `DMA1 CREQ0 / CREQ1` | `0x0ae27074` / `0x78` | **`0x44556677` / `0x00112233`** | Matches DMA0 |
| `DMA1 SW_PIX_EXT` | `0x0ae27100/10/20` | `0x0 / 0x0 / 0x0` | Matches DMA0 |
| `CTL0 LAYER0 / EXT..4` | `0x0ae16000` / `0x40..b8` | `0x0100002d` / `0x0` | Single-layer active staging |
| `CTL0 FETCH_ACTIVE / LAYER_ACTIVE` | `0x0ae160fc` / `0x130` | `0x00030000` / `0x0` | `VIG0` + `VIG1` active |
| `LM0` stages `0..3` (`OP` / `CONST_ALPHA`) | `0x0ae45020..0x0ae4506c` | **`0x00000400` / `0x00ff0000`** | 8-bit `CONST_ALPHA` (`FG=0xff, BG=0x00`) |
| `LM1` stages `0..1` (`OP` / `CONST_ALPHA`) | `0x0ae46020..0x0ae4603c` | **`0x00000400` / `0x00ff0000`** | Matches LM0 |

## 1. Exposed Read-Only Windows (`boards/muyu/muyu.dts` / `DevProxyPolicy.h`)

All bases match `drivers/soc/display/PianoDpu/DpuHw.h` (`kMdss = 0x0ae00000`, `kMdp = 0x0ae01000`).

| Window Name | Base PA | Size | MDP Offset | Purpose |
|---|---:|---:|---|---|
| `dpu-mdss-top` | `0x0ae00000` | `0x2000` | MDSS `+0x0`, MDP `+0x0` | `HW_VERSION`, `UBWC_*`, `TOP0` `INTR*`, `DANGER`/`SAFE` (`0x360/0x364`) |
| `dpu-vig0` | `0x0ae05000` | `0x1000` | `kMdp + 0x04000` | SSPP `VIG0` (primary reference pipe for QoS / `OP_MODE` / `SW_PIX_EXT`) |
| `dpu-vig1` | `0x0ae07000` | `0x1000` | `kMdp + 0x06000` | SSPP `VIG1` |
| `dpu-ctl` | `0x0ae16000` | `0x4000` | `kMdp + 0x15000` | `CTL0..3` (`CTL_LAYER*`, `FETCH_ACTIVE`, `LAYER_ACTIVE`) |
| `dpu-dma0` | `0x0ae25000` | `0x1000` | `kMdp + 0x24000` | SSPP `DMA0` (cursor candidate) |
| `dpu-dma1` | `0x0ae27000` | `0x1000` | `kMdp + 0x26000` | SSPP `DMA1` (cursor candidate) |
| `dpu-dma2` | `0x0ae29000` | `0x1000` | `kMdp + 0x28000` | SSPP `DMA2` |
| `dpu-dma3` | `0x0ae2b000` | `0x1000` | `kMdp + 0x2a000` | SSPP `DMA3` |
| `dpu-dma4` | `0x0ae2d000` | `0x1000` | `kMdp + 0x2c000` | SSPP `DMA4` |
| `dpu-lm` | `0x0ae45000` | `0x4000` | `kMdp + 0x44000` | `LM0..3` (`OP_MODE`, `OUT_SIZE`, 11 blend stages `0x20 + 0x18 * s`) |

> **Precondition:** Only read `0x0ae*` while the display is active (MDSS GDSC and AHB/MDP clocks enabled). Reading unclocked MDSS registers can stall the bus.

## 2. Exact Readback Slots for `DpuCursor.h`'s 4 `=false` Flags

### Flag 1: `kOpModePeOverrideVerified` (currently `false`, `kOpModePlaceholder = 0u`)
Read `SSPP_SRC_OP_MODE` (`+0x38`) on active primary pipe (`VIG0`/`VIG1`) and spare `DMA0..4`:
- `0x0ae05038` (`VIG0 +0x38`), `0x0ae07038` (`VIG1 +0x38`)
- `0x0ae25038` (`DMA0 +0x38`), `0x0ae27038` (`DMA1 +0x38`), `0x0ae29038` (`DMA2 +0x38`), `0x0ae2b038` (`DMA3 +0x38`), `0x0ae2d038` (`DMA4 +0x38`)
- Also read `0x0ae05048` (`VIG0 FETCH_CONFIG`) and `0x0ae25048` (`DMA0 FETCH_CONFIG`).
- Goal: confirm whether SM8635 DPU 10.x sets `PE_OVERRIDE` bit 31 (never copy DPU 12.0's `1u << 31` blindly).

### Flag 2: `kSwPixExtVerified` (currently `false`, `kPixExtOffsets = {0x100u, 0x110u, 0x120u}`)
Read all three component triples (`+0x0`, `+0x4`, `+0x8`) on `VIG0`, `VIG1`, `DMA0`, `DMA1`:
- `VIG0`: `0x0ae05100..0x0ae05108`, `0x0ae05110..0x0ae05118`, `0x0ae05120..0x0ae05128`
- `VIG1`: `0x0ae07100..0x0ae07108`, `0x0ae07110..0x0ae07118`, `0x0ae07120..0x0ae07128`
- `DMA0`: `0x0ae25100..0x0ae25108`, `0x0ae25110..0x0ae25118`, `0x0ae25120..0x0ae25128`
- `DMA1`: `0x0ae27100..0x0ae27108`, `0x0ae27110..0x0ae27118`, `0x0ae27120..0x0ae27128`
- Goal: capture boot/active `SW_PIX_EXT` words to determine exact DMA cursor pixel-extension encoding on DPU 10.x.

### Flag 3: `kBlendModeVerified` (currently `false`, placeholders `0x00000600u` / `0x00ff00ffu`)
Read active `LM0`/`LM1` blend stages (`stage(s) = 0x20 + 0x18 * s`, `BLEND_OP = +0x0`, `CONST_ALPHA = +0x4`):
- `LM0`: `0x0ae45020 + 0x18 * s` (`BLEND_OP`), `0x0ae45024 + 0x18 * s` (`CONST_ALPHA`) for `s = 0..10` (`0x0ae45020..0x0ae45114`)
- `LM1`: `0x0ae46020 + 0x18 * s` (`BLEND_OP`), `0x0ae46024 + 0x18 * s` (`CONST_ALPHA`) for `s = 0..10` (`0x0ae46020..0x0ae46114`)
- Also cross-check active staging via `CTL0` (`0x0ae16000` `LAYER0`, `0x0ae16040` `EXT`, `0x0ae16070` `EXT2`, `0x0ae160a0` `EXT3`, `0x0ae160b8` `EXT4`, `0x0ae160fc` `FETCH_ACTIVE`, `0x0ae16130` `LAYER_ACTIVE`).
- Goal: confirm coverage vs premultiplied alpha bits and 8-bit vs 10-bit `CONST_ALPHA` layout (do NOT copy DPU 12.0's `0x40000602u` / `0x03ff0000u`).

### Flag 4: `kQosLutVerified` (currently `false`, `kQosOffsets = {0x60u, 0x64u, 0x74u, 0x78u, 0x134u}`)
Read `DANGER_LUT` (`+0x60`), `SAFE_LUT` (`+0x64`), `QOS_CTRL` (`+0x6c`), `CREQ_LUT_0` (`+0x74`), `CREQ_LUT_1` (`+0x78`), and `CDP_CNTL` (`+0x134`) on `VIG0`, `VIG1`, `DMA0`, `DMA1` plus TOP danger/safe:
- `TOP`: `0x0ae01360` (`kTopDanger`), `0x0ae01364` (`kTopSafe`)
- `VIG0`: `0x0ae05060`, `0x0ae05064`, `0x0ae0506c`, `0x0ae05074`, `0x0ae05078`, `0x0ae05134`
- `VIG1`: `0x0ae07060`, `0x0ae07064`, `0x0ae0706c`, `0x0ae07074`, `0x0ae07078`, `0x0ae07134`
- `DMA0`: `0x0ae25060`, `0x0ae25064`, `0x0ae2506c`, `0x0ae25074`, `0x0ae25078`, `0x0ae25134`
- `DMA1`: `0x0ae27060`, `0x0ae27064`, `0x0ae2706c`, `0x0ae27074`, `0x0ae27078`, `0x0ae27134`
- Goal: record actual SM8635 DPU 10.x QoS LUT values to eliminate underrun `0x14000000` (compare against `tools/regdiff/manifest.json` `verified: false` entries).

## 3. Security Self-Test (On-Device)

Before recording values, verify read-only enforcement via `muyu-devproxy-helper`:
- `mmio_write` (4 B) to `0x0ae05038`, `0x0ae16000`, `0x0ae45020` -> `status=9` (`read-only`).
- `mmio_read` (4 B) to `0x80000000` -> `status=7` (`dram-excluded`).
