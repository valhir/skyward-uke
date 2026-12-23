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

## 4. `winZ13`/`winZ14` `s2idle` Gates & `aosd/cxsd/ddr=0/0/0` Blocker Analysis (vs `erhai-full`)

Live verification on `winZ13`/`winZ14` (`state=3, pd=1, max=15, wdt=1`, zero resets, zero errors):
- **Gate 1 (`rpmh_flush=1, pdc=0, disp_rsc=0`)**: `15001 ms`, `l3-off=150, rail-pc=14, pd_resumes=164`, `flush 1 (s:15 w:9 busy:0 err:0)`, `aosd/cxsd/ddr=0/0/0`.
- **Gate 2 (`rpmh_flush=1, pdc=1, disp_rsc=0`)**: `15001 ms`, **`2 polls`**, `l3-off=5, rail-pc=14, pd_resumes=19`, `pdc v0x30200 (v3.2+, spi hall:0 spmi:1)` (GPIO 97 refused), `adsp` slept `14.354 s`, `aosd/cxsd/ddr=0/0/0`.

Why `aosd/cxsd/ddr` stay `0/0/0` (compared against `~/muyu-ref/erhai-full/` v0.8.0 breakthrough, 0 GPL copied):
1. **Stale boot-chain `ACTIVE` TCS & unused HLOS BCMs (primary blocker)**: Our `sleep-tcs` dump only withdrew 7 BCMs (`MC0/SH0/SH1/SN0/CN0/QUP0/QUP1`) plus 8 ARCs (`cx/mx/ebi/gfx/mss/nsp/nsp2/xo`). We are missing `erhai`'s `arm64-withdraw-boot-chain-and-unused-HLOS-BCMs-in-the-sleep-.patch` (seeding unused HLOS BCMs such as `ACV/CE0/CN1/CO0/LP0/MM0/MM1/QUP2/SN2/SN3/SN4/UBW0` to `0` asleep and reading boot-chain `ACTIVE` TCS words once at init).
2. **`xo.lvl` wake vote**: Missing `erhai` `bfbe2088` (`xo.lvl` `wake_val=3, sleep_val=0`).
3. **`PCIe0` (`SN4` / Wi-Fi) L2 suspend**: Missing `erhai` `46a19dd` (`PME_Turn_Off`/L2, `PERST#`, clocks, NoC sequence).
4. **SoCCP / USB-C D3 & PMIC RTC WDT**: `erhai` required SoCCP parked in D3 (releasing `aggre2->EBI1`) and PMIC RTC alarm feeding Gunyah WDT (10 s) so CX collapse does not bite. Verify SM8635 equivalent (`ac=1` / USB-C / DWC3) before enabling full CX withdrawal.
5. **`DISP_RSC` (`0x0af20000`)**: `erhai` uses read-only dump only (`tcs-offset=0x520`, `tcs-stride=0x150`); SM8635 `muyu-stock-abl.dtb` specifies `tcs-offset=0x1c00` without explicit `tcs-stride`. Keep `piano-sleep-disp-rsc=0` until stride is read back safely on SM8635.
6. **`mmcx.lvl`**: Intentionally preserved (keeps UEFI DPU/DSI/DISPCC state intact); `lcx.lvl`/`lmx.lvl` follow ADSP proxy handover.

## 5. `winZ16` Live RO2 Dump & `winZ17` `PME_Turn_Off` + USB `sleep-clk` Results (2026-12-22)

Live `MuyuDevProxy` read-only dump on `winZ16` (`7a8a8434...`, `allow_count=23`, negative tests `write=9/9/9`, `PDC=8`, `SMEM=8`):

