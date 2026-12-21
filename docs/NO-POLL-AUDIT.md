<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Muyu No-Poll Audit (`PW2-Q2`)

Static scan produced by [`tools/check-no-poll.py`](../tools/check-no-poll.py) across `482` driver source files (excluding `tests/`, `stubs/`, `*_host.*`, `*_test.*`).
Wired into [`tools/pr-check`](../tools/pr-check) as the non-blocking `no-poll` stage (`--info` mode for pre-existing debt).
To gate new unexempted polls against a base revision:

```sh
python3 -B tools/check-no-poll.py --diff HEAD~1
```

## 1. Summary Delta

| Metric | Before `PW2-Q2` | After `PW2-Q2` |
| --- | ---: | ---: |
| Scanned files | 482 | 482 |
| Unexempted findings | 108 | 95 |
| `iosleep-in-loop` (unexempted) | 105 | 95 |
| `short-timer` (`< 100 ms`, unexempted) | 3 | 0 |
| Explicitly exempted (`// no-poll-exempt: <reason>`) | 0 | 10 |

## 2. Subsystem Ranking (Pre-PW2-Q2 Baseline)

| Rank | Subsystem | Baseline Sites | Key Sites / Impact | `PW2-Q2` Status |
| ---: | --- | ---: | --- | --- |
| 1 | `drivers/soc/wifi` (`PianoWifi`) | 34 | `PianoWifi.cpp:523,585,608,2477..9234`, `PianoWifi80211.h:349,971,1891,1910,1919` (2–20 ms loops; up to 500 wakes/s during active/parked transitions) | Deferred to **Q1** (`wt/pw2-q1-wifi-ps`); reference erhai `d98f342d` (`IOLock` parked radio) |
| 2 | `drivers/soc/gpu` (`MuyuGpu` / `Adreno740` / `GpuPowerProbe`) | 12 | `NativeAdrenoPublish.cpp:114,510` (default **1 ms = 1000 wakes/s** mailbox poller), `NativeAdrenoMemory.cpp:63`, `MuyuGpu.cpp:188`, `GpuPowerProbe.cpp:2499,2694,2759,3029` | **Converted** mailbox default `1 -> 16 ms` adaptive backoff (**1000 → 62.5 wakes/s idle, 0 when detached**); legacy 1 ms A/B path & one-time init/fallback exempted. `GpuPowerProbe` deferred |
| 3 | `drivers/soc/video` (`PianoVideo` / `PianoVideoVTHost`) | 5 | `PianoVideoVTHost.cpp:745` (idle decoder **10 ms = 100 wakes/s**), `1331` (idle encoder **10 ms = 100 wakes/s**), `667` (20 ms frame-0 `Dbuf`), `PianoVideo.cpp:2378`, `PianoFirmware.cpp:121` | **Converted** idle decoder & encoder waits `10 → 100 ms` (**100 → 10 wakes/s**, instant wakeup via `workEvent`); active 1 ms & frame-0 20 ms exempted |
| 4 | `drivers/soc/adsp` (`MuyuAdspGlink`) | 4 | `MuyuAdspGlink.cpp:856` (1–30 s retry in `100 ms` ticks), `1109` (250–1000 ms retry in `50 ms` ticks), `1087` (IRQ drain), `1261` (survey wait) | **Converted** `856` & `1109` to stop-interruptible `sleepStoppableMs()` (`assert_wait_deadline` on `&gPending`, **0 polling wakeups**, no unmapped MMIO touch); `1087` & `1261` exempted |
| 5 | `drivers/soc/bluetooth` (`Sm8750Bluetooth`) | 5 | `Sm8750Bluetooth.cpp:1537` (firmware wait `20×50 ms`), `1261` (50 ms IBS `WAKE_IND`), `1703` (`IOSleep(1)` UART fallback), `198`, `1618` | **Converted** `1537` `20×50 → 10×100 ms` (2× fewer wakeups); `1261`, `1537`, `1703` exempted (`1703` is already IRQ-first via `fUartIrq.sleepIfIdle`) |
| 6 | `drivers/board/muyu` (touch & audio/SoundWire) | 15 | `MuyuTouch.cpp:1425..1486` (IRQ-first with poll fallback), `SoundWire.cpp:41,90,104,139` (`IOSleep(1)` command/FIFO/device-enum polls), `MuyuAudioBackend.cpp:231,356` | Deferred follow-up (requires audio/touch hardware timing verification) |
| 7 | `drivers/soc/usb` (`PianoUsbHost` / `PianoDwc3`) | 11 | `PianoUsbHost.cpp:984` (`nubPoll` `IOSleep(1)` fallback), `207,1636,2074,2506,2951` (10 ms waits), `774,3188` (`gArgs.period`), `common/PianoIrq.h:472` | Deferred follow-up (IRQ-first `nubPoll` already parks 60 s when idle; xHCI bring-up/handoff paths) |
| 8 | `drivers/soc/display` (`NativeGopDisplay` / `PianoDpu`) | 8 | `NativeGopDisplay.cpp:4848` (50 ms loop), `common/PianoIrq.h:447` (10 ms), `DpuSlices.cpp:344..610` (100 ms–5 s) | Deferred follow-up; see erhai `ea4760be` for interrupt-driven fence wait |
| 9 | `drivers/soc/ufs` (`NativeUfs` / `RootPower.h`) | 8 | `NativeUfs.cpp:1059` (10 ms), `RootPower.h:137` (1 ms), `181,351` (backoff), `2330..2779` (100 ms–5 s) | Deferred follow-up |
| 10 | `drivers/soc/thermal` (`MuyuThermal`) | 2 (+1 manual) | `MuyuThermal.cpp:244` (5 ms debug readback, non-quiet only), `SchedulerCallbacks.inc:274` (1 ms loop), **manual note**: `MuyuThermal.cpp:1192,1421` (`nextLoad = nowMs + 50` and `interactive ? 50 : 250` via `nanoseconds_to_absolutetime` + `IOLockSleepDeadline`) | Deferred to avoid colliding with **V1** (`wt/v1-sched-dvfs` `SchedGovernor`) |
| 11 | `drivers/soc/power` (`MuyuPower`) | 2 | `MuyuPower.cpp:389,400` (`IOSleep(1000)` / 1 Hz) | Low priority (1 wake/s) |
| 12 | `drivers/common` | 2 | `PianoSharedI2cLock.h:28` (`IOSleep(1)`), `NativeRamBlock.cpp:1103` (`IOSleep(100)`) | Low priority / shared lock & boot wait |

