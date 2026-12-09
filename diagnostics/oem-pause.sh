#!/bin/sh
# Pause or resume Ford's USB launcher and iPod service for the owner-approved
# takeover test (2026-12-01). The USB probe calls "stop" right before it
# selects the iPhone's CarPlay configuration; the probe and the wrapper call
# "cont" afterwards. Paused "name:pid" entries are kept in $SYNCPLAY_PAUSE_STATE.
# "stop" also starts a detached safety net that resumes them after
# $SYNCPLAY_PAUSE_SAFETY seconds (default 240) whatever happens.
#
# The 2026-12-01 r12 run paused usblauncher_otg before the iPhone arrived and
# the iPhone was never announced: io-usb announces devices once the launcher
# has configured them, so the pause has to come after that.

action=${1:-}
state=${SYNCPLAY_PAUSE_STATE:-}
safety=${SYNCPLAY_PAUSE_SAFETY:-240}
targets='usblauncher_otg usblauncher mm-ipod'

case "$safety" in
    ''|*[!0-9]*) safety=240 ;;
esac
if [ -z "$state" ] || [ ! -d "${state%/*}" ]; then
    echo 'oem_pause=state_unavailable'
    exit 2
fi

signal_pid() {
    kill -s "$1" "$2" 2>/dev/null || kill "-$1" "$2" 2>/dev/null
}

case "$action" in
    stop)
        paused=
        for name in $targets; do
            pids=$(pidin -p "$name" -F '%a' 2>/dev/null |
                awk 'NF == 1 && $1 ~ /^[0-9]+$/ && !seen[$1]++ { print $1 }')
            for pid in $pids; do
                if signal_pid STOP "$pid"; then
                    echo "$name:$pid" >> "$state"
                    paused="$paused $pid"
                    echo "oem_paused=$name pid=$pid"
                else
                    echo "oem_pause_failed=$name pid=$pid"
                fi
            done
        done
        if [ -z "$paused" ]; then
            echo 'oem_paused=none'
            exit 0
        fi
        # Revision 30: once "cont" has run (it removes the state file) the
        # net stands down. Before, a net from a finished test still sent
        # SIGCONT later and could resume Ford during a test started within
        # $safety seconds of the previous one.
        # Revision 46: with SYNCPLAY_PAUSE_SAFETY=0 (always-on) the net
        # follows the probe (SYNCPLAY_PAUSE_OWNER) instead of a clock, so
        # Ford is not resumed in the middle of a drive, and is resumed
        # within 2 s of the probe ending, however it ends.
        owner=${SYNCPLAY_PAUSE_OWNER:-}
        case "$owner" in
            ''|*[!0-9]*) owner= ;;
        esac
        if [ "$safety" -eq 0 ] && [ -n "$owner" ]; then
            ( while [ -f "$state" ] && kill -0 "$owner" 2>/dev/null; do sleep 2; done
              [ -f "$state" ] || exit 0
              for pid in $paused; do signal_pid CONT "$pid"; done
              rm -f "$state" ) >/dev/null 2>&1 &
        else
            [ "$safety" -gt 0 ] || safety=240
            ( sleep "$safety"
              [ -f "$state" ] || exit 0
              for pid in $paused; do signal_pid CONT "$pid"; done ) >/dev/null 2>&1 &
        fi
        ;;
    cont)
        [ -f "$state" ] || exit 0
        while IFS= read -r entry; do
            name=${entry%%:*}
            pid=${entry##*:}
            case "$pid" in
                ''|*[!0-9]*) continue ;;
            esac
            if signal_pid CONT "$pid"; then
                echo "oem_resumed=$name pid=$pid"
            else
                echo "oem_resume_failed=$name pid=$pid"
            fi
        done < "$state"
        rm -f "$state"
        ;;
    unstick)
        # Revision 62: between always-on rounds, with no pause of ours on
        # record, resume Ford's launcher and iPod service in case an earlier
        # probe died and left them stopped (the r60 car run: USB drives were
        # ignored and the iPhone stayed invisible until SYNC was reset).
        # SIGCONT does nothing to a process that is running.
        [ -f "$state" ] && exit 0
        for name in $targets; do
            pids=$(pidin -p "$name" -F '%a' 2>/dev/null |
                awk 'NF == 1 && $1 ~ /^[0-9]+$/ && !seen[$1]++ { print $1 }')
            for pid in $pids; do
                signal_pid CONT "$pid"
            done
        done
        ;;
    *)
        echo 'oem_pause=usage'
        exit 2
        ;;
esac
exit 0
