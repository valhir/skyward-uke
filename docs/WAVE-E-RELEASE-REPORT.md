# Wave E Release Report (`winZ22-16k`)

- **Date:** 2026-12-22
- **Release Target Tag:** `v-z22-final` (code merge `ebcf1a1`)
- **Previous Tags:** `v-z21` (`eb526cf`), `v-z20-s2idle` (`28d5bb0`), `v-z19-16k` (`ab75f43`), `v-z18` (`0488cb6`, 4K LKG)
- **Production Profiles:**
  - `boards/muyu/profiles/winZ22-16k-daily.plist` (daily driver with `piano-sleep=1` + full Wave A–E gains)
  - `boards/muyu/profiles/winZ22-16k-safe-nosleep.plist` (steady no-sleep fallback with `piano-sleep=0` + full I/O, Touch, Video, Wi-Fi, UFS, Display gains)
- **Safety Invariants:** Both profiles keep `-v` (verbose boot) and `muyu-touch-doze-rearm=0` (110 ms first-touch freeze guard), and keep critical early-boot flags inside the first 512 bytes of `boot-args` matching the `winZ21-16k-*.plist` convention.

## 1. Wave A → E Evolution Metrics

Numbers for Waves A–E come directly from the recorded live JSON reports (`docs/perf-history/2026-12-22-winZ{18-waveA,19-16k,20-s2idle,21-waveD,22-waveE}-live.json`) and `docs/SPRINT-LOG.md`.

| Metric | Wave A (`v-z18`, 4K) | Wave B (`v-z19-16k`, 16K) | Wave C (`v-z20-s2idle`, 16K) | Wave D (`v-z21`, 16K) | Wave E (`v-z22-final`, 16K) |
| --- | --- | --- | --- | --- | --- |
| Commit / Tag | `0488cb6` / `v-z18` | `ab75f43` / `v-z19-16k` | `28d5bb0` / `v-z20-s2idle` | `eb526cf` / `v-z21` | `ebcf1a1` / `v-z22-final` |
| `BOOT*.BIN` SHA-256 (prefix) | `75c47554...` | `958f42cb...` | `e03de3c0...` | `c19ecafa...` | `3e64b83e...` (delta 521 KB) |
| `boot_a` Flashed? | No | No | No | No | **No** (awaiting user auth) |
| Page Size (`hw.pagesize`) | 4096 B | 16384 B | 16384 B | 16384 B | 16384 B |
| `hw.memsize` | 12,067,454,976 B | 12,067,356,672 B | 12,067,356,672 B | 12,067,356,672 B | 12,067,356,672 B |
| `muyu_kfeat_mask` | `63` (`0x3f`) | `63` (`0x3f`) | `63` (`0x3f`) | `63` (`0x3f`) | `63` (`0x3f`) |
| Cold Boot Time | 58.2 s | — | — | — | ~45–58 s (USB-NCM auto up) |
| 3R Unlocked Drag Mean FPS | 119.998 fps (`0/3016`, 0.000%) | Stage 1: 116.995 (`46/3004`); Stage 3: **119.997 fps** (`0/2929`, 0.000%) | Skipped (`IOConsoleLocked=Yes`) | Skipped (`IOConsoleLocked=Yes`) | Skipped (`IOConsoleLocked=Yes`) |
| Worst Frame / DPU `p50` | 8.982 ms / 15–17 µs | Stage 3: 8.925 ms / 14–15 µs | — | — | — |
| Display Features | Fixed 120 Hz, `dpu_ubwc=6545/6545` | P3, HDR (PQ/BT.2020), VRR 24–120 Hz, PCC=2, CABC tx=`0x0` | + `INTF` counters fixed (`+2/+2`) | + O81 DTS init verified (3 dispcc gates fail-closed) | + `MuyuDispccProbe` / `MuyuQseedVer=0x3003` readback; `panel_level=1` fail-closed |
| Idle Load (`mW`, AC=1) | — | Stage 1: 4428 mW; Stage 3: 4027 mW | Stage 3 post-wake: 3427 mW (SoC 50.7 °C) | Stage 0 park: 2893 mW (SoC 42.4 °C) | **ASPM=1 park: 2294 mW** (`-599 mW`, SoC 40.0 °C; range 2294–2725 mW) |
| s2idle Max Verified | — | — | 2×45 s (`rtc:8`, `rail-pc=28`, `l3-off=32`, `err=0`) | 2×45 s (`rtc:8`, `rail-pc=28`, `l3-off=34`, `err=0`, battery 34.9→32.0 °C) | **3×45 s (`135003 ms`, `rtc:12`, `rail-pc=42`, `l3-off=44`, `err=0`, battery 33.7→31.5 °C)** |
| GPU Suspend / CX Collapse | — | — | `fail=2` (`err=9` HfiFailed / `err=6` Busy; `gSuspendPaused` WS loop) | 4/4 pass: `sus=2 res=2 fail=0 cxcol=2 err=0 ms=67 pst=0` | **3/3 pass: `sus=3 res=3 fail=0 cold=3 cxcol=3 err=0 ms=67 hst=0 pst=0`** |
| RPMh `aosd/cxsd/ddr` | — | — | `0/0/0` (`@0x48/0x68/0x88`) | `0/0/0` (`@0x48/0x68/0x88`) | `0/0/0` (`@0x48/0x68/0x88`, pending `panel=2` MMCX drop + `ac=0`) |
| Touch Idle / Peeks | — | — | 44,495 IRQs / 60 s (741/s) | `peeks=0`, 0 idle IRQs across bench window (201→201) | **`peeks=0`**, 109 frames / 41 page writes across 3×45 s |
| UFS Bare-Metal (`F_NOCACHE` 256M rnd) | — | — | — | `coh=0`: W 665.33 / R 765.67 MB/s, RR 3889.3 / RW 2656.9 IOPS | **`coh=1`: W 702.27 (+5.6%) / R 904.90 (+18.2%) MB/s, RR 3994.6 / RW 2725.0 IOPS** |
| Video (`video-vt-bench`) | — | — | — | — | 1080p & 4K H.264 round-trip 0 drops/errors (`PianoVideo !registered`, SW fallback) |
| Wi-Fi MBI / Offload | `irqs=744`, `empty=0`, `storm=0` | — | `irqs=424`, `empty=0`, `storm=0` | `RXCSUM,TXCSUM`, `irqs=1120` (S0) / `3611` (S2), `empty=0`, `storm=0` | `RXCSUM,TXCSUM`, `ASPM=1`, `irqs=1155` (daily) / `2682` (safe), `empty=0`, `storm=0` |
| USB-NCM / BT | `TX-timeouts=0` | `piano_usb_fail_reason=ok` | — | NCM SSH 8.27 MB/s (`stalls 0`, NTB err 0); BT `tx_irq_waits=92` | 521 KB delta @ **13.0 MB/s** |
| WindowServer Post-Wake | — | — | Restarted every ~30 s (`gSuspendPaused`) | S1 2×45 s: PID 167; S1 20 s & S2: PID 167→783 / 772 (`SIGABRT`) | **3/3 intact: PID `167 → 167 → 167 → 167`, 0 new `.ips`** |

