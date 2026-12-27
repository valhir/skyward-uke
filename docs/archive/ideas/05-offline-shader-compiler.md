<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #5: Host Offline Shader Compiler (`NMAIRPK1` Precompile & Byte-Compare)

- **Verdict**: **GO** (host tooling & inspection harness implemented on branch `wt/ideas-b`; full 368/368 byte-compare requires seed metallib enumeration + runtime `fc-manifest`)
- **Gain**: High — eliminates on-device first-boot shader compilation stalls/OOMs (`ir3_spill`), lets CI catch compiler regressions before flashing, and enables reproducible read-only `air-cache.nmpack` overlays.
- **Effort**: Medium (host Mesa + `nm_air_precompile` build already works on macOS arm64; remaining work is systematic metallib enumeration and capturing dynamic `fc-manifest` specializations).
- **Risk**: Low-Medium — compiler revision string mismatch or missing specialization constants cause cache misses (safe fallback to on-device compile), not corruption, because `nm_air_cache_compute_key` hashes `nm_air_compiler_revision()`.

## Feasibility & Evidence

Inspected local repositories and build artifacts:

1. **`~/muyu-ref/UniXNU/patches/mesa/offline-adreno-compiler-probe.patch`**:
   - Adds two Meson options (`offline-adreno-probe`, `offline-air-nir-dir`, `offline-air-nir-llvm-config`) in `src/freedreno/ir3/meson.build` to build `adreno_compiler_probe` and `air_nir` against `libfreedreno_ir3`.
   - That path targets the Turnip/AirNir prototype. Our production GPU stack (`NativeMetal`) already has a **more direct** host precompiler: `NativeMetal/cpp/air-to-nir/tools/precompile_corpus.py` + `nm_air_precompile.cpp`.
2. **`~/muyu-ref/NativeMetal/cpp/air-to-nir/tools/precompile_corpus.py`**:
   - Already supports macOS arm64 natively (`is_darwin = sys.platform == "darwin"`, `clang++`, `-std=c++20`, links `libfreedreno_ir3.a`, `libir3encode.a`, `libir3decode.a`, `libfreedreno_common.a`, `libnir.a`, `libisaspec.a`, `libcompiler.a`, `libmesa_util.a`, `libmesa_util_c11.a`, `libmesa_util_simd.a`, `libblake3.a`).
   - Verified host dependencies on this machine (macOS 26.7.3 arm64):
     - `meson`, `ninja`, `cmake`, `cargo`, `rustc`, `clang++`, `python3` — installed.
     - `/opt/homebrew/opt/bison` and `/opt/homebrew/opt/llvm` — installed (note: `llvm-config` is under `/opt/homebrew/opt/llvm/bin`, not on default `$PATH`).
     - Prebuilt host Mesa libraries **already exist** at `~/muyu-build/native-metal-v2/mesa-host/` (`libnir.a`: 11.27 MB, `libfreedreno_ir3.a`: 1.16 MB).
3. **Device-generated baseline (`~/muyu-build/winV-cache-12g/air-cache.nmpack`)**:
   - Header verified: magic `NMAIRPK1`, `368` entries, `1,935,784` bytes, SHA-256 `62885030c95ba7bb95a382c81fa6948f62d786e44c814afde8990c2f00fa9998`.
   - Provenance (`air-cache.provenance.json`): `compiler_revisions = ["air-to-nir-v121-nospill2-tpcap0-w128r20mw6w4i2750-a750r3-up67-aliasrt-preimm-ldga-ldgk-ubo19-earlypre-t2clamp-ibf32-mipw-c480+mesa-85fda3b36405bcaea8bffc64aa4f2651dc90770d"]`.
   - Entry 0 header: magic `0x43414D4E` (`NMAC` LE), version `12`, `flags/meta` verified.
4. **Why 368/368 byte-compare is not yet closed offline**:
   - `air-cache.nmpack` stores compiled IR3 blobs keyed by SHA-256 of `(metallib/AIR, entry, flags, specialization/fc, compiler_revision)` — it does not contain the input `.metallib` source or runtime `spec=` constants (e.g., `fixed_frag_lph_cpf spec=Xghfc`).
   - Closing the 368/368 loop requires:
     1. Enumerating all `.metallib` files from the macOS seed image into a `manifest.json`.
     2. Ensuring `mesa-host` is built at the exact pinned commit (`85fda3b36405bcaea8bffc64aa4f2651dc90770d`) with the same patches (`0011`/`0013` `-nospill2`) as `NativeAdrenoMetalV2.bundle`.
     3. Running `precompile_corpus.py --chip a735 --cache-dir <out> --fc-manifest <runtime-fc.json>`.
     4. Packing with [`tools/pack-air-cache-overlay.py`](../../../tools/pack-air-cache-overlay.py) (byte-identical format to `NativeMetal/cpp/air-to-nir/tools/pack_air_cache.py`).
     5. Diffing the host `air-cache.nmpack` against the device `air-cache.nmpack` using `nmpack_inspect.py diff`.

## v1 Deliverable

- Tool: [`tools/shader-cache/nmpack_inspect.py`](../../../tools/shader-cache/nmpack_inspect.py)
  - `check-host`: checks `clang++`, `meson`, `ninja`, `bison`, `llvm-config`, and optional `--mesa-build` static libs.
  - `inspect <pack>`: validates `NMAIRPK1` / `NMAC` headers, sorted keys, entry size distribution, and SHA-256.
  - `diff <device.nmpack> <host.nmpack>`: exact byte-compare reporting `exact_match`, `payload_diff` (with first diverging byte offset), `device_only`, and `host_only`.
- Tests: [`tests/tools/test_nmpack_inspect.py`](../../../tests/tools/test_nmpack_inspect.py)
