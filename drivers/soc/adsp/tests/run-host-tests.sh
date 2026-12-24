#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/adsp-host.XXXXXXXX")
trap 'rm -rf "$out"' EXIT HUP INT TERM
cc=${CC:-cc}
cxx=${CXX:-c++}
san="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g"
"$cc" -std=c11 -Wall -Wextra -Werror $san -I"$root/soc/adsp" -c "$root/soc/adsp/FatVolume.c" -o "$out/fat.o"
"$cc" -std=c11 -Wall -Wextra -Werror $san -I"$root/soc/adsp" -c "$root/soc/adsp/QcomMdt.c" -o "$out/mdt.o"
"$cc" -std=c11 -Wall -Wextra -Werror $san -I"$root/soc/adsp" -c "$root/soc/adsp/QcomQmp.c" -o "$out/qmp.o"
"$cc" -std=c11 -Wall -Wextra -Werror $san -I"$root/soc/adsp" -c "$root/soc/adsp/QcomSmem.c" -o "$out/smem.o"
"$cxx" -std=c++20 -Wall -Wextra -Werror $san -I"$root/soc/adsp" -I"$root/common/include" \
  "$root/soc/adsp/tests/adsp_parsers_host.cpp" \
  "$out/fat.o" "$out/mdt.o" "$out/qmp.o" "$out/smem.o" -o "$out/adsp_parsers_host"
"$out/adsp_parsers_host"