## 2. Known Limitations & Environment-Gated Items

1. **Display Cold Sleep (`piano-dpu-panel=2`) & RPMh Deep Sleep (`aosd/cxsd/ddr`):**
   - `winZ21` remained at `panel_level=1` because 3 SM8635 `dispcc@0af00000` gates (`PLL`/`aux RCG`/`CFG_GDSCR`) remained fail-closed in `DpuCold.h` pending silicon verification.
   - `aosd/cxsd/ddr` read `0/0/0` (`@0x48/0x68/0x88`) under AC=1 with `panel_level=1`; re-test on battery (`ac=0`) is pending `piano-dpu-panel=2` dropping MMCX.
2. **WindowServer Post-Wake Restart (`PID 167→772`):** *(Resolved in Wave E / `winZ23`)*
   - Fixed by E2 (`be3112a`, `NativeAdrenoSuspendGate`); verified **3/3** intact on `winZ22` (`PID 167 → 167 → 167 → 167`) and **2/2** intact on `winZ23` (`PID 167 → 167 → 167`), with **0 new `.ips` crash reports**.
3. **Environment-Gated Benchmarks (not run in Wave D live):**
   - Wi-Fi associated AP throughput & <1 s directed fast-rejoin (`en0` inactive, no lab AP).
   - Unlocked 3R drag bench & 144 Hz / HiDPI A/B (`IOConsoleLocked=Yes`).
   - `piano-wifi-aspm=1` steady park-mode mW comparison on `ac=0` (Stage 2 auto-slept before park idle reading; post-wake stayed in `performance` at 6281 mW / 64.2 °C).
   - 4K hardware encode & VP9 live playback fixture test (`we3-bench-video-ufs-suite`).
   - RAM-only `fastboot boot` or approved `boot_a` flash of C7 `muyu-esp.fd` (`/chosen/piano-extra-ram`).
4. **Deferred Opt-In Flags (not enabled by default):**
   - `piano-cpuidle-gov=1` (A4 predictive cpuidle governor helper, `sysctl_only`).
   - `muyu-timer-registry=1` (A3 periodic timer registry fire recording, `sysctl_only`).
   - 144 Hz refresh / HiDPI scaling flags (manual A/B overrides until unlocked validation completes).

## 3. `boot_a` (`/dev/block/sde11`) Upgrade Assessment Checklist

> **等待用户显式授权 — 本轮未刷写 `boot_a`**

