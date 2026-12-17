# PianoVideo (Xiaomi Pad 7 Pro `muyu`, SM8635 `cliffs`)

`muyu`'s hardware video core for native macOS 27.3: the SM8635 `cliffs` Iris 3.0 2-pipe core (`PROD_IRIS3_2P`, `qcom,cliffs-iris`, firmware `vpu30_2v.mbn`).
Host tests (`drivers/soc/video/PianoVideo/tests/run-host-tests.sh`) pass with ASan/UBSan clean; hardware bring-up on tablet `117cdd7a` is staged offline first (`piano-video=0` by default).

`piano-video=6 piano-video-vt=1` publishes the restricted `AppleVideoToolboxParavirtualizationDriver` / `AppleVideoToolboxParavirtualizationUserClient` AVC qualification endpoint (`kern.piano_video_vt`). Other levels remain inert to VideoToolbox.

- `piano-video=1`: read-only survey (`GCC` three video branches; `VIDEO_CC` when `gcc_video_ahb_clk` is on: `PLL0`, `mvs0_clk_src`, dividers, `mvs0c`/`mvs0` GDSCs, branches; core registers behind controller gate; 2 VPP pipe idle words behind codec gate; apps SMMU `0x1940..0x194f`; optional `piano-video-carveout=1` read of `0x9899c000`).
- `piano-video=2` (V1): power on/off cycles at the lowest `cliffs` OPP (`PLL0` `576 MHz` `L=0x1e alpha=0`, `mvs0_clk_src` `src=2`, `mvs0 / 3 = 192 MHz`, `MXC` `svs`, `MMCX` at display floor `NOM_L1`, `BCM MM1` on, `SM8635` core presets, collapse/reset `4` `cliffs_clk_reset_table` ARES lines).
- `piano-video=3` (V2): + `vpu30_2v.mbn` loaded from `macos_esp` (`EFI/UniXNU/firmware/PianoVideo/vpu30_2v.mbn`) or boot addon, checked against the pin (`2331336` bytes, SHA-256 `900bd7ff545789b8a0c4cac214a842dfa16071f51bcdc286c12a1d520a7540e9`), PAS 9 (`0x9899c000`, `8 MiB`) + `MP_VIDEO_VAR` under `PianoScmLock`, then PAS shutdown.
- `piano-video=4` (V3): + dedicated SMMU stage-1 bank (`0x1940`, `0x1947`), 4 MiB UC region at `0x80000000`, HFI boot (`CTRL_INIT`, `SYS_INIT`, `IMAGE_VERSION`), idle power collapse + resume cycles (`piano-video-resumes`), and legal teardown (`piano-video-unload=1`).
- `piano-video=5` (V4): bounded single 320x240 Baseline H.264 IDR self-test into NV12 golden SHA-256 + teardown.
- `piano-video=6 piano-video-vt=1` (V6): native `AppleVideoToolboxParavirtualizationUserClient` decode (AVC / HEVC Main & Main10 P010 up to **8K30** `7680x4320`, AV1 up to 4K60; VP9 gated cleanly via `VideoDecodeControls.h` / `piano-video-vp9=0|1` so unsupported requests fall back to software decode cleanly) & encode (AVC / HEVC up to 4K) endpoint with interrupt-driven HFI, Zero-Copy Direct Output, mixed-arena 12 GB memory management, and dynamic 6-step `cliffs` OPP scaling.

## 4K60 / 8K30 IRQ + Zero-Copy Direct Output Architecture

