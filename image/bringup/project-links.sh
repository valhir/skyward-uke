#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# One-shot, idempotent launchd disabled-jobs sync from the read-only Project Overlay.
#
# Reads image/disabled-jobs staged into the overlay (default:
# /Library/Application Support/Muyu/share/disabled-jobs), compares its SHA-256
# against /private/var/db/muyu-disabled-jobs.sha256, and incrementally applies
# `launchctl disable` / `launchctl enable` deltas without touching SHNGSEED2 or
# rewriting base-data-seed.img.
#
# SAFETY: NEVER run `launchctl bootout` here — stopping a live com.apple.watchdogd
# triggers a kernel panic. `launchctl disable` only updates launchd's persistent
# override database so changes take effect cleanly on the next launch/boot.

set -eu

SRC="${1:-/Library/Application Support/Muyu/share/disabled-jobs}"
STATE_DIR="${MUYU_DISABLED_JOBS_STATE_DIR:-/private/var/db}"
STATE="${STATE_DIR}/muyu-disabled-jobs"
STATE_HASH="${STATE_DIR}/muyu-disabled-jobs.sha256"
LAUNCHCTL="${MUYU_LAUNCHCTL:-/bin/launchctl}"
GUI_UIDS="${MUYU_GUI_UIDS:-501}"

if [ ! -f "$SRC" ]; then
    printf 'muyu-project-links: source missing (%s); skipping\n' "$SRC" >&2
    exit 0
fi

sha256_file() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    elif [ -x /usr/bin/shasum ]; then
        /usr/bin/shasum -a 256 "$1" | awk '{print $1}'
    elif command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v openssl >/dev/null 2>&1; then
        openssl dgst -sha256 "$1" | awk '{print $NF}'
    else
        printf 'muyu-project-links: no sha256 tool available\n' >&2
        return 1
    fi
}

parse_jobs() {
    src_file="$1"
    tr -d '\r' < "$src_file" |
        sed -e 's/#.*//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' |
        while IFS= read -r entry || [ -n "$entry" ]; do
            [ -n "$entry" ] || continue
            case "$entry" in
                gui/*)
                    label="${entry#gui/}"
                    case "$label" in
                        ''|*[!A-Za-z0-9._-]*)
                            printf 'muyu-project-links: ignoring invalid gui job %s\n' "$entry" >&2
                            continue
                            ;;
                    esac
                    printf 'gui/%s\n' "$label"
                    ;;
                *[!A-Za-z0-9._-]*)
                    printf 'muyu-project-links: ignoring invalid system job %s\n' "$entry" >&2
                    continue
                    ;;
                *)
                    printf '%s\n' "$entry"
                    ;;
            esac
        done |
        LC_ALL=C sort -u
}

current_hash="$(sha256_file "$SRC")"
if [ -z "$current_hash" ]; then
    printf 'muyu-project-links: failed to hash %s\n' "$SRC" >&2
    exit 1
fi

if [ -f "$STATE" ] && [ -f "$STATE_HASH" ]; then
    stored_hash="$(tr -d '[:space:]' < "$STATE_HASH")"
    if [ "$stored_hash" = "$current_hash" ]; then
        exit 0
    fi
fi

tmp="$(mktemp -d "${TMPDIR:-/tmp}/muyu-project-links.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

desired="$tmp/desired"
previous="$tmp/previous"
to_disable="$tmp/to_disable"
to_enable="$tmp/to_enable"
applied="$tmp/applied"

parse_jobs "$SRC" > "$desired"
if [ -f "$STATE" ]; then
    parse_jobs "$STATE" > "$previous"
else
    : > "$previous"
fi

# comm requires LC_ALL=C sorted inputs (guaranteed by parse_jobs).
LC_ALL=C comm -12 "$previous" "$desired" > "$applied"
LC_ALL=C comm -23 "$desired" "$previous" > "$to_disable"
LC_ALL=C comm -13 "$desired" "$previous" > "$to_enable"

disabled=0
enabled=0
failed=0

apply_action() {
    action="$1"
    entry="$2"
    entry_failed=0
    case "$entry" in
        gui/*)
            label="${entry#gui/}"
            for uid in $GUI_UIDS; do
                target="gui/${uid}/${label}"
                if "$LAUNCHCTL" "$action" "$target"; then
                    if [ "$action" = "disable" ]; then
                        disabled=$((disabled + 1))
                    else
                        enabled=$((enabled + 1))
                    fi
                else
                    rc=$?
                    printf 'muyu-project-links: launchctl %s %s failed (rc=%d)\n' "$action" "$target" "$rc" >&2
                    failed=$((failed + 1))
                    entry_failed=1
                fi
            done
            ;;
        *)
            target="system/${entry}"
            if "$LAUNCHCTL" "$action" "$target"; then
                if [ "$action" = "disable" ]; then
                    disabled=$((disabled + 1))
                else
                    enabled=$((enabled + 1))
                fi
            else
                rc=$?
                printf 'muyu-project-links: launchctl %s %s failed (rc=%d)\n' "$action" "$target" "$rc" >&2
                failed=$((failed + 1))
                entry_failed=1
            fi
            ;;
    esac
    return "$entry_failed"
}

while IFS= read -r entry || [ -n "$entry" ]; do
    [ -n "$entry" ] || continue
    if apply_action disable "$entry"; then
        printf '%s\n' "$entry" >> "$applied"
    fi
done < "$to_disable"

while IFS= read -r entry || [ -n "$entry" ]; do
    [ -n "$entry" ] || continue
    if ! apply_action enable "$entry"; then
        printf '%s\n' "$entry" >> "$applied"
    fi
done < "$to_enable"

short_hash="$(printf '%.12s' "$current_hash")"
printf 'muyu-project-links: disabled=%d enabled=%d failed=%d hash=%s\n' "$disabled" "$enabled" "$failed" "$short_hash" >&2

# Always persist actually-applied entries to STATE so incremental system/*
# disable/enable tracking stays accurate even when a gui/<uid> job fails at
# early boot before the user domain exists. Only advance STATE_HASH when
# every entry succeeded so deferred entries are retried on the next boot.
mkdir -p "$STATE_DIR"
state_tmp="${STATE}.tmp.$$"
LC_ALL=C sort -u "$applied" > "$state_tmp"
chmod 0644 "$state_tmp"
mv -f "$state_tmp" "$STATE"

if [ "$failed" -ne 0 ]; then
    exit 1
fi

hash_tmp="${STATE_HASH}.tmp.$$"
printf '%s\n' "$current_hash" > "$hash_tmp"
chmod 0644 "$hash_tmp"
mv -f "$hash_tmp" "$STATE_HASH"