### Candidate Firmware Artifact (Offline `-b RELEASE`)
- **File:** `muyu-esp.fd` (RELEASE, built offline; **not** flashed to `boot_a`)
- **SHA-256:** `fef1afce7bdf882186d1da1b429491532f9dfd8cfe1e5143e7c8fe9d3ca722ec`
- **Volume Headroom:**
  - `FVMAIN`: **504 B free** (`99%Full`)
  - `FVMAIN_COMPACT`: `8%Full`
- **Baseline Backup Already Captured:** Stock `boot_a` (`/dev/block/sde11`, 96 MiB, SHA-256 `2e9d93a3ffb48e324b746c2a0dcb5b800674922b3e99d789040d3e425013f8cc`)

### Expected Benefits
1. **Faster UEFI/boot chain** with `-b RELEASE` `muyu-esp.fd` (lower firmware logging overhead vs DEBUG builds).
2. **C7 `MuyuCore.c` 512 B early-boot head priority:** guarantees critical early-boot flags remain in the first 512 bytes of `kern.bootargs`, activating `piano-last-reset=1` and `piano-last-panic=1` (currently reported `off` in Wave C Stage 0 on the unflashed `boot_a`).
3. **C7 `DarwinLoader.c` `/chosen/piano-extra-ram`:** emits the ADT node and wires the `+1,630 MiB` (16 runs) GPU memory pool into `MuyuGpu` / `PianoVideo` (currently `adt=absent` while `boot_a` remains unflashed).

### Risks
1. **`FVMAIN` tight margin:** only **504 B free** (`99%Full`); any future DXE growth or debug print added to `FVMAIN` can overflow the volume during rebuild.
2. **Unverified live on `boot_a`:** C7 `DarwinLoader.c` `/chosen/piano-extra-ram` has not yet been live-booted via `boot_a` or RAM-only `fastboot boot`.
3. **Partition criticality:** `/dev/block/sde11` (`boot_a`) is required to enter UEFI/macOS; a bad flash requires `fastboot` recovery.

### Rollback Plan
1. Verify double-backed-up stock `boot_a` image SHA-256 matches `2e9d93a3ffb48e324b746c2a0dcb5b800674922b3e99d789040d3e425013f8cc`.
2. Boot device into bootloader (`fastboot` mode).
3. Restore stock image with `fastboot flash boot_a <backup-boot_a.img>` and verify boot back into Android / UEFI recovery.
4. Keep `BOOT.PREV.BIN` (`winZ21` `c19ecafa...` / `winZ20` `e03de3c0...` / `v-z19-16k` `958f42cb...`) intact on ESP (`sda33`) for instant kernel rollback.

### Pre-Flash Sign-Off Checklist
- [ ] User explicitly authorizes flashing `boot_a` (`/dev/block/sde11`) — **NOT YET GRANTED**
- [ ] Optional RAM-only `fastboot boot` smoke test of C7 `muyu-esp.fd` (`/chosen/piano-extra-ram` + `piano-last-reset`/`piano-last-panic`)
- [ ] Confirm stock `boot_a` backup integrity (`2e9d93a3...`, 96 MiB) is accessible on host
- [ ] Confirm `muyu-esp.fd` SHA-256 matches `fef1afce7bdf882186d1da1b429491532f9dfd8cfe1e5143e7c8fe9d3ca722ec`
- [ ] Keep `winZ22-16k-safe-nosleep.plist` staged on ESP alongside `winZ22-16k-daily.plist`

## 4. `winZ23-16k` (`v-z23`) Addendum

