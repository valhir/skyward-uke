#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
#
# Host-side T2 orchestrator: pre-flight checks, image staging, device-side
# background flash launch, and reconnect-resilient log polling.
#
# Risk analysis:
#   - boot_a and userdata are untouched; Android can always boot normally.
#   - Worst case is sda33 (macos_esp) being half-written (e.g. USB disconnect
#     or crash), which only affects macOS booting and can always be recovered
#     from Android by reflashing the rollback ESP image onto /dev/block/sda33.
#
# Authorization gate:
#   - Requires T2_AUTHORIZED=YES in the environment; otherwise aborts immediately.

set -eu

if [ "${T2_AUTHORIZED:-}" != "YES" ]; then
    echo "ERROR: T2_AUTHORIZED=YES is required to run T2 on a device. Aborting." >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DEVICE_SCRIPT_LOCAL="${SCRIPT_DIR}/t2-device.sh"

BUILD_ROOT="${MUYU_BUILD_DIR:-$HOME/muyu-build}"
NEW_IMG="${T2_NEW_IMG:-$BUILD_ROOT/winG-repro-12g/esp-c2-winG2-repro.img}"
NEW_SHA="${T2_NEW_SHA:-fcc19c5225a389e55f1c340c5765c1997d70b34d921511943891e0239c3cd62e}"
ROLLBACK_IMG="${T2_ROLLBACK_IMG:-$BUILD_ROOT/persist-esp-12g/esp-c2-winF-phase1-nomenu-27ff.img}"
ROLLBACK_SHA="${T2_ROLLBACK_SHA:-e5806fdf18c87bc4b6284daf950aa19dd10f707aa778a0d83ab2453e711aceed}"

TARGET_SYMLINK="/dev/block/by-name/macos_esp"
TARGET_DEV="/dev/block/sda33"
EXPECTED_BYTES="1073741824"
MIN_DATA_FREE_KIB="2621440" # 2.5 GiB in KiB (2.5 * 1024 * 1024)

DEVICE_STAGE_DIR="/data/local/tmp"
DEVICE_NEW_IMG="${DEVICE_STAGE_DIR}/t2-new.img"
DEVICE_ROLLBACK_IMG="${DEVICE_STAGE_DIR}/t2-rollback.img"
DEVICE_SCRIPT_REMOTE="${DEVICE_STAGE_DIR}/t2-device.sh"
DEVICE_LOG="${DEVICE_STAGE_DIR}/t2.log"
POLL_INTERVAL="${T2_POLL_INTERVAL:-5}"

adb_cmd() {
    if [ -n "${ADB_SERIAL:-}" ]; then
        adb -s "$ADB_SERIAL" "$@"
    else
        adb "$@"
    fi
}

host_sha256() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    elif command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        echo "ERROR: neither shasum nor sha256sum found on host" >&2
        exit 1
    fi
}

# --- Host local file verification ---
for req in "$DEVICE_SCRIPT_LOCAL" "$NEW_IMG" "$ROLLBACK_IMG"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: missing required host file: $req" >&2
        exit 1
    fi
done

actual_local_new="$(host_sha256 "$NEW_IMG")"
if [ "$actual_local_new" != "$NEW_SHA" ]; then
    echo "ERROR: local NEW_IMG SHA mismatch: got $actual_local_new expected $NEW_SHA" >&2
    exit 1
fi
actual_local_rb="$(host_sha256 "$ROLLBACK_IMG")"
if [ "$actual_local_rb" != "$ROLLBACK_SHA" ]; then
    echo "ERROR: local ROLLBACK_IMG SHA mismatch: got $actual_local_rb expected $ROLLBACK_SHA" >&2
    exit 1
fi
echo "Host images verified:"
echo "  NEW_IMG:      $NEW_IMG ($actual_local_new)"
echo "  ROLLBACK_IMG: $ROLLBACK_IMG ($actual_local_rb)"

# --- Device pre-flight checks ---
echo "Waiting for adb device..."
adb_cmd wait-for-device

su_id="$(adb_cmd shell "su -c id" | tr -d '\r')"
case "$su_id" in
    *uid=0*) ;;
    *)
        echo "ERROR: su -c id did not return uid=0 (got: $su_id)" >&2
        exit 1
        ;;
esac

resolved_esp="$(adb_cmd shell "readlink -f $TARGET_SYMLINK" | tr -d '\r\n')"
if [ "$resolved_esp" != "$TARGET_DEV" ]; then
    echo "ERROR: $TARGET_SYMLINK resolved to '$resolved_esp', expected '$TARGET_DEV'" >&2
    exit 1
fi

