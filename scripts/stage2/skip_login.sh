#!/bin/sh
# Stock A-slot boot hook invoked by /etc/init.d/S99_run_test_scripts.
# - Normal boot: keeps Stock A healthy and runs a 0%-CPU combo watcher.
# - Hold Voice key through boot OR hold Voice + Power together for 1.5s anytime
#   inside Stock A -> immediately switches to Slot B (A7-PenOS) and reboots.

# Safety guard: only run when booted in Stock A slot.
grep -q 'androidboot\.slot_suffix=_a' /proc/cmdline 2>/dev/null || exit 0

KEY_BIN="/userdisk/a7os/bin/a7-boot-key"
UE="/usr/bin/update_engine"
LOG_DIR="/userdisk/a7os/logs"
LOG_FILE="$LOG_DIR/boot-key.log"

[ -x "$KEY_BIN" ] || exit 0
[ -x "$UE" ] || exit 0

log_msg() {
    mkdir -p "$LOG_DIR" 2>/dev/null || true
    UP="$(awk '{print $1}' /proc/uptime 2>/dev/null || echo '?')"
    echo "$(date '+%Y-%m-%d %H:%M:%S') [up=${UP}s] $1" >> "$LOG_FILE" 2>/dev/null || true
    if [ -f "$LOG_FILE" ]; then
        LINES="$(wc -l < "$LOG_FILE" 2>/dev/null || echo 0)"
        if [ "$LINES" -gt 40 ]; then
            tail -n 20 "$LOG_FILE" > "${LOG_FILE}.tmp" 2>/dev/null && mv -f "${LOG_FILE}.tmp" "$LOG_FILE"
        fi
    fi
}

# Replenish slot_a tries_remaining if below 3 so normal Stock A boots never roll back to B.
DISP="$("$UE" --misc=display 2>&1 || true)"
A_PRIO="$(printf '%s\n' "$DISP" | awk -F'=' '/slot\.\[0\]->priority/{gsub(/[^0-9]/,"",$2); print $2; exit}')"
A_TRIES="$(printf '%s\n' "$DISP" | awk -F'=' '/slot\.\[0\]->tries_remaining/{gsub(/[^0-9]/,"",$2); print $2; exit}')"
if [ "$A_PRIO" != "15" ] || [ -z "$A_TRIES" ] || [ "$A_TRIES" -lt 3 ]; then
    "$UE" --misc=now >/dev/null 2>&1 || true
fi

# Ensure only one watcher instance runs.
killall a7-boot-key 2>/dev/null || true

log_msg "skip_login started (watching Voice@boot or Voice+Power 1.5s)"

CHILD_PID=""
cleanup() {
    [ -n "$CHILD_PID" ] && kill "$CHILD_PID" 2>/dev/null || true
    exit 0
}
trap cleanup TERM INT

"$KEY_BIN" --confirm-ms 150 --watch-combo-ms 1500 &
CHILD_PID="$!"
wait "$CHILD_PID"
RC=$?

if [ "$RC" -eq 0 ]; then
    # Instant visual feedback: turn off backlight so user knows combo triggered.
    echo 4 > /sys/class/backlight/backlight/bl_power 2>/dev/null || true
    log_msg "combo triggered -> switching to Slot B and rebooting"

    # Stop stock guardian/miniapp cleanly before switching slot to avoid crash-count races.
    killall guardian_run 2>/dev/null || true
    killall runDictPen 2>/dev/null || true
    killall miniapp 2>/dev/null || true
    rm -f /tmp/app_crash_count 2>/dev/null || true

    "$UE" --misc=other >/dev/null 2>&1 || true
    sync
    /sbin/reboot
    exit 0
fi

log_msg "watcher exited rc=$RC"
exit 0