- **Code Head / Tag:** `a309f80` / `v-z23` (merges `3a424a4` F1 `4c4d4af` review `f0e72efd SIGN-OFF`, `a309f80` F2 `2666641` review `320a1873 SIGN-OFF`).
- **Artifacts:** `BOOT-winZ23-16k.BIN` (`ee2a843d506d25d673c9feb1d489f3331d7a3a9c24e4841d009a0e5ac61dfe90`), delta from `winZ22` `572,344 B` (`411` 4K blocks, `0.30%`), `BOOT.PREV.BIN` = `winZ22` (`3e64b83e...`), `boot_a` untouched.
- **Checks:** `pr-check --quick` **14/14 PASS (5.04 s)**; `pr-check --preflash` **15/15 PASS (5.29 s)**.
- **Expanded `MuyuDispccProbe` & `MuyuQseedVer`:** Captured `0x8000..0x84fc` (`rcg_nz=52/73`, `rcg2_nz=22/247`), `0xc000..0xc03c` (`2/16`), `0xe000..0xe080` (`18/33`), `f000=0`, 11-word `pll@0000`/`pll@1000`, and `VIG0` QSEED `0x3003` (`a10..a1c=0x00200000`, `a20=0x03070307`, `a4c=0x80000000`). `kCliffsPllOffsetsVerified=true` and `kCliffsGdscCfgVerified=true` are unlocked; `kCliffsAuxClocksVerified=false` remains intentionally fail-closed until the exact 9-RCG mapping in `0x8000..0x84fc` is decoded (`piano-dpu-panel-level=1`, `aosd/cxsd/ddr=0/0/0`).
- **`PianoVideo` Real HW Decode Proof (`AppleVideoToolboxParavirtualizationDriver`):** Previous `before=no after=no` was a bench query mismatch (`PianoVideo` vs registered `AppleVideoToolboxParavirtualizationDriver`). Live `video-vt-bench` (`bf6a2668...`) proved HW decode with **0 errors / 0 drops / 0 quarantine** (`irq-active=1`, cumulative `dec_sessions=23, dec_frames=32, messages=207, sent=189`):
  - **1080p H.264 (8 f):** `dec` HW `14.04 fps` (`msgs=+50, dec=+8`); `enc` SW `2.63 fps` (`enc_sessions=+0`).
  - **1080p HEVC (8 f):** `dec` HW `7.42 fps` (`msgs=+40, dec=+8`); `enc` SW `0.91 fps` (`enc_sessions=+0`).
  - **4K H.264 (6 f):** `dec` HW `5.23 fps` (`msgs=+34, dec=+6`); `enc` SW `0.75 fps` (`enc_sessions=+0`).
  - **AV1 probe:** `av1_hw_decode=true`, `session_ok=true`, `session_status=0`, `hw_decoder_used=true`.
  - **VP9 probe:** `vp9_hw_decode=false`, `session_status=-12906` (`kVTCouldNotFindVideoDecoderErr` — kernel `vp9-enabled=1`, guest VT plugin not yet advertising VP9).
- **Daily `2×45 s` `s2idle` PASS (`w22-daily-probe.plist`, `afe8baa1...`):** `kern.boottime=1797917480` unchanged, `16384 B` pages, `12,067,356,672 B` RAM, `WindowServer` PID `167 → 167 → 167` (0 new `.ips`), `sus=2 res=2 fail=0 cold=2 cxcol=2 err=0 ms=70 pst=0`, `90002 ms`, `rail-pc=28 l3-off=30`, `rtc:8`, `LLCC 178/177`, `battery 31.6→31.2 °C`, `soc=42.4 °C`, `MuyuTouch peeks=0`, `Wi-Fi MBI irqs=1358 empty=0`. Persistent soak script installed at `~/s2idle-soak.sh`.
- **Full record:** `docs/perf-history/2026-12-22-winZ23-panel2-video-live.json`.

## 5. `winZ24-16k` (`v-z24-finale`) Addendum

- **Merged Tracks (all independent `Gemini Helium (High)` `SIGN-OFF: APPROVED`):**
  - **G1** (`f491b2c`, review `8303712b`): decoded all 9 SM8635 `dispcc` RCGs + 2 `byteDiv` + 3 CBCRs; flipped `kCliffsAuxClocksVerified=true` (all 4 `DpuCold.h` gates `true`); kept honest Level 1 fallback in `DpuSlices.cpp` pending `KernelIo::vddio()` + `dispRscMmcxVote()` runtime wiring.
  - **G2** (`9078bd8`, review `a04de4f7`): VP9 supplemental decoder registration + `encs` v6 integer FourCC schema + `PianoVideoVTEnc.h` (`Epba`, `Efds ,ext`, `sbuf v2`, 16 KiB `FlagFragment`, pure-int IEEE-754) + upgraded `video-vt-bench` (`5a851237...`).
  - **G3** (`81f2bee`, review `3fd00cd6`): Iris HFI Gen2 encoder codec IDs (`2`/`4`), port order (`kPortBitstream=1`, `kPortRaw=2`), `kBufArp=9`, removed `CmdSubscribe`, `START` ACK gating before `Bitstream` queue, 2-pipe `encBinBytes`/pooled `Dpb` sizing, HEVC LCU=32.
  - **G4** (`64bbb5d`, review `acd6f252`): `autoLevel()`/`autoHevcLevel()`, Q2 firmware diagnostics (`txDebugConfig` + `dumpFwDiag`), and non-blocking `kMaxJobs=32` (after `acd6f252` caught outer `UserClient::lock` deadlock in `76c0c7a`).