dev_bytes="$(adb_cmd shell "su -c 'blockdev --getsize64 $TARGET_DEV'" | tr -d '\r\n')"
if [ "$dev_bytes" != "$EXPECTED_BYTES" ]; then
    echo "ERROR: $TARGET_DEV size is '$dev_bytes', expected '$EXPECTED_BYTES'" >&2
    exit 1
fi

mounts_out="$(adb_cmd shell "cat /proc/mounts" | tr -d '\r')"
if printf '%s\n' "$mounts_out" | grep -q 'sda33'; then
    echo "ERROR: sda33 appears mounted in /proc/mounts; refusing to proceed" >&2
    exit 1
fi

data_avail_kib="$(adb_cmd shell "df -k /data" | tr -d '\r' | tail -n 1 | awk '{print $(NF-2)}')"
case "$data_avail_kib" in
    ''|*[!0-9]*)
        echo "ERROR: could not parse /data free space KiB (got: '$data_avail_kib')" >&2
        exit 1
        ;;
esac
if [ "$data_avail_kib" -lt "$MIN_DATA_FREE_KIB" ]; then
    echo "ERROR: insufficient /data free space: ${data_avail_kib} KiB < ${MIN_DATA_FREE_KIB} KiB (2.5 GiB)" >&2
    exit 1
fi

echo "Device pre-flight checks passed (uid=0, sda33=1073741824B unmounted, /data free=${data_avail_kib} KiB)."

# --- Push images & verify SHA-256 on device ---
echo "Pushing new ESP image to $DEVICE_NEW_IMG..."
adb_cmd push "$NEW_IMG" "$DEVICE_NEW_IMG"
remote_new_sha="$(adb_cmd shell "sha256sum $DEVICE_NEW_IMG | awk '{print \$1}'" | tr -d '\r\n')"
if [ "$remote_new_sha" != "$NEW_SHA" ]; then
    echo "ERROR: device SHA mismatch for $DEVICE_NEW_IMG: got $remote_new_sha expected $NEW_SHA" >&2
    exit 1
fi

echo "Pushing rollback ESP image to $DEVICE_ROLLBACK_IMG..."
adb_cmd push "$ROLLBACK_IMG" "$DEVICE_ROLLBACK_IMG"
remote_rb_sha="$(adb_cmd shell "sha256sum $DEVICE_ROLLBACK_IMG | awk '{print \$1}'" | tr -d '\r\n')"
if [ "$remote_rb_sha" != "$ROLLBACK_SHA" ]; then
    echo "ERROR: device SHA mismatch for $DEVICE_ROLLBACK_IMG: got $remote_rb_sha expected $ROLLBACK_SHA" >&2
    exit 1
fi
echo "Device-side staged image SHA-256 checks passed."

# --- Push & launch device script detached ---
adb_cmd push "$DEVICE_SCRIPT_LOCAL" "$DEVICE_SCRIPT_REMOTE"
adb_cmd shell "chmod 700 $DEVICE_SCRIPT_REMOTE"
adb_cmd shell "su -c 'rm -f $DEVICE_LOG && T2_NEW_SHA=$NEW_SHA T2_OLD_SHA=$ROLLBACK_SHA nohup sh $DEVICE_SCRIPT_REMOTE > $DEVICE_LOG 2>&1 &'"

echo "Launched $DEVICE_SCRIPT_REMOTE on device; polling $DEVICE_LOG..."

# --- Poll only t2.log until terminal RESULT line ---
printed_lines=0
while true; do
    if ! log_snapshot="$(adb_cmd shell "cat $DEVICE_LOG 2>/dev/null" 2>/dev/null | tr -d '\r')"; then
        echo "WARN: adb disconnected while polling; waiting for device reconnect..." >&2
        adb_cmd wait-for-device
        sleep "$POLL_INTERVAL"
        continue
    fi

    if [ -n "$log_snapshot" ]; then
        total_lines="$(printf '%s\n' "$log_snapshot" | wc -l | tr -d ' ')"
        if [ "$total_lines" -gt "$printed_lines" ]; then
            start_line=$((printed_lines + 1))
            printf '%s\n' "$log_snapshot" | sed -n "${start_line},${total_lines}p"
            printed_lines="$total_lines"
        fi
    fi

    result_line="$(printf '%s\n' "$log_snapshot" | grep -oE '(^|[[:space:]])RESULT=(OK|ROLLED_BACK|FAILED_MANUAL)$' | tail -n 1 | sed 's/^[[:space:]]*//' || true)"
    case "$result_line" in
        RESULT=OK)
            exit 0
            ;;
        RESULT=ROLLED_BACK)
            exit 1
            ;;
        RESULT=FAILED_MANUAL)
            exit 2
            ;;
    esac

    sleep "$POLL_INTERVAL"
done
