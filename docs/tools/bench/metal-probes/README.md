<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Metal Regression Probes (`tools/bench/metal-probes/`)

Standalone MIT-licensed Metal regression probes imported cleanly from
`sqlsec/Snapdragon-Hackintosh` commit `eaa3489d52e7bc3b552530f6d96547f0ab8f8c2a`
(`tools/stage4-native-metal/probes/`). See [`LICENSE`](../../../../tools/bench/metal-probes/LICENSE) (MIT) and
[`ORIGIN.toml`](../../../../tools/bench/metal-probes/ORIGIN.toml) for full provenance and per-file commits.

## Files

| File | Upstream commit | Purpose | Extra flags / SPI |
| --- | --- | --- | --- |
| `mip_writes.mm` | `eb81bd3` | Compute shader `texture2d::write()` across 4 mip levels and 2–8 bound textures without rebinding | None |
| `pixel_regression.m` | `f1ea160` | 21-item Metal + CoreImage + IOSurface pixel regression dump (writes `.rgba8` and `.png` to `argv[1]`, default `/tmp/pixel-reg`) | Optional `[output-dir [13-icon-input.bgra]]` |
| `surface_callback_order.mm` | `f22a67c` | Checks enqueue/commit ordering and `addScheduledHandler` / `addCompletedHandler` visibility against an `IOSurface`-backed `BGRA8Unorm` texture | Optional `--require-visible` |
| `submission_wait.mm` | `7a26f74` | Checks `-[MTLCommandBuffer commitAndWaitUntilSubmitted]` separation from scheduled callback delivery | Private NativeMetal SPI (exits `2` if absent); optional `--require-submit` |
| `threadgroup_memory.mm` | `7cbb44b` | Verifies dynamic `threadgroup` memory offsets across swapped layouts and the 32 KiB boundary | None |

## Dependency & Portability Audit

- **Zero sqlsec-specific headers or helpers**: every probe includes only standard macOS system frameworks (`Foundation`, `Metal`, and where needed `IOSurface`, `AppKit`, `CoreImage`, `QuartzCore`) and C/C++ standard headers.
- **No hardcoded user/repo paths**:
  - `pixel_regression.m` defaults its output directory to `/tmp/pixel-reg` (overridable via `argv[1]`) and captures 16 system app icons from standard macOS paths (`/System/Library/CoreServices/...`, `/System/Applications/...`, `/bin/zsh`) unless a pre-captured `13-icon-input.bgra` fixture is passed via `argv[2]`.
  - Upstream comments in `pixel_regression.m` mention `Adreno X1-85 (NativeAdrenoMetalV2)` and `macOS 27 (arm64e)`; the code itself uses `MTLCreateSystemDefaultDevice()` and runs against any Metal device.
  - On MUYU (SM8635 / Adreno 735), UBWC private texture behavior, `commitAndWaitUntilSubmitted` SPI availability, and scheduled-handler handoff timing depend on the live device/driver stack (待对照 muyu 实时 FDT/厂商模块核实).
- **License headers**: `surface_callback_order.mm` and `submission_wait.mm` had `// SPDX-License-Identifier: MIT` prepended on line 1; all other probe code is verbatim from upstream `eaa3489`.

## Compile & Run on macOS arm64 / arm64e

Do not compile Metal probes during offline audits. On a macOS arm64/arm64e host (use `-arch arm64e` and `codesign --force --sign - --pagesize 4096` when targeting a 4K-page MUYU macOS bring-up environment):

```sh
OUT="$(mktemp -d)"

# Compute mip writes (4 cycles x 4 mip levels x 2/4/8 textures)
xcrun clang++ -arch arm64e -O2 -std=c++17 -fobjc-arc \
    tools/bench/metal-probes/mip_writes.mm \
    -framework Metal -framework Foundation -o "$OUT/mip_writes"
codesign --force --sign - --pagesize 4096 "$OUT/mip_writes"
"$OUT/mip_writes"

# 21-item Metal + CoreImage + IOSurface pixel regression suite
xcrun clang -arch arm64e -O2 -fobjc-arc \
    tools/bench/metal-probes/pixel_regression.m \
    -framework AppKit -framework CoreImage -framework Foundation \
    -framework IOSurface -framework Metal -framework QuartzCore \
    -o "$OUT/pixel_regression"
codesign --force --sign - --pagesize 4096 "$OUT/pixel_regression"
"$OUT/pixel_regression" "$OUT/pixel-reg-out"

# IOSurface enqueue/commit & callback ordering
xcrun clang++ -arch arm64e -O2 -std=c++17 -fobjc-arc \
    tools/bench/metal-probes/surface_callback_order.mm \
    -framework Foundation -framework Metal -framework IOSurface \
    -o "$OUT/surface_callback_order"
codesign --force --sign - --pagesize 4096 "$OUT/surface_callback_order"
"$OUT/surface_callback_order" # add --require-visible for strict scheduled visibility

# NativeMetal commitAndWaitUntilSubmitted SPI probe (exits 2 if unsupported)
xcrun clang++ -arch arm64e -O2 -std=c++17 -fobjc-arc \
    tools/bench/metal-probes/submission_wait.mm \
    -framework Foundation -framework Metal \
    -o "$OUT/submission_wait"
codesign --force --sign - --pagesize 4096 "$OUT/submission_wait"
"$OUT/submission_wait" # add --require-submit to fail on gate timeouts

# Dynamic threadgroup memory offsets & 32 KiB limit
xcrun clang++ -arch arm64e -O2 -std=c++17 -fobjc-arc \
    tools/bench/metal-probes/threadgroup_memory.mm \
    -framework Metal -framework Foundation \
    -o "$OUT/threadgroup_memory"
codesign --force --sign - --pagesize 4096 "$OUT/threadgroup_memory"
"$OUT/threadgroup_memory"
```

Replace `-arch arm64e` with `-arch arm64` (and drop `--pagesize 4096`) when compiling golden references on a standard 16K-page Apple Silicon Mac.

Note: `pixel_regression.m` contains two unused/shadowed upstream locals (`zero[4]` in test 20 and `W`/`H`/`buf` shadowed inside tests 20–21); kept unmodified for exact provenance against sqlsec `eaa3489`.
