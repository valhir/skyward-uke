#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Boot-time self-healing and idempotent launchd sync from the read-only Project Overlay.
#
# Runs as root at boot via /System/Library/LaunchDaemons/org.muyu.project-links.plist
# (RunAtLoad=true, LaunchOnlyOnce=true) using only POSIX /bin/sh and native macOS tools.
#
# Phases (all idempotent, leaving base-data-seed.img / SHNGSEED2 untouched):
#   1. Auto-retire stale seed /Library/GPUBundles/NativeAdrenoMetalV2.{bundle,publish}
#      into /Library/GPUBundles/.legacy-seed-retired/ when the 16K overlay bundle at
#      /System/Library/Extensions/NativeAdrenoMetalV2.bundle is mounted, preserving
#      /Library/GPUBundles/NativeAdrenoMetal.cache untouched, and signaling
#      WindowServer once if any stale entry was retired.
#   2. One-shot fresh-Data SSH bootstrap guarded by /private/var/db/.muyu-ssh-bootstrapped:
#      generate missing host keys via /usr/bin/ssh-keygen -A, enable
#      system/com.openssh.sshd, and bootstrap /System/Library/LaunchDaemons/ssh.plist
#      (never kickstart an inetd-style socket-activated daemon).
#   3. Incremental launchd disabled-jobs sync from image/disabled-jobs staged into
#      the overlay (default: /Library/Application Support/Muyu/share/disabled-jobs),
#      compared by SHA-256 against /private/var/db/muyu-disabled-jobs.sha256.
#
# SAFETY: NEVER run `launchctl bootout` here — stopping a live com.apple.watchdogd
# triggers a kernel panic. `launchctl disable` only updates launchd's persistent
# override database so changes take effect cleanly on the next launch/boot.

set -eu

SRC="${1:-/Library/Application Support/Muyu/share/disabled-jobs}"

SYS_ROOT="${MUYU_SYS_ROOT:-}"
while :; do
    case "$SYS_ROOT" in
        */) SYS_ROOT="${SYS_ROOT%/}" ;;
        *) break ;;
    esac
done

DATA_ROOT="${MUYU_DATA_ROOT:-}"
while :; do
    case "$DATA_ROOT" in
        */) DATA_ROOT="${DATA_ROOT%/}" ;;
        *) break ;;
    esac
done

STATE_DIR="${MUYU_DISABLED_JOBS_STATE_DIR:-${DATA_ROOT}/private/var/db}"
STATE="${STATE_DIR}/muyu-disabled-jobs"
STATE_HASH="${STATE_DIR}/muyu-disabled-jobs.sha256"
LAUNCHCTL="${MUYU_LAUNCHCTL:-/bin/launchctl}"
GUI_UIDS="${MUYU_GUI_UIDS:-501}"

SLE_METAL_BIN="${MUYU_SLE_METAL_BIN:-${SYS_ROOT}/System/Library/Extensions/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2}"
GPU_BUNDLES_DIR="${MUYU_GPU_BUNDLES_DIR:-${DATA_ROOT}/Library/GPUBundles}"
KILLALL="${MUYU_KILLALL:-/usr/bin/killall}"

SSH_MARKER="${MUYU_SSH_MARKER:-${STATE_DIR}/.muyu-ssh-bootstrapped}"
SSH_DIR="${MUYU_SSH_DIR:-${DATA_ROOT}/private/etc/ssh}"
SSH_ED25519_KEY="${SSH_DIR}/ssh_host_ed25519_key"
SSH_KEYGEN="${MUYU_SSH_KEYGEN:-/usr/bin/ssh-keygen}"
SSH_PLIST="${MUYU_SSH_PLIST:-${SYS_ROOT}/System/Library/LaunchDaemons/ssh.plist}"