| Block | Phys Addr | Live Value (Hex) | Conclusion |
|---|---|---|---|
| `rpmh-stats-sram` | `0x0c3f0000` (`0x400 B`) | `0x048="aosd"`, `0x068="cxsd"`, `0x088="ddr "` (all `0`), `0x0b8=0xa1157a75` (`DDR_STATS`, `19` records) | **`PIANO_RPMH_RECORDS=0x48` confirmed accurate**; `aosd/cxsd/ddr` are genuinely `0/0/0`. |
| `pcie0-elbi` / `DBI` | `0x60000000` / `+0x728` / `+0x72c` / `+0xf20` / **`+0xf24`** / `+0xf28` | `0x011d17cb` / `0x0341e211` / `0x08000010` / `0x00001370` / **`0x00000000`** / `0x00011401` | Clean SM8635 `ELBI+0x04` (bit 4 unlatched), link up L0; enabled `kPmeTurnOffVerifiedSm8635=true` (`001240e`). |
| `pcie0-parf` | `0x01c00000` / `+0x024` / `+0x1b0` / `+0x230` | `0x0000365e` / `0xc0000400` / `0x00000111` / `0x00000b40` | LTSSM `0x11` (L0). |
| `disp-rsc-drv0` | `0x0af20000` / `+0x04` / `+0x08` / `+0x0c` / `+0x1c1c` / **`+0x1c28`** / **`+0x1ec8`** | `0x00030200` / `0x01040401` / `0x01200214` / `0x80000002` / `0x0000ffff` / **`0x1`** / **`0x1`** | RSC v3.0.2; `0x1ec8 - 0x1c28 = 0x2a0 = 2 * 0x150`, **confirming `TCS_STRIDE=0x150`**. |
| `apps-rsc-drv2` (post-sleep) | `0x17a20d00..` (`HDR`: `0x30200/0x4010100/0x4800414/0x800c8104`) | `SLEEP TCS` (`+0x1508`, `+0x17a8`) zeroes `cx/mx/ebi/mss/gfx`, `0x30090/c0/d0`, 11 BCMs; **`0x50020` (`SN4`) stayed `0x60000ebd` in `ACTIVE TCS 0` when `l2=0`** | `SN4` withdrawn only when `wifi-l2-sleep=1`. |

Live `winZ17` (`deb49fb9...`, `PME_Turn_Off` + `piano-usb-sleep-clk=1`):
- **`PianoDwc3` `sleep-clk=1` VERIFIED 100% on SM8635 hardware**:
  - Suspend: `ok=1 gated=8 gdsc=2/2 tcsr=1/0 rb=0(1) to=0 pre=gf822f800/04070000 pf8222800/04070000 enff/off08 t1/0 post=g0022f801/04088000 p00222801/04088000 en00/offff t0/0`.
  - Wake: `ok=1 gdsc=1(was=1) clk=1(8) to=0`, exact reverse restore, USB-NCM `480 Mb/s` re-enumerated with `0` errors / `0` `kHoUnsafe`.
- **4/4 consecutive `15002 ms` `s2idle` cycles PASS** (`total 60007 ms`, `rail-pc=56 l3-off=14 pd_resumes=70 err=0 denied=0 flush 4 (s:19 w:13 busy:0 err:0)`), `LLCC 8729/8728`, `soc=42.4 °C`, `load_mW=2908 mW (ac=1)`.
- **`aosd/cxsd/ddr` still `0/0/0`**: next candidates to audit (note SM8635 DTB has zero `soccp` nodes): `display`/`mmcx.lvl`/`DISP_RSC` active votes, `UFS`/`GPU GMU`/`Iris VPU`, `modem`/`cdsp`/`wpss`/`adsp_island` subsystem sleep stats, and verifying `0x50020` (`SN4`) withdrawal post-sleep with `PME=1`.

## 6. `winZ36` Unplugged `ac=0` (`state=3/5`, `disp-rsc=1`, `gdsc-sleep=1`) & PMIC / `ACTIVE TCS` Audit (2026-12-23)

Live unplugged (`ac=0`, `profile=battery`, Wi-Fi `192.168.31.98`, `28% -> 25%`) results on `winZ36` (`1613741c...`):

| Test | Config | Outcome | `smem apss` | `disp-rsc` / `mmcx` | `rpmh aosd/cxsd/ddr` |
|---|---|---|---|---|---|
| Test 1 | `state=3, disp_rsc=0, gdsc=0` | 1×45s PASS (cum 9/9) | `0/0.000s` | `not mapped` / `0x6/0x0` | `0 / 0 / 0` |
| Test 2 | `state=5 (llcc-off), disp_rsc=0, gdsc=0` | 1×45s PASS | **`9/44.976s (99.95%)`** | `not mapped` / `0x6/0x0` | `0 / 0 / 0` |
| Test 3 | `state=5 (llcc-off), disp_rsc=1, gdsc=0` | **3×45s PASS** | **`27/134.930s (99.94%)`** | **`gdsc=0x22f801`, `slots(0): none`** / `0x6/0x0` | `0 / 0 / 0` |
| Test 4 | `state=5, disp_rsc=1, gdsc-sleep=1` | **RESET at ~45s wake/sleep** (auto-rebooted safe to `state=3`) | — | — | — |

