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

if [ -f "$SUPP_DIR/run-host-tests.sh" ]; then
  sh "$SUPP_DIR/run-host-tests.sh"
fi

echo "userland/wifi-services host checks: ALL PASSED"
