#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile and run Xiaomi Pad 7 Pro (muyu) built-in speaker strict C11 checks,
# ACF header validation (when aw882xx_acf.bin is available), and ASan + UBSan host tests.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../../.." && pwd)"
AUDIO_DIR="$ROOT/drivers/board/muyu/audio"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-audio-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
C_WARN_FLAGS=(
  -std=c11 -Wall -Wextra -Werror
  -Wsign-compare -Wunused-function -Wmissing-field-initializers
  -Wincompatible-pointer-types-discards-qualifiers
)
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}")

echo "Running MuyuAudio strict C11 + ASan/UBSan host tests from $ROOT..."

python3 -m py_compile "$ROOT/tools/muyu-audio-acf.py" "$AUDIO_DIR/capture/board-header.py"

mkdir -p "$TMP_DIR/gen"
python3 "$ROOT/drivers/soc/wifi/board-header.py" "$ROOT/boards/muyu/board.toml" "$TMP_DIR/gen/MuyuWifiBoard.h"
python3 "$AUDIO_DIR/capture/board-header.py" "$ROOT/boards/muyu/board.toml" "$TMP_DIR/gen/MuyuMicBoard.h"

ACF_PATH="${1:-${MUYU_AUDIO_ACF:-}}"
if [[ -z "$ACF_PATH" ]]; then
  if [[ -f "$ROOT/../muyu-inputs/vendor/aw882xx_acf.bin" ]]; then
    ACF_PATH="$ROOT/../muyu-inputs/vendor/aw882xx_acf.bin"
  elif [[ -f "$HOME/muyu-inputs/vendor/aw882xx_acf.bin" ]]; then
    ACF_PATH="$HOME/muyu-inputs/vendor/aw882xx_acf.bin"
  fi
fi

if [[ -n "$ACF_PATH" ]]; then
  python3 "$ROOT/tools/muyu-audio-acf.py" "$ACF_PATH" --strict-stock --out-dir "$TMP_DIR/gen"
else
  echo "Skipping aw882xx_acf.bin generation check (no vendor ACF binary found)."
fi

"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$AUDIO_DIR" \
  -c "$AUDIO_DIR/reach/AudioSequence.c" -o "$TMP_DIR/AudioSequence.o"
"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$AUDIO_DIR" \
  -c "$AUDIO_DIR/reach/PianoAudioReach.c" -o "$TMP_DIR/PianoAudioReach.o"
"$CC" "${C_WARN_FLAGS[@]}" "${SANITIZE_FLAGS[@]}" -I"$AUDIO_DIR" \
  -c "$AUDIO_DIR/reach/PianoGpr.c" -o "$TMP_DIR/PianoGpr.o"

"$CXX" "${CXXFLAGS[@]}" -I"$AUDIO_DIR" -I"$TMP_DIR/gen" -I"$ROOT/drivers/soc/adsp" -I"$ROOT/drivers/common/include" \
  "$AUDIO_DIR/tests/audio_host.cpp" \
  "$TMP_DIR/AudioSequence.o" "$TMP_DIR/PianoAudioReach.o" "$TMP_DIR/PianoGpr.o" \
  -o "$TMP_DIR/audio_host"

"$TMP_DIR/audio_host"

"$CXX" "${CXXFLAGS[@]}" -I"$ROOT/drivers/soc/adsp" \
  "$AUDIO_DIR/tests/audio_binding.cpp" -o "$TMP_DIR/audio_binding"
"$TMP_DIR/audio_binding"
