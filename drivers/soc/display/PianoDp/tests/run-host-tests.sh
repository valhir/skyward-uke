#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BIN=$(mktemp "${TMPDIR:-/tmp}/piano-dp-host.XXXXXX")
trap 'rm -f "$BIN"' EXIT

clang++ -std=c++17 -O1 -g \
    -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$DIR/.." \
    "$DIR/piano_dp_host.cpp" \
    -o "$BIN"

"$BIN"
