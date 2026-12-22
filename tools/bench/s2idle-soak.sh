#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Pure POSIX sh s2idle soak & snapshot logger (zero python3 dependency on tablet).
# Supports delayed offline mode (--delay-sec N --duration-sec M --rounds R --out FILE)
# so the user can unplug USB and let the tablet sleep on pure battery (ac=0).
set -eu

DELAY_SEC=0
DURATION_SEC=60
ROUNDS=1
OUT_FILE=""
CHECK_ONLY=0
SLEEP_CMD=""

usage() {
    cat <<'EOF'
Usage: s2idle-soak.sh [options]
  --delay-sec N      Wait N seconds before round 1 (for unplugging USB) [default: 0]
  --duration-sec M   Sleep/soak window in seconds per round [default: 60]
  --rounds R         Number of soak rounds [default: 1]
  --out FILE         Append all snapshots and summaries to FILE (default: stdout)
  --sleep-cmd CMD    Optional custom sleep trigger command for each round
  --check-only       Take one snapshot and verify probes without sleeping
  --help, -h         Show this help
EOF
}

is_nonneg_int() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

is_pos_int() {
    is_nonneg_int "$1" && [ "$1" -gt 0 ]
}

while [ $# -gt 0 ]; do
    case "$1" in
        --delay-sec)
            [ $# -ge 2 ] || { echo "ERROR: --delay-sec requires a value" >&2; exit 2; }
            DELAY_SEC="$2"; shift 2 ;;
        --duration-sec)
            [ $# -ge 2 ] || { echo "ERROR: --duration-sec requires a value" >&2; exit 2; }
            DURATION_SEC="$2"; shift 2 ;;
        --rounds)
            [ $# -ge 2 ] || { echo "ERROR: --rounds requires a value" >&2; exit 2; }
            ROUNDS="$2"; shift 2 ;;
        --out)
            [ $# -ge 2 ] || { echo "ERROR: --out requires a value" >&2; exit 2; }
            OUT_FILE="$2"; shift 2 ;;
        --sleep-cmd)
            [ $# -ge 2 ] || { echo "ERROR: --sleep-cmd requires a value" >&2; exit 2; }
            SLEEP_CMD="$2"; shift 2 ;;
        --check-only)
            CHECK_ONLY=1; shift ;;
        --help|-h)
            usage; exit 0 ;;
        *)
            echo "ERROR: unknown option: $1" >&2
            usage >&2
            exit 2 ;;
    esac
done

is_nonneg_int "$DELAY_SEC" || { echo "ERROR: --delay-sec must be >= 0" >&2; exit 2; }
is_pos_int "$DURATION_SEC" || { echo "ERROR: --duration-sec must be > 0" >&2; exit 2; }
is_pos_int "$ROUNDS" || { echo "ERROR: --rounds must be > 0" >&2; exit 2; }

emit() {
    if [ -n "$OUT_FILE" ]; then
        printf '%s\n' "$1" >> "$OUT_FILE"
    else
        printf '%s\n' "$1"
    fi
}

read_sysctl() {
    val="$(sysctl -n "$1" 2>/dev/null | tr '\n' ' ' | sed 's/[[:space:]]*$//')"
    if [ -z "$val" ] && command -v sudo >/dev/null 2>&1; then
        val="$(sudo -n sysctl -n "$1" 2>/dev/null | tr '\n' ' ' | sed 's/[[:space:]]*$//' || true)"
    fi
    if [ -n "$val" ]; then
        printf '%s' "$val"
    else
        printf 'N/A'
    fi
}

read_dpu_prop() {
    key="$1"
    if ! command -v ioreg >/dev/null 2>&1; then
        printf 'N/A'
        return
    fi
    val="$(ioreg -r -c PianoDpu -d 1 2>/dev/null | awk -F'= ' -v k="\"$key\"" 'index($1, k) { print $2; exit }' | tr -d '"' | tr -d ' ')"
    if [ -n "$val" ]; then
        printf '%s' "$val"
    else
        printf 'N/A'
    fi
}

read_rpmh_summary() {
    # Primary tablet sysctl containing rpmh aosd/cxsd/ddr, rtc, pd_resumes, l3-off, rail-pc, flush.
    ps="$(read_sysctl machdep.piano_sleep)"
    if [ "$ps" != "N/A" ]; then
        printf '%s' "$ps"
        return
    fi
    # Fallback optional sysctls; on SM8635 raw SRAM (0x0c3f0000) is also readable via tools.devproxy.
    aosd="$(read_sysctl machdep.rpmh_aosd)"
    cxsd="$(read_sysctl machdep.rpmh_cxsd)"
    ddr="$(read_sysctl machdep.rpmh_ddr)"
    if [ "$aosd" != "N/A" ] || [ "$cxsd" != "N/A" ] || [ "$ddr" != "N/A" ]; then
        printf 'aosd=%s cxsd=%s ddr=%s' "$aosd" "$cxsd" "$ddr"
        return
    fi
    raw="$(read_sysctl machdep.rpmh_stats)"
    if [ "$raw" != "N/A" ]; then
        printf '%s' "$raw"
    else
        printf 'N/A (use devproxy audit-s2idle --rpmh-stats for 0x0c3f0000 SRAM)'
    fi
}

