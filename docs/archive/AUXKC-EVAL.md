<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# W6-3: AuxKC (`KCKindAuxiliary`) Feasibility Evaluation

> **Verdict: NO-GO (Defer)** — Reverses the preliminary paper-only `GO` in [10-runtime-driver-loading.md](../ideas/10-runtime-driver-loading.md) after auditing the actual XNU `12377.121.6` source code, `kc-build.py` / `kc_native.py` linker, `DarwinLoader.c`, and all 25 native kext descriptors. Keep `tools/build --kext-fast` and W7 `MuyuDevProxy` as the iteration-speed strategy; do **not** split native kexts into AuxKC right now.

---

## 1. Executive Summary

While `MuyuBacklight` (`com.unixnu.driver.MuyuBacklight`) is **dependency-clean** (KPI-only `OSBundleLibraries`, zero cross-kext C symbol imports), actually booting it as an XNU `MH_FILESET` `KCKindAuxiliary` collection on `muyu` requires **four coordinated changes** across the linker, bootloader, kernel/ADT parser, and userspace activation path — none of which exist today in either `muyu` or upstream `macOS-DroidVM` / `onepluspad-2pro-macos`:

1. **Linker gap**: `kc-build.py` and `kc_native.py` only emit monolithic BootKCs (`cacheLevel=0`, `com.apple.kernel` + `LC_UNIXTHREAD`, PC-relative `BRANCH26`/`ADRP`). There is zero AuxKC mode (`cacheLevel=3` vs `0`, base-0 RW-before-RO segment ordering, `_BootKCID`/`_PrelinkKCID` emission).
2. **Bootloader/memory layout gap**: XNU (`osfmk/arm64/arm_vm_init.c`) requires `/chosen/memory-map/AuxKC` and `/chosen/memory-map/AuxKC-mach_header` placed **strictly contiguous immediately below `segLOWEST`** (zero gap). `DarwinLoader.c` places BootKC at `ram.Address + slide_in_block` (as low as `0x4000`), leaving no space below it without re-architecting kernel window placement. Neither `DarwinBoot.c` nor `MuyuMemoryHandoff.c` parses `AuxKC` / `AuxKC-mach_header`.
3. **ARM64 `kernelmanagerd` deferral**: On ARM64 (`VM_MAPPED_KEXTS == 0`), file-backed AuxKC loading is compiled out, early boot defers **all** AuxKC kexts (`bootstrap.cpp:268–285`), and `IOCatalogue` hides them (`IOCatalogue.cpp:599–600`) until userspace `kernelmanagerd` calls `OSKext::loadFileSetKexts()`.
4. **Tight native cross-kext coupling**: Only **3 of 25** native kexts (`MuyuBacklight`, `Sm8750Policy`, `MuyuThermal`) have zero native-kext dependencies; Wi-Fi, BT, Video, ADSP, Power, USB, and Audio call directly into `NativeUfs`, `ARMPlatformStandIn`, or each other.

In this worktree (no `/build` container artifacts present), we could not link a real `MuyuBacklight` Mach-O binary against `kernelcollection.bin`. Instead, we added an offline contract prototype and validator at [build-auxkc.py](../../tools/build-auxkc.py) with unit tests in [test_build_auxkc.py](../../tests/tools/test_build_auxkc.py). Default `DarwinLoader.c` and BootKC paths are **unchanged**.

---

## 2. Exact XNU `12377.121.6` `KCKindAuxiliary` Code Path

All line numbers below are verified directly against XNU `12377.121.6`:

| Stage | XNU Location | Exact Behavior / Invariant |
| --- | --- | --- |
| DT lookup & early map | `osfmk/arm64/arm_vm_init.c:1364–1400` | Reads `/chosen/memory-map/AuxKC` and `/chosen/memory-map/AuxKC-mach_header` (each a 16-byte `DTMemoryMapRange`). Panics if `auxkc_base >= segLOWEST`. Maps `[auxkc_base, auxkc_base + length)` RWNX temporarily. |
| Slide & chained fixups | `osfmk/arm/arm_init.c:315–340`, `osfmk/mach/dyld_kernel_fixups.h:112–140, 210–325`, `pexpert/gen/kcformat.c:41–45` | Asserts `akc_mh->filetype == MH_FILESET`. Registers `PE_set_kc_header_and_base(KCKindAuxiliary, akc_mh, base, slide)`. Walks `LC_DYLD_CHAINED_FIXUPS` using `DYLD_CHAINED_PTR_64_KERNEL_CACHE`: `cacheLevel=0` resolves against `basePointers[0]` (BootKC), `cacheLevel=3` against `basePointers[3]` (AuxKC). `target` is 30 bits (1 GiB max offset from base). Expects lowest `vmaddr == 0` with **RW segments before RO segments**. |
| Permission finalization | `osfmk/arm64/arm_vm_init.c:1207–1266, 2208–2222` | `arm_vm_auxkc_init()` asserts `segLOWESTAuxKC == segLOWEST`, `segHIGHESTROAuxKC == segHIGHESTNLEAuxKC` (extended over `__LINKEDIT`), **`segHIGHESTROAuxKC == auxkc_right_above`** (zero gap directly below BootKC / TrustCache / DT), and `RW <= RO <= RX <= RO_end`. Maps RX as `ARM64_PAGE_UNGUARDED` (BTI unchecked). |
| Early boot UUID check & deferral | `libsa/bootstrap.cpp:211–215, 267–285`, `libkern/c++/OSKext.cpp:11026–11074, 14218–14285` | Calls `OSKext::validateKCFileSetUUID(infoDict, KCKindAuxiliary)`: requires BootKC `_PrelinkKCID` (16-byte UUID) to match AuxKC `_BootKCID`, plus AuxKC's own 16-byte `_PrelinkKCID`. Calls `registerDeferredKextCollection()` and jumps to `skip_adding_kexts` — **no AuxKC kexts are added or matched in early boot**. |
| Catalogue gating | `iokit/Kernel/IOCatalogue.cpp:592–606` | `KCKindAuxiliary` returns `false` (unlike `KCKindPrimary` / `KCKindUnknown`), deferring matching until userspace. |
| Userspace activation | `libkern/c++/OSKext.cpp:173–182, 13203–13460` | On ARM64, `VM_MAPPED_KEXTS` is defined as **`0`** (`#define VM_MAPPED_KEXTS 0`). File-based AuxKC load is disabled (`allow_fileset_load = false` on non-x86, `loadKCFileSet()` compiled out under `#if VM_MAPPED_KEXTS`). When `kernelmanagerd` calls `loadFileSetKexts()` with `sLoadEnabled == true`, XNU consumes `deferredAuxKCXML`, calls `addKextsFromKextCollection(..., KCKindAuxiliary)`, sends all personalities to `IOCatalogue`, and triggers `IOService::startDeferredMatches()`. |
| Kext receipt check | `osfmk/kern/kext_alloc.c:248–294` | `kext_receipt()` looks up `__RECEIPT_INFO,__aux_kc_receipt`. If missing, it returns `KERN_INVALID_KC` and calls `kext_receipt_set_queried()`. *(Subtle XNU preprocessor detail: `OSKext.cpp:13220` and `13316` guard the wait/receipt gate with `#if !defined(VM_MAPPED_KEXTS)`, which evaluates to **false** on ARM64 because line 178 defines `VM_MAPPED_KEXTS` to `0`.)* |

### `kernelmanagerd` Matching Behavior

- `muyu`'s XNU patch stack already keeps `kernelmanagerd` alive (`droidvm/0024` union-mount fix for `/dev/console`), and `kernelmanagerd` is responsible for calling `loadFileSetKexts()` once userspace starts.
- Wait implications for `MuyuBacklight`:
  - `MuyuBacklight` publishes `IOClass "ErhaiBacklight"` on `IOPlatformExpertDevice`.
  - Both `NativeGopDisplay` (`drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:2548–2579`) and `Sm8750Policy` (`drivers/common/policy/Sm8750Policy.cpp:378–399`) call `callPlatformFunction("ErhaiBacklight*")` dynamically after matching.
  - Moving `MuyuBacklight` into AuxKC delays its availability until `kernelmanagerd` runs — leaving boot-time display without active backlight control if `kernelmanagerd` is delayed or fails, and creating an ordering race with `NativeGopDisplay` (which starts in BootKC).

---

## 3. All 25 Native Kexts — Migration Eligibility Matrix

Based on [collection.py](../../tools/build-support/collection.py) (`MODULES`), each driver's `.json` descriptor, and source scan for direct cross-kext C imports (`native_ufs_part_find/read`, `armcpu_spi_attach`, `muyu_adsp_vrm_enable`, `muyu_audio_pcm_transport`):