# Step A: Auto-retire stale seed /Library/GPUBundles/NativeAdrenoMetalV2.{bundle,publish}
# that would shadow /System/Library/Extensions/NativeAdrenoMetalV2.bundle.
# NEVER touches /Library/GPUBundles/NativeAdrenoMetal.cache.
retire_legacy_gpubundles() {
    if [ ! -f "$SLE_METAL_BIN" ]; then
        return 0
    fi
    legacy_bundle="${GPU_BUNDLES_DIR}/NativeAdrenoMetalV2.bundle"
    legacy_publish="${GPU_BUNDLES_DIR}/NativeAdrenoMetalV2.publish"
    if [ ! -e "$legacy_bundle" ] && [ ! -e "$legacy_publish" ]; then
        return 0
    fi

    retire_dir="${GPU_BUNDLES_DIR}/.legacy-seed-retired"
    if [ -L "$retire_dir" ] || { [ -e "$retire_dir" ] && [ ! -d "$retire_dir" ]; }; then
        printf 'muyu-project-links: %s is not a directory; skipping legacy GPU bundle retirement\n' "$retire_dir" >&2
        return 0
    fi
    if ! mkdir -p "$retire_dir"; then
        printf 'muyu-project-links: failed to create %s; skipping legacy GPU bundle retirement\n' "$retire_dir" >&2
        return 0
    fi

    retired=0
    for item_name in NativeAdrenoMetalV2.bundle NativeAdrenoMetalV2.publish; do
        item_src="${GPU_BUNDLES_DIR}/${item_name}"
        if [ ! -e "$item_src" ]; then
            continue
        fi
        item_dst="${retire_dir}/${item_name}"
        if [ -e "$item_dst" ] || [ -L "$item_dst" ]; then
            suffix=1
            while [ -e "${item_dst}.${suffix}" ] || [ -L "${item_dst}.${suffix}" ]; do
                suffix=$((suffix + 1))
            done
            item_dst="${item_dst}.${suffix}"
        fi
        if mv -- "$item_src" "$item_dst"; then
            retired=$((retired + 1))
            printf 'muyu-project-links: retired stale %s -> %s\n' "$item_src" "$item_dst" >&2
        else
            printf 'muyu-project-links: failed to retire %s -> %s\n' "$item_src" "$item_dst" >&2
        fi
    done

    if [ "$retired" -gt 0 ]; then
        printf 'muyu-project-links: retired %d stale GPU bundle item(s); signaling WindowServer\n' "$retired" >&2
        if [ -x "$KILLALL" ]; then
            "$KILLALL" -TERM WindowServer >/dev/null 2>&1 || true
        fi
    fi
}

# Step B: One-shot fresh-Data SSH bootstrap.
# Guarded by SSH_MARKER so user changes to Remote Login are respected afterwards.
# ssh.plist is socket-activated (inetdCompatibility Wait=false): enable + bootstrap
# opens TCP port 22 cleanly via launchd without kickstarting an inetd job directly.
bootstrap_ssh() {
    if [ -f "$SSH_MARKER" ]; then
        return 0
    fi

    if [ ! -f "$SSH_ED25519_KEY" ]; then
        if [ -x "$SSH_KEYGEN" ]; then
            if [ -n "$DATA_ROOT" ]; then
                if ! "$SSH_KEYGEN" -A -f "$DATA_ROOT" >/dev/null 2>&1; then
                    printf 'muyu-project-links: ssh-keygen -A failed\n' >&2
                fi
            else
                if ! "$SSH_KEYGEN" -A >/dev/null 2>&1; then
                    printf 'muyu-project-links: ssh-keygen -A failed\n' >&2
                fi
            fi
        else
            printf 'muyu-project-links: ssh-keygen not executable (%s)\n' "$SSH_KEYGEN" >&2
        fi
    fi

    ssh_enable_ok=0
    if "$LAUNCHCTL" enable system/com.openssh.sshd >/dev/null 2>&1; then
        ssh_enable_ok=1
    else
        printf 'muyu-project-links: launchctl enable system/com.openssh.sshd failed\n' >&2
    fi

    if [ "$ssh_enable_ok" -eq 1 ]; then
        if [ -f "$SSH_PLIST" ]; then
            "$LAUNCHCTL" bootstrap system "$SSH_PLIST" >/dev/null 2>&1 || true
        else
            printf 'muyu-project-links: ssh plist missing (%s); skipping bootstrap\n' "$SSH_PLIST" >&2
        fi
    fi

    if [ "$ssh_enable_ok" -eq 1 ] && [ -f "$SSH_ED25519_KEY" ]; then
        marker_dir="$(dirname "$SSH_MARKER")"
        if mkdir -p "$marker_dir" 2>/dev/null; then
            marker_tmp="${SSH_MARKER}.tmp.$$"
            if touch "$marker_tmp" 2>/dev/null && chmod 0644 "$marker_tmp" 2>/dev/null && mv -f "$marker_tmp" "$SSH_MARKER" 2>/dev/null; then
                printf 'muyu-project-links: bootstrapped com.openssh.sshd\n' >&2
            else
                rm -f "$marker_tmp" 2>/dev/null || true
                printf 'muyu-project-links: failed to write %s\n' "$SSH_MARKER" >&2
            fi
        else
            printf 'muyu-project-links: failed to create %s\n' "$marker_dir" >&2
        fi
    fi
}

retire_legacy_gpubundles
bootstrap_ssh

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
