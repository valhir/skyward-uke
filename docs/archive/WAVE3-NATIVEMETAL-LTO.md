<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wave 3: NativeMetal `-O3` + `-flto=thin` + `mimalloc` Build Evaluation

Evaluation and opt-in build-flag wiring for `NativeAdrenoMetalV2.bundle` (`arm64e`, PAC-rewritten, zero-Vulkan) in [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py).

> [!IMPORTANT]
> All new flags default to the existing baseline (`--opt-level o2 --lto none --allocator system`). Default builds via [`tools/build`](../../tools/build) are **unchanged** until CP3 A/B benchmarks and an overnight soak prove net gain with zero PAC/stability regressions.

## 1. Current Baseline State

Two of the three NativeMetal V2 compilation layers already run with high optimization; only NativeMetal's own C++/ObjC++ layer remained at `-O2` without LTO:

| Layer | Build System | Existing Opt / LTO Flags | Artifact Size (host ref) |
| --- | --- | --- | --- |
| Mesa (`ir3`, `nir`, `util`) | Meson `--buildtype=release` (`mesa-arm64e`) | `-O3`, no LTO | ~17 MiB static `.a` (`libnir.a` 11M, `libmesa_util.a` 4.2M, `libfreedreno_ir3.a` 1.1M) |
| Rust (`native-metal-v2-ffi`) | Cargo `[profile.release]` | `opt-level = 3`, `lto = "thin"`, `codegen-units = 1` | `libnative_metal_v2_ffi_pac.a` 10M |
| NativeMetal C++ / ObjC++ (14 TUs) | `tools/build-native-metal-v2.py` | `-O2 -DNDEBUG`, no LTO | ~5.3M `.o` (`NativeAdrenoMetalV2.o` 2.5M, `air_air_to_nir.o` 1.1M, `air_ir3_pipeline.o` 506K, `pm4_emitter.o` 372K) |
| PAC boundary (`RustPacBoundary.c`) | `tools/build-native-metal-v2.py` | `-O2 -DNDEBUG`, no LTO (must stay non-LTO) | `RustPacBoundary.o` 4.4K (30 × 12 B `_nmb_pac_call_x0..x29`) |
| Linked unrewritten bundle | `clang++ -bundle` | `-Wl,-dead_strip -Wl,-fixup_chains -Wl,-map,...` | 17M (`__TEXT` 14.8 MB: `__text` 5.39 MB, `__const` 8.70 MB; `__DATA_CONST` 442 KB; `__DATA` 131 KB) |

Measured from host Apple Clang 21.0.0 (`arm64-apple-darwin25.6.0`) and cached `bundle-work/` reference artifacts (`~/muyu-build/tmp-nm-rebase/bundle-work/`, read-only inspection).

### Exception-Flag Fact Check

`tools/build-native-metal-v2.py` does **not** currently pass `-fno-objc-exceptions` or `-fno-exceptions`. With default Clang ObjC++ settings (`-fobjc-arc`), Clang defines `OBJC_ZEROCOST_EXCEPTIONS=1`, `__EXCEPTIONS=1`, and `__cpp_exceptions=199711L`.

- Checking the cached NativeMetal checkouts: `cpp/pm4-a740/src/emitter.cpp` contains C++ exception syntax (9 matches in `aaaa1f9b`), so `-fno-exceptions` must **not** be added blindly.
- `objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm` contains zero `@try`/`@catch`/`@finally`/`@throw` sites in the inspected checkouts (`aaaa1f9b` and `tmp-nm-rebase`), though the historical note for old patch `0018` in [`userland/native-metal-v2/README.md`](../userland/native-metal-v2/README.md) referenced `@try/@finally`.
- To preserve exact default build behavior, `-fno-objc-exceptions` was **not** added to `mm_flags`. It remains a separate opt-in candidate to evaluate after auditing active patches for `@try/@catch/@finally/@throw`.

## 2. Opt-In Flags Added

