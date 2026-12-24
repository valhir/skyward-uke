#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run strict C11 + ASan+UBSan host tests for MuyuSensors.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../../.." && pwd)"
DIR="$ROOT/drivers/board/muyu/sensors"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-sensors-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
CFLAGS=(-std=c11 -Wall -Wextra -Werror -Wsign-compare -Wunused-function -Wmissing-field-initializers "${SANITIZE_FLAGS[@]}")
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}")

echo "Running MuyuSensors strict C11 + ASan/UBSan host tests..."
"$CC" "${CFLAGS[@]}" -I"$DIR" -c "$DIR/SensorsCore.c" -o "$TMP_DIR/SensorsCore.o"
"$CXX" "${CXXFLAGS[@]}" -I"$DIR" "$DIR/tests/sensors_host.cpp" "$TMP_DIR/SensorsCore.o" -o "$TMP_DIR/sensors_host"
"$TMP_DIR/sensors_host"
