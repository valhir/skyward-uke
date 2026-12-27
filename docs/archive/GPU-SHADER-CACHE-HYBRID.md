<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Hybrid GPU Shader Cache (`nmpack` + System Shader Cache View)

This document defines `muyu`'s merged two-tier shader cache architecture for `NativeAdrenoMetalV2`:

1. **Factory read-only cache (`air-cache.nmpack`)** — built at image-packaging time into the `project-image` APFS overlay for zero first-boot compile stalls.
2. **Runtime incremental system cache (`/Library/GPUBundles/NativeAdrenoMetal.cache`)** — populated at runtime by `_windowserver` (uid `88`) and exposed read-only, non-executable to every sandboxed graphics process by [gpucache-system-shader-cache-view.patch](../../kernel/patches/xnu-12377.121.6/local/gpucache-system-shader-cache-view.patch).

Background: [GPU-NATIVEMETAL-V2.md](../plans/GPU-NATIVEMETAL-V2.md) §7 and [120FPS-MILESTONE.md](120FPS-MILESTONE.md).

## Architecture Overview

| Tier | Path | Writer | Readers | Lifecycle & Mounting | Format |
| --- | --- | --- | --- | --- | --- |
| **1. Factory (`seedPack`)** | `/System/Library/Extensions/NativeAdrenoMetalV2.bundle/Contents/Resources/air-cache.nmpack` | Host build (`tools/pack-air-cache-overlay.py`) | All Metal processes (shared read-only `mmap()`) | Shipped inside `project-image` (`MNT_RDONLY \| MNT_UNION`, Plan A); atomically updated with bundle & trustcache | `NMAIRPK1` (sorted 32-byte keys, mode `0644`, optional `air-cache.provenance.json`) |
| **2. Runtime system (`sysCacheDir`)** | View: `/Library/GPUBundles/NativeAdrenoMetal.cache/air-v3`<br>Backing: `/private/var/tmp/NativeAdrenoMetal.cache/air-v3` | `_windowserver` (`uid 88`, `gid 0`) only (via backing path) | All graphics sandboxes (`WebKit.GPU`, `Safari`, `Finder`, `replayd`, `iconservicesagent`, etc.) | Kernel boot mount (`bindfs`, `MNT_RDONLY \| MNT_NOEXEC \| MNT_NOSUID \| MNT_NODEV`, `BINDM_FORCE_ROOT`) | Loose `*.nmir3` (`NMAC`) files |
| **3. Legacy bundle seed (`seedDir`)** | `<bundle>/Contents/Resources/<seedDir>` (if present) | Host build (legacy) | All Metal processes | Read-only fallback when present | Loose `*.nmir3` |
| **4. Per-process writable (`cacheDir`)** | `WindowServer` (`euid 88`/`0`): `/private/var/tmp/NativeAdrenoMetal.cache/air-v3`<br>Other processes: container/user `com.apple.metal` cache | Owning process only | Owning process only | Writable APFS on Data volume | Loose `*.nmir3` |

## Lookup Order

With NativeMetal V2 patches [0012](../../userland/native-metal-v2/patches/0012-feat-air-bump-compiler-revision-for-0011-and-prefer-.patch) and [0013](../../userland/native-metal-v2/patches/0013-fix-air-fall-back-to-spill-for-graphics-shaders-that.patch), `nm_v2_compile_air_function_ex()` resolves shaders in strict read-only-first order:

```text
seedPack (factory NMAIRPK1, shared mmap)
  -> sysCacheDir (/Library/GPUBundles/NativeAdrenoMetal.cache/air-v3, WindowServer runtime view)
    -> seedDir (legacy bundle directory, if present)
      -> cacheDir (per-process writable; for WindowServer this is /private/var/tmp/NativeAdrenoMetal.cache/air-v3)
        -> legacy pre-sandbox dirs (read-only fallback)
          -> cold AIR -> NIR -> IR3 compile -> write to cacheDir
```

Why this order works cleanly:

- **Zero first-boot stall**: WindowServer, `replayd`, `WebKit.GPU`, and `Safari` hit the versioned factory `air-cache.nmpack` immediately via shared read-only `mmap()` without compiling or touching `/private/var/tmp`.
- **Cross-process runtime sharing**: Any shader *not* in `seedPack` that WindowServer compiles is written once into `/private/var/tmp/NativeAdrenoMetal.cache/air-v3` and immediately visible read-only to every sandboxed client at `/Library/GPUBundles/NativeAdrenoMetal.cache/air-v3` — eliminating duplicate compiles across `WebKit.GPU`, `Safari`, `Finder`, and system agents.
- **No shadowing by stale local caches**: Checking `seedPack -> sysCacheDir` before per-process `cacheDir` guarantees an upgraded factory pack always takes priority over leftover per-app files.
- **MSL fallback compatibility**: `nm_v2_msl_legacy_cache_dirs()` (patch [0007](../../userland/native-metal-v2/patches/0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch)) checks `/Library/GPUBundles/NativeAdrenoMetal.cache/msl-v2` as a read-only fallback (`R_OK | X_OK`) and continues to work with zero changes.