- **Artifacts:** `BOOT-winZ24-r3-16k.BIN` (`c5ad767ac2a301d13aa65b3ea362a2e6480b7817d4a53348568751e5b7b84256`), `pr-check --preflash` **15/15 PASS (5.13 s)**, delta `219 KB` (`224,556 B`, `111` blocks, `0.12%`).
- **1a Video HW Breakthrough:**
  - **VP9 & AV1 HW decode:** both `yes(sess=OK, st=0, hw=yes)`.
  - **4K (`3840×2160`) HEVC HW encode (`30/30` frames):** **`22.17 fps` E2E** (`0.957 s` raw HW ≈ `31.3 fps`), 4K HEVC decode `23.64 fps`, `648,122 B`, `kf=2`, `max_kf=55,720 B`, **`0` drops / `0` errors / `dma-held=0` / `quarantine=0`**.
  - **Open follow-up:** `1080p/720p/2048×1088` HEVC and `720p/1080p/4K` H.264 hit `venc_c2Start(3886): Send HFI_CMD_START error response for port 1` (`rc=-19`).
- **1b Daily `2×45 s` `s2idle` & Power:** `load_mW` park low **`2,119 mW`** (`soc=34.4 °C`, `battery=28.4 °C`, `ac=1`); `2×45 s` (`90,002 ms`): `WindowServer` PID `167` intact (**`7/7` across `winZ22`–`winZ24`**, `0` new `.ips`), GPU `sus=2 res=2 fail=0 cold=2 cxcol=2 ms=70 pst=0`, `rail-pc=28 l3-off=32`, `LLCC 820/819`, `rtc:8`, `aosd/cxsd/ddr=0/0/0` (`piano-dpu-panel-level=1` honest fallback), `MuyuTouch peeks=0`, `Wi-Fi MBI irqs=1162 empty=0`.
- **`boot_a` Upgrade Status (NOT flashed yet — stopped cleanly at physical fastboot gate):** Verified offline dual-boot image `~/muyu-build/winZ24-16k/boot-z24-release-hooked.img` (96 MiB, SHA `e6980e6552a5ebe276221d583e471311802df743b5463ea653553fe9491626f5`, built from stock `2e9d93a3...` + C7 `-b RELEASE muyu-esp.fd` `fef1afce...`, `AVB` matching stock, `orig_kernel` byte-for-byte identical). Stopped before flashing because neither `MuyuBootMailbox` nor `boot-switch` is installed to enter `fastboot` button-free.
- **Full record:** `docs/perf-history/2026-12-22-winZ24-finale-live.json`.

## 6. `winZ25-16k` (`v-z25`) Addendum

- **Merged Tracks (both independent `Gemini Helium (High)` `SIGN-OFF: APPROVED`):**
  - **H1** (`c4e2599`, commits `ce4d4e9` + `3a642a5`, review `a651c102`): wired `DpuColdIo.h` + `DpuSlices.cpp` runtime `ColdKernelIo` (`cmd-db` `ldob8` `1900 mV`, `mmcx.lvl` via `DRV-2`, `SM8750_MM_DISPLAY=2`), fixed 4 deep-review blockers (`DISP_RSC DRV-0` `HDR_00c=0x80000002` has 0 AMC slots, fresh `IRQ_STATUS` poll, non-downgrading `max()` on `mmcxVote(true)`, non-blocking `mmcxContentionReason()` + `kMmLockBoundMs=5000`); `5/5` ASan+UBSan host tests PASS.
  - **H2** (`6ab7a0f`, commit `d19296c`, review `3fe84cde`): bitrate-aware `autoLevel()`/`autoHevcLevel()`, 6 zero-rebuild RW sysctls `machdep.piano_video_enc_{pipe,stage,profile,level,dbg_mask,flags}`, `dumpFwDiag()` cap `64→256`; `12/12` host tests PASS.
