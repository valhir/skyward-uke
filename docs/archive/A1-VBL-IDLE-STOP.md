# A1: VBL Idle Stop & Hardware VSync Evaluation

Branch: `wt/a1-vbl-idle` (base `f276899`).
Scope: `drivers/soc/display/NativeGopDisplay/{GopRefresh.h,NativeGopDisplay.cpp,tests/gop_host.cpp}`.
Default `boards/muyu/Sample.plist` and `boards/muyu/boot-args-golden.toml` are **unchanged** (P2 promotes after live A/B on `winZ2`).

## 1. Effective Defaults in `winZ` / `winZ2`

Contrary to the initial assumption in the architecture review that `native-gop-display-vbl` defaulted to `1` (continuous 120 Hz software timer), the effective defaults in both `winZ` and `winZ2` are:

| Setting | Source | Effective Value |
|---|---|---|
| `NATIVE_GOP_IOMFB_ABI` | `tools/build-support/drivers.py:291`, `tools/checks/check-kext-compile.py:103` | `2` (macOS 27.3; `kVsyncClients` at `+0x2078`) |
| `fDamageMode` | `NativeGopDisplay.cpp:1182` (unset in `Sample.plist` & golden TOML) | `1` |
| `native-gop-display-vbl` | `NativeGopDisplay.cpp:1194` (`fDamageMode ? 2 : 1`) | **`2`** |
| `fVblDarkStop` | `NativeGopDisplay.cpp:1196` (`vbl != 0 && !fExternal`) | **`true`** |
| `fVblIdleStop` | `NativeGopDisplay.cpp:1197` (`vbl >= 2 && !fExternal`) | **`true`** |
| `fFlipMode` | `NativeGopDisplay.cpp:1248-1250` (`piano-dpu=2`, `piano-dpu-flip=4`) | **`true`** |
| `idleStop` arg to `chooseVblSource` | `NativeGopDisplay.cpp:1938` (`fFlipMode \|\| fVblIdleStop`) | **`true`** |
| `fRefreshContract` / `fRefreshHz` | `Sample.plist:144` (`native-gop-display-120=1`) | **`true` / `120` Hz** |

**So `vbl=2` and `fVblIdleStop` are already ON by default in `winZ`/`winZ2`.**

### Why a 120 Hz tick can still prevent `l3-off` (8.33 ms < 9.14 ms) at idle

Even with `vbl=2` and `fFlipMode=true`, three mechanisms can keep a 120 Hz wake running on a static desktop:

1. **`kVsyncClients` self-sustaining feedback loop (primary suspect on ABI 2):**
   - `vsyncClientsWanted()` (`NativeGopDisplay.cpp:1973-1980`) checks whether the IOMFB family's linked-list head at `kVsyncClients` (`+0x2078`) is non-null.
   - If WindowServer/CoreAnimation leaves a listener linked at idle, `vsyncClients` stays `true` even with zero swaps queued/waiting.
   - `hasActivity` (`NativeGopDisplay.cpp:1926-1930`) includes `vsyncClients`, so every tick calls `dpuVsyncActivity()` (`NativeGopDisplay.cpp:1934`), which resets `gFlipper.vblank.idleLeft = kPianoDpuVsyncDefaultIdleFrames` (`60` frames = **~500 ms at 120 Hz** in `DpuFlip.cpp:1016`).
   - Simultaneously, `chooseVblSource()` keeps returning `VblSource::HardwareVsync` (if `fHwVsyncLive`) or `VblSource::SoftwareTimer` (if `!fHwVsyncLive`). Each tick re-enters `swap_begin_gated()`, sees `vsyncClients == true`, and re-arms `idleLeft = 60` indefinitely.
2. **500 ms post-activity tail on HW vsync:**
   - Even when `vsyncClients == false`, every single `hasActivity` event arms `idleLeft = 60` (`PianoDpuFlipClient.h:37`), keeping SPI 83 firing at 120 Hz for 500 ms after the last frame.
3. **Software timer fallback if INTF1 IRQ is not live:**
   - If SPI 83 fails to attach or trips `missGuard(3)` (`DpuFlip.cpp:519-526`), `fHwVsyncLive` becomes `false` and `chooseVblSource()` falls back to the 120 Hz `IOTimerEventSource` (`fVBL`).

Before this change there was no sysctl exposing the active `VblSource`, `vsyncClients`, or lifetime fire/stop counters, making it impossible to distinguish those three cases from `powertop` alone.

## 2. Can `vbl=2` Lock Animations or Video to 60 Hz?

No, under normal operation:

- **Wake-on-swap:** IOMFB invokes `swap_begin_gated()` directly on swap submission (`swap_queue_finalize_gated`), `jobDoneAction()` calls `swap_begin_gated()` when a deferred flip/copy finishes (`NativeGopDisplay.cpp:3162`), and `setPowerState()` wakes it on display-on (`NativeGopDisplay.cpp:2477`). Idle stop does not add a polling wake delay.
- **120 Hz drag / continuous animations:** While swaps arrive, `hasSwapWork` (`fFrames != frames || queued || waiting || refreshLeft != 0 || unfinished || timedHeld`) stays `true`, keeping `chooseVblSource()` active in `HardwareVsync` (or `SoftwareTimer` on a drift-free 8.333 ms grid via `goprefresh::nextDeadline()`).
- **Timed swaps / 60 fps video (`swapNotDue` + `evaluatePresent`):**
  - When a video frame targets a future timestamp, `swapNotDue()` sets `timedHeld = true`, preventing idle stop while it waits (`NativeGopDisplay.cpp:1739-1742`).
  - When `!fHwVsyncLive`, `swapNotDue()` returns `false` (`NativeGopDisplay.cpp:2024`), avoiding timestamp deferral stalls on fallback.
  - `evaluatePresent()` explicitly escapes 2-frame latch-up (`PresentVerdict::EscapeLatchup`, `GopRefresh.h:235-236`), preventing a 120 Hz stream from pinning to 60 Hz after jitter.
  - On software fallback with `timedHeld`, `fVBL` wakes at `period/2` clamped to `[500 us, 16000 us]` (~4.17 ms at 120 Hz).
