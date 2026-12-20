#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
#
# Device-side T2 ESP image flasher and automatic rollback verifier.
#
# Risk analysis:
#   - boot_a and userdata are untouched; Android can always boot normally.
#   - Worst case is sda33 (macos_esp) being half-written (e.g. power loss or kill
#     mid-write), which only affects macOS booting and can always be recovered
#     from Android by reflashing the rollback ESP image onto /dev/block/sda33.
#
# Rollback policy:
#   - On post-write readback mismatch (or write failure), automatically writes
#     back T2_ROLLBACK_IMG and verifies full direct-I/O readback against
#     T2_OLD_SHA, up to 3 total attempts (1 initial rollback + 2 retries).
#
# Exit status & final log line:
#   - RESULT=OK            (exit 0): New image written and direct-readback verified.
#   - RESULT=ROLLED_BACK   (exit 1): Readback failed; rollback verified on target.
#   - RESULT=FAILED_MANUAL (exit 2): Pre-check failed or rollback failed; manual
#                                    recovery commands are printed to the log.

set -u

T2_TARGET_DEV="${T2_TARGET_DEV:-/dev/block/sda33}"
T2_EXPECTED_BYTES="${T2_EXPECTED_BYTES:-1073741824}"
T2_BS="${T2_BS:-4096}"
T2_COUNT="${T2_COUNT:-262144}"
T2_NEW_IMG="${T2_NEW_IMG:-/data/local/tmp/t2-new.img}"
T2_ROLLBACK_IMG="${T2_ROLLBACK_IMG:-/data/local/tmp/t2-rollback.img}"
T2_NEW_SHA="${T2_NEW_SHA:-fcc19c5225a389e55f1c340c5765c1997d70b34d921511943891e0239c3cd62e}"
T2_OLD_SHA="${T2_OLD_SHA:-e5806fdf18c87bc4b6284daf950aa19dd10f707aa778a0d83ab2453e711aceed}"
T2_MOCK_MODE="${T2_MOCK_MODE:-0}"
T2_FORCE_RECOVERY="${T2_FORCE_RECOVERY:-0}"
T2_MAX_ROLLBACK_ATTEMPTS="${T2_MAX_ROLLBACK_ATTEMPTS:-3}" # 1 initial rollback + 2 retries
if [ -z "${T2_DD:-}" ]; then
    if [ -x /data/adb/ksu/bin/busybox ]; then
        T2_DD="/data/adb/ksu/bin/busybox dd"
    else
        T2_DD="dd"
    fi
fi

log() {
    printf '%s %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$1"
}

calc_sha_stdin() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 | awk '{print $1}'
    else
        return 127
    fi
}

calc_sha_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        return 127
    fi
}

get_size_bytes() {
    target_path="$1"
    if [ "$T2_MOCK_MODE" = "1" ]; then
        if [ -b "$target_path" ] && command -v blockdev >/dev/null 2>&1; then
            blockdev --getsize64 "$target_path"
        else
            wc -c < "$target_path" | tr -d ' \t\r\n'
        fi
    else
        blockdev --getsize64 "$target_path"
    fi
}

dd_read_sha() {
    src_path="$1"
    if [ "$T2_MOCK_MODE" = "1" ]; then
        if [ -n "${T2_MOCK_NO_DIRECT:-}" ]; then
            $T2_DD if="$src_path" bs="$T2_BS" count="$T2_COUNT" 2>/dev/null | calc_sha_stdin
        else
            $T2_DD if="$src_path" bs="$T2_BS" count="$T2_COUNT" iflag=direct 2>/dev/null | calc_sha_stdin
        fi
    else
        # Device mode: iflag=direct is mandatory to bypass page cache.
        $T2_DD if="$src_path" bs="$T2_BS" count="$T2_COUNT" iflag=direct 2>/dev/null | calc_sha_stdin
    fi
}

