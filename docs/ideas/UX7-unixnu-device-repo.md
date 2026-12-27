<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# UX7: Evaluation of Restructuring `muyu` as a UniXNU Device Repository

> **Scope & Evidence Notice**: Timeboxed offline architectural evaluation conducted on branch `wt/ux7-unixnu-eval` (base `bc380fa`). All findings are derived from direct inspection of `~/muyu-ref/UniXNU` (`733ec93`), `~/muyu-ref/UniXNU-sm8550-common` (`507be68`), `~/muyu-ref/UniXNU-sheng` (`b33607a`), this repository, and offline `unixnu` CLI dry-runs executed strictly inside `/tmp/unixnu-ux7-eval` (cleaned up afterward). No workspace repo files outside this document were modified; no network fetches, device commands, or flashing operations were performed.

## Executive Verdict: **NO-GO** (Defer Full Restructuring)

**Do NOT restructure `xiaomipad7pro-macos` into a thin UniXNU device repo + `UniXNU-sm8635-common` against UniXNU `733ec93` right now.**

The 3-layer `UniXNU` schema v2 metadata model works cleanly on paper (verified offline with `unixnu status`, `defconfig`, and `release --check --no-deps`), **but** full migration fails on four hard blockers today:

1. **Closed component catalog (`components.py`)**: Every component in `[components] include` must exist in `UniXNU/components.toml`; SM8635/muyu components (`Adreno735`, DPU 10.x, EPSS 3-domain `MuyuThermal`, `MuyuUfs`, AW88261 audio, KTZ8866 backlight, NT36532E 60×40) are rejected with `unixnu: unknown component: <ID>`.
2. **Non-offline, non-containerized build driver**: `unixnu build kernel` unconditionally runs `git submodule update` before compilation and expects host LLVM/LLD or `/opt/unixnu-linux`, clashing with `muyu`'s reproducible `--network none` Docker build (`gunyahvm-macos-kit-build:97028a05676ac1f6`, `SOURCE_DATE_EPOCH`, `ZERO_AR_DATE`).
3. **Deep patch & ABI divergence**: `muyu` carries 164 active XNU patches (`49 droidvm + 3 veil + 0 platform + 23 sm8750 + 89 local`; 3 extra `platform` `.patch` files sit on disk unused = 167 total) on a 4 KiB CPU baseline (`vmm-present=0`, `erhai`-lineage boot/memory layout), whereas `UniXNU` (`733ec93`) layers `95 arch + 76 os` patches tuned for hybrid 16 KiB CPU + `vmm-present=1` + `SHENGESP`/`uefi-chunks`.
4. **Zero native support for `erhai` productization lineage**: UniXNU core provides no abstraction for `boot/stage0/muyu_guard.{h,c}` + AVB footer + PMIC `SDAM2` guard + `BOOT.PREV.BIN` + `boot-healthy`, `firmware/boot-manager/`, the `s2idle` / `xo.lvl` / BCM / RTC-alarm WDT sleep stack, or `Project Overlay` (`image/trust_gate.py`).

**Estimated full migration effort**: **6–10 engineering weeks** (plus **2–3 weeks/quarter** ongoing rebase/dual-track overhead if out-of-tree components remain outside upstream `components.toml`), with high regression risk and no immediate user-facing payoff.

**Recommended alternative (GO — low-cost alignment)**: Keep the monorepo build intact, preserve our existing `drivers/{common,soc,board/muyu}/` separation, selectively cherry-pick individual UniXNU/upstream fixes (e.g., `macos-swapin-io-priority.patch`), and re-evaluate migration only after `muyu` closes pure-RAM closeout, hybrid 16 KiB boot (M1–M5), Stage 0/AVB, and `s2idle` — **and** after `UniXNU` supports external component catalogs and offline/hermetic builds.

---

## 1. Reference Architecture vs. Current `muyu` Layout

### 1.1 Reference Snapshot Inspected