- **Caveat for `native-gop-display-vbl-zero-client=1`:**
  - If a `CADisplayLink` client registers on `kVsyncClients` and waits for vsync ticks *without* submitting swaps for more than `kVblZeroClientGraceFrames = 8` ticks (~66.7 ms at 120 Hz), it will stop receiving vsync callbacks until the next swap, cursor update, or power event.
  - Because `8` ticks exceeds inter-frame gaps for 120/60/30/24 fps streams (1/2/4/5 ticks), active playback and 120 Hz drag never trigger idle stop under `zero-client=1`. Still, it remains default **`0`** until live A/B verifies both power savings and `CADisplayLink`/animation smoothness.

## 3. Hardware VSync IRQ & Zero-Client Stop Design

- **Hardware vsync IRQ is already wired** via `PianoDpu`'s `kPianoDpuVsyncFunction` (`INTF1` SPI 83 → `vsyncIrqCallback` → `IOInterruptEventSource fVsyncEvent` → `vsyncAction` → `swap_begin_gated()`).
- **`chooseVblSource()` (`GopRefresh.h`)** already prefers `VblSource::HardwareVsync` whenever `fHwVsyncLive && fVsyncEvent != nullptr && !fExternal && !panelOff`, suppressing `fVBL` completely, and automatically falls back to `VblSource::SoftwareTimer` if `fHwVsyncLive` drops to `false`.
- **Stopping when `vsyncClients == 0`:** Already implemented in `chooseVblSource()` whenever `idleStop` is `true` and no swap work or `timedHeld` is active.
- **Handling persistent `kVsyncClients` (new, gated default `0`):**
  - `goprefresh::VblZeroClientGate` tracks `graceLeft` (`kVblZeroClientGraceFrames = 8`).
  - When `native-gop-display-vbl-zero-client=0` (default): `rawVsyncClients` is passed straight through (100% existing behavior).
  - When `native-gop-display-vbl-zero-client=1`: any `hasSwapWork` resets `graceLeft = 8`. Once `8` consecutive idle ticks elapse with no swap work, `evaluate()` returns `false`, `dpuVsyncActivity()` is not re-armed, `chooseVblSource()` returns `VblSource::Stopped` (`idleStopped = true`), and `dpuVsyncDisable()` is called on the idle transition (guarded by `!hasSwapWork`; `DpuFlip.cpp:1029` also guards `!flipBusy`) to immediately end the 500 ms `PianoDpu` tail.

## 4. Controls & Live Telemetry Added (Default-Safe)

All sysctls are registered under `machdep.*` for the primary internal panel only (`!fExternal`), passing `this` via `oid_arg1` and unregistered cleanly in `stop()`.

| Interface | Type | Default | Purpose |
|---|---|---|---|
| `native-gop-display-vbl-zero-client` | boot-arg | `0` | Seeds `fVblZeroClientMode` (`0` = exact legacy behavior, `1` = idle-grace stop for persistent `kVsyncClients`). |
| `machdep.native_gop_display_vbl_idle_stop` | RW int (`0\|1`) | `1` (effective in `winZ`/`winZ2`) | Runtime override mirroring `native-gop-display-vbl=2` for instant A/B (`0` forces always-on even in flip mode, `1` forces idle-stop). Applies on next `swap_begin_gated()`. |
| `machdep.native_gop_display_vbl_zero_client` | RW int (`0\|1`) | `0` | Runtime toggle for `VblZeroClientGate`. |
| `machdep.native_gop_display_vbl_stats` | RD string | — | Atomic snapshot: `vbl_source=<stopped\|hw\|sw> vbl_mode=<N> vbl_idle_stop=<0\|1> zero_client=<0\|1> hw_live=<0\|1> vsync_clients=<0\|1> vbl_fires=<N> vbl_hw_fires=<N> vbl_sw_fires=<N> vbl_idle_stops=<N> vbl_dark_stops=<N> grace_left=<N>`. Lifetime counters are **not** reset by the 10 s log period. |

## 5. Live A/B Plan for `winZ2` / `powertop`

1. Capture baseline at static lit desktop (10 s delta of `machdep.native_gop_display_vbl_stats` + `powertop` wakes/s + `l3-off%` + `load_mW`):
   - Check `vbl_source`, `hw_live`, `vsync_clients`, `vbl_hw_fires`, `vbl_sw_fires`.
   - If `vsync_clients=1` and `vbl_hw_fires` advances ~1200 over 10 s (120 Hz), the `kVsyncClients` loop is confirmed live.
2. Toggle `sudo sysctl machdep.native_gop_display_vbl_zero_client=1`, wait 2 s, capture 10 s delta:
   - Verify `vbl_source=stopped`, `vbl_hw_fires` delta ≈ 0, `vbl_sw_fires` delta = 0, and measure `wakes/s`, `l3-off%`, and `load_mW`.
3. Run W5 120 Hz drag + 60 fps video playback + `CADisplayLink` animation check under `zero_client=1`.
4. Compare `sudo sysctl machdep.native_gop_display_vbl_idle_stop=0` vs `1` if needed for full A/B matrix.
5. Only after live sign-off, promote `native-gop-display-vbl-zero-client=1` (or targeted `PianoDpu` idle-frames tuning) in P2.