- **Artifacts:** `BOOT-winZ25-16k.BIN` (`3b3e5e359d5da4cec6dda4afebbe0aa8ffd6f9b8fabed5d359a9056f3ebb5648`), `BOOT.PREV.BIN` = `winZ24-r3-16k` (`c5ad767ac2a301d13aa65b3ea362a2e6480b7817d4a53348568751e5b7b84256`), `config.plist` (`w25-daily.plist`, `47a59eb22d7c146828eeb8001d9f63a271e18f1d14fc6cedb94c84248021c039`), C7 `RELEASE` `UniXNU.efi` (`8e153832fa6247d50a38f33416782179c80a958c31670c38135b2c7cbfb0238c`, backup `UniXNU.prev.efi` `7510df2b...`), delta `585,987 B` (`420` blocks), `pr-check --quick` **14/14 PASS**, `pr-check --preflash` **15/15 PASS (5.22 s)**.
- **C7 `UniXNU.efi` Live:** 512 B head priority active in `kern.bootargs`; `/chosen/piano-extra-ram` LIVE (`312 B`, `13` entries, **`716 MiB`**: `use=0: 376 MiB`, `use=2: 24 MiB`, `use=3: 316 MiB`). `boot_a` (`/dev/block/sde11`) remains **not flashed** (RAM-boot passed; dual-boot image `boot-z24-release-hooked.img` SHA `e6980e6552a5ebe276221d583e471311802df743b5463ea653553fe9491626f5` ready).
- **Video 6-Mode HW Grand Slam (`machdep.piano_video_enc_pipe=1`, `0` drops, `0` errors, `quarantine=0`, `irq_active=1`):**
  - Bisect proved SM8635 Iris 3.0 (`vpu30_2v.mbn`) rejects `kPropPipe=2` on all H.264 and non-4K HEVC in `venc_c2Start(3886) port 1 rc=-19`; `pipe=1` fixes **6/6** modes:
    - **720p HEVC (30/30):** enc `80.88 fps` (`hw=yes, kf=2, max_kf=19826B`), dec `206.45 fps`.
    - **1080p HEVC (30/30):** enc `57.66 fps` (`hw=yes, kf=2, max_kf=26684B`), dec `123.69 fps`.
    - **4K HEVC (30/30):** enc `22.96 fps` (`hw=yes, kf=2, max_kf=55720B`), dec `44.90 fps`.
    - **720p H.264 (30/30):** enc `79.15 fps` (`hw=yes, kf=2, max_kf=18048B`), dec `68.44 fps` (`hw=yes`).
    - **1080p H.264 (30/30):** enc `38.49 fps` (`hw=yes, kf=2, max_kf=23411B`), dec `54.22 fps` (`hw=yes`).
    - **4K H.264 (15/15):** enc `11.74 fps` (`hw=yes, kf=3, max_kf=36765B`), dec `17.72 fps` (`hw=yes`).
    - **VP9 & AV1 HW decode:** both `yes(sess=OK,st=0,hw=yes)`.
- **`piano-dpu-panel=2` Live Test:** Runtime probe reports `piano-dpu-panel-level=2` (`cold-failures=0`). Boot-time `piano-dpu-panel-test=1` executed the first real `panel=2` cold sleep (`cold-sleeps=1`, `cold-wakes=0`, `cold-failures=1`, `cold-fail-reason="post-wake snapshot mismatch"` in `DpuCold.h:1239`, safely demoted to `level=1` / `panel="broken"` with `WS PID 167` alive; exact differing register line rolled out of `dmesg` ring before SSH connected). `pmset displaysleepnow` does not route to `PianoDpu::panelSleep()`.
- **Clean Reboot + `2×45 s` `s2idle` PASS (`w25-daily.plist`, no `panel-test=1`):** `boottime=1797922921`, `16384 B` pages, `12,067,356,672 B` RAM, `pipe=1`, `piano-dpu-panel="awake"` (`level=2`, `cold-failures=0`, `2697/2697` `ubwc` swaps flipped), `WindowServer` PID `167` intact (**`9/9` across `winZ22`–`winZ25`**, `24→24` `.ips`, `0` new), GPU `sus=2 res=2 fail=0 cold=2 cxcol=2 ms=67 pst=0`, `90002 ms`, `rail-pc=28 l3-off=32` (`pd_resumes=60, err=0`), `LLCC 1270/1269`, `flush 2 (s:19 w:13 err=0)`, `pdc v0x30200 (spmi:1, rtc:8)`, `aosd/cxsd/ddr=0/0/0 [@0x48/0x68/0x88]`, `soc 53.2→39.6 °C`, `battery 33.5→31.4 °C`, `load_mW=2616` (`ac=1`, `park`), `MuyuTouch peeks=0`.
- **Unplugged `ac=0` soak helper:** `sh ~/s2idle-soak.sh --delay-sec 15 --duration-sec 60 --out ~/ac0-s2idle.log`.
- **Full record:** `docs/perf-history/2026-12-22-winZ25-panel2-venc-live.json`.

## 7. `winZ26-16k` (`v-z26`) Final Addendum

- **Merged Tracks (all independent `Gemini Helium (High)` `SIGN-OFF: APPROVED`):**
  - **J1** (`c514b53`, `9b089d8`, review `8290c06f`): fixed `NativeGopDisplay` `fDpuPanel` (`dpuPanelEnabled` for `1||2`), `classifySleepReply`, and persisted exact `domain/addr/want/got/count` into `piano-dpu-cold-mismatch` & `piano-dpu-cold-fail-reason`.
  - **J2** (`f3111b9`, `910ba7e`, review `5bda1041`): set SM8635 default `kEncDefaultPipe=1`, raised 4K100/120 prefetch depth `4→6`, exported live VTPV telemetry (`opp-mhz`, `zc-hits`, `zc-misses`, `avg-ack-us/ms`, `prefetch-depth`), added `--decode-ceiling`.
  - **J1b** (`676622e`, `e90cd5f`+`22a1e7b`, review `33b85466`): added `0x1d4` stage probe, fixed wake `lockBusyOnly` retry + stale `lastMmcxBusy` clear, restored `INTF1/2` `kIntfEn` after `CTL_FLUSH` + `kIntfStatus` poll + `cold::interruptsOn()` before `flipPanelEnd(false)`.
  - **J2b** (`59ec2b5`, `0c4db98`+`7dc1c4d`, review `ad95e4ec`): added `kCVPixelBufferExtendedPixelsBottomKey=16` for exact `Dpba` ZC match, release/acquire `VideoPower` OPP ordering + live telemetry publish, `--ceiling-inflight 6` pacing + post-Invalidate drain, SW GOP default, atomic ZC counters, single-load `avg-ack` snapshot.
  - **J1c** (`de0abe8`, `cf9684b`, review `9fbcef05`): excluded read-only `DSI_RDBK_DATA_CTRL` (`0x1d4`, `CLR` bit 0 + RO `COUNT` bits 16–23) from `rebuiltAsRead()` backed by `winZ26b` silicon proof `d0(s=e0000 pre=0 pw=0 ...) d1(s=0 ...)`.