| Repository | Commit | Role | Key Files Inspected |
| --- | --- | --- | --- |
| `UniXNU` | `733ec93` | Core CLI, catalog, OS/arch profiles, shared XNU patches | `components.toml` (647 lines), `feeds.toml`, `unixnu`, `scripts/unixnu/{cli,components,feeds,kernel,pipeline}.py`, `profiles/os/macos-27.3-26C5035r/profile.toml`, `profiles/arch/{arm64,arm64e}/profile.toml`, `examples/device/` |
| `UniXNU-sm8550-common` | `507be68` | SoC layer (Kalama) | `soc.toml`, `README.md`, `configs/sm8550.config`, `patches/xnu-12377/series`, `kits/Sm8550Platform/{dpu,ipc}/` |
| `UniXNU-sheng` | `b33607a` | Thin device repo (Xiaomi Pad 6S Pro) | `board.toml` (416 lines), `feeds.toml`, `unixnu.lock`, `configs/sheng_macos_defconfig`, `patches/xnu-12377/` (27 patches) |
| `xiaomipad7pro-macos` (`muyu`) | `bc380fa` | Self-contained monorepo (Xiaomi Pad 7 Pro, SM8635 `cliffs`) | `boards/muyu/{board.toml,sm8635.dtsi,muyu.dts}`, `drivers/{common,soc,board/muyu}/`, `kernel/patches/xnu-12377.121.6/`, `tools/build`, `pins/*.lock.toml`, `docs/unixnu-device-record-draft.toml` |

> Note: `muyu`'s [pins/firmware.lock.toml](../../pins/firmware.lock.toml) currently pins `UniXNU` at `47657585ad2b357de7d544e7bd94057d0cef6c13` strictly as a source dependency for EDK2/DarwinBoot staging in `tools/build`, not for the `unixnu` CLI or XNU patch stack.

### 1.2 Proposed 3-Layer Target Architecture

```mermaid
flowchart TB
    subgraph Core["Layer 1: UniXNU Core (733ec93)"]
        direction LR
        CLI["unixnu CLI\n(scripts/unixnu/*.py)"]
        CAT["components.toml\n(CLOSED catalog)"]
        OS["profiles/os/macos-27.3-26C5035r\n(76 OS patches + macos.config)"]
        ARCH["profiles/arch/arm64e\n(95 arch patches + common.config)"]
        FEED["feeds.toml\n(xnu, edk2, lib*, corecrypto)"]
    end

    subgraph SoC["Layer 2: New UniXNU-sm8635-common (NOT yet existing)"]
        direction LR
        SOCTOML["soc.toml + configs/sm8635.config\n+ dts/sm8635.dtsi"]
        GPU["Adreno 735 (gen7_11_0)\nGMU/GPUCC/SMMU (not A740)"]
        DPU["SM8635 DPU 10.x\nDISP_CC + dual DSI v2.8"]
        EPSS["EPSS 3-domain DVFS\n(3xA520 + 4xA720 + 1xX4, srb=1)"]
        UFS["SM8635 UFS 4.0\n(0x01d84000, stream 0x60)"]
        IPC["IPC / Video / RPMh / LLCC v50\n(apps_rsc drv-2 0x17a20000)"]
    end

    subgraph Dev["Layer 3: Thin UniXNU-muyu Device Repo"]
        direction LR
        BOARD["board.toml + feeds.toml\n+ unixnu.lock + porting.toml"]
        PANEL["CSOT O81 3200x2136\ndual KTZ8866 backlight"]
        TOUCH["NT36532E 60x40 SPI\n+ 4x AW88261 + WCD939x"]
        MEM["8/12 GB memory map\nramoops@0xa7000000, splash@0xe3940000"]
        GPT["256 GB UFS GPT\n31 protected stock partitions"]
    end

    subgraph Erhai["Out-of-Model Productization (erhai lineage)"]
        direction LR
        STAGE0["boot/stage0/muyu_guard\nAVB footer + SDAM2 + BOOT.PREV.BIN"]
        BM["firmware/boot-manager/\n+ boot-healthy daemon"]
        SLEEP["s2idle / xo.lvl / BCM / RTC-alarm WDT\n(18 synced + 8 unsynced patches)"]
        OVERLAY["Project Overlay + trust_gate.py\n+ Docker --network none build"]
    end

    Core --> SoC
    SoC --> Dev
    Erhai -. "no UniXNU slot today" .-> Dev
```

