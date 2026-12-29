#!/bin/sh
# a7-timesync.sh: Lightweight NTP / HTTP-Date wall-clock synchronizer for A7-PenOS.
# Usage:
#   a7-timesync.sh --once    (run once immediately and exit 0 on success)
#   a7-timesync.sh --daemon  (wait for Wi-Fi IP up to 120s on boot, sync once, then exit)

LOG="/tmp/a7-timesync.log"

log_msg() {
    printf '[%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || echo boot)" "$1" >> "$LOG" 2>/dev/null || true
}

has_wifi_ip() {
    ip -4 addr show wlan0 2>/dev/null | grep -q 'inet ' && return 0
    ifconfig wlan0 2>/dev/null | grep -q 'inet addr:' && return 0
    return 1
}

persist_rtc() {
    if [ -e /dev/rtc0 ] && command -v hwclock >/dev/null 2>&1; then
        hwclock -w -u 2>/dev/null || hwclock -w 2>/dev/null || true
    fi
}

notify_synced() {
    if [ -S /run/a7os/ipc.sock ] && [ -x /usr/bin/a7-ctl ]; then
        /usr/bin/a7-ctl notify push "系统校时完成" "$(date '+%Y-%m-%d %H:%M')" info >/dev/null 2>&1 || true
    fi
}

sync_via_ntp() {
    command -v ntpd >/dev/null 2>&1 || return 1
    for srv in ntp.aliyun.com ntp.tencent.com cn.pool.ntp.org pool.ntp.org; do
        if ntpd -n -q -p "$srv" >/dev/null 2>&1; then
            log_msg "synced via ntpd ($srv)"
            persist_rtc && notify_synced
            return 0
        fi
    done
    return 1
}

sync_via_http() {
    [ -x /usr/bin/curl ] || return 1
    ca_arg=""
    for ca in /etc/ssl/certs/ca-certificates.crt /etc/ssl/cert.pem /etc/pki/tls/certs/ca-bundle.crt; do
        if [ -r "$ca" ]; then
            ca_arg="--cacert $ca"
            break
        fi
    done
    # Prefer HTTPS first; fall back to HTTP Date only if HTTPS fails (e.g. cold boot clock at 1970 breaks cert time checks).
    for url in \
        "https://connect.rom.miui.com/generate_204" \
        "https://www.baidu.com" \
        "https://captive.apple.com" \
        "http://connect.rom.miui.com/generate_204" \
        "http://www.baidu.com" \
        "http://captive.apple.com"; do
        case "$url" in
            https://*)
                # shellcheck disable=SC2086
                hdr=$(/usr/bin/curl -sI $ca_arg --connect-timeout 4 --max-time 6 "$url" 2>/dev/null | grep -i '^Date:' | head -n 1 | tr -d '\r' | sed 's/^[Dd][Aa][Tt][Ee]:[[:space:]]*//')
                ;;
            *)
                hdr=$(/usr/bin/curl -sI --connect-timeout 4 --max-time 6 "$url" 2>/dev/null | grep -i '^Date:' | head -n 1 | tr -d '\r' | sed 's/^[Dd][Aa][Tt][Ee]:[[:space:]]*//')
                ;;
        esac
        [ -n "$hdr" ] || continue
        # Parse RFC 2822: "Mon, 29 Dec 2026 04:50:12 GMT" -> "2026-12-29 04:50:12"
        parsed=$(echo "$hdr" | awk '
            BEGIN {
                m["Jan"]="01"; m["Feb"]="02"; m["Mar"]="03"; m["Apr"]="04";
                m["May"]="05"; m["Jun"]="06"; m["Jul"]="07"; m["Aug"]="08";
                m["Sep"]="09"; m["Oct"]="10"; m["Nov"]="11"; m["Dec"]="12";
            }
            {
                day=$2; mon=m[$3]; yr=$4; tm=$5;
                if (mon != "" && yr ~ /^[0-9][0-9][0-9][0-9]$/ && (yr + 0) >= 2025 && (yr + 0) <= 2040 &&
                    day ~ /^[0-9]+$/ && (day + 0) >= 1 && (day + 0) <= 31 &&
                    tm ~ /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]$/) {
                    printf "%s-%s-%02d %s", yr, mon, day + 0, tm;
                }
            }')
        if [ -n "$parsed" ]; then
            year=$(printf '%s' "$parsed" | cut -c1-4)
            case "$year" in
                [0-9][0-9][0-9][0-9]) ;;
                *) continue ;;
            esac
            if [ "$year" -lt 2025 ] || [ "$year" -gt 2040 ]; then
                log_msg "rejecting out-of-range Date from $url ($parsed)"
                continue
            fi
            if date -u -s "$parsed" >/dev/null 2>&1; then
                log_msg "synced via HTTP(S) Date ($url -> $parsed UTC)"
                persist_rtc && notify_synced
                return 0
            fi
        fi
    done
    return 1
}

do_sync() {
    if ! has_wifi_ip; then
        log_msg "skip: wlan0 has no IPv4 address"
        return 1
    fi
    if sync_via_ntp || sync_via_http; then
        touch /run/a7os/timesync.ok 2>/dev/null || true
        return 0
    fi
    log_msg "sync failed (all servers unreachable)"
    return 1
}

case "${1:-}" in
    --once)
        do_sync
        exit $?
        ;;
    --daemon)
        i=0
        while [ "$i" -lt 40 ]; do
            if has_wifi_ip; then
                if do_sync; then
                    exit 0
                fi
            fi
            sleep 3
            i=$((i + 1))
        done
        exit 0
        ;;
    *)
        do_sync
        exit $?
        ;;
esac