dd_write_image() {
    img_path="$1"
    dst_path="$2"
    if [ "$T2_MOCK_MODE" = "1" ]; then
        if [ -n "${T2_MOCK_NO_FSYNC:-}" ]; then
            $T2_DD if="$img_path" of="$dst_path" bs="$T2_BS" count="$T2_COUNT" conv=notrunc 2>&1
            rc=$?
            sync
            return "$rc"
        fi
        $T2_DD if="$img_path" of="$dst_path" bs="$T2_BS" count="$T2_COUNT" conv=fsync,notrunc 2>&1
        return $?
    fi
    # Device mode: conv=fsync is mandatory to flush hardware buffers before readback.
    $T2_DD if="$img_path" of="$dst_path" bs="$T2_BS" count="$T2_COUNT" conv=fsync 2>&1
}

log_manual_recovery() {
    log "MANUAL_RECOVERY_CMD_START"
    log "MANUAL_RECOVERY_WRITE: dd if=$T2_ROLLBACK_IMG of=$T2_TARGET_DEV bs=$T2_BS count=$T2_COUNT conv=fsync"
    log "MANUAL_RECOVERY_VERIFY: dd if=$T2_TARGET_DEV bs=$T2_BS count=$T2_COUNT iflag=direct | sha256sum  # expect $T2_OLD_SHA"
    log "MANUAL_RECOVERY_RERUN: T2_FORCE_RECOVERY=1 sh $0"
    log "MANUAL_RECOVERY_CMD_END"
}

perform_rollback() {
    attempt=1
    while [ "$attempt" -le "$T2_MAX_ROLLBACK_ATTEMPTS" ]; do
        log "ROLLBACK_WRITE attempt=$attempt/$T2_MAX_ROLLBACK_ATTEMPTS img=$T2_ROLLBACK_IMG target=$T2_TARGET_DEV"
        if ! dd_write_image "$T2_ROLLBACK_IMG" "$T2_TARGET_DEV" >/dev/null; then
            log "ROLLBACK_WRITE_FAILED attempt=$attempt/$T2_MAX_ROLLBACK_ATTEMPTS"
        else
            log "ROLLBACK_READBACK_VERIFY attempt=$attempt/$T2_MAX_ROLLBACK_ATTEMPTS"
            rb_sha="$(dd_read_sha "$T2_TARGET_DEV")"
            log "ROLLBACK_READBACK_SHA attempt=$attempt/$T2_MAX_ROLLBACK_ATTEMPTS actual=$rb_sha expected=$T2_OLD_SHA"
            if [ "$rb_sha" = "$T2_OLD_SHA" ]; then
                log "ROLLBACK_VERIFIED attempt=$attempt/$T2_MAX_ROLLBACK_ATTEMPTS"
                log "RESULT=ROLLED_BACK"
                exit 1
            fi
        fi
        attempt=$((attempt + 1))
    done
    log "ROLLBACK_EXHAUSTED attempts=$T2_MAX_ROLLBACK_ATTEMPTS"
    log_manual_recovery
    log "RESULT=FAILED_MANUAL"
    exit 2
}

log "START target=$T2_TARGET_DEV bytes=$T2_EXPECTED_BYTES bs=$T2_BS count=$T2_COUNT mock=$T2_MOCK_MODE force_recovery=$T2_FORCE_RECOVERY"

expected_calc=$((T2_BS * T2_COUNT))
if [ "$expected_calc" -ne "$T2_EXPECTED_BYTES" ]; then
    log "ERROR geometry mismatch bs*count=$expected_calc expected_bytes=$T2_EXPECTED_BYTES"
    log_manual_recovery
    log "RESULT=FAILED_MANUAL"
    exit 2
fi

if ! command -v sha256sum >/dev/null 2>&1 && ! command -v shasum >/dev/null 2>&1; then
    log "ERROR neither sha256sum nor shasum found"
    log_manual_recovery
    log "RESULT=FAILED_MANUAL"
    exit 2
fi

