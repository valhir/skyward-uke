#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile and run all SM8635 (muyu) battery & charging offline C++20/C11 host tests under ASan + UBSan.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../.." && pwd)"
POWER_DIR="$ROOT/drivers/soc/power"
ADSP="$ROOT/drivers/soc/adsp"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-power-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
SANITIZE_FLAGS=(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
CFLAGS=(-std=c11 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}")
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror "${SANITIZE_FLAGS[@]}")

echo "Running Power offline tests from $ROOT..."

BATTMGR_OBJ="$TMP_DIR/BatteryBattmgr.o"
"$CC" "${CFLAGS[@]}" -I"$POWER_DIR/protocol" -c "$POWER_DIR/protocol/BatteryBattmgr.c" -o "$BATTMGR_OBJ"

GLINK_OBJ="$TMP_DIR/QcomGlink.o"
"$CC" "${CFLAGS[@]}" -I"$ADSP" -c "$ADSP/QcomGlink.c" -o "$GLINK_OBJ"

"$CXX" "${CXXFLAGS[@]}" -I"$POWER_DIR" "$POWER_DIR/tests/battmgr_host.cpp" "$BATTMGR_OBJ" -o "$TMP_DIR/battmgr_host"
"$TMP_DIR/battmgr_host"

"$CXX" "${CXXFLAGS[@]}" -I"$POWER_DIR" "$POWER_DIR/tests/power_values_host.cpp" "$BATTMGR_OBJ" -o "$TMP_DIR/power_values_host"
"$TMP_DIR/power_values_host"

"$CXX" "${CXXFLAGS[@]}" -I"$POWER_DIR" "$POWER_DIR/tests/charge_policy_host.cpp" "$BATTMGR_OBJ" -o "$TMP_DIR/charge_policy_host"
"$TMP_DIR/charge_policy_host"

"$CXX" "${CXXFLAGS[@]}" -DMUYU_POWER_GLINK=1 \
  -I"$ADSP" -I"$ROOT/drivers/common/include" -I"$POWER_DIR" \
  "$POWER_DIR/tests/glink_power_host.cpp" "$BATTMGR_OBJ" "$GLINK_OBJ" -o "$TMP_DIR/glink_power_host"
"$TMP_DIR/glink_power_host"

"$CXX" "${CXXFLAGS[@]}" -I"$POWER_DIR" "$POWER_DIR/tests/pmic_die_temp_host.cpp" -o "$TMP_DIR/pmic_die_temp_host"
"$TMP_DIR/pmic_die_temp_host"

"$CXX" "${CXXFLAGS[@]}" -I"$POWER_DIR" "$POWER_DIR/tests/adc5_auth_host.cpp" -o "$TMP_DIR/adc5_auth_host"
"$TMP_DIR/adc5_auth_host"

echo "6 Power C++ host tests PASSED"