Implemented in [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py) via `validate_build_options()`, `build_compile_flags()`, and `build_link_flags()`:

| Flag | Choices | Default | Effect |
| --- | --- | --- | --- |
| `--opt-level` | `o2`, `o3` | `o2` | Switches `common_cxx` (PM4, AIR-to-NIR, ObjC++) between `-O2` and `-O3`. `RustPacBoundary.c` stays at `-O2`. |
| `--lto` | `none`, `thin` | `none` | Adds `-flto=thin` to `common_cxx` and adds `<opt_flag> -flto=thin -Wl,-cache_path_lto,<work-dir>/lto-cache` to the bundle link line. `RustPacBoundary.c` stays non-LTO. |
| `--allocator` | `system`, `mimalloc` | `system` | Fail-closed gate: `mimalloc` exits immediately with a clear error because no pinned offline source/library is cached. |

### Default Parity & Preserved Flags

With default arguments (`--opt-level o2 --lto none --allocator system`), generated compiler and linker argv lists are element-for-element identical to the pre-Wave-3 script, keeping intact:

- `-target arm64e-apple-macos14.0`, `-isysroot <sdk>`, `-mmacosx-version-min=14.0`
- `-fobjc-arc`, `-Wno-deprecated-declarations`, `-Werror=objc-method-access`
- `-Wl,-dead_strip`, `-Wl,-fixup_chains`, `-Wl,-map,<map_path>`
- `llvm-objcopy --redefine-sym` PAC symbol renaming and `rust-pac-rewrite.py --retag-uuid` + `--audit-only`

### Host Smoke Test (Apple Clang 21.0.0)

Verified in an isolated temp directory with `-target arm64e-apple-macos14.0` and `MacOSX26.5.sdk`:

- Non-LTO `pac.o` containing `__attribute__((naked, used, visibility("default"))) void nmb_pac_call_x0(void)` linked cleanly with `-O3 -flto=thin` C++ objects using `-bundle -O3 -flto=thin -Wl,-cache_path_lto,<dir> -Wl,-dead_strip -Wl,-fixup_chains -Wl,-map,<map>`.
- Output Mach-O reported `Mach-O 64-bit bundle arm64e`, `-Wl,-cache_path_lto` populated incremental cache files, and `-Wl,-map` preserved exact symbol layout (`_nmb_pac_call_x0` at `0x0C` bytes in object `[  1]`).

## 3. Compile-Time, Binary-Size, and Runtime Considerations

- **Compile time:**
  - Frontend compile of the 14 C++/ObjC++ TUs is parallelized across CPUs; `-flto=thin` shifts backend codegen into the link step (parallelized by `ld`/`libLTO`).
  - Passing `-Wl,-cache_path_lto,<work-dir>/lto-cache` amortizes repeated links during iteration, while cold ThinLTO links are expected to add ~10–30 s over non-LTO links (dominated by `NativeAdrenoMetalV2.mm` at 2.3 MB and `air_to_nir.cpp` at 610 KB).
- **Binary size:**
  - `-O3` aggressive loop unrolling/vectorization + cross-TU inlining across `pm4_*.o` (`ib_writer`, `emitter`, `sysmem_3d`, `gmem_a740`, `descriptors_a740`) and `air_*.o` (`air_to_nir`, `ir3_pipeline`) typically grows `__text` by ~3–12% unless offset by `-Wl,-dead_strip` eliminating unreferenced inline/template code.
  - Because `NativeAdrenoMetalV2` is dominated by `__const` (8.70 MB / 14.8 MB `__TEXT`, mostly static ISA/register tables) and Rust (`libnative_metal_v2_ffi_pac.a`, 10 MB archive), overall bundle size delta is expected to be modest (~+0.2 to +0.8 MB), **to be measured on CP3**.
