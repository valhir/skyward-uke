<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wave 3 PW3: Structural Power Design & Gap Audit (`S1`–`S4`)

> **Status**: Offline design, host-verified userland/header deliverables, and gap audit on branch `wt/w3-pw3`. **No hardware writes, no `boot_a` flash, no `s2idle` enablement.** All runtime mechanisms default **OFF** (`sleep-disabled = 1`, `piano-dpu-idle-refresh = 0`, `machdep.muyu_cpu_deadline_dvfs = 0`, `machdep.muyu_gpu_frame_dcvs = 0`, `machdep.muyu_edge_frame_role = 0`). Do **not** touch `AGENTS.md` or `tools/boot/boot-build-kc.py`.

This document covers the four Wave 3 PW3 structural power tracks for Xiaomi Pad 7 Pro (`muyu` / SM8635 `cliffs`):

| Track | Deliverable | Default | Verification Level |
| --- | --- | :---: | --- |
| **S1** | Idle Refresh-Rate Drop (`120 → 60 / 30 Hz`) + IOMFB VRR Notes | **OFF** | Host unit tests (`dpu_idle_refresh_host.cpp`) |
| **S2** | Frame-Deadline DVFS Power Measurement Plan (`V1` + Idea #1) | **OFF** | CP3 A/B plan (no code changes needed here) |
| **S3** | Standby L1 (Screen-Off) + L2 (`s2idle`) Audit & Gap List | **OFF** (`sleep-disabled = 1`) | Audit vs `S2IDLE-SM8635-PLAN.md`, `UniXNU`, `erhai-full` |
| **S4** | Event-Driven `muyu-power-bridge` LaunchDaemon (Zero-Polling) | Ready (not wired in `image/`) | ASan/UBSan host tests + `build.py` + `plutil` |

---

## S1 — Idle Refresh-Rate Drop (`120 → 60 / 30 Hz`) & IOMFB VRR Notes

### Live Panel Hardware Fact
Live Android `dumpsys display` on this exact `muyu` unit (`CSOT O81`, `2136×3200`) confirmed **7 seamless refresh modes** in one group:
- `144.00002`, `120.00001`, `90.0`, `60.000004`, `50.0`, `48.000004`, `30.000002 Hz`.

### Existing Repo Mode Table vs Missing Modes
In `tools/build-support/dpu_board.py` (`kModes[]`), only `144 / 120 / 60 Hz` exist today (`kBoardLinkPixelClockHz = 158,558,400 Hz`, `htotal = 572` per link for the `120 Hz` family):

| Hz | Switching Family | `vtotal` at `htotal = 572` | In `dpu_board.py` | Verification Status |
| ---: | --- | ---: | :---: | --- |
| `144` | HFP + MM0 vote | N/A (`htotal = 477`) | Yes | Gated by SM8635 MM0 bandwidth vote (`DpuModeSwitch.h`) |
| `120` | VFP baseline | `2310` | Yes | Active default |
| `60` | VFP-only | `4620` | Yes | Implemented in `DpuRefresh.h` (pending `piano-dpu-refresh-db=1|2` check) |
| `50` | VFP-only* | `5544`* | No | Needs live-FDT/MiCode porch & DCS verification |
| `30` | VFP-only* | `9240`* | No | Needs live-FDT/MiCode porch & DCS verification |
| `90` | HFP* | N/A | No | Needs live-FDT/MiCode porch & DCS verification |
| `48` | 144/3 VFP* | N/A | No | Needs live-FDT/MiCode porch & DCS verification |

### Deliverable: `drivers/soc/display/PianoDpu/DpuIdleRefresh.h`
Portable, header-only, **default-OFF** state machine (`piano-dpu-idle-refresh=0`) tested by `drivers/soc/display/PianoDpu/tests/dpu_idle_refresh_host.cpp`:
- Drops `120 → 60 Hz` after `idleTo60Ms` (default `1000 ms`, bounded by `dwellMs = 200 ms`).
- Drops `60 → 30 Hz` after `idleTo30Ms` (default `4000 ms`) **only** when `allow30Hz = true` (default `false`) and `kMode30` is enabled in `supportedMask`.
- **Instant return to `120 Hz`** (bypasses `dwellMs` when `instantWakeBypassDwell = true`) on **any** of:
  - `onDirtyFrame(nowMs)`
  - `onInputEvent(nowMs)` (touch, pen, keyboard, trackpad, button)
  - `onCursorMove(nowMs)` (when `cursorWakesTo120 = true`, default)
- `onBlinkSwap()` ignores cosmetic blinking-cursor swaps so static text screens stay at `60 / 30 Hz`.
- `onPowerModeChanged(PowerMode)` hooks directly into **S4** `kern.muyu_power_mode` (`Low` halves idle thresholds with floors `250 ms / 1000 ms`; `High` holds `120 Hz` if `hold120InHighPower = true`).
- Safety latch: `onSwitchFailed()` immediately commands revert to `120 Hz` and latches `State::Faulted` for the remainder of the boot (matching `DpuRefresh.h`).
- `setSuppressed(true)` immediately returns to `120 Hz` (e.g., screen capture, external mirroring, calibration).

### IOMFB VRR Declaration Notes (`NativeGopDisplay/GopRefresh.h`)
Current `NativeGopDisplay/GopRefresh.h` reports a **fixed-rate** contract to macOS 27.3:
- `IOMobileFramebufferLegacy::get_timing_attributes_gated` (vtable slot `423`) returns 6 × `uint64_t`: `(minFixed, minAbs, maxFixed, maxAbs, stepFixed, stepAbs)` in `32.32` fixed-point seconds + Mach absolute time.
- `fixedAttributes()` currently sets `min == max == 1 / hz` and `step = 0` (`IOMFBDisplayRefresh` registry dictionary).
- `TimingElements` raw `+56 = Hz << 16` reports a single refresh rate for `CGDisplayModeGetRefreshRate`.

**Required steps to declare VRR / idle drop safely (staged AFTER `120 ↔ 60` VFP qualification):**
1. Verify `kDsiShadow` DB mode vs flush register offset (`+0x1ec/+0x1e8` vs `+0x1e8/+0x1e4`) on `muyu` via RAM-only `piano-dpu-refresh=plan`.
2. Keep `DpuRefresh.h` restricted to `2310 / 4620` until `30 Hz` (`vtotal = 9240`) porch/DCS words are confirmed from live FDT / MiCode; confirm no underrun or flicker on `120 ↔ 60 ↔ 30`.
3. Choose between:
   - **Option A (Driver-transparent idle drop, recommended first)**: Keep `GopRefresh.h` fixed at `120 Hz` while `DpuIdleRefresh` transparently lengthens VFP on idle and snaps back to `120 Hz` on dirty frame/input/cursor — zero QuartzCore `displayRefreshStep` quirks, preserves `VblankPeriodTracker`'s 64-frame EMA at 120 Hz. Note: `VblankPeriodTracker::record()` must call `breakRun()` across rate transitions so dropped-rate frames are not averaged into the 120 Hz EMA.
   - **Option B (Explicit IOMFB VRR range)**: Extend `GopRefresh.h` with `vrrAttributes(minHz, maxHz, stepHz)` (`min = 1/120` or `1/144`, `max = 1/30` or `1/60`, `step = 0` or discrete interval) and make `fenceDeadlineAbs()` / `VblankPeriodTracker` rate-aware.

Expected savings (from [POWER-BASELINE.md](../plans/POWER-BASELINE.md)): `120 → 60 Hz` idle drop saves **~150–200 mW** directly plus lowers scanout DDR bandwidth floor; `60 → 30 Hz` adds incremental scanout/DPU/DDR savings (exact `mW` `TBD (pending CP3)`).

---

## S2 — Frame-Deadline DVFS Power Measurement Plan (`V1` + Idea #1)

No new kernel code is required in PW3 for S2; the mechanisms are already implemented **default-OFF** on `main`:
- **Idea #1** ([docs/ideas/01-deadline-dvfs.md](ideas/01-deadline-dvfs.md)): `machdep.muyu_cpu_deadline_dvfs` (default `0`, requires `machdep.muyu_cpu_governor=1`). Consumes XNU `work_interval_notify` (`SCHED_PERFCONTROL_CALLBACKS_VERSION_5`) to compute `remaining_work / remaining_time` CPU floors and **releases immediately** on `finish` (no `next_start`) or after `~4 ms` overrun grace.
- **V1 `gpu-frame-dcvs`** ([docs/V1-SCHED-DVFS.md](V1-SCHED-DVFS.md)): `machdep.muyu_gpu_frame_dcvs` (default `0`, counter `machdep.muyu_gpu_frame_dcvs_hits`). Consumes the 56-byte `MuyuFrameDeadlineSnapshot` from `MuyuThermal` (or swap-deadline fallback) to set GPU OPP floors instead of holding peak OPP; `thermalLimit()` always wins last.
- **V1 `edge-frame-role`** ([docs/V1-SCHED-DVFS.md](V1-SCHED-DVFS.md)): `machdep.muyu_edge_frame_role` (default `0`). Short-lease (~32 ms) clean-room uclamp/role floors (`Compositor`, `CaRender`, `AppMain`, `Background` pinned E with no floor lease).

### CP3 Power-Delta Measurement Matrix (Pure Battery, RAM Boot Only)
Use identical brightness, `120 Hz`, ambient temp, and Wi-Fi state across **3 randomized AB/BA pairs** per configuration (see [POWER-BASELINE.md](../plans/POWER-BASELINE.md)):
- **Commands**: `tools/powertop/muyu-powertop sample --duration 30 --interval 1 --json --output <tag>.json` + `ioreg -l -c MuyuThermal` + frame-trace capture.
- **Workloads**:
  1. `idle-desktop` (30 s static desktop after 60 s settle)
  2. `ui-drag` (30 s continuous WindowServer drag / Control Center / Stage Manager)
  3. `mixed-scroll` (30 s Safari / browser scroll + bursty pauses)
  4. `gpu-3d-or-cpu-bound` (separates CPU-bound GPU over-clocking from GPU-bound frames)

| Arm | Switches Enabled (`gov=1`) | Primary Power / Residency Metrics | Guardrail Metrics |
| --- | --- | --- | --- |
| **B0** (baseline) | All V1/Idea#1 = `0` | `load_mW`, `battery_mW`, E/P/X freq residency, GPU top-OPP %, TSENS max °C | Frame P95/P99, dropped frames |
| **A1** (Idea #1) | `muyu_cpu_deadline_dvfs=1` | `Delta mW` (target: lower idle/burst tail power via immediate finish release), `WiNotifyTotal`, `WiLateTotal`, `WiFloorHitsTotal`, `WiOverrunTotal` | 0 new dropped frames; P99 latency ≤ B0 |
| **A2** (`gpu-frame-dcvs`) | `muyu_gpu_frame_dcvs=1` | `Delta mW`, GPU top-OPP % (**target down ≥ 25%** in CPU-bound), `muyu_gpu_frame_dcvs_hits` | 0 new dropped frames on 120 Hz drag |
| **A3** (`edge-frame-role`) | `muyu_edge_frame_role=1` | `Delta mW`, `FrameRoleLeases`, `FrameRoleFloorHits`, P/X residency | Role runnable P95 **down ≥ 25%**, 0 starvation |
| **A4** (combined) | `A1 + A2 + A3` = `1` | Net `Delta mW` vs B0 and vs sum of individual arms (check synergy/interference) | Same latency + thermal steady-state gates |

*Promotion rule*: Only promote a switch from default `0` to `1` if all 3 AB/BA pairs show no latency/stability regression and net power/thermal benefit is confirmed.

---

## S3 — Standby L1 (Screen-Off) + L2 (`s2idle`) Audit & Exact Gap List

Audited against:
- [docs/S2IDLE-SM8635-PLAN.md](S2IDLE-SM8635-PLAN.md)
- `~/muyu-ref/UniXNU/docs/porting/power.md` (`#platform-sleep`)
- `~/muyu-ref/erhai-full` `s2idle` / suspend commits & `kernel/patches/xnu-12377.121.6/local/`

### Key Design Rules Confirmed from `erhai-full` & `UniXNU`
1. **Unified RPMh sleep/wake votes**: `erhai-full` `77e80981` withdraws boot-chain and unused HLOS BCMs in the SLEEP TCS (reading even `CMD_ENABLE`-cleared ACTIVE TCS entries) so standing NoC votes do not block CX/DDR collapse; `bfbe2088` sets `xo.lvl` `wake_val = 3`, `sleep_val = 0`.
2. **Unified PDC wake**: `arm64-add-unified-PDC-wakeup-for-Hall-GPIO-PMK8550-RTC-and-P.patch` routes PMK8550 RTC alarm, PON power key, Hall GPIO, and keyboard wake through PDC; `986fe2f6` feeds the Gunyah watchdog every `10 s` from the PMIC RTC alarm (CPU vtimer stops during CX collapse).
3. **Preserve `mmcx.lvl` across sleep to avoid black screen on resume** (`arm64-preserve-mmcx-sleep-vote-and-log-ddr-stats.patch`): `dispcc`, `mdss_mdp`, `dsi0`, `dsi1`, and `dp0` lose register state when `mmcx.lvl` drops to `0` on sleep entry. Keep `mmcx.lvl` preserved across `s2idle` **until** full DPU/DSI/PHY cold rebuild on resume (`erhai-full` `2a29c531` `piano-dpu-cold=3`, `8f022a6d`, `a77b17dd`) is qualified on `muyu`.
4. **Gate peripheral clocks / GDSCs in Linux's suspend order**:
   - **Wi-Fi PCIe0**: `46a19dd5` (MSI off + chip SW reset → `PME_Turn_Off`/L2 poll → `PERST#` 1 ms → `WLAN_EN` low → rails owner bit → PHY/controller clocks → NoC vote → power domains) + `c5e9b6b8` (collapse PCIe0 GDSCs and clocks on suspend).
   - **USB30**: `37f99a33` (`usb: gate USB30 clocks and collapse GDSCs on suspend`).
   - **UFS**: `af3d273b` (`ufs: enable 150 ms Auto-Hibern8 by default and recover UHES/UHXS errors`).
   - **BT UART**: `0e11b712` (`bluetooth: keep WCN7860 powered and park GENI UART across system sleep`).
   - **Backlight / Display**: `9537d329` (synchronous lamp power-off on system sleep), `2a29c531` (`piano-dpu-cold=3` MDSS off — only after `mmcx` resume rebuild is verified on `muyu`).
   - **GPU**: `2b03ccd0` (park GMU/hub RCGs on XO, keep AON branches on) + `4bbec15c` (mask `CX_MISC_INT_0_MASK` to `0` on slumber, restore on wake).
5. **L1 vs L2 staging (`UniXNU` `power.md` `#platform-sleep`)**:
   - **L1 (screen-off, already partially wired via `sm8750-policy-blank=1`)**: Turn off backlight, DPU scanout, touch IRQ/scanning, park GPU in slumber, enable 802.11 STA power-save (PW2 Q1), enable UFS Auto-Hibern8. Keep CPU/OS awake for instant wake and background tasks.
   - **L2 (`s2idle` system sleep, currently gated off by `sleep-disabled = 1`)**: Secondary CPUs down via PSCI `CPU_OFF`, boot CPU enters `s2idle` waiting on PDC wake (PON power key + PMIC RTC alarm first; Hall/keyboard last), peripheral clock/GDSC gating above, RTC alarm watchdog feed every `10 s`.

### Exact L2 `s2idle` Kernel & Driver Gap List (`muyu` / SM8635)

| Layer | Gap Item | Reference | Blocking Verification Required on `muyu` |
| --- | --- | --- | --- |
| **Kernel patch** | Missing #1: withdraw boot-chain + unused HLOS BCMs in SLEEP TCS | `erhai-full` `77e80981` | Build SM8635 (`cliffs`) HLOS BCM list from `cmd-db` + stock `bcm-voter` (**do NOT copy SM8750 BCM list**) |
| **Kernel patch** | Missing #2: PMIC RTC alarm watchdog feed (10 s) in `s2idle` | `erhai-full` `986fe2f6` | Confirm Gunyah WDT bark/bite & SMC ID, PMK8550 RTC PDC route, writable `SDAM2` byte (**do NOT blindly write `0x6f`**) |
| **Kernel patch** | Missing #3/#4: SoCCP D3 bus-path hold / gate latch | `erhai-full` `409014f4`, `f3f24ba` | Verify on live FDT/firmware whether SM8635 has independent early SoCCP & TCSR PA (**do NOT copy `0x1fda000`**) |
| **Kernel patch** | Missing #5: vote `xo.lvl` `wake_val` on wake, `sleep_val = 0` | `erhai-full` `bfbe2088` | Confirm `xo.lvl` resource name & valid ON value in SM8635 `cmd-db` / `clk-rpmh` |
| **Kernel patch** | Missing #6: unconditional driver `sleep-cancel` honor | `erhai-full` `9b3671fa` | Generic low-risk patch; ready to port offline |
| **Kernel patch** | Missing #7: cpuidle drop level only on `INVALID_PARAMETERS` | `erhai-full` `8727b9f` | Generic; merge carefully with `muyu-sm8635-pm-audit-fixes.patch` |
| **Kernel patch** | Missing #8 (diag): stuck-CPU interrupt verdict print | `erhai-full` `bbfaf9ea` | Adapt to `muyu` `ramoops@0xa7000000` (1 MiB console + 3 MiB FD) |
| **RPMh / MMCX** | Verify `mmcx.lvl` preservation patch stays active during early L2 bring-up | `arm64-preserve-mmcx-sleep-vote-and-log-ddr-stats.patch` | Confirm `DDR_STATS` PA (`0x0C3F0000 + 0xb8`) and `mmcx.lvl` `cmd-db` name on `muyu` |
| **PDC / GPIOs** | Resolve Hall GPIO (`97` vs `99`), `GPIO80` (`WLAN SW_CTRL` conflict), KBD GPIO, PON IRQ | `MuyuSleep.h`, `board.toml` | Verify from live FDT before enabling any non-power/non-RTC wake source |
| **Wi-Fi PCIe0** | Ordered `PME_Turn_Off`/L2 suspend + PCIe0 GDSC/clock collapse + host unit test | `erhai-full` `46a19dd5`, `c5e9b6b8` | Port to `PianoWifi.cpp` / `WifiBringup.h` using `muyu` `pcie@1c00000` & `pci-msm-drv.ko`; add `pcie_sleep_host.cpp` |
| **USB30** | Gate USB30 clocks and collapse GDSCs on suspend | `erhai-full` `37f99a33` | Port clock/GDSC sequence for SM8635 `gcc-cliffs` USB30 offsets |
| **UFS** | Enable 150 ms Auto-Hibern8 + UHES/UHXS error recovery | `erhai-full` `af3d273b` | Verify SM8635 UFS PHY/controller Auto-Hibern8 stability in parallel `wt/w3-ufs` |
| **Bluetooth** | Regress `kParkUart` on `QUP1 SE2` across CX collapse + clean stale `QUP2 SE6` comments | `erhai-full` `0e11b712` | Host test passes; needs device `s2idle` + `3.2 Mbps` post-wake check |
| **Display / BL** | Synchronous KTZ8866 off (`9537d329`), CSOT O81 cold rebuild on resume (`2a29c531`) | `erhai-full` `9537d329`, `2a29c531` | Keep `mmcx.lvl` preserved first; test MDSS cold off only after panel+DSC+PLL resume passes 5/5 |
| **GPU (A735)** | Park `gpucc@0x03d90000` GMU/hub RCGs on XO; mask CX misc INT on slumber | `erhai-full` `2b03ccd0`, `4bbec15c` | Derive offsets strictly from SM8635 `gpucc-cliffs` (Adreno 735 ≠ SM8750 A830) |

### CP3 Acceptance Criteria — 30-Minute Screen-Off + RTC / Power-Key Wake
Pure RAM boot only (`data-persist=0`, `piano-nvram-log=0`, `piano-reset-after` armed as safety net):
1. **L1 Baseline (screen-off, `sleep-disabled = 1`)**:
   - 30 min uninterrupted screen-off on battery with Wi-Fi connected (802.11 PS on) and USB unplugged.
   - Zero spontaneous wakes, zero panic/SError/reboot, instant wake (< 1 s) on power key with display, touch, Wi-Fi, BT, audio, and GPU intact.
   - Record `load_mW` / battery mAh delta (`Δ%` and computed average `mW`) as the L1 baseline.
2. **L2 `s2idle` Gate (after gap items above are verified on live FDT)**:
   - First pass 10 s / 60 s / 150 s short sleeps (`piano-sleep-max=<N>`), then **20× consecutive** sleep/wake cycles (power key + RTC alarm).
   - **30-minute screen-off soak**:
     - Enters `s2idle`, zero Gunyah watchdog bites (RTC alarm feeds WDT every 10 s), `RPMH_STATS` / `DDR_STATS` collapse counts increment cleanly.
     - **RTC wake test**: wakes on target deadline ±2 s with working console, display (no black screen — `mmcx` preserved or full rebuild verified), Wi-Fi reconnect, BT UART, UFS I/O, and GPU.
     - **Power-key wake test**: wakes within ≤ 1.5 s (backlight returns after 2 presented frames or ≤ 1500 ms fallback).
     - **Standby power**: significant reduction vs L1 screen-off baseline (target: tens of mW class vs stock Android; exact delta recorded in `POWER-BASELINE.md`).
     - Zero `SDAM2` corruption (`restart@48`, `wr_thermal-flag@58`, `alarm-log@76` preserved).

---

## S4 — Event-Driven `muyu-power-bridge` LaunchDaemon

Directly ported from `UniXNU/scripts/power-bridge/` (`UniXNU@733ec93c4b6e41e9b08eef71c7062a9f4758418f`) into [userland/power-bridge/](../../userland/power-bridge/):
- `muyu-power-bridge.m`: Zero-polling Objective-C daemon (`notify_register_dispatch`, `IOPSNotificationCreateRunLoopSource`, `SCPreferences`, `DISPATCH_SOURCE_TYPE_VNODE`). Target sysctl adapted to **`kern.muyu_power_mode`** (`0=auto`, `1=low`, `2=high`).
- **MuyuCore / `muyu-config` coordination**: Falls back to `Misc.Boot.Profile` (from watched `--muyu-config-plist` or boot-time `/chosen/muyucore-applied` `profile=<name>`): `Battery` (`续航`) → `1`, `Balanced` (`平衡`) → `0`, `Performance` (`性能`) → `2`. Explicit CLI overrides, live `powerd` notifications, and `PowerManagement` plist values take higher precedence.
- `org.muyu.power-bridge.plist`: LaunchDaemon (`Label=org.muyu.power-bridge`, `ProcessType=Background`, `LowPriorityIO=true`, `RunAtLoad=true`, `KeepAlive=true`). Not yet wired into `image/` or trustcache.
- `build.py` + `test_power_bridge_host.m` + `run-host-tests.sh`: Host build (`-Wl,-no_inits`, codesign verified), zero-poll static grep check, `plutil -lint`, ASan/UBSan unit tests, and CLI `--dry-run --once` smoke checks.

**Next wiring step (follow-up wave)**: Expose RW `kern.muyu_power_mode` sysctl in `MuyuThermal` (or XNU) and feed its value into:
1. `MuyuThermal` profile selection (`Low` / `Auto` / `High`),
2. `DpuIdleRefresh::onPowerModeChanged()` (S1),
3. `MuyuGpu` / `PianoWifi` power policies.
