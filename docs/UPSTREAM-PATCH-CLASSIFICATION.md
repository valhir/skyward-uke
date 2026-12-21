# Upstream Patch Classification (U1)

> **Scope:** Classify-only audit — no code or patch series modifications.
> **Base worktree:** `wt/u1-patch-classify` at `bc380fa` (167 patches in `kernel/patches/xnu-12377.121.6/`).
> **Upstream references inspected (actual patch/commit diffs read):**
> - **erhai (`onepluspad-2pro-macos`):** `v0.13.1` (`9cf8c02`) → `v0.14.0` (`190aa67`, 83 commits; 164 XNU patches vs our 167).
> - **UniXNU:** `733ec93` (95 patches in `patches/xnu-12377/`, 76 patches in `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/`).
> - **Adreno740:** `0bd6c5e` (unshallowed; full history verified). Local fork `drivers/soc/gpu/drivers/Adreno740/` carries SM8635/A735 adaptations per `ORIGIN.toml`.

## Classification Legend

| Label | Meaning |
| :--- | :--- |
| `已有` | Already present in our tree with matching implementation/behavior |
| `等价` | Different implementation or rename, same functional effect (no port needed) |
| `直接移植` | Can be cherry-picked / ported with minimal or no logic changes |
| `改写后移植` | Useful idea/fix, but requires adaptation for SM8635 (`muyu`), `CONFIG_JETSAM=0`, or local ABI |
| `不适用` | Board-specific (`SM8750`/`sheng`), obsolete (`CONFIG_JETSAM=1`), installer-only, or excluded by policy |

**Waves:** `W1` = immediate/ongoing sync or already landed; `W2` = next recommended low/medium-risk batch; `W3` = larger/higher-risk or deferred work.
**Risk:** `Low` / `Med` / `High`.

---

## Summary Counts

| Source | Total | `已有` | `等价` | `直接移植` | `改写后移植` | `不适用` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **erhai extra XNU patch files** (`comm -13 ours erhai`) | 24 | 0 | 12 | 2 | 4 | 6 |
| **erhai commits `9cf8c02..190aa67`** (all 83) | 83 | 0 | 1 | 3 | 15 | 64 |
| **UniXNU core** (`patches/xnu-12377/`) | 95 | 17 | 50 | 3 | 3 | 22 |
| **UniXNU profile** (`profiles/os/macos-27.3-26C5035r/patches/xnu-12377/`) | 76 | 5 | 25 | 6 | 10 | 30 |
| **Adreno740** (PR `#37` + 8 commits; note `1b48524` is inside PR `#37`) | 9 | 5 | 1 | 2 | 1 | 0 |

*(Note: For UniXNU, many `等价` entries reflect patches already bundled inside our consolidated `droidvm/0001..0048` + `sm8750/k27/*` + `local/*` series rather than matching 1:1 filenames.)*

---

## 1. erhai (`onepluspad-2pro-macos` v0.13.1 → v0.14.0)

### 1a. Extra XNU Patch Files vs Our Tree (24 files from `comm -13`)

Out of 164 patch files in erhai `190aa67`, 140 share identical relative paths with ours (167). The 24 paths present in erhai but not under the same name in ours break down into **12 naming-only renames** (`erhai`/`sm8750` vs `piano`) and **12 genuinely extra `local/` patches**.

*(Only 2 patch files changed inside `kernel/patches/` between `9cf8c02` and `190aa67`: `local/arm64-el0-timebase-fasttrap.patch` (`397ba24`) and `local/vm-build-the-footprint_suspend-sysctls-only-in-DEBUG-kernels.patch` (`d2bca96`).)*

#### Renames (12 — all `等价`)

