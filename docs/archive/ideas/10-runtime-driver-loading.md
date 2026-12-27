<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #10 — Runtime Driver Loading Feasibility Analysis

> **Status**: Feasibility analysis only. **No kernel or driver code modified.**

## Verdict

- **AuxKC (W6-3, boot-time secondary kernel collection)**: **GO** — best balance of iteration speed, safety, and compatibility with our custom EL1 XNU.
- **Full runtime kext loading (`kextload` / `kmutil` / dynamic `OSKext`)**: **NO-GO** — high kernel risk and complexity with poor ROI compared to AuxKC + W7 DevProxy.
- **DriverKit (`.dext`)**: **NO-GO for SoC drivers** (defer; only consider later for simple USB/HID peripherals).
- **KDK-free out-of-tree prelinking**: **GO (as build tooling for AuxKC)** — builds naturally on existing `tools/build-support/kdk-headers.py` and `collection.py`.

---

## 1. How `muyu` Currently Links Kexts

From [`tools/build-support/collection.py`](../../../tools/build-support/collection.py):

- All **25 native modules** (`ARMPlatformStandIn`, `NativeUfs`, `PianoDpu`, `NativeGopDisplay`, `MuyuGpu`, `PianoVideo`, `PianoWifi`, `Sm8750Bluetooth`, etc.) are **statically linked into a single monolithic `kernelcollection.bin`** via `k27/kc-build273-piano.py` + `k273/compact-kc-linkedit.py`.
- Link-time invariants enforced by `collection.py`:
  1. `sandbox_sysctlbyname_slot()` and `amfi_page_shift_slot()` perform **direct chained-pointer rebinding** inside `com.apple.security.sandbox` and AMFI ([L60-L76](../../../tools/build-support/collection.py#L60-L76), [L226-L237](../../../tools/build-support/collection.py#L226-L237)).
  2. `readback()` verifies zero missing `OSBundleLibraries` and **zero overlapping VA segments** across all bundles ([L79-L99](../../../tools/build-support/collection.py#L79-L99)).
  3. As noted in [`docs/DISABLED-JOBS-AND-ECOSYSTEM-PLAN.md`](../../plans/DISABLED-JOBS-AND-ECOSYSTEM-PLAN.md#L145-L148), this repo does **not** yet have upstream's `collection.py:evict()` segment-relocation pass.

Every single-line change to a driver currently requires rebuilding and re-packing `kernelcollection.bin` + `BOOT.BIN` (and rebooting).

## 2. Approach Comparison Matrix

| Approach | How It Works | Custom EL1 XNU Fit | Iteration Speed | Effort | Risk | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| **AuxKC (W6-3)** | Secondary prelinked Mach-O collection loaded at boot alongside immutable base KC (Apple `MH_FILESET` split) | **Strong** — reuses existing `fileset_kc` / `kc-build273-piano.py` logic; keeps chained-pointer rebinds in base KC | **Fast** — rebuild only board/dev kext slice, no full base KC relink | **Medium** (1–2 weeks) | **Low–Medium** (deterministic boot-time layout check) | **GO** |
| **Runtime `kextload` / `kmutil`** | Userspace daemon triggers XNU `OSKext` dynamic Mach-O loading, symbol binding, and executable page allocation at runtime | **Poor** — requires live kernel KPI export table, `OSKext` loading path unblocked, AMFI/SIP/TXM-style signing bypass, RW→RX kernel page mapping on 4K/mixed16K EL1, and clean `IOService::stop()`/`terminate()` for unload | Very fast *if* it never panics | **High** (4–8+ weeks) | **High** (kernel memory fragmentation, dangling locks/IRQs, silent ABI drift with `26C5035r` base KC) | **NO-GO** |
| **DriverKit (`.dext`)** | Userspace driver host (`IOUserServer`) communicating with kernel via Mach IPC | **Poor for SoC** — lacks arbitrary MMIO/GIC/SMMU/SCM/PMIC access without custom kernel entitlements & nub families; IPC overhead hurts DPU/GPU | Fast (userspace restart) | **High** (for SoC hardware); Low (for standard USB/HID class devices) | **Low** (sandboxed crashes) | **NO-GO** (SoC) / Defer (USB/HID) |
| **KDK-free AuxKC prelink** | Compile kexts using extracted headers ([`kdk-headers.py`](../../../tools/build-support/kdk-headers.py)) and prelink against base KC symbol map | **Strong** — matches our existing CI/container flow without needing Apple KDK installs | Fast (same as AuxKC) | **Low** (incremental on W6-3) | **Low** | **GO** (enables W6-3) |

## 3. Why Runtime `kextload` Is a NO-GO Right Now

1. **No production need**: End users never hot-load third-party SoC kexts. The only motivation is **developer edit-compile-test turnaround**.
2. **Better alternatives already planned**:
   - **W7 DevProxy** lets developers probe MMIO/I2C/SPI/DCS registers from userspace with zero reboot.
   - **W6-3 AuxKC** decouples fast-changing board/feature kexts from the large Apple base KC (`desktop_collection.bin`), cutting rebuild/staging time dramatically without touching runtime XNU memory/execution permissions.
3. **Custom EL1 XNU fragility**: Our kernel boots with `4 KiB` (moving toward `mixed16k` Stage M1) and relies on build-time chained-pointer rebinds and `compact-kc-linkedit.py`. Enabling live executable kext allocation and symbol patching in-kernel adds a large attack/bug surface directly in the EL1 boot path.

## 4. Recommended Path

1. Keep base `kernelcollection.bin` immutable with core platform + Apple families (`ARMPlatformStandIn`, `NativeUfs`, `SoftwareAES`, `IOBluetoothFamily`, etc.).
2. Implement **W6-3 AuxKC** using KDK-free compilation (`kdk-headers.py`) + static non-overlapping VA window reservation verified at build time.
3. Pair AuxKC with **W7 DevProxy** for zero-reboot hardware exploration.
4. Re-evaluate DriverKit only if/when standard USB/HID accessory drivers need userspace sandboxing.