- **Artifacts:** `BOOT-winZ26c-16k.BIN` (`c6329be3c5963cc992bc6389746d95265b63da7c6bc905b16e57268961f0ed08`, delta `47,822 B` / 25 blocks), `BOOT.PREV.BIN` = `winZ26b-16k` (`88f3338c...`), `config.plist` (`afe8baa1...`, `panel=2`, **no `piano-video-enc-pipe=1` override**), `video-vt-bench-z26b-16k` (`b073a5c3...`, `pageSizeLog2=14`), `pr-check --preflash` **15/15 PASS (5.16 s)**. `boot_a` untouched.
- **Default `pipe=0→1` Out-of-Box Video 6-Mode + VP9/AV1 (`winZ26`, `0` drops/errors/quarantine, `zc=75/0`, `avg_ack_us=383`):**
  - HEVC `720p/1080p/4K`: enc **`93.62 / 67.82 / 25.80 fps`**, dec **`300.42 / 195.98 / 72.94 fps`**.
  - H.264 `720p/1080p/4K`: enc **`103.02 / 59.48 / 13.24 fps`**, dec **`93.08 / 73.74 / 25.34 fps`** (`hw=yes`).
  - VP9 & AV1 HW decode: both `yes(sess=OK,st=0,hw=yes)`.
- **4K120 HEVC HW Decode Ceiling (`winZ26b`, 300 frames / steady 270, `inflight=6`, `prefetch=6`, `opp=533 MHz`, `dropped=0/errors=0/refused=0`):**
  - **8-bit (`420v`):** **`166.69 fps`** (`p50=6.01 ms`, `p95=6.25 ms`, `max=7.14 ms` — **all frames `< 8.33 ms`, sustained 4K120!**), `zc=300/0` (100% zero-copy), `avg_ack=778 µs`.
  - **10-bit Main10 (`x420`):** **`61.56 fps`** (`p50=16.24 ms`, `p95=16.47 ms`, `max=16.68 ms` — **sustained 4K60 HDR10!**), `zc=300/0` (cumulative **`600/0`** zero-copy), `avg_ack=943 µs`.
- **`piano-dpu-panel=2` + `2×45 s` `s2idle` BREAKTHROUGH (`winZ26c-16k`):**
  - **`cold-sleeps=3, cold-wakes=3, cold-failures=0, cold-mismatch="", panel="awake", panel-level=2`!**
  - Cold off `depth=3, rscDropped=1, dcs=3, stores=170, refused=0, 153.37 ms`; cold wake `dcs=108, stores=5011, refused=0, 216.43–221.25 ms`; PCC re-applied `5.95–6.70 ms` (`0` refused); `dpu_ubwc` zero-copy flips resumed `2124 → 2153 → 2247 → 2698` (`0` copied).
  - Display-off `panel=2` `park` load dropped to **`1,523 mW`** (`soc=39.2 °C`, `battery=32.8 °C`, `ac=1`, **`-596 mW`** vs prior `2,119 mW` record).
  - `WindowServer` PID `167` (**`11/11` across `winZ22`–`winZ26c`**, `24→24` `.ips`, `0` new), GPU `sus=2 res=2 fail=0 cold=2 cxcol=2 ms=89 pst=0`, `90002 ms`, `rail-pc=28 l3-off=32` (`pd_resumes=60, err=0`), `LLCC 1679/1678`, `flush 2 (s:20 w:14 err=0)`, `pdc v0x30200 (spmi:1, rtc:8)`, `adsp 6361/313.061s*`, `aosd/cxsd/ddr=0/0/0 [@0x48/0x68/0x88]` (`ac=1`), `battery 32.8→31.7 °C`, `MuyuTouch peeks=0`.
- **Full record:** `docs/perf-history/2026-12-22-winZ26-panel2-4k120-live.json`.

