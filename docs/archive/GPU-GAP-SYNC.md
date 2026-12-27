# GPU / Display Gap Audit vs `erhai-full`

Audit of 5 reference commits from `~/muyu-ref/erhai-full` against `main` (`0b484b0`).
No speculative GPU code changes are made on this branch.

## Summary Matrix

| Ref Commit | Topic | Status | Risk / Effort | Notes |
| --- | --- | --- | --- | --- |
| `6e4915ec` | 63.5 GiB WindowServer window / 512 GiB aperture | `HAVE` (N/A) | None | Already exceeded by per-process TTBR0 VM (`GpuClientVaStart = 4 GiB` to `2^input_bits`). |
| `29f704f8` | YCbCr in-place 4:2:0 planes + matrix/plane | `MISSING` | Med / Med | Requires external NativeMetal + Rust bridge patch; not in `userland/native-metal-v2/patches/`. |
| `7fd66320` | Tiered BO cache role bits in kernel ABI | `MISSING` | Low / Low | `NativeAdrenoAbiDeviceInfo::flags` lacks role bits; Turnip `va_size` heuristic hits every client. |
| `0af6ae3f` | DisplayHold watermark at `swap_submit` | `HAVE` | None | Landed in `d3994b3` with host tests. |
| `f083c8bf` | FrameInfo keys & classic notifications | `HAVE` | None | Landed in `2e33d6b` with host tests. |

## Detailed Path Mapping

### 1. `6e4915ec` — 63.5 GiB GPU Window / 512 GiB Aperture (`HAVE` / N/A)
- **Ref (`erhai-full`)**: `drivers/soc/gpu/Sm8750Gpu/adreno830/{A830Regs.h,Adreno830Board.h,Adreno830Start.cpp,NativeAdrenoGpuContext.{h,cpp},NativeAdrenoPublish.{h,cpp},NativeAdrenoSmmuContext.h,NativeAdrenoUserClient.{h,cpp}}`, `drivers/soc/gpu/tests/client-windows.cpp`, `tests/turnip/test_bo_cache_slot_budget.cpp`.
- **Ours (`muyu`)**: `drivers/soc/gpu/drivers/Adreno740/NativeAdrenoGpuContext.h:27` (`GpuClientVaStart=0x100000000`, `NativeAdrenoProcessVm`), `NativeAdrenoPublish.cpp:193-194` (`clientWindowBytes(input_bits)` returns `(1 << input_bits) - GpuClientVaStart` for `32 < input_bits <= 48`), `NativeAdrenoUserClient.cpp:170-180,609`.
- **Why no port needed**: `erhai-full` carved a shared 256 GiB aperture into static per-client slots where slot 0 (WindowServer) got 3.5 GiB. We already give every user client its own TTBR0 address space up to `2^input_bits - 4 GiB` (matching Linux `adreno_private_vm_size`). Only verify `input_bits` in live `GpuTraceConfig` logs if VA exhaustion ever appears.

### 2. `29f704f8` — YCbCr In-Place Planes & Matrix/Plane Propagation (`MISSING`)
- **Ref (`erhai-full`)**: `userland/metal/NativeMetal/NativeBridgeMetalFrontend.mm`, `userland/metal/NativeMetal/bridge/NativeMetalObjects.{h,rs}`, `overlay/metal/NativeAdrenoMetalPlugin.mm`, `tests/metal/{test_texture_view_descriptor.{mm,py},test_ycbcr_in_place_frontend.cpp,ycbcr_in_place_frontend.py}`.
- **Ours (`muyu`)**: No vendored `NativeMetal` source; overlay lives in `userland/native-metal-v2/patches/` (`0001`–`0019`). None forward `kIOSurfaceYCbCrMatrix`, unify `isInPlaceYCbCr420Request()`, or map `/private/var/ngpu/debug/no-ycbcr-planes` to `NATIVE_METAL_YCBCR_PLANES=0`. Existing touches: `0004` (`!bindBiPlanarYCbCr` UBWC scanout guard) and `0017` (plane1 retain).
- **Risk / Effort**: Medium / Medium — touches Metal frontend, Rust bridge FFI, and plugin env plumbing; needs re-basing onto our `native-metal-v2` base and testing with BT.709/BT.2020/P3 video surfaces.

