#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run ASan+UBSan host tests for MuyuKeyboard.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../../.." && pwd)"
DIR="$ROOT/drivers/board/muyu/keyboard"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-keyboard-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CXX="${CXX:-clang++}"
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)

echo "Running MuyuKeyboard ASan+UBSan host tests..."
"$CXX" "${CXXFLAGS[@]}" -I"$DIR" "$DIR/tests/keyboard_host.cpp" -o "$TMP_DIR/keyboard_host"
"$TMP_DIR/keyboard_host"