| Erhai Patch Path | Local Equivalent | Class | Wave | Risk | Notes |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `local/arm64-cap-s2idle-duration-when-erhai-reset-after-is-active.patch` | `local/arm64-cap-s2idle-duration-when-piano-reset-after-is-active.patch` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0056-k27-erhai-reset-after-s-PSCI-reset-after-N-seconds-Gunyah-wa.patch` | `0056-k27-piano-reset-after-s-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0057-k27-erhai-reset-to-bootloader-the-PMIC-SDAM-restart-reason-s.patch` | `0057-k27-piano-reset-to-bootloader-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0060-k27-sm8750-rtc-1-the-calendar-from-the-PMIC-RTC.patch` | `0060-k27-piano-rtc-1-...` | `等价` | W1 | Low | `sm8750` → `piano` rename |
| `sm8750/k27/0061-k27-sm8750-cpuidle-N-the-idle-loop-s-WFI-becomes-a-PS.patch` | `0061-k27-piano-cpuidle-N-...` | `等价` | W1 | Low | `sm8750` → `piano` rename |
| `sm8750/k27/0062-k27-sm8750-sleep-1-macOS-s-system-sleep-as-suspend-to.patch` | `0062-k27-piano-sleep-1-...` | `等价` | W1 | Low | `sm8750` → `piano` rename |
| `sm8750/k27/0063-k27-erhai-boot-guard-SECS-the-installed-system-s-boo.patch` | `0063-k27-piano-boot-guard-SECS-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0064-k27-sm8750-llcc-island-live-1-and-sm8750-sleep-cancel-1.patch` | `0064-k27-piano-llcc-island-live-1-...` | `等价` | W1 | Low | `sm8750` → `piano` rename |
| `sm8750/k27/0066-k27-erhai-boot-args-the-ADT-s-tail-appended-to-the-boot-args.patch` | `0066-k27-piano-boot-args-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0068-k27-erhai-halt-trace-1-markers-on-the-halt-restart-path.patch` | `0068-k27-piano-halt-trace-1-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0069-k27-erhai-psci-halt-restart-and-power-off-through-PSCI-the-guard-keeps-a-started-restart-s-reason.patch` | `0069-k27-piano-psci-halt-...` | `等价` | W1 | Low | `erhai` → `piano` rename |
| `sm8750/k27/0076-k27-export-merged-erhai-boot-args.patch` | `0076-k27-export-merged-piano-boot-args.patch` | `等价` | W1 | Low | `erhai` → `piano` rename |

#### Genuinely Extra `local/` XNU Patches (12)

| Patch | Class | Wave | Risk | Reason (from actual diff) |
| :--- | :---: | :---: | :---: | :--- |
| `local/arm64-el0-timebase-fasttrap.patch` (`397ba24`) | `改写后移植` | W2 | Med | Huge perf win: EL0 SVC `-3`/`-4` fast-trap in `locore.s` with `ISB + CNTVCT_EL0` (Gunyah-safe) and 5/4 shift-add scaling, preserving `kdbg_typefilter` / `kdbg_trace_emit_ptr` fidelity for tailspind. Must rebase onto `piano` `genassym.c` / `locore.s` and verify `muyu` 19.2→24 MHz ratio (also see `wt/ux1-timebase`). |
| `local/vm-build-the-footprint_suspend-sysctls-only-in-DEBUG-kernels.patch` (`d2bca96`) | `直接移植` | W2 | Low | Tiny 2-hunk change in `bsd/vm/vm_unix.c`: `#if __arm64__ && (DEVELOPMENT || DEBUG)` → `#if __arm64__ && DEBUG`. Eliminates speech synthesis audio unit log spam on DEVELOPMENT kernel. |
| `local/codesign-pass-exec-and-the-caller-in-launch-constraint-data.patch` | `直接移植` | W2 | Low | Exports `launch_constraint_data_get_is_exec`, `_get_caller_is_platform_binary`, `_get_caller_is_xpc_launcher` needed for macOS 27.3 (26C62+) AMFI linkage. Low risk, forward-compatible. |
| `local/arm64-keep-a-cpuidle-level-through-pending-wakeups-drop-it-o.patch` | `改写后移植` | W2 | Low | Fixes cpuidle permanently disabling a PSCI retention level after 64 quick returns; only disable on `INVALID_PARAMETERS`. Adapt onto `piano_pm.c` / `muyu-sm8635-cpuidle-psci-powerdown.patch`. |
| `local/arm64-honour-a-driver-s-sleep-cancel-without-a-boot-argument.patch` | `改写后移植` | W2 | Low | Always honor `sm8750_s2idle_cancel` / `IOPMrootDomain` cancel when sleep is enabled instead of requiring a boot-arg. Adapt symbol names for `piano_pm.c`. |
| `local/arm64-print-what-a-CPU-that-stops-taking-interrupts-was-doin.patch` | `改写后移植` | W3 | Low | Diagnostic `sm8750-stuck:` dump (last idle, PSCI `AFFINITY_INFO`, pending signals/AST, irq timestamps, nop IPI probe, running/park thread) + panic area console retention. Very helpful for SM8635 s2idle debugging; adapt onto `piano_pm.c`. |
| `local/arm64-feed-the-s2idle-watchdog-from-the-PMIC-RTC-alarm.patch` | `不适用` | W3 | High | SM8750 s2idle CX collapse RTC alarm watchdog feed (10s period). Depends on SM8750 PDC/RTC/s2idle stack; revisit only when SM8635 CX collapse reaches this stage (`docs/S2IDLE-SM8635-PLAN.md`). |
| `local/arm64-hold-the-SoCCP-s-bus-path-asleep-until-it-parks-in-D3.patch` | `不适用` | W3 | High | SM8750 SoCCP (`TCSR 0x1fda000`) & aggre2→EBI1 BCM sleep-set proxy voting. SoC-specific addresses and remoteproc. |
| `local/arm64-keep-the-SoCCP-gate-open-once-its-image-has-parked.patch` | `不适用` | W3 | High | Follow-up latch fix for SM8750 SoCCP D-state register reading `0x1` after CX collapse. |
| `local/arm64-vote-xo.lvl-on-at-every-wake-as-Linux-s-clk-rpmh-does.patch` | `不适用` | W3 | Med | SM8750 `xo.lvl` wake-set vote (`3` awake / `0` asleep). Verify SM8635 RPMh cmd-db ARC table separately before applying. |
| `local/arm64-withdraw-boot-chain-and-unused-HLOS-BCMs-in-the-sleep-.patch` | `不适用` | W3 | High | SM8750 HLOS BCM seed list & ACTIVE TCS capture. We already have `arm64-withdraw-non-keepalive-BCMs-on-sleep-and-dump-RPMh-TCS.patch` tailored for SM8635; do not overwrite with SM8750 BCMs. |
| `local/bsd-mount-the-Preboot-volume-before-launchd-instead-of-a-Sys.patch` | `不适用` | W3 | High | Major root-mount architecture change (drops SystemOS union over `/` in favor of Preboot mount before launchd). High blast radius, tied to erhai 0.14.0 installer/disk layout. |

---

### 1b. Highlighted erhai 0.14.0 Commits (16 commits)