### 1.3 Patch & Component Layering Comparison (`macos-27.3-26C5035r`)

| Metric | `UniXNU-sheng` (`macos-27`) | `muyu` Synthetic 3-Layer Test | `muyu` Current Monorepo |
| --- | ---: | ---: | ---: |
| `arch` patches | 95 | 95 | (merged into flat series: 49 `droidvm`, 3 `veil`, 0 `platform` active / 3 on disk, 23 `sm8750`, 89 `local`) |
| `soc` patches | 2 | 0 (placeholder) | — |
| `os` patches | 76 | 76 | — |
| `device` patches | 27 | 0 (placeholder) | — |
| **Total active patches** | **200** (`ipados-27`: 127) | **171** | **164** in `series` (167 `.patch` files on disk) |
| Catalog components | 25 (19 `base`, 11 `device`, 1 `soc`, 9 `git`, 1 local) | 9 (core-only subset) | Monorepo `drivers/{common,soc,board/muyu}/` |
| Build isolation | Host Python 3.11+ / Homebrew LLVM or `/opt/unixnu-linux` | Same | Pinned Docker `linux/amd64`, `--network none`, deterministic timestamps |

---

## 2. Offline Dry-Run Results (`unixnu` CLI in `/tmp`)

All CLI experiments ran against `~/muyu-ref/UniXNU/unixnu` (`733ec93`) with `--out /tmp/unixnu-ux7-eval/...` (removed after testing).

| Command | Target | Exit | Observed Result |
| --- | --- | ---: | --- |
| `unixnu status --json --os macos-27 --local-module soc:sm8550=...` | `UniXNU-sheng` | `0` | Resolved 4 layers (`arm64e`, `sm8550`, `macos-27.3-26C5035r`, `sheng`), 25 components, 41 modules, **200 patches** (`95/2/76/27`). |
| `unixnu status --json --os 27 --local-module soc:sm8550=...` | `UniXNU-sheng` | `0` | Resolved **127 patches** (`95/2/3/27`). |
| `unixnu status` | Raw `muyu` worktree | `1` | `unixnu: <repo> has no board.toml`. |
| `unixnu status --local-module soc:sm8635=...` | Synthetic `UniXNU-sm8635-common` + `UniXNU-muyu` | `0` | Resolved 3 layers + 9 core catalog components + 171 patches cleanly (no network needed). |
| `unixnu defconfig muyu_macos_defconfig` | Synthetic 3-layer | `0` | Merged `arch:configs/common.config`, `soc:configs/sm8635.config`, `os:configs/macos.config`, and `muyu_macos_defconfig` into `.config`. |
| `unixnu release --check --no-deps` | Synthetic 3-layer | `0` | Completed preflight + listed 171 patches (`check done: 171 patches, configuration muyu_macos_defconfig, OS macos-27.3-26C5035r`). |
| `unixnu status` (with `Adreno735` added to `components.include`) | Synthetic 3-layer | `1` | **`unixnu: unknown component: Adreno735`** — proves hard lock-in to `UniXNU/components.toml`. |
| `unixnu build kernel` (proxy blocked, offline env) | Synthetic 3-layer | `1` | Failed inside `feeds.update_submodules()` trying to clone `GopFramebuffer`, `NativeIOA2Audio`, `NativeMetal`, `QcomBaseband` from GitHub. |