Audit conclusions (source + `muyu-live-fdt.dtb` + live dumps):
1. **`native-ufs-gdsc-sleep=1` reset root cause**: `muyu-live-fdt.dtb` confirms `gcc_ufs_phy_gdsc` (`0x177004`, parent `cx.lvl`) and `gcc_ufs_mem_phy_gdsc` (`0x19e000`, parent `mx.lvl`) both declare `qcom,retain-regs; qcom,support-cfg-gdscr` (live values `f822f800/04070000` and `f8222800/04070000` match `PianoDwc3`). `tcsr_ufs_clkref_en` (`0x01ff1110`) reads `00000001`. However, **`drivers/soc/ufs/NativeUfs.cpp:603` leaves `gPhyReinitFn = nullptr`** (no SM8635 `qcom,ufs-phy-qmp-v4-cliffs` SerDes cold-init sequence yet). When dual-GDSC collapse loses HC/PHY state (`!retained`), `RootPower.h` -> `hostColdRebuild()` -> `phyReinit()` is a no-op (`return true`), failing `DME_LINKSTARTUP` and resetting via `hostPowerPanic()`. Test 4 reproduced this reset (`14:12:46 -> 14:14:02`, auto-recovered cleanly onto pre-restored `config.z36-daily.plist`).
2. **PMIC active-only VRM votes (`piano-rpmh cache (30.3)`)**: `ldob5+0x8 (0x41108)=0x7/-` (`pmxr2230_l5`), `smpe3 (0x43c00)=0x3ac/-`, `smpe3+0x4=0x1/-` (`pmr735a_s3`), `ldoe4 (0x41d00)=0x708/-`, `ldoe4+0x4=0x1/-` (`pmr735a_l4`) originate from `PianoWcnRails.h` (shared Wi-Fi/BT rails) as `ACTIVE`-only VRM votes (no sleep TCS entry). `ldob8+0x4 (0x41b04)=0x0/-` (display VDDIO) is already turned off by `DpuColdIo.h` under `panel=2`.
3. **`ACTIVE TCS` & `DRV-2 SLEEP TCS`**: `muyu-sm8635-s2idle-bcm-all.patch` captures `ACTIVE TCS 0..2` once read-only at init and zeros sleep votes for all non-keepalive BCMs under `piano-sleep-bcm-all=1`. Live Test 3 R2 confirmed all 20 `DRV-2 SLEEP TCS` entries (`cx/mx/ebi/gfx/mss/mmcx/nsp/nsp2/xo` + all BCMs) are `0x0`, `disp-rsc-slots (0): none`, `PianoDwc3` double-GDSC collapsed, `MuyuGpu cxcol` OK, and `PianoWifi` woke in `4,411 ms`.
4. **Remaining blockers for `rpmh aosd/cxsd/ddr > 0`**: (a) `NativeUfs` dual GDSCs (`0x177004`/`0x19e000`) + `tcsr_ufs_clkref_en` (`0x01ff1110`) held ON until SM8635 `qcom,ufs-phy-qmp-v4-cliffs` cold-init (`gPhyReinitFn`) is implemented; (b) non-HLOS / AOP voters (`adsp_island=0/0.000s`, `cdsp`/`modem`/`wpss`/`slpi` absent from SMEM sleep_stats).

## 7. `winZ37` Closeout: 7/7 Daemons Absent, GPU `m0`, SM8635 QMP v6 PHY Map, Stack Fix & Longsleep Wake Finding (2026-12-23)

Live results across `winZ37`..`winZ37d` (`7dd2f416...`, `main@c983b9e` + `91c78f7`, local tag `v-z37`):

1. **Stage 1 (`state=5 llcc-off`, `max=45`, `gdsc-sleep=0`, no `caffeinate`) — PASS**:
   - **7/7 daemons `absent`** (`com.apple.mobileactivationd`, `xprotectd`, `prngseedd`, `endpointsecurityd`, `modelcatalogd`, `cryptexd`, `watchdogd`; 0 respawns) via 282 B union-mounted stub plist in `z37-overlay-16k` (no seed rebuild).
   - **8/8 CPUs healthy** (`cpu0..cpu7`, `1,022–2,455` reset-vector resumes on `state=3`, `denied=0, rejected=0, err=0`).
   - **3×45s `s2idle` (`state=5`)**: `suspends=3 aborted=0 total=135,006 ms`, `llcc-off=47(err=0,den=0,last=0)`, `rail-pc=42`, `pd_resumes=89`, `smem apss=47/134.888s (99.91%)`, `adsp=5233/269.936s*`, `LLCC=250/249`, `flush=3(s:20 w:14 err:0)`, `rtc=12 foreign=0`, `MuyuGpu cxcol=3/3 ms=81 err=0`, **`MuyuGpu` coherence `C63..C88 m0` (0 `m1`!)**, `PianoDpu cold 2/2 fail=0 mismatch=""`, `WS PID 166`, `aosd/cxsd/ddr=0/0/0`.
