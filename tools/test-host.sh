#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Discover test runners; this script intentionally does not execute them.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
printf '%s\n' 'Host test runners (discovery only; not executed):'
find "$root/drivers" "$root/firmware" "$root/userland" -type f \
  \( -name 'run-host-tests.sh' -o -name 'run_host_tests.py' -o -name 'run.sh' \) -print | sort | sed "s#^$root/##"
