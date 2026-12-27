<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #7 — Hardware Layer Composition (Merged into V3)

> **Status**: **Merged into V3** (DPU structural refactor). This document is a pointer stub; active implementation and design belong to the V3 DPU refactor track.

## Scope in V3

- **Direct scanout** for primary and secondary layers without GPU/CPU intermediate copies.
- **YUV ViG + QSEED4** plane bring-up for zero-copy hardware video overlay (currently disabled in IOMFB declarations: `IOMFBYUVSupportKey=false`, `IOMFBYUV420UnSupported=true`, `IOMFBYUVPackedUnSupported=true` in [`NativeGopDisplay.cpp`](../../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp)).
- **Multi-layer composition** beyond the current `IOMFBNumLayers.MaxNumLayers = 2` (primary + cursor).

## Known Prerequisites Before Enabling

1. **Cross-LM cursor DMA underrun root cause** (see [`docs/known-issues.md`](../../known-issues.md#L14-L17)):
   - `piano-dpu-cursor=1` (`DMA0`/`DMA1`) triggers `underrun=0x14000000` (`intf1=1 intf2=1`, `fsr=0x400`) on mouse movement, with `DMA0`/`DMA1` reporting `op=0` and `pixext c0=0/0/0 c1c2=0/0/0 c3=0/0/0`.
   - Under `ubwc=2`, `UBWC error 00ff0001` is also observed before revert.
   - `VIG0`/`VIG1` residual register state (`static=0xc0000101`, `src2=0`, `op=0x80000000`, `fetch=0x87`) differs from active UBWC4 frames (`static=0x40000000`, `op=0x80000001`, `fetch=0xc0087`) and must be cleanly scrubbed on disable/revert.
2. **SM8635 DPU 10.x cursor / pipe register verification**:
   - [`DpuCursor.h`](../../../drivers/soc/display/PianoDpu/DpuCursor.h#L10-L40) explicitly notes that DMA cursor programming values remain pending verification against the SM8635 DPU 10.x catalog / `msm_drm.ko`.
3. **Fault / rearm state hygiene (already resolved in current code)**:
   - `cursorRearmPending` handling in [`DpuFlip.h`](../../../drivers/soc/display/PianoDpu/DpuFlip.h#L560-L572) now explicitly ignores rearm and does **not** write `cursorRearmPending` back to `1` when `!cfg.cursorLab`.
   - `pianoDpuFlipIsFatalForUbwc` in [`PianoDpuFlipClient.h`](../../../drivers/soc/display/PianoDpu/PianoDpuFlipClient.h#L168-L175) still treats `ubwc && result == kPianoDpuFlipOff` as fatal, but cursor-off no longer returns `kPianoDpuFlipOff` and leaves `State::ready` + UBWC intact (covered by [`muyu_dpu_host.cpp`](../../../drivers/soc/display/PianoDpu/tests/muyu_dpu_host.cpp#L1076)).
4. **Live-FDT / vendor catalog check for `activeMixers()`**:
   - DPU 10.x `CTL_LAYER*` staging assumptions in `DpuSlices.h` must be validated on real hardware before scaling to multi-layer ViG + DMA composition.

## Verdict

**MERGED → V3** (do not pursue as a standalone idea branch).