2. **SM8635 QMP v6 UFS PHY Clean-Room Discovery (`winZ37b`, `MuyuDevProxy` 4 RO windows)**:
   - Clocks/GDSCs all ON: `0x177004=0xf822f800`, `0x19e000=0xf8222800`, `0x1770b0=0x1`, `0x01ff1110=0x1`; 4/4 negative write tests rejected (`status=9`).
   - `2,048/2,048` words read cleanly (`0` hangs, `751` non-zero). Two full-window empirical diffs isolated `14` volatile regs (`0x01e4`, RX0 `0x1534..0x156c`, RX1 `0x1d34..0x1dc4`).
   - Verified static blocks: `SerDes 0x0000/0x01d0`, `PCS 0x0400/0x0600` (`start=0x0400`, `power_down=0x0404`, `sw_reset=0x0408`, isolated `ready=0x05a8=0x43`), `TX0 0x1000/0x0400`, `RX0 0x1400/0x0130`, `TX1 0x1800/0x0400`, `RX1 0x1c00/0x0130`.
3. **16.6 KiB Kernel Stack Overflow Fix (`91c78f7`)**:
   - `winZ37` (`phy-probe=2`) and `winZ37c` (`phy-cold=1`) hung at `ACPUInterruptController` because `UfsPhyCold.h` `out = Snapshot {}` inlined into `probeAndCaptureUfsPhyBoot()` emitted `sub sp, sp, #0x40e0` (`16,608 B`), blowing XNU's 16 KiB kernel stack.
   - Replaced with in-place `memset` `reset()`; `objdump` verified `probeAndCaptureUfsPhyBoot` = `0x1c0` (`448 B`, `-37x`) and `hostPhyColdReinit` = `0xe0` (`224 B`).
4. **Stage 2 (`native-ufs-gdsc-sleep=1 + phy-cold=1`) — HELD**:
   - Boot capture succeeded cleanly (`count=685 nonZero=685 skipped=15 lhash=1e300d2f csum=aab0f0d1 ready=0x43 pcs0580=0x03 pcs05a8=0x43 pcs05cc=0x01`).
   - Reset twice on `s2idle` (`15:48->15:50`, `15:54->15:55`), both auto-recovered safely via pre-restored ESP. `1 MB` `nvram-log` was filled prior to sleep by `PianoDwc3 SETUP not armed` spam, preventing final wake/panic capture. Next step: silence `PianoDwc3` log spam, test `skipZeroOnCapture=false` / post-deassert reset delay, and re-test `gdsc-sleep=1` in isolation (`disp_rsc=0`).
5. **Stage 3 (`piano-sleep-max=3600`, `ac=0`) — HELD (`max=45` safe default)**:
   - Unplugged `ac=0` at `26%` entered `state=5, max=3600` sleep cleanly at `16:04:05`, but short power-key press at `~16:12` (~8 min) did not wake SoC (Wi-Fi ping/SSH unreachable). Forced reboot recovered macOS at `26%`.
   - `boards/muyu/profiles/winZ37-16k-daily.plist` and tablet ESP restored to safe **`piano-sleep-max=45`**. Next step: audit `piano_handle_spmi_irq` (`pon_hit` vs repeated `PIANO_RTC_FEED` re-arming) and `PianoDwc3` `1 MB` ring spam before re-enabling `max > 45`.

## 8. `winZ38` Closeout: Longsleep Power-Key Wake (`622 s`, `1,367 mW`), `APC1 rail-pc` Freeze Fix & UFS GDSC 3-Way Bisect (2026-12-23)

Live results across `winZ38` (`33568c65...`), `winZ38b` (`6bd550f6...`), and `winZ38c` (`4740fca6...`, local tag `v-z38`, `XNU 204`):

1. **`W38-B Phase 1` (`61f075d`) — `PianoDwc3` Quiet Retry Logs — PASS**:
   - `SETUP not armed` count dropped to `0` (`DBGC` live length `432,670 B / 1 MB` instead of overflowing).
