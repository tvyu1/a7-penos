#!/bin/sh
# Stock A-slot boot hook invoked by /etc/init.d/S99_run_test_scripts.
# - Hold Voice/Home key (KEY_HOME / GPIO0_A1) during boot -> jump to Slot B (A7-PenOS).
# - Normal boot (Voice key not held) -> keep Stock A healthy & exit immediately.

# Safety guard: only run when booted in Stock A slot.
grep -q 'androidboot\.slot_suffix=_a' /proc/cmdline 2>/dev/null || exit 0

KEY_BIN="/userdisk/a7os/bin/a7-boot-key"
UE="/usr/bin/update_engine"
LOG_DIR="/userdisk/a7os/logs"
LOG_FILE="$LOG_DIR/boot-key.log"

[ -x "$KEY_BIN" ] || exit 0
[ -x "$UE" ] || exit 0

if "$KEY_BIN" --confirm-ms 150; then
    # Instant visual feedback: turn off backlight so user knows Voice key was detected.
    echo 4 > /sys/class/backlight/backlight/bl_power 2>/dev/null || true

    mkdir -p "$LOG_DIR" 2>/dev/null || true
    echo "$(date '+%Y-%m-%d %H:%M:%S') voice-key held on boot -> switching to Slot B" >> "$LOG_FILE" 2>/dev/null || true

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

# Normal Stock A boot: replenish slot_a tries_remaining if below 3 so it never auto-rolls back to B.
DISP="$("$UE" --misc=display 2>&1 || true)"
A_PRIO="$(printf '%s\n' "$DISP" | awk -F'=' '/slot\.\[0\]->priority/{gsub(/[^0-9]/,"",$2); print $2; exit}')"
A_TRIES="$(printf '%s\n' "$DISP" | awk -F'=' '/slot\.\[0\]->tries_remaining/{gsub(/[^0-9]/,"",$2); print $2; exit}')"

if [ "$A_PRIO" != "15" ] || [ -z "$A_TRIES" ] || [ "$A_TRIES" -lt 3 ]; then
    "$UE" --misc=now >/dev/null 2>&1 || true
fi

exit 0
