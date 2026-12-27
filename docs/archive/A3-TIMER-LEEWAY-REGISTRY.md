<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# A3: Timer Leeway & Unified Timer Registry

Audit of all unavoidable periodic timers, `IOTimerEventSource` timers, and `thread_call_enter_delayed` call sites across `drivers/`, cross-referenced against [NO-POLL-AUDIT.md](NO-POLL-AUDIT.md).

> [!IMPORTANT]
> Ownership boundaries honored: **`drivers/soc/display/NativeGopDisplay/`** (owned by **A1**) and **`drivers/soc/usb/`** (owned by **D1**) were **not edited** in this branch. Exact implementation recommendations for both subsystems are documented in Sections 2 and 3 below.

---

## 1. Policy & Freestanding Registry (`MuyuTimerRegistry.h`)

[`drivers/common/power/MuyuTimerRegistry.h`](../../drivers/common/power/MuyuTimerRegistry.h) provides a pure, freestanding C11/C++ header (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only):

- **Zero heap allocation & fixed table:** `MUYU_TIMER_REGISTRY_MAX_ENTRIES = 64`, static BSS friendly (`MUYU_TIMER_REGISTRY_INIT`).
- **Concurrency safety:** Lock-free `__atomic_fetch_add` on `fire_count` (safe from timer/IRQ callbacks); lightweight CAS spinlock for `register` / `unregister` / `find` / `update_period` / `get` / `format_all`.
- **Mandatory `>= 10%` leeway clamping:** `muyu_timer_min_leeway_us(period_us)` computes overflow-safe ceiling division $\lceil \text{period\_us} / 10 \rceil$ so even non-multiples of 10 (e.g., `15 us -> 2 us`, 13.3%) strictly satisfy `leeway_us * 10 >= period_us`. Event-driven timers (`period_us == 0`) keep their requested leeway.
- **Per-entry fields:** `name`, `owner_kext`, `period_us`, `leeway_us`, `fire_count`, `event_driven`, `active`, `occupied`.
- **Host unit tests:** [`tests/kernel/test_muyu_timer_registry.c`](../../tests/kernel/test_muyu_timer_registry.c) compiled with `-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -fsanitize=address,undefined`.

---

## 2. Complete Periodic Timer Inventory (`drivers/`)

All `IOTimerEventSource`, `thread_call_enter_delayed`, and persistent periodic sleep/deadline sites across `drivers/`:

| Owner / File:Line | Mechanism | Current Period | Recommended Leeway (`>= 10%`) | Event-Driven Feasibility | Action / Owner |
| --- | --- | --- | --- | --- | --- |
| `PianoUsbHost` (`drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp:134,774,2567,2900,3188`) | `IOSleep(gArgs.period)` / `portWait(deadline)` (`piano-usbhost-period=500` in README, default `1000 ms`, min `100 ms`) | `500 ms` (README) / `1000 ms` (default) / `250 ms` (validation) | `50 ms` / `100 ms` / `25 ms` (10–20%) | **High** — see Section 3 (`watch=300` & `period=500`) | **D1** (do not edit) |
| `PianoUsbHost` (`drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp:1316`, `HostTrace.h:44`) | `thread_call_enter_delayed(gTraceTick, deadline)` | `500 ms` (`trace::kTickMs`, capped at `25.5 s`) | `50 ms` (10%, `thread_call_enter_delayed_with_leeway`) | **Low** (deadlock-safe heartbeat during hand-off reset trace); auto-stops after `25.5 s` or device enum | **D1** (do not edit) |
| `PianoUsbHost` (`drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp:2909`) | `portWait` UCSI deadline | `250 ms` (when `ucsiOn`) | `25 ms` (10%) | **High** — gate behind CCI/interrupt or SPMI notification when available | **D1** (do not edit) |
| `NativeGopDisplay` (`drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:1532,1961,1970`) | `IOTimerEventSource::setTimeoutUS` (`fVBL`) | `8,333 us` (120 Hz) / `16,667 us` (60 Hz) / `500–16,000 us` (`timedHeld`) | `834 us` (120 Hz) / `1,667 us` (60 Hz) / `>= ceil(waitUs/10)` **or** `kIOTimeOptionsWithLeeway` only when idle-coalesced | **High** — replace soft VBL timer with DPU hardware vsync IRQ (`fVsyncEvent`) and stop when idle/dark | **A1** (do not edit) |
| `NativeGopDisplay` (`drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:1555,1576,1673`) | `IOTimerEventSource::setTimeoutMS` (`fPlugTimer`) | Variable (`(next.atS - step.atS) * 1000 ms`, D6 test schedule) | `>= 10%` via `setTimeoutMS` + `kIOTimeOptionsWithLeeway` (or `wakeAtTime` with leeway) | **N/A** (finite synthetic hotplug schedule, stops when done) | **A1** (do not edit) |
| `PianoDpu` (`drivers/soc/display/PianoDpu/DpuFlip.cpp:1124,1253,1286`) | `gWatch.wait(seen, watching ? cfg.watchS * 1000 : 3600 * 1000)` | `10 s` (when surface shown), `3600 s` (idle) | `1 s` (10%) / `360 s` (10%) | **Medium** — fault/underrun bits already have DPU IRQ status; idle path already parks for 1 h | Follow-up |
| `PianoWifi` (`drivers/soc/wifi/PianoWifi/PianoWifi80211.h:161,406-409`) | `thread_call_enter_delayed` (`fAttachCall`, `fAssociationCall`, `fScanDoneCall`, `fReportCall`) | Attach `200 ms` (max 180 s), Assoc `250 ms`, ScanDone `2000 ms`, Report `60 s` (first `5 s`) | Attach `20 ms`, Assoc `25 ms`, ScanDone `200 ms`, Report `6 s` (`thread_call_enter_delayed_with_leeway`) | **Medium** — `fAttachCall` stops once ifnet attaches; `fReportCall` is unavoidable telemetry (give 10–25% leeway); `fAssociationCall` can become event-driven on link state changes | Follow-up (Q1/Wifi) |
| `PianoWifi` (`drivers/soc/wifi/PianoWifi/PianoWifi.cpp:395,7333,7335,8322`) | `IOLockSleepDeadline` (`waitForTx`) | Adaptive `500 us` active → `2..16 ms` idle (`kTxIdlePollDefaultMs = 16`, tunable up to `100 ms`) | `50 us` active / `1.6 ms` idle (10% min; `25%` idle recommended) | **High** — erhai `d98f342d` parks radio thread on `IOLock` when idle/no-TX | Follow-up (Q1/Wifi) |
| `NativeUfs` (`drivers/soc/ufs/NativeUfs.cpp:582`, `UfsCpuQos.h:21`) | `thread_call_enter_delayed` (`gCpuQosCall`) | One-shot `10 ms` linger (`kUfsCpuQosLingerUs`) | `1 ms` (10%) | **Already event-driven** (only armed when I/O drains to 0) | Register as `ev=1` |
| `NativeUfs` (`drivers/soc/ufs/NativeUfs.cpp:666`) | `thread_call_enter_delayed` (`gTimeoutCall`) | One-shot command timeout deadline | `10%` of command timeout window | **Already event-driven** (disarmed on completion IRQ) | Register as `ev=1` |
| `NativeAdrenoPublish` (`drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPublish.cpp:539-540`, `NativeAdrenoMailbox.h:15`) | `IOLockSleepDeadline` | Adaptive `1..64 ms` (`kDefaultBackoffMs = 64 ms`; `0` when detached) | `>= 6.4 ms` at idle cap (10%; `10 ms` recommended) | **High** — erhai `565b4f7b` adds userland doorbell wake to push idle sleep to `1000 ms` / event-driven | Follow-up |
| `PianoVideoVTHost` (`drivers/soc/video/PianoVideo/vt/PianoVideoVTHost.cpp:745,1331`) | `IOLockSleepDeadline` | `100 ms` idle (both dec & enc); `1 ms` active enc drain | `10 ms` idle (10%); `100 us` active | **Mostly event-driven** — wakes immediately on `workEvent` | Register idle timer |
| `MuyuThermal` (`drivers/soc/thermal/MuyuThermal.cpp:1199,1403,1438,1448`) | `IOLockSleepDeadline` | `50 ms` interactive / `250 ms` steady / `1000 ms` dark | `5 ms` / `25 ms` / `100 ms` (10%) | **Low** — thermal & power telemetry loop is unavoidable; dark mode can stretch to `2–5 s` with 20% leeway | Register (coord. w/ V1) |
| `MuyuPower` (`drivers/soc/power/MuyuPower.cpp:400`) | `IOSleep(1000u)` | `1000 ms` (1 Hz) | `100 ms` (10%; `250 ms` recommended) | **Medium** — status updates only publish when `generation`/`stage`/`host` changes; can wait on ADSP GLINK notification | Register / convert |
| `PianoInput` (`drivers/board/muyu/input/PianoInput.cpp:481,490,493`, `Buttons.h:43-44`) | `IOLockSleepDeadline` | `10 ms` busy / `100 ms` idle (`kIdlePollMs`) / up to `200 ms` dark | `1 ms` busy / `10 ms` idle / `20 ms` dark (10%) | **High** — PMIC PON / GPIO key press has hardware interrupts; fallback polling only if IRQ absent | Follow-up |
| `MuyuTouch` (`drivers/board/muyu/touch/MuyuTouch.cpp:63-65,555,1449,1464`) | `irqPin.wait` / `IOSleep` fallback | `500 ms` IRQ timeout; `2 ms` active / `6 ms` idle fallback; `250 ms` power-wait | `50 ms` (IRQ timeout) / `200 us` / `600 us` / `25 ms` | **Mostly event-driven** when IRQ live; raise fallback idle poll & keep `checkedAfterTimeout` | Register |
| `Sm8750Bluetooth` (`drivers/soc/bluetooth/Sm8750Bluetooth.cpp:1261,1537,1703`) | `IOSleep` (exempted) | `1 ms` IBS/UART fallback, `100 ms` FW wait (max 1 s) | `100 us` / `10 ms` (10%) | **Mostly event-driven** (`fUartIrq.sleepIfIdle`); fallback only when IRQ unattached | Register as fallback |
| `MuyuAdspGlink` (`drivers/soc/adsp/MuyuAdspGlink.cpp`) | `sleepStoppableMs` (`assert_wait_deadline` on `&gPending`) | Stop-interruptible retry only | `>= 10%` of retry step | **Already event-driven** (0 idle polling wakeups after PW2-Q2) | No periodic timer |