2. **`W38-B Phase 2` (`4bf9b45`) — `native-ufs-gdsc-mask` 3-Way Bisect — SOLVED**:
   - `m7` (`all=7`, `disp_rsc=0`): hard-reset immediately inside `NativeUfs::setPowerState(kOff)` **before** `piano_s2idle_enter` (`sdam2` stayed `prev e:45s p:9 q:0 r:6 f:0x38`).
   - `m1` (`tcsr_ufs_clkref_en` @ `0x01ff1110`): **PASS** (`tcsr=00000000`, woke in `963 us`, `HS-G5 2-lane + WB ON`).
   - `m2` (`gcc_ufs_mem_phy_gdsc` @ `0x19e000`, `pm_v8_s8_level` / `VDD_MXA`): **HARD RESET** before `s2idle` (`sdam2` unchanged) — exact culprit!
   - `m4` (`gcc_ufs_phy_gdsc` @ `0x177004`, `pm_v6c_s1_level` / `VDD_CX`): **PASS** (`GDSC 0022f801/04088000`, `AXI/AHB/UniPro/ICE=CLK_OFF`, woke in `888 us`).
   - `m5` (`tcsr + gcc_ufs_phy_gdsc`, `3×45s`): **PASS** (`suspends=3 aborted=0 llcc-off=49(err=0) rtc_feeds=12 rtc_fail=0`, wake `988/978/860 us`, `MuyuGpu cxcol=3/3 err=0`, `WS PID 166`, 64 MB random SHA-256 `PASS`, `ufs-raw-bench-z27 --verify` `errors=0 / 3,623 blocks`). `rpmh aosd/cxsd/ddr` still `0/0/0`.
3. **`W38-C` (`9a23d1d`, patch `#204`) — `APC1` (`cpu3..cpu7`, `0xf8`) `rail-pc` Freeze Fix — PASS**:
   - Captured exact `piano-stuck` lines from `winZ38b` `disk8`: `cpu7` entered `rail-pc` (`0x40000004, pd=1, s2idle_pd=0`) `687,615 ms` ago, then `cpu3..6` entered within `481 us` (`687,170 ms` ago); all 5 stayed `left=-1us affinity=0 poke=+0/20ms`, making `WindowServer` unrunnable (`sched-amp-keep-critical-tg-off-ecores`).
   - Patch `#204` (`muyu-sm8635-cpuidle-apc1-railpc-guard.patch`) defaults `apc1_railpc=0`, capping normal `cpuidle` on `cpu3..cpu7` at `pc` (`0x40000003`) while leaving `APC0` and `s2idle` (`llcc-off`) 100% untouched. Live on `winZ38c`: `66,682 / 61,405 / 41,875 / 33,934 / 22,113` `pc` resumes over 16 min, `0` freezes.
4. **`W38-A` (`10ae2fe`, patch `#203`) — Longsleep Power-Key Wake Ladder & 10-min Pure Battery Standby — PASS**:
   - `muyu-sm8635-s2idle-pon-rtc-hardening.patch`: fixed SM8635 `pon_pwrkey` trigger to `EDGE_BOTH (0x03)`, checked `EN_SET` readback with `piano_qpnpint_mask_clear` on failure, prioritized `pon_hit` over `rtc_hit`, clamped `PIANO_S2IDLE_RTC_MAX_DELTA_S` to `0x7ffffffeu`, and exposed `rtc_feeds`/`rtc_fail` + `sdam2` boot snapshot.
   - `max=120` ladder: **3/3 PASS** — `101.284 s` woken by `power-key`, `120.002 s` woken by `timer`, `15.813 s` woken by `power-key` (`pdc pon:2 rtc:20 foreign:0 rtc_feeds:20 rtc_fail:0`, `MuyuGpu st=0 sus=3 res=3 cxcol=3 err=0 ms=69`, `PianoDpu cold 4/4 fail=0`, `WS PID 167`).
   - `max=3600` pure battery (`ac=0`, `37% -> 36%`, `2,906 -> 2,843 mAh`, `delta=63 mAh` over `632 s` wall / **`622.043 s`** asleep): woken on a single short power-key press (**`pdc pon:1 rtc:56 foreign:0 rtc_feeds:56 rtc_fail:0`**, `llcc-off=114`, `smem apss 114/621.728s (99.95% asleep)`, `adsp 172/632.417s`, `MuyuGpu st=0 sus=1 res=1 cxcol=1 err=0`, `PianoDpu cold 1/1 fail=0`, `WS PID 166` unchanged). **True 10-min unplugged standby power: `1,366.7 mW` (`4.34 %/hr` raw, `5.70 %/hr` rounded)**.
   - Polish note: with `-v` boot-arg enabled, brief console text lingered right after `power-key` wake before `WindowServer` painted its first frame (`caffeinate -u` immediately restored `panel="awake", brightness=911, piano-display-power=Yes`).