if [ "$T2_MOCK_MODE" = "1" ]; then
    if [ ! -f "$T2_TARGET_DEV" ] && [ ! -b "$T2_TARGET_DEV" ]; then
        log "ERROR mock target missing: $T2_TARGET_DEV"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
else
    if [ ! -b "$T2_TARGET_DEV" ]; then
        log "ERROR target is not a block device: $T2_TARGET_DEV"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
    if ! $T2_DD if="$T2_TARGET_DEV" of=/dev/null bs="$T2_BS" count=1 iflag=direct >/dev/null 2>&1; then
        log "ERROR $T2_DD iflag=direct unsupported or unreadable on $T2_TARGET_DEV"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
fi

target_bytes="$(get_size_bytes "$T2_TARGET_DEV")"
if [ "$target_bytes" != "$T2_EXPECTED_BYTES" ]; then
    log "ERROR target size mismatch actual=$target_bytes expected=$T2_EXPECTED_BYTES"
    log_manual_recovery
    log "RESULT=FAILED_MANUAL"
    exit 2
fi

for pair in "NEW:$T2_NEW_IMG:$T2_NEW_SHA" "ROLLBACK:$T2_ROLLBACK_IMG:$T2_OLD_SHA"; do
    label="${pair%%:*}"
    rest="${pair#*:}"
    img="${rest%%:*}"
    exp_sha="${rest#*:}"
    if [ ! -f "$img" ]; then
        log "ERROR missing $label image: $img"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
    img_bytes="$(wc -c < "$img" | tr -d ' \t\r\n')"
    if [ "$img_bytes" != "$T2_EXPECTED_BYTES" ]; then
        log "ERROR $label image size mismatch actual=$img_bytes expected=$T2_EXPECTED_BYTES"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
    img_sha="$(calc_sha_file "$img")"
    if [ "$img_sha" != "$exp_sha" ]; then
        log "ERROR $label image SHA mismatch actual=$img_sha expected=$exp_sha"
        log_manual_recovery
        log "RESULT=FAILED_MANUAL"
        exit 2
    fi
    log "STAGED_${label}_OK sha=$img_sha"
done

log "STEP1_READBACK_OLD_SHA target=$T2_TARGET_DEV"
actual_old_sha="$(dd_read_sha "$T2_TARGET_DEV")"
log "STEP1_ACTUAL_OLD_SHA actual=$actual_old_sha expected=$T2_OLD_SHA"

if [ "$T2_FORCE_RECOVERY" = "1" ]; then
    log "STEP1_FORCE_RECOVERY_ENABLED actual=$actual_old_sha"
    perform_rollback
fi

if [ "$actual_old_sha" != "$T2_OLD_SHA" ]; then
    log "ABORT_OLD_SHA_MISMATCH actual=$actual_old_sha expected=$T2_OLD_SHA refusing to overwrite"
    log_manual_recovery
    log "RESULT=FAILED_MANUAL"
    exit 2
fi
log "STEP1_OLD_SHA_MATCHED"

log "STEP2_WRITE_NEW_IMAGE img=$T2_NEW_IMG target=$T2_TARGET_DEV"
if ! dd_write_image "$T2_NEW_IMG" "$T2_TARGET_DEV" >/dev/null; then
    log "STEP2_WRITE_FAILED initiating automatic rollback"
    perform_rollback
fi
log "STEP2_WRITE_DONE"

log "STEP3_READBACK_VERIFY_NEW target=$T2_TARGET_DEV"
actual_new_sha="$(dd_read_sha "$T2_TARGET_DEV")"
log "STEP3_ACTUAL_NEW_SHA actual=$actual_new_sha expected=$T2_NEW_SHA"

if [ "$actual_new_sha" = "$T2_NEW_SHA" ]; then
    log "STEP3_NEW_SHA_VERIFIED"
    log "RESULT=OK"
    exit 0
fi

log "STEP3_NEW_SHA_MISMATCH initiating automatic rollback"
perform_rollback