| Commit | Summary | Class | Wave | Risk | Reason |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `397ba24` | `kernel: add EL0 fast-trap for mach_absolute_time and mach_continuous_time` | `改写后移植` | W2 | Med | Core timebase perf patch (`local/arm64-el0-timebase-fasttrap.patch`); coordinate with `wt/ux1-timebase`. |
| `b4acdf4` | `boot: emit SM8750 CPU cluster/core topology and clock frequencies in ADT` | `改写后移植` | W2 | Low | Emits `die-cluster-id`, `cluster-core-id`, `l2-cache-id`, `l2-cache-size`, 64-bit `clock-frequency`. Essential for correct topology (`hw.cpufrequency`, L2 cache), **must use SM8635 1+4+3 (or 4+3+1) Kryo topology/clocks, NOT SM8750 Oryon 6+2 3.53/4.32 GHz**. |
| `bf8b4fa` | `wifi: drive Sm8750AirLink queues and link from enable/disable events` | `改写后移植` | W3 | Med | Removes `bsdPollTimer_` by overriding `IOSkywalkNetworkBSDClient::enable()`/`disable()` (slots 272/273) & `configureIfnet()` (slot 492). Good power/latency win to adapt to `PianoWifi` if AWDL/AirLink interface is used. |
| `f083c8b` | `display: negotiate FrameInfo keys and classic notifications` | `直接移植` | W2 | Low | Returns `false` from `finfo_support_io_shared_queue()` (slot 461) and advertises the 5 SwapInfo keys with mask 0 so SkyLight/QuartzCore receives FrameInfo notifications and `MTL_HUD_ENABLED=1` reports real FPS instead of `inf`. Check `NativeGopDisplay` / `PianoDpu`. |
| `d2bca96` | `kernel: build the footprint_suspend sysctls only in DEBUG kernels` | `直接移植` | W2 | Low | 2-line `#if __arm64__ && DEBUG` guard in `bsd/vm/vm_unix.c`. |
| `619ba8c` | `boot, menubar: add one-shot fastboot target via Stage 0 mailbox and UEFI` | `改写后移植` | W3 | Low | Adds `STAGE0_ID_FASTBOOT` (5) to SDAM2 `+0x50` mailbox so macOS/Linux can reboot directly into ABL Fastboot. Nice QoL; adapt to `boot/stage0/` and `piano` mailbox. |
| `f9c99b2` | `boot: keep the boot guard counters in macos_nvram` | `改写后移植` | W3 | Med | Dual 4 KiB CRC-32 slot counter in `macos_nvram` because stock SM8750 firmware clears SDAM2 `0x55` bit 0. Worth checking whether SM8635 firmware also corrupts SDAM2 `0x55` before adopting (`wt/w3-bootchain`). |
| `9a63df6` | `display: scale through the stock QSEED3LITE coefficient tables` | `改写后移植` | W2 | Low | Uses stock separable 4-tap 33-phase LUT tables instead of fixed bilinear (filter 3). Check if `PianoDpu` QSEED version matches `QSEED3_V1_10_LITE` and verify SM8635 coefficients. |
| `48a2484` | `display: give each QSEED4 split pipe an exact whole-pixel source range` | `改写后移植` | W2 | Low | Fixes vertical seam at non-200% scaling by fetching exact `[floor(begin * src/panel), next_begin)` per VIG split pipe with `initial_phase=0`. Clean win to check in `PianoDpu`. |
| `7e91e2a` | `image: disable only jobs that do harm; Spotlight's interface runs again` | `改写后移植` | W2 | Low | Re-enables `com.apple.campo` (needed by macOS 27 Spotlight/Apps.app) and keeps only genuinely harmful jobs disabled (`watchdogd`, `mobileactivationd`, `prngseedd`, `xprotectd`, `endpointsecurityd`). Audit against `docs/DISABLED-JOBS-AND-ECOSYSTEM-PLAN.md`. |
| `e41017e` | `image: disable only jobs without hardware behind them; still default wallpaper` | `改写后移植` | W2 | Low | Per-job reason list + still Mac Blue default wallpaper (saves ~100–164 MB RAM vs `WallpaperAerialsExtension`). Merge policy into our image builder. |
| `af3d273` | `ufs: enable 150 ms Auto-Hibern8 by default and recover UHES/UHXS errors` | `直接移植` | W2 | Low | Sets `AHIT = 0xc96` (150 ms) unconditionally matching Linux `ufshcd.c` and routes unexpected `IS.UHES`/`IS.UHXS` to reset recovery. Good power win for `drivers/soc/ufs/`. |
| `21140f7` | `ufs: use hardware-coherent DMA barriers per sm8750.dtsi` | `改写后移植` | W3 | Med | Upgrades SMMU `CBAR` to `0x1f300` (stage-1 Normal WB + stage-2 bypass MemAttr=0xf) and replaces `dc cvac/civac/ivac` with `dmb oshst`/`oshld`. **Verify `dma-coherent` in SM8635 (`cliffs.dtsi`) first** before dropping software cache maintenance! |
| `a1ee076` | `ufs, smmu: assign per-bank SMMU ASID and check active S1 conflicts` | `改写后移植` | W2 | Low | Shared `SmmuAsid.h` active stage-1 ASID collision check + programs `bank & 0xff` into `TTBR0_HI`/`TTBR1_HI` with readback verification. Good safety fix; port to `drivers/common/smmu/` & `drivers/soc/ufs/`. |
| `18f9ec3` | `usb: route every xHCI transfer event to interrupter 0` | `等价` | W1 | Low | Patches AppleUSBXHCI TRB literals (10 TRB fields + 5 `addTD` args) to route to interrupter 0 (only SPI wired to GIC). Check SM8635 `xhci-abi.py` — if our USB bulk transfers stall/enumerate slowly, escalate to `直接移植`. |
| `f926aa6` | `boot: reserve the full Erhai ADSP image before handing RAM to XNU` | `不适用` | W3 | Low | Fixes Erhai-specific ADSP end address `0xa3a80000` (last 4 MiB). Check SM8635 live FDT ADSP reservation separately; do not copy Erhai address. |

### 1c. Remaining 67 erhai Commits (`9cf8c02..190aa67`)

Grouped by subsystem for completeness (total: 16 highlighted + 67 below = **83**):

| Group | Count | Commits | Class | Wave | Notes |
| :--- | :---: | :--- | :---: | :---: | :--- |
| **On-tablet installer, image assembly & Ubuntu dual-boot** | 34 | `8bfbf2a`, `4e7a98b`, `fd414ca`, `743761b`, `9c24263`, `4617edc`, `18827a5`, `54631d7`, `0f22d68`, `9dba154`, `a64007f`, `7241585`, `e6ee3fe`, `cada3f4`, `347b047`, `20c1f38`, `8165a3a`, `d0d9e81`, `50e3ace`, `9ba2f9c`, `1fe6d1b`, `f9beee5`, `6719204`, `5cf56b6`, `1bb5278`, `7adbe6d`, `724aac6`, `38dce0d`, `e6a7a57`, `81649a8`, `eff9d0b`, `05212f7`, `2dd53c6`, `6e13477` | `不适用` | W3 | Erhai on-tablet installer/Ubuntu partition architecture; not part of our current macOS bring-up. |
| **Release, docs, CI & host tests** | 16 | `190aa67`, `f4b74d4`, `8c9ffc9`, `e542973`, `4316578`, `b88af3b`, `1f20963`, `c6df358`, `2bf0ac8`, `9cb0243`, `98444d2`, `4d02e0b`, `37f8c5b`, `715577a`, `02eb909`, `0903465` | `不适用` | W3 | Erhai repo maintenance/CI/docs (`715577a` is the host test for `21140f7`/`a1ee076`). |
| **Board-specific hardware & boot-manager branding** | 8 | `ac254b4` (80W SUPERVOOC), `287b331` (OPD2409/2415), `1fa9056` (XN242 P3 primaries), `5035e4e` (boot-manager menu), `88359d0` (author ID), `75e5a49` (erhai-net region), `c89fdbd` (erhai-net regdomain), `1c76303` (erhai-net reply addr) | `不适用` | W3 | Erhai hardware/branding specific. |
| **Metal frontend fixes** | 4 | `d3bf800` (arg-buffer sampler), `0dfb8fe` (raster order group color read), `dde1784` (pre-3.0 Metal source), `6b6214c` (format 2.2 metallib & struct array) | `改写后移植` | W2 | Worth evaluating during next NativeMetal userland pin bump (check if already in pinned NativeMetal v2). |
| **APFS / image / Screen Sharing / overrides** | 5 | `9d30d58` (keep Data volume), `333df29` (Data template), `4e11491` (APFS container checkpoint), `46288ee` (`disabled.<uid>.plist` overrides), `46ac874` (disable Screen Sharing High Perf mode) | `不适用` | W3 | Image tooling specific (except `46288ee`/`46ac874` which are tiny nice-to-haves if needed). |

*(Count check: 16 + 34 + 16 + 8 + 4 + 5 = **83 commits** exact.)*

---

## 2. UniXNU (`733ec93`)

### 2a. Explicitly Requested Evaluations

