#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu

OUT=${1:-cursor-scan-$(date +%Y%m%dT%H%M%S)}
PATTERN='UBWC error|underrun|SMMU fault|revert|flip refused|CPU composition skipped'

if ! dmesg >/dev/null 2>&1; then
  echo "cursor-scan: cannot read dmesg (non-root? re-run with sudo)" >&2
  exit 1
fi

mkdir -p "$OUT"
SRC="$OUT/warp_cursor.m"
BIN="${CURSOR_SCAN_BIN:-$OUT/warp_cursor}"
if [ -n "${CURSOR_SCAN_BIN:-}" ]; then
  test -x "$BIN"
else
  cat > "$SRC" <<'M'
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#include <stdio.h>
#include <unistd.h>

static int clamp_int(int v, int lo, int hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

int main(void) {
  @autoreleasepool {
    CGDirectDisplayID mainId = CGMainDisplayID();
    CGRect bounds = CGDisplayBounds(mainId);
    size_t pixW = CGDisplayPixelsWide(mainId);
    size_t pixH = CGDisplayPixelsHigh(mainId);
    int w = (int)bounds.size.width;
    int h = (int)bounds.size.height;
    if (w < 2 || h < 2) {
      fprintf(stderr, "cursor-scan: invalid display bounds %dx%d\n", w, h);
      return 1;
    }
    int maxX = w > 2 ? w - 2 : w - 1;
    int maxY = h - 1;
    int mid = w / 2;
    int yMain = clamp_int(h / 5, 0, maxY);
    int ySweep = clamp_int((h * 3) / 8, 0, maxY);
    printf("display bounds=%dx%d pixels=%zux%zu mid=%d\n", w, h, pixW, pixH, mid);
    fflush(stdout);

    int baseXs[] = {
      clamp_int(w / 16, 0, maxX),
      clamp_int(w / 4, 0, maxX),
    };
    for (unsigned i = 0; i < sizeof(baseXs) / sizeof(baseXs[0]); i++) {
      CGWarpMouseCursorPosition(CGPointMake(baseXs[i], yMain));
      printf("cursor %d %d\n", baseXs[i], yMain);
      fflush(stdout);
      usleep(150000);
    }

    int seamOffStart = -130;
    int seamOffEnd = 80;
    for (int off = seamOffStart; off <= seamOffEnd; off += 10) {
      int x = clamp_int(mid + off, 0, maxX);
      CGWarpMouseCursorPosition(CGPointMake(x, yMain));
      printf("cursor %d %d\n", x, yMain);
      fflush(stdout);
      usleep(150000);
    }

    int tailXs[] = {clamp_int((w * 11) / 16, 0, maxX), maxX, 0};
    for (unsigned i = 0; i < sizeof(tailXs) / sizeof(tailXs[0]); i++) {
      CGWarpMouseCursorPosition(CGPointMake(tailXs[i], yMain));
      printf("cursor %d %d\n", tailXs[i], yMain);
      fflush(stdout);
      usleep(150000);
    }

    int edge[][2] = {{maxX, 0}, {maxX, maxY}, {0, maxY}, {0, 0}};
    for (unsigned i = 0; i < 4; i++) {
      CGWarpMouseCursorPosition(CGPointMake(edge[i][0], edge[i][1]));
      printf("cursor %d %d\n", edge[i][0], edge[i][1]);
      fflush(stdout);
      usleep(150000);
    }

    double sweepStart = clamp_int(w / 16, 0, maxX);
    double sweepSpan = (double)maxX - sweepStart;
    for (int i = 0; i <= 120; i++) {
      double x = sweepStart + (sweepSpan * i / 120.0);
      CGWarpMouseCursorPosition(CGPointMake(x, ySweep));
      usleep(41666);
    }
  }
  return 0;
}
M
  clang -arch arm64 -mmacosx-version-min=14.0 -framework Foundation -framework CoreGraphics -framework ApplicationServices "$SRC" -o "$BIN"
fi

: > "$OUT/dmesg.log"
DP=""
cleanup() {
  if [ -n "$DP" ]; then
    kill "$DP" 2>/dev/null || true
    wait "$DP" 2>/dev/null || true
  fi
}
trap cleanup EXIT INT TERM

(
  while sleep 0.5; do
    matches=$(dmesg 2>/dev/null | grep -Ei "$PATTERN" || true)
    [ -n "$matches" ] || continue
    if [ -s "$OUT/dmesg.log" ]; then
      printf '%s\n' "$matches" | grep -Fvxf "$OUT/dmesg.log" >> "$OUT/dmesg.log" || true
    else
      printf '%s\n' "$matches" >> "$OUT/dmesg.log"
    fi
  done
) &
DP=$!

"$BIN" | tee "$OUT/coordinates.log"
cleanup
DP=""

if grep -Ein "$PATTERN" "$OUT/dmesg.log"; then
  echo "FAIL $OUT"
  exit 1
else
  echo "PASS $OUT"
fi