> **Note on WindowServer cold misses**: For WindowServer (`uid 88`), `sysCacheDir` and `cacheDir` refer to the read-only bindfs view and writable backing path of the same directory. A cache hit in `seedPack` skips both; a cold miss checks `sysCacheDir` then `cacheDir` (one extra `ENOENT` `open()`), compiles, writes once to `cacheDir`, and hits `sysCacheDir` on subsequent queries.

## Cache Versioning & Invalidation

Both cache tiers share the exact same key and validation logic in `air_cache.cpp`:

1. **Key derivation (`nm_air_cache_compute_key`)**: SHA-256 over shader AIR metadata, specialization/function constants, `chip_id` (`0x43030b00` for Adreno 735), and `nm_air_compiler_revision()` (e.g., `air-to-nir-v121-nospill2-tpcap...`).
2. **Exact blob validation (`decode_cache_blob`)**: Verifies `NMAC` magic, embedded 32-byte key, `chip_id`, payload integrity, and **exact string equality** of `nm_air_compiler_revision()`.
3. **Pack validation (`tools/pack-air-cache-overlay.py` & `nm_air_cache_load_pack_ex`)**: Checks `NMAIRPK1` header, strictly sorted unique keys, offset/size bounds, embedded key match, and copies matched blobs before decoding (no TOCTOU/SIGBUS on pack reads).
4. **Upgrade behavior**: Bumping the revision tag (for example `-nospill1` → `-nospill2` in patch `0013`) atomically ships a matching `air-cache.nmpack` inside `project-image` while automatically invalidating stale `.nmir3` entries in `/private/var/tmp/NativeAdrenoMetal.cache/air-v3` without requiring a manual wipe. Old loose entries are simply ignored on lookup.

### Provenance Tracking

When staging `air-cache.nmpack` with [pack-air-cache-overlay.py](../../tools/pack-air-cache-overlay.py), pass `--provenance-json` to embed `air-cache.provenance.json` next to the pack (recording source image, bundle SHA-256, compiler revision, entry count, and pack SHA-256). Use [nmpack_inspect.py](../../tools/shader-cache/nmpack_inspect.py) to inspect or byte-diff packs.

## Why This Does Not Reintroduce Commit `7bd1199`

Commit `1367d95` previously added `sandbox-allow-ro-gpubundles-exec-mmap.patch` (modifying `security/mac_file.c`) to drop Sandbox's refusal of `VM_PROT_EXECUTE` `mmap()` on `/Library/GPUBundles/`. That was required only because the executable `NativeAdrenoMetalV2.bundle` lived under `/Library/GPUBundles/`, whereas `com.apple.WebKit.GPUProcess.sb` and `replayd` grant `file-map-executable` only on `/System/Library/Extensions/`.

Commit `7bd1199` reverted `1367d95` once Plan A (`dc5d3ac`) moved `NativeAdrenoMetalV2.bundle` (and `air-cache.nmpack`) to `/System/Library/Extensions` via `project-image`.

Our `gpucache-system-shader-cache-view.patch` strictly preserves `7bd1199` and closes every attack surface on the runtime cache view:

| Concern | Mitigation |
| --- | --- |
| Sandbox MAC policy bypass | **None.** Zero edits to `security/mac_file.c` or Sandbox hooks. `system.sb` already grants `file-read*` on `/Library/GPUBundles` to graphics sandboxes. |
| Executable code in `/Library/GPUBundles` | The kernel mounts `/Library/GPUBundles/NativeAdrenoMetal.cache` with **`MNT_RDONLY \| MNT_NOEXEC \| MNT_NOSUID \| MNT_NODEV`**. Even processes holding `file-map-executable` on `/Library/GPUBundles` (e.g., `WindowServer`, `mtlcompilerservice`) cannot execute code from the runtime cache view. |
| Unauthorized writes to shared cache | Backing `/private/var/tmp/NativeAdrenoMetal.cache` is forced to `uid 88` (`_windowserver`), `gid 0` (`wheel`), mode `0755` on every boot; sticky-bit `/private/var/tmp` blocks unprivileged rename/unlink. |
| Symlink / file-planting attack at boot | Both the backing dir and mount point (`/Library/GPUBundles` and `/Library/GPUBundles/NativeAdrenoMetal.cache`) are checked with `vnode_lookup(..., VNODE_LOOKUP_NOFOLLOW, ...)` and rejected with `ENOTDIR` unless `vnode_vtype(vp) == VDIR`. |
| Ownership presentation in view | Mounted with `native_bindfs_boot_mount = 1` (`BINDM_FORCE_ROOT`), so entries seen through `/Library/GPUBundles/NativeAdrenoMetal.cache` appear owned by `root:wheel` (`0:0`). It intentionally does **not** use `BINDM_INHERIT_DEVVP` (`2`), because cached `.nmir3` files are pure data, not rootless-trusted executable bundles. |
| Plan B / missing directory failure | Never panics. Under a read-only `/Library/GPUBundles` overlay (Plan B) without a pre-created empty `NativeAdrenoMetal.cache` mountpoint, step 3 records `0x300 + EROFS` and clients fall back cleanly to `seedPack` + per-process `cacheDir`. |
| `gpu-bundle-system=1` dependency | Removed. Unlike UniXNU's upstream patch, `muyu` does not depend on `native_owner_macos_gpu_addon()`, `native_cryptex_os_bind()`, or `native_gpu_bundle_system_view` because Plan A mounts `NativeAdrenoMetalV2.bundle` directly over `/System/Library/Extensions` via `project-image`. |

## Boot Arguments & Runtime Knobs

| Knob | Scope | Effect |
| --- | --- | --- |
| `gpu-prime-system=0` | Kernel boot-arg | Disables `native_owner_gpu_shader_cache_prepare()` (`native_gpu_shader_cache_view = 0`). Clients still use `seedPack` and per-process writable `cacheDir`. |
| `NATIVE_METAL_DISABLE_DISK_CACHE=1` | Process env | Disables `seedPack`, `sysCacheDir`, and `cacheDir` for that process. |
| `NATIVE_METAL_SEED_CACHE_PACK=<path>` | Process env | Overrides bundle `air-cache.nmpack` path (loaded via `pread()`, without `mmap()`). |
| `NATIVE_METAL_CACHE_DIR=<path>` | Process env | Overrides per-process writable `cacheDir`. |
| `NATIVE_METAL_AIR_CACHE_ONLY=1` | Process env | Refuses cold compiles on cache miss (diagnostic/determinism testing). |

### Kernel Boot Status (`native_gpu_shader_cache_view`)

Logged once during `native_owner_data_prepare()` as:

```text
owner Data: GPU shader cache /private/var/tmp/NativeAdrenoMetal.cache shown at /Library/GPUBundles/NativeAdrenoMetal.cache: step <S>, <ERR>
```

| Value | Meaning |
| --- | --- |
| `0` | Disabled via `gpu-prime-system=0` (or Data mount failed earlier) |
| `1` | Mounted read-only, non-executable at `/Library/GPUBundles/NativeAdrenoMetal.cache` |
| `0x100 + errno` | Step 1 failed: `mkdir` of backing directory |
| `0x200 + errno` | Step 2 failed: backing `VNODE_LOOKUP_NOFOLLOW`, `VDIR` check, or `vnode_setattr(88:0, 0755)` |
| `0x300 + errno` | Step 3 failed: `/Library/GPUBundles` or mountpoint `mkdir` / `VDIR` check (e.g., `0x300 + EROFS` on Plan B without empty dir) |
| `0x400 + errno` | Step 4 failed: `bindfs` `mount()` |

## Next-Boot Verification Checklist

Status: XNU patch verified offline with `git apply --check --whitespace=error` on the 168-patch `xnu-12377.121.6` tree; **pending kernel compilation and on-device boot verification**.

On the next kernel build + boot:

1. Confirm boot log line shows `step 4, 0` (and `native_gpu_shader_cache_view == 1`).
2. Verify backing ownership and mount flags:
   - `ls -ld /private/var/tmp/NativeAdrenoMetal.cache` → `drwxr-xr-x _windowserver wheel`
   - `mount | grep NativeAdrenoMetal.cache` → `bindfs ... (read-only, noexec, nosuid, nodev, dontbrowse)`
3. Confirm sandboxed clients record `sys=` hits alongside `pack=` hits in `os_log` (`nmv2-air-cache q=... writable=... sys=... pack=... seed=... cold=...`).
4. Confirm `WindowServer`, `replayd`, and `WebKit.GPU` load `NativeAdrenoMetalV2.bundle` from `/System/Library/Extensions` with zero Sandbox `exec` denials and zero `CA::OGL::SW` fallback.