| Patch | Source | Class | Wave | Risk | Detailed Evaluation (from actual patch contents) |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `gpucache-system-shader-cache-view.patch` | profile | `改写后移植` | W2 | Low | Creates `/private/var/tmp/NativeAdrenoMetal.cache` (uid 88 `_windowserver`, mode `0755`) and bind-mounts read-only at `/Library/GPUBundles/NativeAdrenoMetal.cache` so all sandboxed apps share precompiled shaders. Check whether our NativeMetal v2 uses this exact path before porting. |
| `cshash-native4k-parallel.patch` | profile | `直接移植` | W2 | Med | Parallelizes `cs_native4k_prepare()` for images > 32 MiB (dyld shared cache ~6.8 GiB) across helper threads (1 per extra CPU). Cuts ~30s boot time drastically on 4 KiB kernels. |
| `cshash-native4k-lazy.patch` | profile | `改写后移植` | W3 | High | Opt-in (`cs-lazy=1`) on-demand 16 KiB block auth at first 4 KiB page validation. Bigger blast radius (vm_fault + ubc_subr + mach_loader); defer behind `cshash-native4k-parallel`. |
| `cshash-native4k-stats.patch` | profile | `直接移植` | W2 | Low | Read-only telemetry (`sysctl vm.cs_native4k_stats`) measuring CS hash prepare time, wired bytes, and blocks validated. Great baseline before enabling parallel/lazy. |
| `xnuconfig-macos-idle-compressor.patch` | profile | `改写后移植` | W3 | Med | **Two parts:** (1) 4× scaling of 4 KiB macOS free-page reserve limits — **ALREADY `已有`** in our `vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch` + `vm-scale-compressor-free-reserved-limit-4k-parity.patch`; (2) bounded zero-swap `VM_idle_compress` thread (`MAXPRI_THROTTLE`, ≤4096-page sub-batches, ≤50% compressor cap). Only port part (2) if desktop RAM pressure warrants it. |
| `arm64-ui-critical-tg-ageout.patch` | core | `等价` | W1 | Low | Our `local/sched-keep-the-compositor-s-thread-groups-critical-and-fix-c.patch` already does this **and is safer** (keys on privileged `PRIV_WORK_INTERVAL` instead of unprivileged `coalition_info()` name!). |
| `native-work-interval-instance.patch` | core | `等价` | W1 | Low | Our `local/work_interval-serve-instance-start-update-finish.patch` already serves ops 6/7/8 properly (not just no-op `break`). |
| `native-work-interval-soft-fail.patch` | core | `等价` | W1 | Low | Our `local/work_interval-match-macOS-CREATE2-privilege-selection.patch` implements the clean macOS CREATE2 admission rule without `#if XNU_TARGET_OS_OSX || 1`. |
| `native-work-interval-trace.patch` | core | `不适用` | W3 | Low | Bring-up diagnostic ring buffer (`native_wi_log[4][100]`). Not needed. |
| `xnuconfig-work-interval-counters.patch` | profile | `直接移植` | W2 | Low | Zero-behavior-change `sysctl kern.work_interval_stats` counting work interval creates/notifies/missed deadlines by type. Handy for perf tuning. |
| `macos-perf-strip-dev-overhead.patch` | profile | `改写后移植` | W2 | Low | Strips `iokitstats`, `iotracking`, `lock_stats`, `config_iotrace`, `config_memory_microstackshot` from `IOKIT_DEV`/`LIBKERN_DEV`/`PERF_DBG_DEV` in `MASTER.arm64.bcm2837`. Nice CPU/RAM overhead reduction while keeping `config_dtrace`/`zleaks`/debugger. Check against our `config-adopt-macos-vm-options-and-encrypted-swap.patch`. |
| `macos-corebrightness-physical-blcontrol.patch` | profile | `改写后移植` | W2 | Low | Returns `kern.hv_vmm_present = 0` for `corebrightnessd` so CoreBrightness enables physical backlight control. Reconcile with our `k27-answer-kern.hv_vmm_present-1-for-Sandbox-s-rebound-_sysc.patch` and `macos-vmm-present-proc-filter.patch`. |
| `native-ktrace-bg-policy.patch` | core | `直接移植` | W2 | Low | Disables background `tailspind` ktrace (100 MiB kdebug + 10 ms kperf PET sampling) on DEVELOPMENT kernels unless `ktrace-bg=1`. Foreground ktrace/Instruments/spindump unaffected. Low risk, clear CPU/memory win. |
| `arm64-connectivity-tg-isolation.patch` | core | `直接移植` | W2 | Low | Isolates `airportd`, `wifid`, `bluetoothd`, `sharingd`, `wifip2pd`, `mDNSResponder`, `configd`, `coreaudiod` into dedicated `THREAD_GROUP_FLAGS_STRICT_TIMERS` thread groups without changing `struct task` or `struct image_params` ABI. Safe latency win. |

#### Memory / VM Policy Group Evaluation (explicitly checked)

Because our `local/config-adopt-macos-vm-options-and-encrypted-swap.patch` **already switched `MASTER.arm64.bcm2837` to macOS `VM_BASE` (`CONFIG_JETSAM=0`, `CONFIG_FREEZE=0`, `ENCRYPTED_SWAP=1`)**, every UniXNU patch written to work around `CONFIG_JETSAM=1` is obsolete/inapplicable here:

| Patch | Source | Class | Wave | Risk | Reason |
| :--- | :--- | :---: | :---: | :---: | :--- |
| `macos-jetsam-swap-policy.patch` | profile | `不适用` | — | — | Targets `CONFIG_JETSAM=1` + `CONFIG_FREEZE=1`; we run `CONFIG_JETSAM=0` + `ENCRYPTED_SWAP=1`. |
| `xnuconfig-macos-memorystatus-policy.patch` | profile | `不适用` | — | — | Suppresses `CONFIG_JETSAM=1` highwater/idle kills; disabled in our tree. |
| `xnuconfig-macos-pageout-balance.patch` | profile | `不适用` | — | — | Gates `CONFIG_JETSAM` blocks in `vm_pageout.c` with `!XNU_TARGET_OS_OSX`; already off via `CONFIG_JETSAM=0`. |
| `switch-memorystatus-clean-warn.patch` | profile | `不适用` | — | — | Relies on jetsam inactive limits; not relevant with `CONFIG_JETSAM=0`. |
| `arm64-memorystatus-idle-warn.patch` | core | `不适用` | — | — | Companion flag for `switch-memorystatus-clean-warn`. |
| `switch-dyld-shared-region-lazy-cow.patch` | profile | `改写后移植` | W3 | High | Defers `VM_PROT_COPY` on nested shared-region submaps until write fault, saving ~114 MiB/process without TPRO. High payoff but complex VM map/fault lock ordering (`op_lock → map->ilock → table_lock`). |
| `macos-4k-zone-va-budget.patch` | profile | `直接移植` | W2 | Low | Bumps `ZONE_MAP_VA_SIZE` from 8 GiB to 16 GiB on `!ARM_LARGE_MEMORY && XNU_TARGET_OS_OSX`. Verify against `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch` KVA math before applying. |
| `memwired-kc-segment-release.patch` | profile | `改写后移植` | W2 | Med | Releases ~40 MiB wired KC `__LINKEDIT`/`__BOOTDATA`/`__KLDDATA`/`__KLD` segments back to VM via `kc-segment-release=1`. Verify `physmap_base` geometry on `muyu`. |
| `memwired-booter-size-accounting.patch` | profile | `改写后移植` | W2 | Low | Fixes `ml_get_booter_memory_size()` unsigned wrap when `memSizeActual < memSize` under excluded ranges. Clean telemetry fix. |
| `memwired-cs-lazy-page-chunks.patch` | profile | `不适用` | W3 | Low | Only applies if `cshash-native4k-lazy.patch` (`cs-lazy=1`) is adopted. |
| `arm64-pmap-remove-batch.patch` | core | `已有` | W1 | Low | Present verbatim as `local/arm64-pmap-remove-batch.patch`. |
| `macos-swapin-io-priority.patch` | profile | `已有` | W1 | Low | Already imported verbatim as `local/macos-swapin-io-priority.patch`. |