**Key takeaway from the dry-run**:
- Metadata/config resolution (`status`, `defconfig`, `release --check --no-deps`) works purely offline with a local `--local-module soc:sm8635=...` override.
- **No actual build step (`tree` / `build kernel`) can run offline** in `UniXNU` `733ec93` without first pre-populating every submodule/git source or patching `cli.py:prepare()`.

Also verified in `~/muyu-ref/UniXNU`: 16+ driver submodules are only partially populated (`ArmCpu`, `ArmDTPlatform`, `Adreno740`, `DarwinBoot` have 1 entry; `NativeMetal` and `GopFramebuffer` have 0 entries), and `python3` < 3.11 fails immediately with `ModuleNotFoundError: No module named 'tomllib'`.

---

## 3. Detailed Gap Matrix (`UniXNU` vs. `SM8635` / `muyu`)

### 3.1 SoC & Hardware Layer (`UniXNU-sm8550-common` vs. Required `UniXNU-sm8635-common`)

| Subsystem | `UniXNU-sm8550-common` (`507be68`) | `muyu` / SM8635 (`cliffs`) | Reusable? | Effort |
| --- | --- | --- | --- | --- |
| **GPU & GMU** | Adreno 740 (`Adreno740`, `ShengGmu*`, `ShengGpuSmmu*`, `NativeMetal` targeting A740) | Adreno 735 (`gen7_11_0`, `0x43030b00`, GMU `0x070b0000`, `gpu@0x03d00000`, `gmu@0x03d68000`, `gpucc@0x03d90000`, `smmu@0x03da0000`, 11 OPPs 255–1100 MHz, `gen71100_*` fw) | **Partial** (`AdrenoPM4`/HFI concepts; **must rewrite** GMU/GPUCC/SMMU/chip params) | 1.5–2 wk |
| **Display / DPU** | DPU 9.0 (`Sm8550Dpu9Catalog.h`: `VIG0..3`, `DMA0..5`, `CTL0..3`, single `WB_2`, `UBWC 4.0`, SM8550 `DISP_CC`) | SM8635 DPU 10.x (`DpuHw.h`: `qcom,cliffs-dispcc`, dual DSI `v2.8` @ `0x0ae94000/96000`, `dsi-phy-v5.2`, `apps_smmu` stream `0x1c00`, `regdma@0x0af80000`, CSOT O81 3200×2136) | **Partial** (catalog structure; registers, dual-DSI, `dispcc`, UBWC/flip paths differ; hw cursor disabled due to underrun) | 1–1.5 wk |
| **CPU / EPSS DVFS** | SM8550 topology + `sheng` `cpufreq=4` | 3× Cortex-A520 + 4× Cortex-A720 + 1× Cortex-X4 (`19.2 MHz` timebase); 3-domain EPSS (`0x17d91000/2000/3000`, `dom1`/`dom2` shared APC1 rail `srb=0x1`); `MuyuThermal` | **No** (register layout & coupling differ; `sched_perfcontrol` v5 not yet wired) | 0.5–1 wk |
| **UFS Storage** | `ShengUfs` (SM8550 clocks/SMMU + `sheng` userdata LBA layout) | `ufshc@0x01d84000`, `gcc_ufs_block=0x77000`, `gcc_ufs_mem_phy_block=0x9e000`, `apps_smmu` stream `0x60`, GIC SPI 265, UFS 4.0 256 GB GPT | **Partial** (core transport; clocks/SMMU/GPT layout differ) | 0.5 wk |
| **Memory Map & Boot** | `sheng`: 6 GiB universal window (`0x180000000`), `splash@0xb8000000` (43 MiB), 16 KiB hybrid default | `ramoops@0xa7000000` (1 MiB console + 3 MiB `muyuPkg` FD), `splash@0xe3940000` (43 MiB), 12 GB top reserve `0xafff00000..0xb00000000`, 8/12 GB dynamic FDT map, 4 KiB CPU default | **No** (board/SoC specific; `boot/darwin/muyu/` already owns dynamic map) | 0.5 wk |
| **Audio** | `NativeIOA2Audio` (iPadOS) / Mode B Dolby DAP + 6× CS35L43 I2S (`sheng`) / TFA9874 (`xigua`) | 4× AW88261 (`0x2113`, I2C `0x34..0x37`, TDM `LPAIF_VA`) + WCD939x mic/capture + `apps_smmu` SIDs `0x1001/1081/1061` | **Partial** (`QcomGlink`/`Gpr`/`AudioReach` primitives only) | 0.5–1 wk |
| **Video (Iris VPU)** | `QcomIris` (SM8550 Iris, `sheng`-verified) | `qcom,cliffs-vidc` (`PROD_IRIS3_2P`, `vpu30_2v.mbn`, PAS 9, `0x0aa00000`, `videocc@0x0aaf0000`, streams `0x1940/0x1947`) | **Partial** (core HFI protocol; clocks/GDSC/fw differ; `videocc` shift TODOs open) | 0.5 wk |
| **Wi-Fi / BT** | `Ath12kWifi` + `QcaBluetooth` (WCN7850) | WCN7850 (`kiwi_v2`, PCIe0 `17cb:1107`, QUP1 SE2 UART `0x888000`, 9 PMIC rails, `GPIO80` = `WLAN SW_CTRL`); manual join verified, auto-join unstable | **High conceptual overlap**, but `muyu`'s runtime loader reads directly from `modem_a` FAT via `NativeUfs` | 0.5–1 wk |
| **RPMh / Sleep / PM** | Minimal (`sheng-platform-power.patch`, `sleep-disabled=1`) | `apps_rsc drv-2 @ 0x17a20000`, `LLCC v50 @ 0x25800000`, `spmi@0x0c400000` (arbiter v7), `tsens-v2` (35 channels), 18 synced + 8 missing `erhai` `s2idle` patches | **No** (`UniXNU-sm8550-common` lacks `erhai`-class `s2idle`/BCM/`xo.lvl`/RTC-WDT stack) | 1–2 wk |

