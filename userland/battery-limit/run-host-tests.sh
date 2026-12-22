#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/muyu-battery-limit-test.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

clang -std=c11 -Wall -Wextra -Werror -O1 -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$DIR" "$DIR/tests/test_battery_limit.c" -o "$TMP/test_battery_limit"
"$TMP/test_battery_limit"

if command -v xcrun >/dev/null 2>&1; then
    python3 "$DIR/build.py" "$TMP/build-host" host --pagesize 16384
    python3 "$DIR/build.py" "$TMP/build-arm64e" macos27 --pagesize 16384
    "$TMP/build-host/usr/local/bin/muyu-battery-limit" --default-80 --dry-run
    "$TMP/build-host/usr/local/bin/muyu-battery-limit" 100 --dry-run
    "$TMP/build-host/usr/local/bin/muyu-battery-limit" --legacy-ship-limit 80 --dry-run
    if "$TMP/build-host/usr/local/bin/muyu-battery-limit" 49 --dry-run 2>/dev/null; then
        echo "ERROR: limit 49 should have been rejected" >&2
        exit 1
    fi
fi

echo "muyu-battery-limit host tests passed"
