#!/bin/sh
# /usr/bin/a7-watchdog.sh: Lightweight 0%-CPU system health guardian for A7-PenOS.
# Keeps ADB lifeline, Dropbear SSH, and a7-shell alive & responsive,
# and prevents /tmp exhaustion without interfering with running external Apps.
# CRITICAL SAFETY: never invokes update_engine --misc=now.

PID_FILE="/var/run/a7-watchdog.pid"
GLOG_DIR="/userdata/a7os/logs"
GLOG="$GLOG_DIR/guardian.log"
PAUSE_FILE="/tmp/a7os.pause"
APP_PID_FILE="/run/a7os/app_active.pid"

echo "$$" > "$PID_FILE"
echo -500 > "/proc/$$/oom_score_adj" 2>/dev/null || true

cleanup() {
    if [ "$(cat "$PID_FILE" 2>/dev/null || true)" = "$$" ]; then
        rm -f "$PID_FILE"
    fi
    exit 0
}
trap cleanup TERM INT

glog() {
    mkdir -p "$GLOG_DIR" 2>/dev/null || true
    if [ -f "$GLOG" ]; then
        sz=$(wc -c < "$GLOG" 2>/dev/null || echo 0)
        if [ "$sz" -gt 65536 ] 2>/dev/null; then
            tail -n 80 "$GLOG" > "${GLOG}.tmp" 2>/dev/null && mv -f "${GLOG}.tmp" "$GLOG"
        fi
    fi
    printf '[%s] [watchdog] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >> "$GLOG" 2>/dev/null || true
}

shell_hang_cnt=0

while [ -f "$PID_FILE" ]; do
    sleep 15

    # 1. Lifeline #1: keep adbd alive unless explicitly stopped by user
    if [ ! -f /tmp/adbd.stop ]; then
        if ! ps | grep -q "[ /]adbd$"; then
            glog "adbd missing -> restarting S15usb-adb"
            /etc/init.d/S15usb-adb start >/dev/null 2>&1 || true
        fi
    fi

    # 2. Lifeline #2: keep dropbear SSH alive unless explicitly stopped
    if [ ! -f /tmp/dropbear.stop ]; then
        if ! ps | grep -Eq '[ /]dropbear([[:space:]]|$)'; then
            glog "dropbear missing -> restarting S30dropbear"
            /etc/init.d/S30dropbear start >/dev/null 2>&1 || true
        fi
    fi

    # 3. Desktop shell responsiveness & duplicate-orphan check
    if [ ! -f "$PAUSE_FILE" ]; then
        # Reap any stray/orphan duplicate a7-shell instances not matching active PID
        if [ -f /var/run/a7-shell.pid ]; then
            active_sh=$(cat /var/run/a7-shell.pid 2>/dev/null || true)
            case "$active_sh" in
                ''|*[!0-9]*|0|1) active_sh="" ;;
            esac
            if [ -n "$active_sh" ] && kill -0 "$active_sh" 2>/dev/null; then
                for p in $(ps | awk '/[ \/]a7-shell($| )/ {print $1}'); do
                    if [ "$p" != "$active_sh" ]; then
                        glog "reaping stray duplicate a7-shell pid=$p (active=$active_sh)"
                        kill -9 "$p" 2>/dev/null || true
                    fi
                done
            fi
        fi

        app_alive=0
        if [ -f "$APP_PID_FILE" ]; then
            apid=$(cat "$APP_PID_FILE" 2>/dev/null || true)
            case "$apid" in
                ''|*[!0-9]*|0|1) apid="" ;;
            esac
            if [ -n "$apid" ] && kill -0 "$apid" 2>/dev/null; then
                app_alive=1
            fi
        fi

        if [ "$app_alive" -eq 0 ]; then
            if ! ps | grep -Eq '[ /]a7-shell([[:space:]]|$)'; then
                glog "a7-shell not running -> starting S90a7-shell"
                /etc/init.d/S90a7-shell start >/dev/null 2>&1 || true
                shell_hang_cnt=0
            elif [ -x /usr/bin/a7-ctl ]; then
                if /usr/bin/a7-ctl ping >/dev/null 2>&1; then
                    shell_hang_cnt=0
                else
                    shell_hang_cnt=$((shell_hang_cnt + 1))
                    glog "a7-shell IPC unresponsive (streak=$shell_hang_cnt)"
                    if [ "$shell_hang_cnt" -ge 3 ]; then
                        glog "a7-shell hung >=45s -> force killing for S90a7-shell respawn"
                        killall -9 a7-shell 2>/dev/null || true
                        shell_hang_cnt=0
                    fi
                fi
            fi
        else
            shell_hang_cnt=0
        fi
    fi

    # 4. Prevent /tmp tmpfs exhaustion (>80%) from leaked app temp captures
    tmp_pct=$(df /tmp 2>/dev/null | awk 'NR==2 {gsub(/%/, "", $5); print $5}')
    if [ -n "$tmp_pct" ] && [ "$tmp_pct" -gt 80 ] 2>/dev/null; then
        glog "/tmp usage ${tmp_pct}% -> pruning old temp captures"
        rm -f /tmp/*.ppm /tmp/*.pgm /tmp/a7_ocr_last.png /tmp/a7_asr_rec.wav /tmp/a7_demo_voice.wav /tmp/a7_notes_voice.wav /tmp/a7_study_voice.wav 2>/dev/null || true
    fi
done