### 3.2 Build System, Tooling & Schema Gaps

| Dimension | `UniXNU` (`733ec93`) | `muyu` Current Repo | Gap / Friction |
| --- | --- | --- | --- |
| **Component registry** | Closed `UniXNU/components.toml`; `official_alias()` restricted to `github.com/unixnu/*` | Self-contained `drivers/` tree (`board/muyu`, `soc`, `common`) | **Hard blocker**: requires upstream PRs per component or maintaining a forked `UniXNU` core. |
| **Hermetic/offline build** | `prepare()` runs `git submodule update` unconditionally; host LLVM/LLD or `/opt/unixnu-linux` | Pinned `linux/amd64` Docker `--network none`, SHA-256 locks in `pins/*.lock.toml`, compile cache | **Hard blocker**: loses byte-reproducible offline CI and Docker hermeticity unless `cli.py` is bypassed/patched. |
| **Kernel patch stack** | 4-layer `series` (`95 arch + 2 soc + 76 os + 27 device` on `sheng` macOS 27) | Flat 164-entry `series` (`49 droidvm + 3 veil + 0 platform [3 on disk] + 23 sm8750 + 89 local`) | **Major effort**: de-duplicating & re-basing 164 patches onto `UniXNU`'s 171 `arch+os` patches without regressing 120 fps UBWC / A735 / VM behavior. |
| **Page-size default** | Hybrid `16 KiB` CPU + `4 KiB` GPU (`CONFIG_XNU_ARM64_16K_PAGES=y`) | `4 KiB` CPU (`16 KiB` only probed via `ID_AA64MMFR0_EL1` `TGran16=1`, Stage M0 host-tested) | Must keep `4k` defconfig default until Stage M1–M5 pass hardware verification. |
| **`vmm-present` & ADT** | `vmm-present=1` + QuartzCore text fixups | `vmm-present=0`, `lp-sip0=10`, `mac-address-wifi0` runtime override | Semantic drift requires re-auditing QuartzCore / `WindowServer` / `fairplay` behavior. |
| **Boot image & ESP** | `SHENGESP` / `header_version=4` / `embed_ramdisk_in_kernel=true` / `uefi-chunks` | `muyu.fd` (`0xa7100000`, 3 MiB) + `ramoops` (`0xa7000000`, 1 MiB) + `macos_esp`/`macos_root`/`macos_data` | Incompatible flash/boot contract with `erhai` lineage & `muyu` fastboot workflow. |
| **Device record / schema** | `board.toml` v2 + `porting.toml` (321 KB on `sheng`) + `unixnu.lock` | `boards/muyu/board.toml` + `porting.toml` (75 KB) + `docs/unixnu-device-record-draft.toml` | Low friction: draft record already sanitized; aligns cleanly once upstream schema freezes. |