- **Runtime (expected hot paths):**
  - Cross-TU inlining between `NativeAdrenoMetalV2.mm` ↔ `pm4_ib_writer`/`pm4_emitter`/`pm4_descriptors_a740` and `air_to_nir` ↔ `air_bitcode_reader`/`air_metadata`/`ir3_pipeline` removes call overhead on CPU-bound command encoding and cold AIR shader compilation.
  - Does not affect GPU shader ISA execution (Mesa `ir3` is already `-O3`).

## 4. Symbol Visibility, PAC, and Linker Hazards

1. **`RustPacBoundary.c` must remain non-LTO:**
   - Contains 30 naked-asm trampolines (`_nmb_pac_call_x0`..`_nmb_pac_call_x29`) invoked via rewritten `bl`/`b` instructions from [`rust-pac-rewrite.py`](../../userland/native-metal-v2/rust-pac-rewrite.py).
   - Keeping `RustPacBoundary.c` compiled with `common_cc` (no `-flto=thin`, `-O2`) guarantees trampolines stay verbatim 12-byte sequences inside object `[  1]` and retain exact map entries.
2. **Rust ↔ C++ boundary stays native Mach-O (not cross-language bitcode LTO):**
   - `libnative_metal_v2_ffi_pac.a` is produced by Cargo as native arm64e Mach-O objects (already internally ThinLTO'd via `lto = "thin"`).
   - Clang's `-flto=thin` **must not** be extended to cross-language bitcode LTO with Rust, because `rust-pac-rewrite.py` locates Rust code solely by matching `libnative_metal_v2_ffi_pac.a` in `NativeAdrenoMetalV2.map`. Merging Rust bitcode into C++ LTO units would break PAC rewriting and audit attribution.
3. **Strip & dead-strip ordering:**
   - `rust-pac-rewrite.py --retag-uuid` runs on the linked binary *before* `strip -x`, followed by `--audit-only`. ThinLTO link-time dead stripping (`-Wl,-dead_strip`) must not drop `visibility("default")` / `used` symbols (`nmb_pac_call_xN`, `NativeAdrenoMetalDevice` principal class, `objc` metadata). Every ThinLTO candidate build must pass the full `audit_binary()` gate: `AUDIT PASS`, `arm64e`, zero forbidden `otool -L` entries, zero `_vk*` imports.
4. **Separate `--work-dir` for A/B builds:**
   - Always pass distinct `--work-dir` paths for baseline vs candidate builds so `lto-cache`, `NativeAdrenoMetalV2.map`, and `NativeAdrenoMetalV2.unrewritten` cannot cross-contaminate.
5. **Codesign page size:**
   - Keep `--codesign-pagesize` matching the target kernel profile (`4096` for 4K baseline, `16384` only when testing `mixed16k`).

## 5. `mimalloc` Evaluation (Offline Status & Integration Analysis)

### Offline Availability Check

Checked host caches on 2026-12-21:

- `~/muyu-inputs/` (including `vendor/` and `git/`): **not present**
- `/opt/homebrew/Cellar/`: **not installed**
- `/usr/local/`: **not present**
- `~/.cargo/`: **not cached**

Per repo policy, **no unpinned network download and no GPL dependency** was added (`mimalloc` itself is MIT-licensed). Accordingly, `--allocator mimalloc` is implemented as a **fail-closed stub** in `tools/build-native-metal-v2.py` directing readers here.

### Why Process-Wide `malloc` Interposition Is High-Risk in `WindowServer`

`NativeAdrenoMetalV2.bundle` is dynamically loaded as a Metal driver plugin **inside** macOS sandboxed processes — most critically `WindowServer`, plus client apps and WebKit GPU processes. Replacing or interposing `libsystem_malloc` inside a plugin bundle carries severe platform-specific hazards on `arm64e` macOS:

1. **Foreign-pointer `free()` / `realloc()` mismatch:**
   - `NativeAdrenoMetalV2.mm` receives host pointers via `newBufferWithBytesNoCopy:` (and CoreFoundation/ObjC/IOKit APIs) allocated by `libsystem_malloc` and hands them to caller deallocators or framework APIs.
   - `NativeAdrenoMetalV2.mm` explicitly calls `malloc_zone_pressure_relief(nullptr, 0)` (lines 6642, 6714) via `<malloc/malloc.h>`.
   - Interposing global `malloc`/`free` inside a `.bundle` loaded via `dlopen` causes cross-allocator frees and crashes unless **every** allocation in the process is intercepted at process startup (`DYLD_INSERT_LIBRARIES` — blocked by SIP/library validation on `WindowServer`!).
2. **`arm64e` PAC & dyld chaining constraints:**
   - `mimalloc`'s macOS zone override (`mi_malloc_zone_t` / `malloc_zone_register`) involves function-pointer tables that must be `IA`-key signed for `arm64e` `libsystem_malloc` callbacks.
   - Because `libnative_metal_v2_ffi_pac.a` uses unsigned Rust pointers with `nmb_pac_call_xN` trampolines, any Rust `#[global_allocator]` wrapper routing into `mimalloc` must keep the C/zone ABI strictly inside `arm64e` Clang-compiled code (not inside Rust staticlib directly).
3. **Code-size, RSS, and sandbox impact:**
   - Static `mimalloc` (`libmimalloc.a`, `-DMI_OVERRIDE=OFF`) adds ~100–200 KB `__text` plus per-thread segment/arena caches (typically 2–32 MiB resident per process depending on `MI_PURGE_DELAY` and thread count). Inside `WindowServer` + dozens of sandboxed app processes on a 12 GiB tablet (with 2.5 GiB compressor limit), per-plugin arena retention can **increase** steady-state RSS and memory pressure compared to Apple's shared `libsystem_malloc` nano/tiny/small/large zones.
4. **Private zone (`MI_OVERRIDE=OFF`) vs global interposition (`MI_OVERRIDE=ON`):**
   - `MI_OVERRIDE=ON` is **unsafe / unsupported** for a `dlopen`'d Metal plugin bundle.
   - The **only** viable design inside `NativeAdrenoMetalV2.bundle` is a **private, prefixed allocator** (`MI_OVERRIDE=OFF`, `MI_BUILD_SHARED=OFF`, `MI_BUILD_STATIC=ON`, custom prefix e.g. `nm_mi_malloc` / `nm_mi_free`), used explicitly by **internal** hot-path allocations only:
     - Rust `#[global_allocator]` (with `extern "C" { fn nm_mi_malloc(...); }` routing cleanly through `RustPacBoundary` / Clang-compiled `libmimalloc.a`), and/or
     - Explicit `air-to-nir` arena/compiler temporary allocations (`air_to_nir.cpp`, `ir3_pipeline.cpp`) where allocations never escape to callers or `free()`.
   - Even better, `NativeAdrenoMetalV2.mm` already includes a bounded 256 KiB owned small-buffer sub-allocator slab and `NMV2RenderSlotTable` pooling (patch `0017`), reducing allocation churn without an external allocator dependency.

### Exact Steps If Future Evaluation Pins `mimalloc` (MIT)

1. Pin a specific `microsoft/mimalloc` release commit SHA + tarball SHA-256 in [`pins/native-metal-v2.lock.toml`](../../pins/native-metal-v2.lock.toml) and cache it offline under `$MUYU_INPUTS/git/mimalloc`.
2. Build static, **non-overriding**, `arm64e` library with CMake:
   ```bash
   cmake -S "$MUYU_INPUTS/git/mimalloc" -B "$WORK/mimalloc-arm64e" \
     -DCMAKE_SYSTEM_NAME=Darwin \
     -DCMAKE_OSX_ARCHITECTURES=arm64e \
     -DCMAKE_OSX_SYSROOT="$SDK" \
     -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
     -DCMAKE_BUILD_TYPE=Release \
     -DMI_OVERRIDE=OFF \
     -DMI_BUILD_SHARED=OFF \
     -DMI_BUILD_STATIC=ON \
     -DMI_BUILD_OBJECT=OFF \
     -DMI_BUILD_TESTS=OFF \
     -DMI_OSX_ZONE=OFF \
     -DMI_OSX_INTERPOSE=OFF \
     -DMI_SECURE=OFF \
     -DCMAKE_C_FLAGS="-O3 -fvisibility=hidden"
   cmake --build "$WORK/mimalloc-arm64e" -j
   ```
3. Verify zero global `malloc`/`free`/`malloc_zone_register` exports via `nm -gU libmimalloc.a` (fail build if any global interpose symbol leaks).
4. Wire **only** opt-in prefixed calls (`mi_malloc`/`mi_free`/`mi_realloc`/`mi_posix_memalign`) into internal arenas and Rust `#[global_allocator]` behind `--allocator mimalloc`, preserving `libsystem_malloc` for all ObjC/CF/IOKit/API-boundary pointers and keeping `malloc_zone_pressure_relief` intact.
5. Re-run `audit_binary()` and compare steady-state `WindowServer` RSS (`vmmap`/`footprint`) + p50/p95/p99 frame times across CP3 A/B and overnight soak.

## 6. CP3 A/B Benchmark & Overnight Soak Plan

Run on identical pinned NativeMetal (`24d15979` + patches `0001..0019`) and Mesa (`85fda3b3` + `mesa-patches/0001..0003`) checkouts, using separate `--work-dir` and `--out` directories:

### Matrix

| Variant | Flags | Status |
| --- | --- | --- |
| **A (control / default)** | `--opt-level o2 --lto none --allocator system` | Current default |
| **B (O3 only)** | `--opt-level o3 --lto none --allocator system` | Optional isolate |
| **C (O3 + ThinLTO)** | `--opt-level o3 --lto thin --allocator system` | Primary Wave 3 candidate |

### Host Gate (before flashing / seeding)

1. Build A and C with identical `--src`, `--mesa-src`, `--sdk`, `--codesign-pagesize`, and record:
   - Wall-clock compile + link time (cold & incremental with `lto-cache`)
   - Final stripped `NativeAdrenoMetalV2` file size and `size -m` breakdown (`__text`, `__const`, `__DATA_CONST`, `__DATA`)
   - `rust-pac-rewrite.py --audit-only` counts (jump-table `br` preserved, tail-call `br` + `blr` trampoline counts)
   - `otool -L` and `nm -u` zero-Vulkan verification
2. Run NativeMetal host-mock unit tests against both A and C (verifying zero behavioral or ABI regressions).

### Device CP3 A/B Metrics (3 interleaved runs per variant, same thermal floor)

- `WindowServer` CPU time per frame (ms) and sustained FPS / p50, p95, p99, p99.9 frame times (120 Hz target workload: scroll, window resize, blur/compositing).
- Cold AIR shader compile latency (median and p95 ms on cache-miss pass).
- `WindowServer` memory footprint (RSS / dirty / compressed bytes via `footprint` or `vmmap`) at idle and after 10-minute workload.
- GPU thermal throttle / freq residency stability.

### Promotion Criteria & Overnight Soak

Promote **C (`--opt-level o3 --lto thin`)** to default **only if**:

1. p95/p99 frame time improves reproducibly (or `WindowServer` CPU/frame drops ≥ 3%) with zero visual corruption or shader cache regression.
2. Bundle `__TEXT` growth stays within budget and `WindowServer` dirty RSS does not regress > 5%.
3. **Overnight soak (≥ 8 hours)** with continuous desktop/compositor cycling completes with zero:
   - `WindowServer` crash / PAC auth failure (`EXC_BAD_ACCESS` / `EXC_BREAKPOINT` with pointer-auth fault code)
   - GPU hang / fault / `gpu-reclaim` storm
   - Unbounded RSS growth (slope near 0 after warm-up).

If any criterion fails or gain is within noise, keep default at `--opt-level o2 --lto none --allocator system` and retain the opt-in flags for future toolchains.