## 3. Converted Sites (`PW2-Q2`)

1. **GPU Mailbox adaptive backoff enabled by default** (`NativeAdrenoMailbox.h`, `NativeAdrenoPublish.cpp`, `MuyuGpu.cpp`, `muyu_mailbox_backoff_host.cpp`)
   - Changed `gMailboxBackoffMaxMs` default from `kMinBackoffMs` (`1 ms`) to `kDefaultBackoffMs` (`16 ms`).
   - Idle wakeup rate drops from **1000 wakes/s → 62.5 wakes/s** (and **0 wakes/s** when WindowServer is detached, blocking on `IOLockSleep(g.lock, &gMailboxWait)`).
   - Worst-case added latency is bounded at 16 ms; resets immediately to 1 ms on any request, owner change, or early wakeup.
   - `machdep.muyu_gpu_mailbox_backoff_max_ms=1` still selects the legacy 1 ms mode for A/B testing.
   - *Erhai reference*: `565b4f7b` (`kTrustedMs = 1000`, `mailboxShouldSleep`). Reaching `1000 ms` on `muyu` requires adding a userland doorbell selector in the render-server mailbox client (out of scope for this kernel-only pass).

2. **ADSP stop-interruptible retry sleeps** (`MuyuAdspGlink.cpp`)
   - Added `sleepStoppableMs(uint32_t ms)` waiting directly on `&gPending` via `assert_wait_deadline` + `thread_block` (safe even when `gIpcc` is unmapped; does not consume pending bits; wakes immediately on `muyu_adsp_request_stop()`).
   - Replaced `openFirmware()` `100 ms` loop (line 856) and `startTransport()` `50 ms` loop (line 1109).

3. **Video VT idle worker timeouts** (`PianoVideoVTHost.cpp`)
   - Raised idle decoder (`!activeVpu`, line 745) and idle encoder (`!hasPending && !finish`, line 1331) `IOLockSleepDeadline` timeouts from `10 ms` to `100 ms` (**100 → 10 wakes/s** per idle session).
   - All request paths (`dfrm`, `dfin`, `dinv`, `efrm`, `ecfr`, `einv`, `guest.reply`) already set `workEvent = true` and call `IOLockWakeup(&s->workEvent)`, so active latency is unchanged.

4. **Bluetooth firmware-wait step coarsening** (`Sm8750Bluetooth.cpp`)
   - Changed line 1537 from `20 × IOSleep(50)` to `10 × IOSleep(100)` (same 1 s retry window, 2× fewer wakeups).

## 4. Explicitly Exempted Sites (10)

| File:Line | Reason |
| --- | --- |
| `drivers/soc/adsp/MuyuAdspGlink.cpp:1103` | one-time IRQ drain on transport stop (cf. erhai `4982daad`) |
| `drivers/soc/adsp/MuyuAdspGlink.cpp:1277` | one-time startup wait for in-flight survey |
| `drivers/soc/bluetooth/Sm8750Bluetooth.cpp:1261` | bounded 50 ms IBS `WAKE_IND` handshake wait |
| `drivers/soc/bluetooth/Sm8750Bluetooth.cpp:1537` | bounded 1 s retry wait for firmware partition readiness (100 ms steps) |
| `drivers/soc/bluetooth/Sm8750Bluetooth.cpp:1703` | `GeniUart.h` polled fallback when IRQ unattached, draining TX, or RX-backpressured |
| `drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.cpp:63` | one-time boot init barrier while `ownedMap()` allocates |
| `drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPublish.cpp:510` | explicit 1 ms A/B baseline mode when `machdep.muyu_gpu_mailbox_backoff_max_ms=1` |
| `drivers/soc/gpu/macos/MuyuGpu.cpp:188` | fallback when `IOLockAlloc` failed |
| `drivers/soc/video/PianoVideo/vt/PianoVideoVTHost.cpp:667` | one-time frame-0 `ZcAuto` `Dbuf` reply wait |
| `drivers/soc/video/PianoVideo/vt/PianoVideoVTHost.cpp:1331` | 1 ms active encode/drain completion wait; idle branch raised to 100 ms + `workEvent` |

## 5. Erhai Reference Commits

- `565b4f7b`: GPU mailbox doorbell wake synchronization & `kTrustedMs = 1000` (issue #350).
- `7a63b708`: Event-driven waits replacing 1 ms/50 µs polls in GPU power/suspend/QMP state machine.
- `d98f342d`: Event-driven `IOLock` replacing parked-radio `IOSleep` loops in `Sm8750Wifi` (reference for Q1).
- `4982daad`: Video `synchronize_irq` handler drain and per-session stuck-line guard.
- `ea4760be`: Display waiting on interrupt-driven GPU fence completion.
