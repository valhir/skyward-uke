<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #1: Frame-deadline DVFS (`gov1` + `work_interval_notify`)

- **Verdict**: **GO** (sysctl-gated, default OFF; telemetry always on while `gov=1`)
- **Reference mechanism**: `参考机制：deadline-driven DVFS (EDF / remaining-work-over-remaining-time floor)，未复制代码`

## Feasibility

High. XNU already exposes `sched_perfcontrol_callbacks.work_interval_notify` starting at `SCHED_PERFCONTROL_CALLBACKS_VERSION_2` (our `drivers/soc/thermal/SchedulerCallbacks.inc` already registers `VERSION_5`), passing `struct perfcontrol_work_interval` (`thread_id`, `qos_class`, `urgency`, `flags`, `work_interval_id`, `start`, `finish`, `deadline`, `next_start`, `thread_group_id`, `thread_group_data`, `create_flags`) directly to the registered performance controller with no locks held.

## Evidence

1. **Our XNU patch series (`kernel/patches/xnu-12377.121.6/series`) already carries all 3 erhai `work_interval` patches**:
   - `local/work_interval-match-macOS-CREATE2-privilege-selection.patch` — admits `CA_CLIENT` and grouped `UNRESTRICTED` (`DEFAULT` / `COREAUDIO` / `CA_CLIENT`) intervals.
   - `local/work_interval-release-the-interval-s-thread-group-at-disposa.patch` — releases `wi_group` on deallocation.
   - `local/work_interval-serve-instance-start-update-finish.patch` — serves ops 6/7/8 (`START`/`UPDATE`/`FINISH`) and dispatches to `sched_perfcontrol_work_interval_ctl` (`VERSION_7`).
2. **UniXNU comparison (`~/muyu-ref/UniXNU`)**:
   - `patches/xnu-12377/native-work-interval-{instance,soft-fail,trace}.patch` and `native-priv-work-interval.patch` establish macOS/UIKit work-interval compatibility without a registered performance controller.
   - `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/xnuconfig-work-interval-counters.patch` explicitly notes the open measurement gap: *whether macOS userspace produces actionable work-interval notifications/deadlines was only measured on iPadOS, not macOS*.
3. **Our current `gov1` baseline**: `drivers/soc/thermal/SchedGovernor.h` and `SchedulerCallbacks.inc` only register `csw` and `state_update`, leaving `work_interval_notify` unused. `winV`/`winW` drag tests achieve `118.2–118.6 fps` (`0.69%` long frames) with `gov=0`; `gov1` currently lacks deadline awareness for bursty frames.

## CP1 On-Device Measurement Gap

Before promoting `machdep.muyu_cpu_deadline_dvfs` from default `0` to `1`, measure on device at CP1 (with `machdep.muyu_cpu_governor=1`):
- `WindowServer` / CoreAnimation `work_interval_notify` arrival rate (Hz) and `create_flags` type distribution (bits `[31:28]`).
- Actual `finish - start` vs `deadline - start` distribution, `next_start` population rate, and late-finish ratio (`WiLateTotal / WiNotifyTotal`).
- Overrun frequency (`WiOverrunTotal`) and deadline-floor hit rate (`WiFloorHitsTotal`).
- Optional follow-up: bump `callbacks.version` to `VERSION_7` and register `work_interval_ctl` (read-only counters first) if `coreaudiod` / `os_workgroup_interval_*` instance ops need profiling.

## Expected Gain

- **Tail latency**: Cuts frame-deadline misses during sudden WindowServer / WebKit bursts before 32 ms PELT ramps up.
- **Power**: Releases the floor immediately on `finish` (without `next_start`) or after a `~4 ms` overrun grace window, avoiding prolonged fixed boosts.

## Effort & Risk

- **Effort**: Low (~1 day including CP1 A/B verification).
- **Risk**: Low. Disabled by default (`machdep.muyu_cpu_deadline_dvfs=0` and `machdep.muyu_cpu_governor=0`), `ThreadLoad` stays unchanged (`<= 64 B`), all callbacks use `CallbackScope` for safe unregister drain, and the floor is strictly clamped to the OPP table and `thermalCapKhz`.

## First Version Implemented on This Branch

- `drivers/soc/thermal/SchedGovernor.h`: `computeDeadlineFloorKhz()`, `DomainDeadline`, `Tracker::recordWorkInterval()`, `Tracker::deadlineFloorKhz()`, optional `deadlineEnabled` parameter on `Tracker::domainDemandKhz()`.
- `drivers/soc/thermal/SchedulerCallbacks.inc`: registers `workIntervalNotify` on `VERSION_5`; telemetry recorded while `gov=1`, EPSS actuation gated by `machdep.muyu_cpu_deadline_dvfs`.
- `drivers/soc/thermal/MuyuThermal.cpp`: adds RW sysctl `machdep.muyu_cpu_deadline_dvfs` (default `0`) and IORegistry telemetry (`CpuDeadlineDvfs`, `WiNotifyTotal`, `WiLateTotal`, `WiFloorHitsTotal`, `WiOverrunTotal`).
- `drivers/soc/thermal/tests/sched_governor_host.cpp`: host unit tests covering the formula, clamping, thermal dominance, default-OFF gating, release on finish, and stale overrun expiry.
