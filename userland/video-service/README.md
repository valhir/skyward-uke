<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoVideoService (`.videodecoder` factory for sandboxed clients)

`PianoVideoService.bundle` is a clean-room (`BSD-2-Clause-Patent`) CoreMedia
`.videodecoder` plug-in that allows sandboxed `VTDecoderXPCService` clients
(Safari, WebKit, QuickTime, Photos, TV, and App Sandbox apps) to discover and
route hardware video decode requests through `PianoVideo`'s paravirtualized
HFI V4 decoders.

## Why it is needed

On macOS 27.x, `VTDecoderXPCService` skips in-process-only paravirtualized
decoders unless a decoder specification explicitly names one with
`kVTVideoDecoderSpecification_DecoderID = "paravirtualized:<vtId>"`.

This bundle registers the four codecs advertised by
`drivers/soc/video/PianoVideo/vt/PianoVideoVTEnc.h::buildDecoderInventory`
(`avc1`, `hvc1`/`hev1`, `av01`, `vp09`) with:

- `CMFactoryFunction = PianoVideoServiceCreateInstance`
- `VTRating = 300` (strictly below `PianoVideo`'s host rating `400`, so
  in-process clients that can open `AppleVideoToolboxParavirtualizationDriver`
  keep decoding directly)
- `VTAllowSandboxedDecode` and `CMDependencies` omitted so
  `VTDecoderXPCService` may select the plug-in
- `PianoVideoServiceMap.h` failing closed (`nullptr` ->
  `kVTCouldNotFindVideoDecoderErr`) for unknown FourCCs

## Staging and overlay layout

- **Primary (Project Overlay union mount)**:
  `System/Library/Video/Plug-Ins/PianoVideoService.bundle` mounted
  `MNT_RDONLY | MNT_UNION` via `tools/project_overlay.py` (`DAILY_DRIVER_MOUNTS`).
- **Fallback (`image/bringup/project-links.sh`)**:
  If the bundle is absent from `/System/Library/Video/Plug-Ins` but staged under
  `/Library/Application Support/Muyu/Video/Plug-Ins/PianoVideoService.bundle`,
  `wire_video_service()` creates an idempotent symlink at
  `/Library/Video/Plug-Ins/PianoVideoService.bundle`. (Runtime sandbox loading
  from `/Library/Video/Plug-Ins` on macOS 27.x is secondary to the
  `/System/Library/Video/Plug-Ins` union mount.)

## Clean-room provenance & SM8635 hardware notes

- Architecture adapted from the BSD-2-Clause-Patent `userland/video-service/`
  pattern in `erhai` (`Sm8750VideoService.cpp`), rewritten against `muyu`'s
  `PianoVideo` decoder IDs (`com.unixnu.pianovideo.decoder.{avc,hevc,vp9,av1}`)
  and inventory schema. No GPL/LGPL/AGPL or vendor files were copied.
- `VTDecoderCapabilities` is intentionally omitted until SM8635 Iris VPU30
  (`vpu30_2v.mbn`) per-codec resolution/bit-depth limits are verified live;
  `待对照 muyu 实时 FDT/厂商模块核实`.
- Default 4 KiB XNU kernel build behavior and `WallpaperAerialsExtension` are
  unchanged.