read_batt_summary() {
    th="$(read_sysctl machdep.muyu_thermal)"
    pm="N/A"
    if command -v pmset >/dev/null 2>&1; then
        pm_raw="$(pmset -g batt 2>/dev/null | tr '\n' ' ' | tr -s '[:space:]' ' ' | sed 's/[[:space:]]*$//' || true)"
        if [ -n "$pm_raw" ]; then
            pm="$pm_raw"
        fi
    fi
    if [ "$th" != "N/A" ] && [ "$pm" != "N/A" ]; then
        printf 'thermal=[%s] pmset=[%s]' "$th" "$pm"
    elif [ "$th" != "N/A" ]; then
        printf '%s' "$th"
    elif [ "$pm" != "N/A" ]; then
        printf '%s' "$pm"
    else
        printf 'N/A'
    fi
}

snapshot() {
    label="$1"
    ts_utc="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    ts_ep="$(date -u '+%s')"
    bt="$(read_sysctl kern.boottime)"
    ws_pid="$(pgrep -x WindowServer 2>/dev/null | head -n 1 || true)"
    [ -n "$ws_pid" ] || ws_pid="missing"
    rpmh="$(read_rpmh_summary)"
    gpu_s="$(read_sysctl machdep.muyu_gpu_suspend_stats)"
    dpu_panel="$(read_dpu_prop piano-dpu-panel)"
    dpu_level="$(read_dpu_prop piano-dpu-panel-level)"
    batt="$(read_batt_summary)"
    touch_s="$(read_sysctl machdep.muyu_touch_stats)"
    wifi_s="$(read_sysctl machdep.piano_wifi_irq_stats)"

    emit "[$label] ts_utc=$ts_utc ts_epoch=$ts_ep"
    emit "[$label] kern.boottime=$bt"
    emit "[$label] WindowServer_pid=$ws_pid"
    emit "[$label] rpmh=$rpmh"
    emit "[$label] machdep.muyu_gpu_suspend_stats=$gpu_s"
    emit "[$label] piano-dpu-panel=$dpu_panel piano-dpu-panel-level=$dpu_level"
    emit "[$label] battery=$batt"
    emit "[$label] machdep.muyu_touch_stats=$touch_s"
    emit "[$label] machdep.piano_wifi_irq_stats=$wifi_s"

    LAST_EPOCH="$ts_ep"
    LAST_BT="$bt"
    LAST_WS="$ws_pid"
}

if [ -n "$OUT_FILE" ]; then
    out_dir="$(dirname "$OUT_FILE")"
    mkdir -p "$out_dir"
fi

emit "=== s2idle-soak start delay=${DELAY_SEC}s duration=${DURATION_SEC}s rounds=${ROUNDS} check_only=${CHECK_ONLY} ==="

if [ "$CHECK_ONLY" -eq 1 ]; then
    snapshot "check-only"
    emit "=== s2idle-soak check-only done ==="
    exit 0
fi

if [ "$DELAY_SEC" -gt 0 ]; then
    emit "Waiting ${DELAY_SEC}s before round 1 (unplug USB now if running offline)..."
    sleep "$DELAY_SEC"
fi

r=1
while [ "$r" -le "$ROUNDS" ]; do
    snapshot "r${r}-before"
    t0="$LAST_EPOCH"
    bt0="$LAST_BT"
    ws0="$LAST_WS"

    if [ -n "$SLEEP_CMD" ]; then
        emit "[r${r}-sleep] running custom sleep-cmd: $SLEEP_CMD"
        sh -c "$SLEEP_CMD" || emit "[r${r}-sleep] WARNING: sleep-cmd exited non-zero"
        sleep "$DURATION_SEC"
    elif command -v pmset >/dev/null 2>&1 && [ "$(id -u)" -eq 0 ]; then
        emit "[r${r}-sleep] triggering pmset sleepnow (window ${DURATION_SEC}s)"
        pmset sleepnow >/dev/null 2>&1 || emit "[r${r}-sleep] WARNING: pmset sleepnow failed"
        sleep "$DURATION_SEC"
    else
        emit "[r${r}-sleep] passive wait ${DURATION_SEC}s (not root or pmset unavailable)"
        sleep "$DURATION_SEC"
    fi

    snapshot "r${r}-after"
    elapsed=$((LAST_EPOCH - t0))
    bt_changed="no"
    [ "$bt0" != "$LAST_BT" ] && bt_changed="yes"
    ws_changed="no"
    [ "$ws0" != "$LAST_WS" ] && ws_changed="yes"
    emit "[r${r}-summary] wall_elapsed_s=$elapsed boottime_changed=$bt_changed ws_pid_changed=$ws_changed"
    r=$((r + 1))
done

emit "=== s2idle-soak done ==="