---

## 3. Evaluation of `piano-usbhost-period=500` & `watch=300` (D1 Recommendations)

In [`drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp`](../../drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp):
- `piano-usbhost-watch=300` (`gArgs.watch`, line `132`) bounds the duration (in seconds, max `3600`) of the port-watch loop in bring-up/diagnostic levels (`2`, `5`, `6`).
- `piano-usbhost-period=500` (documented in [`drivers/soc/usb/host/README.md:48`](../drivers/soc/usb/host/README.md#L48); runtime default `1000 ms`, clamped `[100, 60000]`) sets the wake interval for `livePoll(gLive)` (lines `2567`, `2898–2900`) and the standalone `IOSleep(gArgs.period)` watch loops (lines `774`, `3188`).
- `trace::kTickMs = 500` (`HostTrace.h:44`, line `1316`) arms `gTraceTick` via `thread_call_enter_delayed` every `500 ms` during the hand-off reset trace (auto-cancelling on `kDevice` or after `25.5 s`).

**Exact recommendations for D1 (`drivers/soc/usb/`):**
1. **Replace periodic `livePoll` with interrupt-driven events:** xHCI root-port connect/disconnect/reset changes assert **Port Change Detect (`USBSTS.PCD`)** via the primary interrupter, and Type-C attach/orientation changes originate from **PMIC/SPMI CC interrupts** or UCSI notifications. Wake the `portWait` condition variable on IRQ instead of waking every `500 ms` for `300 s` (eliminates up to `600` idle wakeups per session).
2. **Keep `period` only as a diagnostic fallback with `>= 10%` leeway:** When diagnostic polling is explicitly requested (e.g., `piano-usbhost-period=500`), compute `leeway_us = muyu_timer_clamp_leeway_us(period_ms * 1000ULL, 0)` (`50 ms` for `500 ms`, `100 ms` for `1000 ms`), pass it to `portWait` / `thread_call_enter_delayed_with_leeway`, and default `watch` polling off once IRQ mode is confirmed live.
3. **Register `usb.port_watch`, `usb.trace_tick`, and `usb.ucsi_poll` in `MuyuTimerRegistry`** (marking `usb.trace_tick` with `active=false` outside hand-off transitions).

## 4. Exact Recommendations for A1 (`NativeGopDisplay/`)

In [`drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp`](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp):
1. **`fVBL` (`lines 1532, 1961, 1970`):** Prefer hardware DPU vsync IRQ (`fVsyncEvent`) and stop `fVBL` completely when idle/dark (already gated by `vbl.idleStopped` / `vbl.darkStopped`). While the software fallback timer is active, compute leeway with `muyu_timer_clamp_leeway_us(period_us, 0)` and switch `fVBL->setTimeoutUS(...)` / `wakeAtTime(...)` to the leeway-aware variant (`kIOTimeOptionsWithLeeway`) for non-deadline-critical `timedHeld` or idle cadence ticks.
2. **`fPlugTimer` (`lines 1555, 1576, 1673`):** Synthetic D6 hotplug schedule — pass `>= 10%` leeway (e.g., `1 s` on a `10 s` step) via `kIOTimeOptionsWithLeeway` and register with `event_driven=false`, `active=false` once `next.valid` becomes `false`.
3. **Register `gop.vbl_soft` and `gop.d6_plug` in `MuyuTimerRegistry`**, incrementing `fire_count` via lock-free `muyu_timer_record_fire()`.

---

## 5. `muyu-powertop` Integration Format

Export the registry as a read-only string sysctl (e.g. `sysctl -n machdep.muyu_timers`) formatted by `muyu_timer_format_all()`. Each line represents one occupied slot with comma-separated `key=value` fields:

```text
name=usb.watch,period_us=500000,leeway_us=50000,fires=120,pct=10,owner=PianoUsbHost,ev=0,act=1
name=wifi.tx_idle,period_us=16000,leeway_us=1600,fires=48210,pct=10,owner=PianoWifi,ev=0,act=1
name=thermal.loop,period_us=250000,leeway_us=25000,fires=240,pct=10,owner=MuyuThermal,ev=0,act=1
name=ufs.qos_linger,period_us=0,leeway_us=0,fires=832,pct=0,owner=NativeUfs,ev=1,act=1
```

**Field contract:**
- `name`: Unique timer identifier (no whitespace, `,`, `=`, or `;`).
- `period_us`: Nominal periodic interval in microseconds (`0` for purely event-driven / one-shot timers).
- `leeway_us`: Enforced leeway in microseconds (guaranteed `>= ceil(period_us / 10)` whenever `period_us > 0`).
- `fires`: Monotonic atomic fire counter since registration.
- `pct`: Integer leeway percentage of period (`floor(leeway_us * 100 / period_us)`, `0` when `period_us == 0`).
- `owner`: Owning kext/driver identifier.
- `ev`: `1` if event-driven / interrupt-backed, `0` if periodic polling.
- `act`: `1` if currently active/armed, `0` if parked/quiesced.

A `muyu-powertop` parser (`tools/powertop/parsers.py`) can split lines on `\n`, split fields on `,`, flag any active periodic entry (`ev=0,act=1,period_us>0`) with `pct < 10`, and compute per-interval wakeup rate from `(fires_t2 - fires_t1) / dt_s`.

---

## 6. Verification

```sh
# 1. Host unit test (strict C11 + ASan/UBSan)
cc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion \
   -fsanitize=address,undefined -I. \
   tests/kernel/test_muyu_timer_registry.c -o /tmp/test_muyu_timer_registry \
   && /tmp/test_muyu_timer_registry

# 2. C++17 header compatibility check (included by kernel C++ drivers)
printf '#include "drivers/common/power/MuyuTimerRegistry.h"\n' | \
  c++ -std=c++17 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -I. -fsyntax-only -x c++ -

# 3. Repo static/policy checks
python3 -B tools/pr-check --quick
```
