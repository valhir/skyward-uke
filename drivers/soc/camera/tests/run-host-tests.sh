#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile and run all SM8635 (muyu) camera & virtual UVC offline C++20 host tests under ASan + UBSan.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../../.." && pwd)"
CAM_DIR="$ROOT/drivers/soc/camera"
COMMON_INC="$ROOT/drivers/common/include"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/muyu-camera-tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

CXX="${CXX:-clang++}"
CXXFLAGS=(-std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)

echo "Running Camera & Virtual UVC offline tests from $ROOT..."

"$CXX" "${CXXFLAGS[@]}" -I"$CAM_DIR" "$CAM_DIR/tests/camera_isp_host.cpp" -o "$TMP_DIR/camera_isp_host"
"$TMP_DIR/camera_isp_host"

"$CXX" "${CXXFLAGS[@]}" -I"$CAM_DIR" "$CAM_DIR/tests/camera_uvc_host.cpp" -o "$TMP_DIR/camera_uvc_host"
"$TMP_DIR/camera_uvc_host"

"$CXX" "${CXXFLAGS[@]}" -I"$CAM_DIR" -I"$COMMON_INC" "$CAM_DIR/tests/camera_core_host.cpp" -o "$TMP_DIR/camera_core_host"
"$TMP_DIR/camera_core_host"

echo "3 Camera & Virtual UVC C++ host tests PASSED"