| Category | Module(s) | Native-Kext `OSBundleLibraries` / Direct C Calls | AuxKC Verdict |
| --- | --- | --- | --- |
| **Must stay in Boot KC** (early boot / storage / display handoff / security / core platform) | `ARMPlatformStandIn`, `NativeUfs`, `NativeRamBlock`, `NativeGopDisplay`, `PianoDpu`, `SoftwareAES`, `PianoNullEthernet` | Root platform, `native_ufs_part_*` provider, early display handoff, APFS/AES crypto | **Stay (Boot KC)** |
| **Must stay in Boot KC** (thermal / power / IPC base) | `MuyuThermal`, `MuyuAdspCore`, `MuyuPower` | `MuyuAdspCore` & `MuyuPower` depend on `ARMPlatformStandIn` + `NativeUfs` (`MuyuAdspCore` also calls `armcpu_spi_attach`); `MuyuThermal` is KPI-only but protects SoC thermal limits before userspace | **Stay (Boot KC)** |
| **Clean KPI-only (theoretically movable)** | `MuyuBacklight`, `Sm8750Policy` | Zero native-kext deps, zero cross-kext C imports | **Movable in theory** (delayed until `kernelmanagerd`; low payoff) |
| **Blocked by Boot KC / sibling deps** (display/input/USB) | `MuyuTouch`, `PianoInput`, `PianoDwc3`, `PianoUsbHost`, `PianoUsbHostStackA2`, `PianoXhciHost` | `MuyuTouch`/`PianoInput`/`PianoDwc3` depend on `ARMPlatformStandIn`; `PianoUsbHost` depends on `ARMPlatformStandIn` + `MuyuAdspCore` + `MuyuPower` + `NativeUfs` (+ `armcpu_spi_attach`); `PianoUsbHostStackA2`/`PianoXhciHost` wrap Apple USB family | **Blocked / Stay** |
| **Blocked by `NativeUfs` / `armcpu_spi_attach` / ADSP** (major subsystems) | `MuyuGpu`, `PianoVideo`, `PianoWifi`, `PianoWifiEthernet`, `Sm8750Bluetooth`, `MuyuAudioBackend`, `MuyuAudioOutput` | `PianoWifi`/`Sm8750Bluetooth`/`PianoVideo` call `native_ufs_part_find/read`; `PianoVideo`/`Sm8750Bluetooth`/`MuyuGpu` (`GpuPowerProbe.cpp`) call `armcpu_spi_attach`; `MuyuAudioBackend` depends on `MuyuAdspCore` + `muyu_adsp_vrm_enable`; `MuyuAudioOutput` depends on `MuyuAudioBackend` (`muyu_audio_pcm_transport`); `PianoWifiEthernet` depends on `PianoWifi` | **Blocked without cross-KC thunking / IOKit service refactor** |

**Key takeaway**: Even if AuxKC worked end-to-end tomorrow, **only 2 non-critical kexts** (`MuyuBacklight`, `Sm8750Policy`) could move cleanly without refactoring `NativeUfs`, `ARMPlatformStandIn`, and `MuyuAdspCore` direct C calls into IOKit/platform-function interfaces.

---

## 4. Concrete Blockers

1. **No AuxKC Linker (`kc-build.py` / `kc_native.py`)**:
   - `kc-build.py:446` hardcodes `cacheLevel = 0` (`value = target | (step << 51)`).
   - `kc-build.py:493–520` always rebuilds from `desktop_collection.bin` with `com.apple.kernel` and `LC_UNIXTHREAD`.
   - `kc_native.py:193–218` emits PC-relative `BRANCH26` (±128 MiB) and `PAGE21`/`PAGEOFF12` (`adrp`). Today's `26C5035r` `mac17j` segments span ~`0x5d40000` (≈ 93 MiB), leaving only ~34 MiB of `BRANCH26` headroom for an AuxKC placed directly below BootKC before cross-collection calls overflow and fail to link.
   - Neither `kc-build.py` nor `collection.py` explicitly writes/checks `_PrelinkKCID` and `_BootKCID`.