## 8. Wave F — `winZ27-16k` (`v-z27`) vs Stock HyperOS Android

- **Merged Tracks (4/4 independent Helium `SIGN-OFF: APPROVED`):**
  - **K1** (`c56bd43`, `713d542`, review `6bedf35d`): `UfsAsyncEngine::submitBatch()` single-doorbell `UTRLDBR`, `hostReadSegmentsBatch`/`hostWriteSegments`/`hostTransferBatch4k` (up to `8×1 MiB` zero-copy PRD), `NativeRamBlock` `native-ufs-maxio` + segment keys, `ufs-raw-bench --qd N` with per-4K checksum verification.
  - **K2** (`f0e24f9`, `0503e99`, review `893b03bd`): raised all CPU caps `95→100` (`E 2016 / P 2803.2 / X4 3014.4 MHz`), added `machdep.muyu_cpu_cap_eff`, preserved `idle=15%`, `Park={25,20,15}`, and thermal hysteresis.
  - **K3** (`101360d`, `3fa0da9`+`321b0ae`, review `1c1945df`): adaptive encode `kPropPipe` (4K HEVC `pipe=2`, others `pipe=1`), fixed 4K encode `OPP5 533 MHz`, HEVC 10-bit P010 encode path, `video-vt-bench` `--8k-decode`/`--vp9-4k`/`--av1-4k`/`--hevc-10bit-enc`.
  - **K4** (`f0be95f`, `24a090b`+`cfe6708`, review `6bf28f72`): `boards/muyu/profiles/winZ27-16k-daily.plist` (`a692a43f...`), Darwin 16K `boot-switch-macos` (`8b91df1e...`, `ErhaiBootMailbox` not registered in KC).
- **Artifacts:** `BOOT-winZ27-16k.BIN` (`4ccd532345663548b51bb735fed3421d5edb76052f8b1fc89f536a89b52f2197`, delta `669,130 B` / 398 blocks), `BOOT.PREV.BIN` = `winZ26c-16k` (`c6329be3...`), `pr-check --preflash` **15/15 PASS (5.20 s)**. Phase 0 RAM-boot of `boot-z24-release-hooked.img` passed **4/4 gates (`82 s`)**; `boot_a` intentionally left **unflashed** because `ErhaiBootMailbox` is absent from the KC.
- **macOS `v-z27` vs Stock HyperOS Android 17 (`muyu`):**
  - **UFS 4.0 (256 MiB `F_NOCACHE`, `verify_errors=0`):** `QD=1` `1,002.22 W / 961.08 R MB/s` (`5,867.8 / 3,905.9 IOPS`); **`QD=4` `4,084.37 MB/s R` (`+78%..+127%` vs Android `1.8–2.3 GB/s`) / `1,458.51 W` (`28,197 / 15,198 IOPS`)**; **`QD=8` `1,713.32 MB/s W` (`+42.8%` vs Android `1.2 GB/s`) / `3,634.83 R` (`28,550 / 19,723 IOPS`)**.
  - **CPU 3-Cluster Max Turbo:** `E` **`2,016 MHz`** (with `cap_eff=100`, 100% of stock `2,016`), `P` **`2,803 MHz`** (100% of stock `2,803.2`), `X4` **`request 3,014 / live 2,918 MHz`** (100% of stock `3,014.4`); 8T burst `83.6 °C` smoothly entered `band=2→band=1`.
  - **Video:** **4K HEVC auto `pipe=2` enc `40.10 fps`** (`+55.4%` vs `winZ26`, **`+5.5%` over stock max `38 fps`**); 6/6 default encode `0` drops/`0` errors; **4K120 HEVC 8-bit `167.46 fps`** (`p50=5.97 ms`, `max=6.77 ms`, `zc=300/0`); **4K AV1 `178/180` `p50=4.32 ms` (≈`231 fps`, `zc=178/0`, last 2f `cb=-20`)**. Open follow-ups: VP9 4K (`cb=-19`), HEVC 10-bit enc (`-12903`), 8K30 dec (`cb=-19 stage 70`).
  - **`panel=2` `2×45 s` `s2idle`:** New `park` power record **`1,495 mW`** (`soc=40.8 °C, battery=32.4 °C, ac=1`); `cold-sleeps=2, cold-wakes=1, cold-mismatch=""` (1 transient `"mmcx held by another client"` skip right after `av1-4k` exit, stayed `level=2`), `WindowServer` PID `167` (**`13/13`**, `0` new `.ips`), GPU `cxcol=2/2`, `rail-pc=28 l3-off=32`, `LLCC 448/447`, `rtc:8`, `aosd/cxsd/ddr=0/0/0 (ac=1)`, `MuyuTouch peeks=0`.
- **Full record:** `docs/perf-history/2026-12-22-winZ27-waveF-live.json`.