- **IRQ-Driven HFI & Watchdog (`VideoIrq.h`, `drivers/soc/display/common/PianoIrq.h`)**: attaches GIC SPI `174` (`INTID 206`, level-high) via `armcpu_spi_attach` over pre-mapped uncached MMIO pages; clears A2H (`kCpuCsA2hSoftIntClr = 0xa001c`), masks watchdog bit 3 immediately on fire to prevent level-high storms, guards against IRQ storms (`2000` strays / `100 ms` -> GICD disable + polling fallback), wakes HFI/VT waiters via `pianoirq::Waiter` generation counters, and disarms cleanly before power collapse/teardown (`piano-video-irq=0` forces polling fallback).
- **4K/8K Geometry & 12 GB Mixed Arena (`VideoGeometry.h`, `VideoMixedArena.h`, `VideoHw.h`)**: enforces stock-verified `muyu` (`dumpsys media.player` / `media_codecs_muyu.xml`) coded pixel-area limits — **AVC / HEVC decode up to `7680x4320@30` (`<= 7680` edge, `block-count <= 138,240`)**, **AV1 / VP9 decode & AVC / HEVC encode up to `4K` (`<= 4096` edge, area `<= 4096*2176`)** — uses 32-row UV scanline alignment for `NV12_UBWC` DPBs (`dpbUbwcBytes`), rejects physical addresses in `muyu`'s 3 non-granted high-RAM holes (`0x08af900000`, `0x08b7f00000`, `0x08b9f00000`) in `isXnuDramPage()`, caps wired session budgets to fit `muyu`'s `12 GiB` (`11.303 GiB` HLOS) RAM (`<= 448 MiB` Direct / `<= 512 MiB` hard cap for `<= 4K`; `<= 1088 MiB` Direct / `<= 1280 MiB` hard cap for 8K with `>= 2x RAW` headroom), supports SMMU `L1[2]->L1[3]` arenas up to `1280 MiB` (`0x80400000..0xd0400000`), reclaims `Scratch0` immediately after First-PSC `RELEASE_DONE`, and omits arena `RAW` allocations unless fallback occurs.
- **Zero-Copy Direct Output (`VideoDirect.h`, `VideoDirectMode.h`, `VideoDirectAttributes.h`, `VideoSmmu.h`)**: advertises VPU-aligned linear NV12/P010 `Dpba` attributes (`128`/`256` B stride, `4096` B plane alignment, `ExtendedPixelsBottom`); verifies `420v`/`420f`/`x420` IOSurface linearity/alignment/plane offsets against physical `IOMemoryDescriptor` `memLen` vs unrounded `allocSize` via `checkEligible()`; dynamically rewrites page-granular SMMU L3 leaf descriptors (`rewriteL3Leaves`/`restoreL3Leaves`) for direct Iris DMA into client `IOSurface`s (`0xb2000000` `16×32 MiB` slots for `<= 4K`; non-overlapping dual-window `0x28000000..0x7f800000` + `0xd2000000..0xde800000` `16×100 MiB` slots for 8K) with `dc civac` + `dsb sy` cache maintenance (`piano-video-direct=0|1|2`, `piano-video-zc`), falling back safely to bounded lazy arena RAW + CPU copy on mismatch.
- **Dynamic 6-Step `cliffs` OPP Scaling (`VideoOpp.h`, `VideoPower.h`)**: uses verified `cliffs` `VIDEO_CC` OPPs `{192, 240, 338, 366, 444, 533} MHz` (respecting `kMmcxDisplayFloor = 0x140`); dynamically upscales/downscales (`setOpp`: rails up before freq up, RCG park on XO during Lucid EVO PLL0 reprogram + lock rollback, rails down after freq down) from resolution/bitdepth pressure and drops to `192 MHz` on idle/power collapse (`piano-video-opp-min`/`max`).
- **VT 4K60 / 8K30 Main10, Random Access & Decode Controls (`vt/`, `VideoTiming.h`, `VideoDecodeControls.h`)**:
  - **HEVC & AVC Parameter Sets, Dolby Vision & Container Compat (`vt/PianoVideoHEVC.h`, `vt/PianoVideoAVC.h`, `VideoSession.h`)**: retains up to `16` (`2048` B) VPS/SPS/PPS NALs in `hvcC`/`avcC` order, allows 2- and 4-byte HVCC NAL lengths, tolerates mismatched/unspecified box `level`/`tier` (trusting SPS), passes non-VCL Dolby Vision `UNSPEC62`/`63` NALs and AVC Filler Data (`NAL 12`)/auxiliary NALs with `12 MiB` `MaxAu` (`16 MiB` `kMaxMessageBytes`, `128 MiB` `kMaxSurfaceBytes`), preserves Main10 `0x000a000a` P010 `psc.depth` across HFI `Psc` resets, and gates Main10 via `piano-video-hevc10=0|1` (default `1`).
  - **AVC & HEVC Hardware Encode (`VideoEncode.h`, `vt/PianoVideoVTHost.cpp`)**: supports `420v`/`420f` surfaces up to 4K (landscape/portrait) and `160 Mbps`, extracts real HEVC `profile_tier_level` / `general_level_idc` into `hvcC`, uses SPI 174 IRQ wait in `encode::Session::wait()`, and uses bounded `250 ms` `encTeardown()`.
  - **HEVC Random Access & Bounded Seek/Cancel (`vt/PianoVideoHevcRandomAccess.h`, `vt/PianoVideoVTHost.cpp`)**: tracks `RandomAccessState` (`IRAP`/`IDR`/`CRA`/`BLA`/`RASL`/`RADL`/`TRAIL`), safely retires `DropNoOutput` (`err=0, inf=3`) frames without leaking HFI output credits, and performs bounded teardown/cancel (`250 ms` session timeout + ZC L3 leaf restore before closing the native session).
  - **4K60 Cadence & 5-Stage Timing Histograms (`vt/PianoVideoCadence.h`, `VideoTiming.h`)**: maintains `FrameClock` cadence tracking (adaptive prefetch depth up to `4` for 4K60 Direct Output, dynamic `2..10 ms` worker wait slice) and 5-stage microsecond histograms (`AcceptSubmit`, `SubmitEbd`, `SubmitFbd`, `FbdDirect`, `ReadyAck`).
  - **Decode Controls & VP9 Fallback (`VideoDecodeControls.h`)**: defaults VP9 to `DisabledFallbackSw` (`piano-video-vp9=0`) and checks resolution/DRM limits up front, cleanly returning `-12910` (`kUnsupported`) without mutating HW session state; opt-in bring-up testing via `piano-video-vp9=1`.