2. **Contiguous-Below-`segLOWEST` Layout Conflict in `DarwinLoader.c`**:
   - [DarwinLoader.c](../../boot/darwin/DarwinLoader.c) places BootKC at `ram.Address + slide_in_block` (`kernel.Base & (32 MiB - 1)`), with `args_pa`, `tree`, `seed_pa`, `trust_pa` above it.
   - XNU (`arm_vm_init.c:1238, 1391`) panics unless AuxKC sits **strictly contiguous immediately below `segLOWEST`** (`segHIGHESTROAuxKC == auxkc_right_above`). Fitting AuxKC below BootKC requires shifting the BootKC offset inside `XNU_RAM` (or reserving a preceding contiguous region) and updating `DarwinBoot.c` (`AdtNode`) + `MuyuMemoryHandoff.c` + `DarwinBundle.c` to load a separate ESP file and populate `/chosen/memory-map/AuxKC` and `AuxKC-mach_header`.
   - No `DarwinLoader.c` changes were made in this prototype because changing kernel placement without a container build or device boot test carries disproportionate risk.
3. **Unexercised Runtime Path**:
   - Neither `muyu` nor upstream `onepluspad-2pro-macos` / `macOS-DroidVM` has ever booted an ARM64 `KCKindAuxiliary` image under this XNU patch stack.
   - `VM_MAPPED_KEXTS == 0` rules out runtime APFS/ESP file loading by `kernelmanagerd`.
4. **No Prebuilt `/build` Inputs in This Environment**:
   - Real object linking of `MuyuBacklight` against `kernel.macho` / `desktop_collection.bin` requires the Linux build container.

---

## 5. Offline Proof-of-Concept Harness

To capture the exact XNU `KCKindAuxiliary` contract in executable tests without touching `DarwinLoader.c` or BootKC generation:

- [build-auxkc.py](../../tools/build-auxkc.py): stdlib-only prototype with three subcommands:
  - `check-module <descriptor.json>`: verifies KPI-only deps, scans source directory for direct cross-kext C calls (`native_ufs_part_*`, `armcpu_spi_attach`, etc.), and reports `BRANCH26` headroom.
  - `synth <out.bin> --descriptor <json> --boot-kc-uuid <uuid>`: builds a minimal synthetic (non-bootable) `MH_FILESET` AuxKC fixture with base-0 RW-before-RO ordering, `_PrelinkKCID`/`_BootKCID`, optional `__RECEIPT_INFO,__aux_kc_receipt`, and `LC_DYLD_CHAINED_FIXUPS` using `cacheLevel` `0` and `3`.
  - `validate <auxkc.bin> [--boot-kc <boot.bin>]`: validates all structural invariants enforced by `arm_auxkc_init()`, `bootstrap.cpp`, and `dyld_kernel_fixups.h`.
- [test_build_auxkc.py](../../tests/tools/test_build_auxkc.py): verifies `MuyuBacklight` passes `check-module`, `Sm8750Bluetooth` is flagged for `NativeUfs`, synthetic AuxKC validates cleanly against a matching BootKC UUID, and mismatches / bad `cacheLevel` / RW-after-RO / `BRANCH26` overflow are caught.

---

## 6. Recommendation

**Verdict: NO-GO (Defer W6-3 AuxKC).**

- **Keep now**:
  - `tools/build --kext-fast` (already skips `kernel.macho` and unmodified kext recompilation).
  - W7 `MuyuDevProxy` (zero-reboot MMIO/I2C/register probing).
- **Do not** land gated `DarwinLoader.c` AuxKC plumbing or split BootKC today: the ROI is only 2 low-churn kexts (`MuyuBacklight`, `Sm8750Policy`), while the required work spans `kc-build.py`/`kc_native.py`, `DarwinLoader.c` memory placement, `DarwinBoot.c`/`MuyuMemoryHandoff.c` ADT parsing, and unverified `kernelmanagerd` activation.
- **Re-evaluate only if**:
  1. Direct cross-kext C calls (`native_ufs_part_*`, `armcpu_spi_attach`, `muyu_adsp_vrm_enable`) are replaced with IOKit / platform-function boundaries so high-churn drivers (`MuyuGpu`, `PianoWifi`, `Sm8750Bluetooth`, `MuyuAudio*`) become genuinely standalone; and
  2. `kc_native.py` gains an AuxKC mode (`cacheLevel=3` vs `0`, GOT/island stubs for >128 MiB calls, `_PrelinkKCID`/`_BootKCID`); and
  3. BootKC placement reserves an explicit contiguous slot above `auxkc_base` verified on a real boot.
