#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile and run Xiaomi Pad 7 Pro (muyu) MuyuTouch strict C11 checks and ASan + UBSan host adversarial tests.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../../.." && pwd)"
TOUCH_DIR="$ROOT/drivers/board/muyu/touch"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-touch-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
C_WARN_FLAGS=(
  -std=c11 -Wall -Wextra -Werror
  -Wsign-compare -Wunused-function -Wmissing-field-initializers
  -Wincompatible-pointer-types-discards-qualifiers
)
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror -Wno-unused-function "${SANITIZE_FLAGS[@]}")

echo "Running MuyuTouch strict C11 + ASan/UBSan host tests from $ROOT..."

"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$TOUCH_DIR" -c "$TOUCH_DIR/GeniSpi.c" -o "$TMP_DIR/GeniSpi.o"
"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$TOUCH_DIR" -c "$TOUCH_DIR/NvtProtocol.c" -o "$TMP_DIR/NvtProtocol.o"
"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$TOUCH_DIR" -c "$TOUCH_DIR/NvtTouchCore.c" -o "$TMP_DIR/NvtTouchCore.o"

"$CXX" "${CXXFLAGS[@]}" -I"$TOUCH_DIR" \
  "$TOUCH_DIR/tests/muyu-touch-adversarial.cpp" \
  "$TMP_DIR/GeniSpi.o" "$TMP_DIR/NvtProtocol.o" "$TMP_DIR/NvtTouchCore.o" \
  -o "$TMP_DIR/muyu-touch-adversarial"

FW_PATH="${1:-${MUYU_TOUCH_FW:-}}"
if [[ -z "$FW_PATH" ]]; then
  if [[ -f "$ROOT/../muyu-inputs/vendor/novatek_nt36532_o81_fw_csot.bin" ]]; then
    FW_PATH="$ROOT/../muyu-inputs/vendor/novatek_nt36532_o81_fw_csot.bin"
  elif [[ -f "$HOME/muyu-inputs/vendor/novatek_nt36532_o81_fw_csot.bin" ]]; then
    FW_PATH="$HOME/muyu-inputs/vendor/novatek_nt36532_o81_fw_csot.bin"
  fi
fi

if [[ -n "$FW_PATH" ]]; then
  "$TMP_DIR/muyu-touch-adversarial" "$FW_PATH"
else
  "$TMP_DIR/muyu-touch-adversarial"
fi