---

## 4. Coexistence with `erhai` Productization Pieces

`UniXNU` (`733ec93`) is designed primarily around single-board bring-up (`fastboot boot`/`flash boot_a`, `SHENGESP`, `boot-args` under 1000 B). `muyu`'s roadmap inherits several critical productization modules from `erhai` (`onepluspad-2pro-macos`) that **have no home in UniXNU core today**:

1. **Installer & GPT Safety Contract**: `boards/muyu/board.toml` protects all 31 stock Android partitions (`switch..super`, LBA `6..2961407`). `UniXNU` expects a simpler `[userdata]` `first_lba`/`last_lba` pair. Wrapping `UniXNU` would still require keeping our custom installer and partition verifier out-of-band.
2. **Stage 0 + AVB Footer + Boot Menu + `boot-healthy`**: `boot/stage0/muyu_guard.{h,c}`, `firmware/boot-manager/`, `BOOT.PREV.BIN` atomic rollback, PMIC `SDAM2` paired attempt counters, and `org.muyu.boot-healthy` have no hook in `UniXNU/scripts/unixnu/pipeline.py` or `payload.py`. (`muyu`'s `boot_a` remains stock Android today; Stage 0 is host-only prototype.)
3. **`s2idle` / Power Management Lineage**: `muyu` already synced 18 of 25 `erhai` sleep patches and tracks 8 missing ones (`xo.lvl`, BCM withdrawal, RTC-alarm Gunyah WDT, sleep-cancel, cpuidle). `UniXNU-sm8550-common` does **not** carry an equivalent unified RPMh/PDC/SoCCP/RTC-WDT engine; migrating would force us to maintain all 25+ patches inside `device:patches/xnu-12377/` anyway, defeating the "thin device repo" benefit.
4. **Wi-Fi / DVFS / Project Overlay Lineage**:
   - `userland/wifi-services/` (`piano-airportd-kick`, `piano-wifi-join`) and `NativeUfs`-direct `modem_a` firmware loading diverge from `UniXNU-sheng`'s `build-wifi-userspace.py` staging.
   - `MuyuThermal` (EPSS 3-domain, `srb=1`, future `sched_perfcontrol` v5) has no SM8550 equivalent.
   - `image/trust_gate.py` + `Project Overlay` (`overlay-manifest.json`, full Mach-O `MACHINV1` trustcache gate) has no direct counterpart in `UniXNU`'s `runtime.py` (`data-seed-v3`).

---

## 5. Phased Migration Plan & Effort Estimate (If Revisited Later)

Should `UniXNU` add external component catalogs and offline builds **and** `muyu` finish its active bring-up milestones, migration should proceed in 5 gated phases:

| Phase | Scope | Prerequisite | Effort |
| --- | --- | --- | ---: |
| **M0: Upstream Enablers** | PRs to `UniXNU`: external/local component catalog override, `--offline` build flag skipping `update_submodules()`, and container toolchain wrapper hook | Coordination with UniXNU maintainers | 1–1.5 wk |
| **M1: Create `UniXNU-sm8635-common`** | Extract `sm8635.dtsi`, `soc.toml`, `configs/sm8635.config`, Adreno 735 GMU/SMMU kit, DPU 10.x catalog (`DpuHw.h`), EPSS 3-domain DVFS, UFS `0x01d84000`, `LLCC v50` / `apps_rsc drv-2` | M0 + verified `s2idle` constants (S1) | 2–3 wk |
| **M2: Patch Rebase & Parity** | Diff `muyu`'s 164 active patches against `UniXNU`'s `95 arch + 76 os` patches; drop duplicates, move SoC patches to `sm8635-common`, keep board/erhai patches in `device:patches/xnu-12377/` | M1 + pure-RAM baseline parity | 2–3 wk |
| **M3: Thin `muyu` Device Repo & Board Drivers** | Wire `board.toml` v2, `feeds.toml`, `unixnu.lock`, `porting.toml`, CSOT O81, dual KTZ8866, NT36532E 60×40, 4× AW88261 + WCD939x, dynamic 8/12 GB memory map | M2 + host unit tests passing | 1–1.5 wk |
| **M4: Productization Coexistence Layer** | Re-integrate Stage 0/AVB, `boot-manager`, `Project Overlay` (`trust_gate.py`), and `erhai` installer as post-build packaging wrappers over `unixnu` outputs | M3 + Stage 0 hardware approval | 1–1.5 wk |
| **Total** | | | **7–10.5 wk** (realistically **6–10 wk**) |

---

## 6. Key Risks

| Risk | Severity | Impact | Mitigation |
| --- | --- | --- | --- |
| **Fork drift on `UniXNU` core** | High | Without upstream `components.toml` & `--offline` support, we inherit a permanent fork of `UniXNU` core | Refuse migration until upstream accepts external component manifests |
| **Regression of verified 120 fps / A735 / VM baseline** | High | Re-basing 164 patches onto `95 arch + 76 os` risks silent regressions in UBWC zero-copy flips, `NativeAdrenoMetalV2`, and 4 KiB compressor tuning | Require automated A/B parity gates (FrameTrace, DBGC, `test-host.sh`) before cutting over |
| **Loss of reproducible Docker builds** | High | `UniXNU` assumes host toolchains and live GitHub access; breaks offline CI and SHA-256 build stamps | Keep `tools/build` Docker pipeline authoritative until `UniXNU` wraps containerized builds |
| **Cross-SoC magic-number contamination** | High | Borrowing `UniXNU-sm8550-common` constants (`ShengGmu*`, DPU 9.0, `dispcc`, `apps_rsc`, `SDAM2`) risks hangs or bricking | Keep SM8635 hardware headers strictly isolated and live-FDT verified |
| **Schedule distraction from product milestones** | Medium | 6–10 wk refactor yields zero new hardware capability while pure-RAM closeout, 16 KiB M1–M5, `s2idle`, and `26C62` wait | Execute NO-GO now; do only zero-lock-in alignment below |

---

## 7. Actionable Next Steps (Low-Cost Alignment Under NO-GO)

1. **Keep `xiaomipad7pro-macos` as the authoritative monorepo and Docker builder**; do **not** create `UniXNU-sm8635-common` yet.
2. **Maintain clean internal 3-layer boundaries**: keep `drivers/common/` (portable), `drivers/soc/` (SM8635 `cliffs`), and `drivers/board/muyu/` (`muyu`-only) strictly separated so a future split remains mechanical.
3. **Cherry-pick high-ROI upstream patches individually**: track `UniXNU` `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/` (already audited in [UPSTREAM-PATCH-GAP.md](../archive/UPSTREAM-PATCH-GAP.md), e.g., `macos-swapin-io-priority.patch`).
4. **Keep `docs/unixnu-device-record-draft.toml` current** and submit it as an informational/registry record upstream only after `ram_closeout_accepted = true`.
5. **Re-open this evaluation** once both triggers hold: (a) `muyu` completes pure-RAM closeout + 16 KiB hybrid boot + `s2idle` S1–S3, and (b) `UniXNU` ships external component catalog + offline build support.
