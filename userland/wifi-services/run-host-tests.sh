#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host-only syntax and unit checks for userland/wifi-services/.
# Old offline drafts piano-airportd-kick and piano-wifi-join were superseded by piano-wifi-supplicant.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SUPP_DIR="$SCRIPT_DIR/piano-wifi-supplicant"

sh -n "$SCRIPT_DIR/run-host-tests.sh"

if command -v plutil >/dev/null 2>&1; then
  for plist in "$SUPP_DIR"/*.plist; do
    [ -f "$plist" ] && plutil -lint "$plist"
  done
fi

if [ ! -f "$SUPP_DIR/tests/sae_host.c" ]; then
  echo "missing required test: $SUPP_DIR/tests/sae_host.c" >&2
  exit 1
fi

CC_BIN=${CC:-clang}
TMP_BIN=$(mktemp "${TMPDIR:-/tmp}/muyu-sae-host.XXXXXX")
trap 'rm -f "$TMP_BIN"' EXIT
"$CC_BIN" -std=c11 -O1 -Wall -Wextra -Werror "$SUPP_DIR/tests/sae_host.c" -o "$TMP_BIN"
"$TMP_BIN"

echo "userland/wifi-services host checks: ALL PASSED"