## SM8635 (`cliffs`) Hardware Facts

- Core MMIO: `0x0aa00000` (`0xf0000`), SPI `174` (`GIC 206`), `2` VPP pipes (`kVppPipes = 2`).
- Carveout: `0x9899c000` (`0x800000`, `video_mem@9899c000`), XNU DRAM `0x880000000..0xb00000000`.
- RPMh / AOP: `cmd-db` `0x81c60000`, APSS RSC DRV-2 `0x17a20000`.
- GCC: `ahb` `0x32004`, `axi0` `0x32018`, `axi1` `0x32024` (no `gcc_video_xo_clk`).
- `VIDEO_CC` (`0x0aaf0000`): Lucid EVO PLL0 `L=0x1e` (`576 MHz`), `mvs0c_gdsc` `0x804c`, `mvs0c_clk` `0x8064`, `mvs0_gdsc` `0x80a4`, `mvs0_clk` `0x80b8`, `mvs0_div` `0x80c4`, `ahb` `0x80f4`, `xo` `0x8124`, `sleep` `0x8140` (no `freerun` branches).
- Firmware pin: `PianoVideo/vpu30_2v.mbn` (`2331336` bytes, SHA-256 `900bd7ff545789b8a0c4cac214a842dfa16071f51bcdc286c12a1d520a7540e9`, relocatable ELF32 span `0x7ff020` <= `8 MiB`). Staged at runtime on `macos_esp` under `/EFI/UniXNU/firmware/PianoVideo/vpu30_2v.mbn` (never committed to git, not embedded in the KernelCollection).

## Host Tests & Staged RAM-Boot Verification

```bash
bash drivers/soc/video/PianoVideo/tests/run-host-tests.sh
```

Target RAM-boot bring-up ladder (after staging `vpu30_2v.mbn` onto `macos_esp` at `/EFI/UniXNU/firmware/PianoVideo/vpu30_2v.mbn`):
1. `piano-video=1` (read-only survey)
2. `piano-video=2` (V1 power on/off at 192 MHz)
3. `piano-video=3` (V2 PAS 9 auth & `MP_VIDEO_VAR`)
4. `piano-video=4 piano-video-resumes=2 piano-video-unload=1` (V3 HFI INIT + version + collapse/resume)
5. `piano-video=5` (V4 320x240 AVC golden NV12 checksum)
6. `piano-video=6 piano-video-vt=1` (V6 VideoToolbox qualification)

All other file descriptions follow upstream (`UPSTREAM`, `LICENSE`):
- `PianoVideo.cpp`, `VideoHw.h`, `VideoIrq.h`, `VideoSurvey.h`, `VideoPower.h`, `VideoOpp.h`, `VideoRpmh.h`, `VideoFirmware.h`, `VideoSmmu.h`, `VideoHfi.h`, `VideoSession.h`, `VideoBuffers.h`, `VideoGeometry.h`, `VideoArena.h`, `VideoMixedArena.h`, `VideoDirect.h`, `VideoDirectMode.h`, `VideoDirectAttributes.h`, `VideoTiming.h`, `VideoDecodeControls.h`, `VideoFixture.h`, `VideoDiagnostics.h`, `VideoBringup.h`, `vt/`, `vt/PianoVideoHevcRandomAccess.h`, `vt/PianoVideoCadence.h`, `fw/`, `tests/upgrade_4k_host.cpp`, `tests/vt_4k60_host.cpp`.
