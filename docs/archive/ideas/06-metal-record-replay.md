<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Idea #6: Minimal Deterministic Metal Record & Replay (`.nmcap`)

- **Verdict**: **GO** (format spec + host container/pixel-diff harness implemented on branch `wt/ideas-b`; device capture hook is follow-up work in `NativeMetal`)
- **Gain**: High — enables pixel-accurate regression testing between host Apple GPU (`Metal.framework`) and tablet `NativeAdrenoMetalV2` on a single WindowServer composite frame without manual visual inspection or full-OS repro loops.
- **Effort**: Medium (v1 host container + pixel diff is ~1 day; adding the opt-in capture hook in `NativeAdrenoMetalV2.mm` + Apple GPU host replayer is ~2–4 days).
- **Risk**: Low — capture is strictly opt-in (env var / diagnostic flag) and reuses the existing zero-raw-pointer `CommandBatch` ABI.

## Feasibility & Evidence

Surveyed `~/muyu-ref/NativeMetal`:

1. **Existing zero-raw-pointer submission ABI (`schema/command_batch.schema`)**:
   - `NM_COMMAND_BATCH_MAGIC = 0x4e4d4342` (`NMCB`), ABI v1.2, little-endian.
   - Internal tables (`commands`, `resources`, `relocs`, `fences`, `payload`) use `u32` offsets relative to byte 0 — **no raw pointers**, IEEE CRC32 checksummed.
   - Full graphics + compute + blit opcodes (`BEGIN_PASS`, `END_PASS`, `BIND_RENDER_PIPELINE`, `DRAW_PRIMITIVES`, `DRAW_INDEXED_PRIMITIVES`, `BLIT_*`, `SET_VIEWPORT_SCISSOR`, `SET_GRAPHICS_CONSTANTS`, `SET_SHADER_UBO`, `PRESENT_SCANOUT`, etc.).
2. **Existing emit replay tool (`tools/nm-emit-replay/replay_emit_dump.cpp`)**:
   - Already replays `NMEMITF1` / `NMEMITF2` binary dumps containing a raw `CommandBatch` on the host through `nm_pm4_a740_emit_batch_inprocess`.
3. **Single capture choke point in `objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`**:
   - Command buffer submissions converge at `- [.. _commitBatchWithLiveSeeds:...]`, calling `nm_v2_batch_commit` / `nm_v2_batch_commit_with_seeds`.

## Minimal Deterministic `.nmcap` Format (v1)

A single-frame `.nmcap` file is a deterministic, length-prefixed binary container:

- **Header (32 bytes, little-endian)**:
  - `magic`: `b"NMCAP001"` (8 bytes)
  - `version`: `u32` (`1`)
  - `flags`: `u32` (`0` = default)
  - `chunk_count`: `u32`
  - `reserved`: `u32` (`0`)
  - `header_crc32`: `u32` (IEEE CRC32 of bytes `0..24`)
  - `pad`: `u32` (`0`)
- **Chunks** (repeated `chunk_count` times, each 16-byte header + payload):
  - `kind`: `u32`:
    - `1` = `META_JSON` (UTF-8 JSON: frame id, width, height, pixel_format, chip_id, compiler_revision, batch_count)
    - `2` = `RESOURCE_BLOB` (SHA-256 32 bytes + raw resource bytes for initial textures/buffers)
    - `3` = `COMMAND_BATCH` (raw `NMCB` bytes as submitted via `_commitBatchWithLiveSeeds:`)
    - `4` = `GOLDEN_FRAME` (width `u32`, height `u32`, format `u32` (`1`=RGBA8, `2`=BGRA8), raw pixel bytes)
  - `flags`: `u32`
  - `size`: `u64` (payload byte length)
  - `payload`: `size` bytes

## Host vs. Tablet Comparison Strategy

1. **Capture on tablet**: dump the first complete WindowServer composite frame's initial `IOSurface`/texture inputs (`RESOURCE_BLOB`), ordered `NMCB` batches (`COMMAND_BATCH`), and read back final scanout buffer (`GOLDEN_FRAME`).
2. **Replay on tablet** (deterministic PM4 check): replay `COMMAND_BATCH` through `nm_pm4_a740_emit_batch_inprocess` and hardware-execute on Adreno 735.
3. **Replay on host Apple GPU**: execute the equivalent Metal render passes against the same `RESOURCE_BLOB` inputs, producing an Apple-GPU `GOLDEN_FRAME`.
4. **Compare**: run `tools/metal-replay/nmcap.py diff-pixels <host.rgba> <tablet.rgba> --width W --height H --tolerance 2` to compute exact-match flag, max/mean absolute channel error, failing pixel percentage, and PSNR.

## v1 Deliverable

- Tool: [`tools/metal-replay/nmcap.py`](../../../tools/metal-replay/nmcap.py)
  - `pack` / `inspect` / `verify` for `.nmcap` containers
  - `diff-pixels` for RGBA8/BGRA8 framebuffer comparison (exact, max/mean diff, failing %, PSNR)
- Tests: [`tests/tools/test_nmcap.py`](../../../tests/tools/test_nmcap.py)