### 3. `7fd66320` — Tiered BO Cache Role Bits (`MISSING`)
- **Ref (`erhai-full`)**: `drivers/soc/gpu/Sm8750Gpu/adreno830/{NativeAdrenoABI.h,NativeAdrenoPublish.{h,cpp},NativeAdrenoUserClient.{h,cpp},tests/test_userclient.cpp}`, `tests/turnip/test_bo_cache_slot_budget.cpp`, Turnip patch `0039-turnip-darwin-bo-cache-panel-budget.patch`.
- **Ours (`muyu`)**: `drivers/soc/gpu/drivers/Adreno740/NativeAdrenoABI.h:162-165` defines only `NativeAdrenoDeviceClientIova` (1) and `NativeAdrenoDeviceCachedCoherent` (2). `NativeAdrenoUserClient.h:46` already tracks `render_server_`, and `NativeAdrenoPublish.cpp:16` knows `WindowServer`, so publishing role bits in `NativeAdrenoAbiDeviceInfo::flags` is straightforward.
- **Note**: Under per-process VM every client has `va_size >= 4 GiB`, so any Turnip heuristic checking `va_size >= 2 GiB` treats every app as the render server instead of ordinary tier.
- **Risk / Effort**: Low / Low — additive ABI flag bits + host test + Turnip consumer patch.

### 4. `0af6ae3f` — DisplayHold Watermark at `swap_submit` (`HAVE`)
- **Ref (`erhai-full`)**: `drivers/soc/display/NativeGopDisplay/{GopCompose.h,NativeGopDisplay.cpp}`, `drivers/soc/display/tests/display-hold.cpp`.
- **Ours (`muyu`)**: Landed in `d3994b3` — `drivers/soc/display/NativeGopDisplay/GopCompose.h:602-610` (`SwapSyncTable`), `NativeGopDisplay.cpp:829,3704-3885`, and `tests/gop_host.cpp:2681`.

### 5. `f083c8bf` — FrameInfo Keys & Classic Notifications (`HAVE`)
- **Ref (`erhai-full`)**: `drivers/soc/display/NativeGopDisplay/{GopFrameInfo.h,NativeGopDisplay.cpp,tests/gop_host.cpp}`.
- **Ours (`muyu`)**: Landed in `2e33d6b` — `drivers/soc/display/NativeGopDisplay/GopFrameInfo.h`, `NativeGopDisplay.cpp:376-377,5422-5434` (`finfo_support_io_shared_queue()` returns `false`), and `tests/gop_host.cpp:44`.

## Recommended PR Order

1. **PR 1 (`7fd66320` — Kernel ABI + host test)**: Add `NativeAdrenoDeviceRenderServer` / `NativeAdrenoDeviceLargeClient` flag bits to `NativeAdrenoABI.h`, populate them in `NativeAdrenoPublish.cpp` / `NativeAdrenoUserClient.{h,cpp}`, add unit test. Low risk, cuts wasted BO-cache RAM across ordinary apps once Turnip reads the bits.
2. **PR 2 (`7fd66320` — Turnip consumer patch)**: Follow-up patch in our Turnip/NativeMetal series consuming the new `flags` bits in `darwin_cache_default_mb()`.
3. **PR 3 (`29f704f8` — YCbCr in-place planes)**: Add `native-metal-v2` patch(es) for `kIOSurfaceYCbCrMatrix` forwarding, `iosurfacePlane` / `ycbcrInPlace` preservation on views, `isInPlaceYCbCr420Request()`, and `NATIVE_METAL_YCBCR_PLANES=0` opt-out; validate with BT.709/BT.2020 video + WindowServer.
4. **No PR needed** for `6e4915ec` (verify `input_bits` in logs only), `0af6ae3f`, or `f083c8bf`.