---

### 2b. Complete Table: UniXNU Core (`patches/xnu-12377/`, 95 patches)

| Patch | Class | Wave | Risk | Notes |
| :--- | :---: | :---: | :---: | :--- |
| `apple-only-core-type.patch` | `等价` | W1 | Low | Covered by our base `droidvm` + `sm8750/k27` series |
| `apple-only-cpu-tunables.patch` | `等价` | W1 | Low | Covered by our base `droidvm` series |
| `arm-save-panic-info-null-guard.patch` | `等价` | W1 | Low | Null guard in `osfmk/arm/model_dep.c` |
| `arm64-aff2-mpidr-and-16cpus.patch` | `已有` | W1 | Low | Covered by our Aff2/MPIDR & CPU count patches |
| `arm64-bcm2837-16k-option.patch` | `已有` | W1 | Low | Present as `local/arm64-bcm2837-16k-option.patch` |
| `arm64-ccidx-cache-info.patch` | `直接移植` | W2 | Low | Dynamic `FEAT_CCIDX` 64-bit `CCSIDR_EL1` decode gated on `ID_AA64MMFR2_EL1`; nice correctness fix |
| `arm64-commpage-crypto-from-isar0.patch` | `已有` | W1 | Low | Present as `local/arm64-commpage-crypto-from-isar0.patch` |
| `arm64-connectivity-tg-isolation.patch` | `直接移植` | W2 | Low | See §2a |
| `arm64-hotpath-cache-idle.patch` | `改写后移植` | W3 | Med | `arm64_icache_check_cpu_ctr()` on idle wakeup |
| `arm64-memorystatus-idle-warn.patch` | `不适用` | — | — | See §2a (`CONFIG_JETSAM=0`) |
| `arm64-pmap-remove-batch.patch` | `已有` | W1 | Low | Present as `local/arm64-pmap-remove-batch.patch` |
| `arm64-ui-critical-tg-ageout.patch` | `等价` | W1 | Low | See §2a (ours is safer) |
| `arm64-user-ssbs-default.patch` | `等价` | W1 | Low | User SSBS default in `commpage.c`/`status.c` |
| `arm64e-threaded-starts.patch` | `等价` | W1 | Low | Build flag in `MakeInc.def` |
| `arm64e-workloop-active-eventsource.patch` | `改写后移植` | W2 | Low | Keeps `IOInterruptEventSource` & `AppleUSBRequestCompleter` active on arm64e `IOWorkLoop` |
| `armvirt-platform-personality.patch` | `等价` | W1 | Low | Covered by our base `droidvm` series |
| `bcm2837-machine-config.patch` | `等价` | W1 | Low | Covered by our `MASTER.arm64.bcm2837` config patches |
| `bindfs-stable-fsid-uuid-and-ls-store-persist.patch` | `改写后移植` | W2 | Low | Deterministic `f_fsid` + RFC-4122 `ATTR_VOL_UUID` for boot-time bindfs mounts (LaunchServices store persistence) |
| `cxx-flag-dependencies.patch` | `等价` | W1 | Low | Build Makefile template fix |
| `darwin26-kpi.patch` | `等价` | W1 | Low | Covered by our `local/` & `sm8750/k27` KPI patches |
| `darwin26-launch-constraint-kpi.patch` | `等价` | W1 | Low | Covered by our `droidvm`/`k27` patches (see erhai `codesign-pass-exec...` for 26C62 additions) |
| `darwin26-shared-region.patch` | `等价` | W1 | Low | Covered by our base series |
| `darwin26-syscalls.patch` | `等价` | W1 | Low | Covered by `local/bsd-complete-darwin26-clofork-and-at-syscall-semantics.patch` |
| `external-archive-dependencies.patch` | `等价` | W1 | Low | Build dependency fix |
| `fileset-unmapped-call.patch` | `等价` | W1 | Low | Covered by our base series |
| `iokit-platform-serial-string.patch` | `等价` | W1 | Low | Covered by our base series |
| `kernel-sdk-root.patch` | `等价` | W1 | Low | Build SDK path fix |
| `local-availability.patch` | `等价` | W1 | Low | Build symbol aliasing script |
| `mockfs-intermediate-lookup.patch` | `不适用` | — | — | mockfs bring-up only |
| `mockfs-memory-device-width.patch` | `不适用` | — | — | mockfs bring-up only |
| `mockfs-statfs.patch` | `不适用` | — | — | mockfs bring-up only |
| `mockfs-test-file.patch` | `不适用` | — | — | mockfs bring-up only |
| `mockfs-typed-allocation.patch` | `不适用` | — | — | mockfs bring-up only |
| `native-4k-block-split.patch` | `已有` | W1 | Low | Covered by our native 4K series |
| `native-4k-bootstrap-capacity.patch` | `已有` | W1 | Low | Covered by our native 4K series |
| `native-4k-shared-region-slide.patch` | `已有` | W1 | Low | Covered by our native 4K series |
| `native-4k-signature-hash-cache.patch` | `已有` | W1 | Low | Covered by our native 4K CS hash cache |
| `native-4k-user-abi.patch` | `已有` | W1 | Low | Covered by our native 4K user ABI |
| `native-aes-personality.patch` | `等价` | W1 | Low | Covered by our base series |
| `native-arm-pan.patch` | `等价` | W1 | Low | Covered by our `BCM2837.h` config |
| `native-at-par-sync.patch` | `等价` | W1 | Low | Covered by our base series |
| `native-dt-panic-region.patch` | `等价` | W1 | Low | Covered by our base series |
| `native-ktrace-bg-policy.patch` | `直接移植` | W2 | Low | See §2a |
| `native-lookup-trace.patch` | `不适用` | — | — | Bring-up diagnostic trace |
| `native-modload-lock-order.patch` | `等价` | W1 | Low | `OSKext`/`OSMetaClass` late registration lock order |
| `native-non-cprotect-compat.patch` | `等价` | W1 | Low | VFS non-`MNT_CPROTECT` compatibility |
| `native-pac-arm64-user-jop.patch` | `已有` | W1 | Low | Covered by `droidvm/0009` |
| `native-pac-keys.patch` | `已有` | W1 | Low | Covered by our base series |
| `native-priv-work-interval.patch` | `等价` | W1 | Low | Covered by `local/work_interval-match-macOS-CREATE2-privilege-selection.patch` |
| `native-quiet-managed-page-report.patch` | `等价` | W1 | Low | Silences `IOMemoryDescriptor` managed page log |
| `native-rodata-segment.patch` | `等价` | W1 | Low | Covered by our base series |
| `native-security-init.patch` | `等价` | W1 | Low | Covered by our base series |
| `native-text-fixup.patch` | `已有` | W1 | Low | Covered by our base series |
| `native-union-getattrlistbulk.patch` | `已有` | W1 | Low | Covered by our union patches |
| `native-union-lower-directory.patch` | `已有` | W1 | Low | Covered by our union patches |
| `native-union-readdir-eof.patch` | `已有` | W1 | Low | Covered by our union patches |
| `native-union-statfs-fsid.patch` | `已有` | W1 | Low | Covered by our union patches |
| `native-wifi-association-event.patch` | `等价` | W1 | Low | Allows `KEV_IEEE80211_CLASS` mbuf cluster events |
| `native-work-interval-instance.patch` | `等价` | W1 | Low | See §2a |
| `native-work-interval-soft-fail.patch` | `等价` | W1 | Low | See §2a |
| `native-work-interval-trace.patch` | `不适用` | — | — | See §2a |
| `necp-signing-id-without-appid.patch` | `等价` | W1 | Low | Covered by our base series |
| `no-apple-cpu-counters.patch` | `等价` | W1 | Low | Covered by our `BCM2837.h` config |
| `non-apple-cache-monitor.patch` | `等价` | W1 | Low | Covered by our base series |
| `non-apple-iommu-bootstrap.patch` | `等价` | W1 | Low | Covered by our base series |
| `null-root-media.patch` | `等价` | W1 | Low | Covered by our base series |
| `offline-component-load-probes.patch` | `不适用` | — | — | UniXNU offline bring-up probe |
| `offline-legacy-start.patch` | `不适用` | — | — | UniXNU offline bring-up |
| `offline-native-gpu-broker.patch` | `不适用` | — | — | Excluded GL/GPU broker |
| `offline-owner-boot-manifest.patch` | `不适用` | — | — | UniXNU owner boot manifest |
| `offline-owner-cache-carrier.patch` | `不适用` | — | — | UniXNU cache carrier |
| `offline-owner-root-binding-audit.patch` | `不适用` | — | — | UniXNU bring-up audit |
| `offline-owner-root-crypto-probe.patch` | `不适用` | — | — | UniXNU bring-up probe |
| `offline-owner-systemos-mount.patch` | `不适用` | — | — | UniXNU SystemOS mount |
| `offline-owner-z-air-init.patch` | `不适用` | — | — | UniXNU owner init |
| `optional-kernel-support-archive.patch` | `等价` | W1 | Low | Build archive rule |
| `pe-nested-panic-null-info.patch` | `等价` | W1 | Low | Covered by our base series |
| `public-entitlements-header.patch` | `等价` | W1 | Low | Covered by our base series |
| `public-entitlements-v2-header.patch` | `等价` | W1 | Low | Covered by our base series |
| `public-missing-definitions.patch` | `等价` | W1 | Low | Covered by our base series |
| `public-pmap-sart.patch` | `等价` | W1 | Low | Covered by our base series |
| `public-pmap-without-monitor.patch` | `等价` | W1 | Low | Covered by our base series |
| `shutdown-initproc-fault-and-proc-rele-guard.patch` | `等价` | W1 | Low | Shutdown `initproc` fault guard |
| `source-corecrypto14-bootstrap.patch` | `等价` | W1 | Low | Corecrypto bootstrap |
| `source-machine-layer.patch` | `等价` | W1 | Low | Machine layer config |
| `source-pthread-bootstrap.patch` | `等价` | W1 | Low | Pthread bootstrap |
| `trustcache-runtime-layout.patch` | `等价` | W1 | Low | Covered by our base series |
| `zzw-native-adreno-sandbox-grant.patch` | `等价` | W1 | Low | Covered by our GPU sandbox grant patches |
| `zzwb-native-sandbox-grant-set-properties.patch` | `等价` | W1 | Low | Covered by our GPU sandbox grant patches |
| `zzx-pmap-sync-64bit-pa.patch` | `已有` | W1 | Low | 64-bit PA pmap sync |
| `zzy-native-gpu-addon-mount.patch` | `不适用` | — | — | UniXNU addon mount layout |
| `zzy-staged-system-apps.patch` | `不适用` | — | — | UniXNU staged apps layout |
| `zzyb-native-cryptex-os-view.patch` | `不适用` | — | — | UniXNU cryptex view |
| `zzyc-owner-skip-launch-constraints.patch` | `不适用` | — | — | UniXNU owner constraint bypass |
| `zzz-boot-progress.patch` | `不适用` | — | — | UniXNU boot-progress banner |

