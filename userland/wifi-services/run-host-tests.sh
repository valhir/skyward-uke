#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host-only lint, compile, and ASan/UBSan contract tests for userland/wifi-services/.
# Writes all temporary build outputs to a mktemp directory and removes it on exit.
# Does NOT wire into image/, trustcache, or hardware.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
WIFI_HDR_DIR="$REPO_ROOT/drivers/soc/wifi/PianoWifi"
JOIN_DIR="$SCRIPT_DIR/piano-wifi-join"
KICK_DIR="$SCRIPT_DIR/piano-airportd-kick"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/piano-wifi-services-host.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

CC="${CC:-clang}"
CFLAGS="-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer"

echo "[1/5] shell syntax check"
sh -n "$KICK_DIR/piano-airportd-kick.sh"
sh -n "$SCRIPT_DIR/run-host-tests.sh"

echo "[2/5] plist lint"
if command -v plutil >/dev/null 2>&1; then
  plutil -lint "$KICK_DIR/org.muyu.piano-airportd-kick.plist"
  plutil -lint "$JOIN_DIR/org.muyu.piano-wifi-join.plist"
else
  echo "SKIP: plutil not available on this host"
fi

echo "[3/5] BootJoin.h state machine & SET20 parser tests"
# shellcheck disable=SC2086
"$CC" $CFLAGS \
  "$JOIN_DIR/test_boot_join_host.c" \
  -o "$tmp/test_boot_join_host"
"$tmp/test_boot_join_host"

echo "[4/5] profile_io + join_cli contract tests"
# shellcheck disable=SC2086
"$CC" $CFLAGS -DPIANO_WIFI_JOIN_NO_MAIN \
  -I"$WIFI_HDR_DIR" -I"$JOIN_DIR" \
  "$JOIN_DIR/profile_io.c" \
  "$JOIN_DIR/join_cli.c" \
  "$JOIN_DIR/test_profile_io_and_cli_host.c" \
  -o "$tmp/test_profile_io_and_cli_host"
"$tmp/test_profile_io_and_cli_host"

echo "[5/5] standalone host CLI build & smoke checks (CoreWLAN disabled)"
# shellcheck disable=SC2086
"$CC" $CFLAGS \
  -I"$WIFI_HDR_DIR" -I"$JOIN_DIR" \
  "$JOIN_DIR/profile_io.c" \
  "$JOIN_DIR/join_cli.c" \
  -o "$tmp/piano-wifi-join"
contract=$("$tmp/piano-wifi-join" --print-contract)
printf '%s\n' "$contract"
case "$contract" in
  *'"wired":false'*'"corewlan_enabled":false'*'"keychain_cleared":false'*) ;;
  *)
    echo "FAIL: unexpected --print-contract output" >&2
    exit 1
    ;;
esac

if "$tmp/piano-wifi-join" --psk should-be-rejected >/dev/null 2>&1; then
  echo "FAIL: unknown flag --psk was unexpectedly accepted" >&2
  exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
  if "$tmp/piano-wifi-join" --validate-only >/dev/null 2>&1; then
    echo "FAIL: --validate-only succeeded as non-root" >&2
    exit 1
  fi
fi

echo "userland/wifi-services host checks: ALL PASSED"