### 2c. Complete Table: UniXNU Profile (`profiles/os/macos-27.3-26C5035r/patches/xnu-12377/`, 76 patches)

| Patch | Class | Wave | Risk | Notes |
| :--- | :---: | :---: | :---: | :--- |
| `contig-search-report.patch` | `不适用` | — | — | Diagnostic print only |
| `cshash-compressed-text-revalidation.patch` | `改写后移植` | W3 | Med | Compressed executable block revalidation snapshot |
| `cshash-native4k-lazy.patch` | `改写后移植` | W3 | High | See §2a (`cs-lazy=1`) |
| `cshash-native4k-parallel.patch` | `直接移植` | W2 | Med | See §2a |
| `cshash-native4k-stats.patch` | `直接移植` | W2 | Low | See §2a |
| `cshash-signed-text-revalidation.patch` | `改写后移植` | W3 | Med | Signed-text fixup revalidation hash whitelist |
| `cshash-timebase-fixup-revalidation.patch` | `不适用` | — | — | Only needed if `timebase-user-scaled-read.patch` (`ml_timebase_user_fixup`) is used |
| `cssha-digest-time.patch` | `不适用` | — | — | Diagnostic counters |
| `gpubundle-system-extensions-view.patch` | `不适用` | — | — | UniXNU `gpu-bundle-system=1` layout |
| `gpucache-system-shader-cache-view.patch` | `改写后移植` | W2 | Low | See §2a |
| `gpupool-device-pager-close.patch` | `等价` | W1 | Low | IOKit device pager close callback |
| `host-vm-stats-count-ratelimit.patch` | `直接移植` | W2 | Low | Rate-limits noisy `host_statistics64()` oversized-count `vm_log_error` from `sysmond` |
| `iokit-dt-property-miss-report.patch` | `不适用` | — | — | Diagnostic report |
| `iokit-fairplay-uc-call-report.patch` | `不适用` | — | — | Diagnostic report (FairPlay Streaming) |
| `kmem-alloc-failure-report.patch` | `不适用` | — | — | Diagnostic report |
| `kperf-static-if-builtin-args.patch` | `等价` | W1 | Low | Static key reads built-in boot args |
| `kperf-timebase-scale-no-division.patch` | `等价` | W1 | Low | Division-free timebase scaling (superseded if EL0 fast-trap lands) |
| `macos-4k-zone-va-budget.patch` | `直接移植` | W2 | Low | See §2a |
| `macos-addon-applications.patch` | `不适用` | — | — | UniXNU addon layout |
| `macos-addon-sbin.patch` | `不适用` | — | — | UniXNU addon layout |
| `macos-apfs-boot-shim.patch` | `不适用` | — | — | UniXNU `apfs-boot-shim=1` |
| `macos-app-cryptex.patch` | `不适用` | — | — | UniXNU App cryptex layout |
| `macos-bt-h4-prestop-pac-guard.patch` | `等价` | W1 | Low | PAC guard in `sleh.c` |
| `macos-corebrightness-physical-blcontrol.patch` | `改写后移植` | W2 | Low | See §2a |
| `macos-darwin26-kpi.patch` | `等价` | W1 | Low | macOS 27 KPIs |
| `macos-disable-ios-cs-enforcement.patch` | `等价` | W1 | Low | Covered by our `MASTER.arm64.bcm2837` config |
| `macos-droidvm-k27-parity.patch` | `等价` | W1 | Low | Covered by our `droidvm` + `sm8750/k27` series |
| `macos-dyld-16k-image-alignment.patch` | `已有` | W1 | Low | Covered by `local/vm-align-64-bit-user-VA-placements-and-image-slides-to-16-Ki.patch` |
| `macos-end-rename-swap.patch` | `等价` | W1 | Low | VFS rename swap compat |
| `macos-exec-log.patch` | `不适用` | — | — | Diagnostic exec log |
| `macos-gpu-bundle-stale-dylib-cleanup.patch` | `不适用` | — | — | UniXNU GPU bundle layout |
| `macos-gpu-bundles-sandbox-map.patch` | `等价` | W1 | Low | GPU bundle sandbox map |
| `macos-gpu-bundles.patch` | `不适用` | — | — | UniXNU GPU bundle layout |
| `macos-hardware-volume.patch` | `不适用` | — | — | UniXNU volume layout |
| `macos-jetsam-swap-policy.patch` | `不适用` | — | — | See §2a (`CONFIG_JETSAM=0`) |
| `macos-kqworkloop-limits.patch` | `已有` | W1 | Low | Covered by `droidvm/0011` |
| `macos-locationd-state-deadlock.patch` | `直接移植` | W2 | Low | Prevents `locationd` state deadlock |
| `macos-machine-config.patch` | `等价` | W1 | Low | Covered by our `MASTER.arm64.bcm2837` |
| `macos-materialize-library-apple.patch` | `不适用` | — | — | UniXNU volume layout |
| `macos-owner-data-firmlinks.patch` | `不适用` | — | — | UniXNU volume layout |
| `macos-owner-root-authenticated-open.patch` | `不适用` | — | — | UniXNU owner root |
| `macos-owner-volume-group.patch` | `不适用` | — | — | UniXNU volume group |
| `macos-perf-strip-dev-overhead.patch` | `改写后移植` | W2 | Low | See §2a |
| `macos-read-only-system-volume.patch` | `等价` | W1 | Low | Read-only system volume |
| `macos-rw-held-report.patch` | `不适用` | — | — | Diagnostic report |
| `macos-service-port-derive-check.patch` | `等价` | W1 | Low | Service port derive check |
| `macos-shared-region-size.patch` | `等价` | W1 | Low | Shared region size |
| `macos-swapin-io-priority.patch` | `已有` | W1 | Low | Already imported verbatim |
| `macos-target-kernel.patch` | `等价` | W1 | Low | macOS target kernel build |
| `macos-union-one-volume.patch` | `等价` | W1 | Low | Union volume handling |
| `macos-union-shutdown.patch` | `等价` | W1 | Low | Union shutdown |
| `macos-user-address-space.patch` | `已有` | W1 | Low | Covered by `sm8750/k27/0075-k27-user-va-47-bit.patch` |
| `macos-verbose-text-console.patch` | `等价` | W1 | Low | Verbose framebuffer console |
| `macos-vm-volume.patch` | `等价` | W1 | Low | `/System/Volumes/VM` mount |
| `macos-vmm-present-proc-filter.patch` | `等价` | W1 | Low | Compare with our `k27-answer-kern.hv_vmm_present-1-...` |
| `memwired-booter-size-accounting.patch` | `改写后移植` | W2 | Low | See §2a |
| `memwired-cs-lazy-page-chunks.patch` | `不适用` | — | — | See §2a |
| `memwired-kc-segment-release.patch` | `改写后移植` | W2 | Med | See §2a |
| `owner-compat-inject.patch` | `不适用` | — | — | UniXNU compat dylib injection |
| `payload-addon-release.patch` | `不适用` | — | — | UniXNU addon boot payload |
| `payload-boot-memory-report.patch` | `不适用` | — | — | Diagnostic report |
| `payload-radix-root-at-startup.patch` | `等价` | W1 | Low | Page radix root creation at startup |
| `platform-error-name-address.patch` | `等价` | W1 | Low | Prints SError syndrome & address in `sleh.c` |
| `switch-dyld-shared-region-lazy-cow.patch` | `改写后移植` | W3 | High | See §2a |
| `switch-memorystatus-clean-warn.patch` | `不适用` | — | — | See §2a (`CONFIG_JETSAM=0`) |
| `timebase-user-scaled-read.patch` | `等价` | W1 | Med | Alternative to `arm64-el0-timebase-fasttrap.patch` (prefer erhai's EL0 fast-trap) |
| `vfs-union-below-walk.patch` | `等价` | W1 | Low | Union lower walk optimization |
| `vfs-union-readdir-report.patch` | `等价` | W1 | Low | Silences union readdir console spam |
| `vmwait-vnode-pager-peek-name.patch` | `不适用` | — | — | Diagnostic helper |
| `window-memory-excluded-ranges.patch` | `等价` | W1 | Low | Covered by our dynamic memory patches |
| `window-outside-memory-adoption.patch` | `已有` | W1 | Low | Covered by `local/feat-macos-DRAM-outside-the-kernel-s-window-becomes-VM-memor.patch` |
| `xnuconfig-macos-idle-compressor.patch` | `改写后移植` | W3 | Med | See §2a (reserve scaling already `已有`; only idle compressor thread is new) |
| `xnuconfig-macos-memorystatus-policy.patch` | `不适用` | — | — | See §2a (`CONFIG_JETSAM=0`) |
| `xnuconfig-macos-pageout-balance.patch` | `不适用` | — | — | See §2a (`CONFIG_JETSAM=0`) |
| `xnuconfig-timebase-trap-count.patch` | `不适用` | — | — | Diagnostic counter |
| `xnuconfig-work-interval-counters.patch` | `直接移植` | W2 | Low | See §2a |

---

## 3. Adreno740 (`0bd6c5e`, unshallowed)

Verified directly against our `drivers/soc/gpu/drivers/Adreno740/` and `ORIGIN.toml`:

| Item | Summary | Class | Wave | Risk | Evidence in Local Tree |
| :--- | :--- | :---: | :---: | :---: | :--- |
| **PR `#37`** (`fabdf17`, 6 commits) | Opt-in WB-IS client import coherence, two-phase unlocked retire `dc civac`, WC probe (`NativeAdrenoMapFlagRequireUncached`), sched hook | `已有` | W1 | Low | `ORIGIN.toml` lists `"PR 37 coherent imports and two-stage retirement"` as ported; `NativeAdrenoMapFlagRequireUncached` present in `NativeAdrenoABI.h` & `NativeAdrenoUserClient.cpp`. `gpu_render_sched` (PR 39) is explicitly excluded in `ORIGIN.toml`. |
| `1b48524` | Export submit count, GPU render sched hook, default `impw-seed-skip=2`, 1.2ms Ring 1 min slice | `已有` | W1 | Low | Part of PR `#37` (`fabdf17`); sched hook excluded per `ORIGIN.toml`. |
| `60668d7` | Batch physical cache maintenance spans & fallback fence retirements | `已有` | W1 | Low | `maintainPhysicalBatch()` (`kMaxBatchBytes=64*4096`) present in `NativeAdrenoCpu.cpp:157-209`. |
| `503076c` | Physical page index for O(pages) import alias preflight | `已有` | W1 | Low | `NativeAdrenoPhysPageIndex.h` present; `ORIGIN.toml` lists PR 36 as ported. |
| `0da8407` | Fix idle-ring preemption switch timeout (`idleStuck()`, `now > trigger_us_`, `releaseKeepalive()` barrier) & tunable 20ms aging | `直接移植` | W2 | Low | `idleStuck()` and `restoreWptr()` are **absent** from our `NativeAdrenoPreempt.cpp` / `NativeAdrenoRing.cpp`. |
| `1876c27` | Eliminate 12 KiB kernel stack temporaries in `submit`/`release`/`submitManifest` | `已有` | W1 | Low | `NativeAdrenoUserClient::submitManifest()` already uses member array `manifest_accesses_[i]` (`NativeAdrenoUserClient.cpp:526`). |
| `88241fa` | GPU access fault no longer fails other AS; clear SMMU global fault status (`sGFSR` `0x48`) in `endFault()` | `改写后移植` | W2 | Low | Our `NativeAdrenoVm.cpp:130,197` already handles transient CB0 faults (PR 38). Worth adding the `sGFSR` (`0x48`) global fault clear + counter in `NativeAdrenoGpuContext::endFault()`. |
| `4afa955` | Keep GPU usable after one process AS fails (shared buffers stay in use) | `等价` | W1 | Low | `NativeAdrenoVm.cpp:159` already skips quarantine when `mappings_[i].shared` is set. |
| `b3244e0` | Export `native_adreno_both_rings_fences` for dual-ring DPU sync (23 LOC) | `直接移植` | W2 | Low | Absent from our `drivers/soc/gpu/drivers/Adreno740/`. Small, clean ABI export if DPU wants unified dual-ring fence visibility. |

---

## 4. Recommended Wave 2 Low-Risk Batch List

Ordered by payoff-to-risk ratio (all `Low` risk except `cshash-native4k-parallel` which is `Med` but high boot-time win):

1. **Kernel hygiene & telemetry batch (very low risk):**
   - erhai `d2bca96` (`vm-build-the-footprint_suspend-sysctls-only-in-DEBUG-kernels.patch`) — silences speech AU spam.
   - erhai `codesign-pass-exec-and-the-caller-in-launch-constraint-data.patch` — 26C62+ AMFI symbol readiness.
   - UniXNU `host-vm-stats-count-ratelimit.patch` — silences `sysmond` log spam.
   - UniXNU `native-ktrace-bg-policy.patch` — stops background `tailspind` kdebug/kperf overhead.
   - UniXNU `xnuconfig-work-interval-counters.patch` — zero-risk `sysctl kern.work_interval_stats`.
   - UniXNU `cshash-native4k-stats.patch` — zero-risk CS hash cost baseline before parallelizing.
2. **Scheduler & memory headroom batch:**
   - UniXNU `arm64-connectivity-tg-isolation.patch` — ABI-safe strict timers for WiFi/BT/audio/network daemons.
   - UniXNU `macos-4k-zone-va-budget.patch` — verify against `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch` and bump `ZONE_MAP_VA_SIZE` to 16 GiB.
   - UniXNU `macos-perf-strip-dev-overhead.patch` — strip `iokitstats`/`iotracking`/`lock_stats`/`iotrace` from DEV config.
   - UniXNU `memwired-booter-size-accounting.patch` — fix wrapped `VM_KERN_COUNT_BOOT_STOLEN`.
   - UniXNU `macos-locationd-state-deadlock.patch` — prevent `locationd` deadlock.
3. **Adreno740 small fixes batch:**
   - Adreno740 `0da8407` — `idleStuck()` + `now > trigger_us_` guard + `releaseKeepalive()` barrier.
   - Adreno740 `b3244e0` — `native_adreno_both_rings_fences` export (23 LOC).
   - Adreno740 `88241fa` (delta only) — `sGFSR` (`0x48`) clear in `endFault()`.
4. **SM8635 Display / UFS / Boot / Userland quick wins:**
   - erhai `f083c8b` — FrameInfo keys & classic notifications (`MTL_HUD_ENABLED=1` FPS fix).
   - erhai `af3d273` — UFS 150 ms Auto-Hibern8 default + `UHES`/`UHXS` recovery.
   - erhai `a1ee076` — `SmmuAsid.h` per-bank ASID collision check.
   - erhai `b4acdf4` (adapted to SM8635 topology/clocks) — ADT CPU cluster/core/L2/clock properties.
   - erhai `7e91e2a` + `e41017e` (policy merge) — restore `com.apple.campo` for Spotlight + still Mac Blue wallpaper.
   - erhai `48a2484` + `9a63df6` (verify QSEED version) — exact split-pipe source range + separable LUTs.
5. **Follow-up medium-risk W2 items (after telemetry baseline):**
   - erhai `397ba24` (`arm64-el0-timebase-fasttrap.patch`, coordinate with `wt/ux1-timebase`).
   - UniXNU `cshash-native4k-parallel.patch` (measure boot speedup against `cshash-native4k-stats`).
   - erhai `local/arm64-keep-a-cpuidle-level-through-pending-wakeups-drop-it-o.patch` & `local/arm64-honour-a-driver-s-sleep-cancel-without-a-boot-argument.patch` (adapt onto `piano_pm.c`).
