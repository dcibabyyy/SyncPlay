#!/bin/sh
set -u

script_dir=${0%/*}
# Revision 49: reports beside the drive's SyncMyMod by default; the installed
# service (SYNCPLAY_INSTALLED=1) writes them to RAM instead.
report_dir=${SYNCPLAY_REPORT_DIR:-$script_dir/..}
installed=${SYNCPLAY_INSTALLED:-}
payload="$script_dir/payload"
temp_root=/fs/tmpfs
status_file="$temp_root/status"
# Read by the SyncPlay Monitor app so the owner sees on screen when the test
# runs and when to plug or remove the iPhone and the drive.
monitor_file="$temp_root/syncplay-usb-status.txt"
probe_kind=native
hello=syncplay-qnx-hello
socket_probe=syncplay-qnx-socket-probe
http_probe=syncplay-qnx-http-link
elf_api_probe=syncplay-qnx-elf-api-probe
signer_probe=syncplay-qnx-signer-selftest
usb_probe=syncplay-qnx-usb-host-probe
stage=
# Revision 28: the usb_ncm package also carries the SyncPlay - Video CarPlay
# app (video-app/), which replays the screen the probe records into RAM.
# Revision 29 adds SyncPlay - CarPlay Direct (live-app/), which plays the
# probe's live routes; revision 30 SyncPlay - CarPlay (carplay-app/), the
# full-screen live picture with touch. Only the apps whose installer is on
# the drive are considered.
custom_apps_root=/fs/mp/fordhmi/qml/hmicustomapps
# Revision 65: monitor-app/ (optional) installs SyncPlay Monitor.
app_entries='video:SyncPlayVideo:com.syncplay.carplayvideo live:SyncPlayLive:com.syncplay.carplaylive carplay:SyncPlayCarPlay:com.syncplay.carplay monitor:SyncPlayMonitor:com.syncplay.monitor'
app_notes=

case "$probe_kind" in
    native)
        report="$report_dir/SyncPlay-native-probe-report.txt"
        heading='Native Test'
        label='native test'
        ;;
    http)
        report="$report_dir/SyncPlay-http-link-report.txt"
        heading='iPhone Hotspot Test'
        label='hotspot test'
        ;;
    bluetooth)
        report="$report_dir/SyncPlay-bluetooth-context-report.txt"
        heading='Bluetooth Diagnostic'
        label='Bluetooth diagnostic'
        ;;
    bluetooth_api)
        report="$report_dir/SyncPlay-ford-mapped-api-report.txt"
        heading='Bluetooth API Inventory'
        label='Bluetooth API inventory'
        ;;
    signer)
        report="$report_dir/SyncPlay-signer-selftest-report.txt"
        heading='Signer Self-Test'
        label='signer self-test'
        ;;
    usb_inventory)
        report="$report_dir/SyncPlay-usb-inventory-report.txt"
        heading='USB Inventory'
        label='USB inventory'
        ;;
    usb_carplay)
        report="$report_dir/SyncPlay-usb-carplay-request-report.txt"
        heading='USB CarPlay Request'
        label='USB CarPlay request'
        ;;
    usb_takeover)
        report="$report_dir/SyncPlay-usb-takeover-report.txt"
        heading='USB CarPlay Takeover'
        label='USB CarPlay takeover'
        ;;
    usb_ncm)
        report="$report_dir/SyncPlay-usb-carkit-ncm-report.txt"
        heading='USB CarKit Network'
        label='USB CarKit network'
        ;;
    usb_control)
        report="$report_dir/SyncPlay-usb-carkit-control-report.txt"
        heading='USB CarKit Control'
        label='USB CarKit control bring-up'
        ;;
    usb_authenticate)
        report="$report_dir/SyncPlay-usb-carkit-authenticate-report.txt"
        heading='USB CarKit MFi Authentication'
        label='USB CarKit MFi authentication'
        ;;
    usb_identify)
        report="$report_dir/SyncPlay-usb-carkit-identify-report.txt"
        heading='USB CarKit Identification'
        label='USB CarKit identification'
        ;;
    usb_iap2)
        report="$report_dir/SyncPlay-usb-carkit-iap2-report.txt"
        heading='USB CarKit iAP2'
        label='USB CarKit iAP2 link'
        ;;
    usb_session)
        report="$report_dir/SyncPlay-usb-lockdown-session-report.txt"
        heading='USB Lockdown Session'
        label='USB lockdown session'
        ;;
    usb_pair)
        report="$report_dir/SyncPlay-usb-lockdown-pair-report.txt"
        heading='USB Lockdown Pairing'
        label='USB lockdown pairing'
        ;;
    usb_usbmux)
        report="$report_dir/SyncPlay-usb-usbmux-report.txt"
        heading='USB USBMUX Query'
        label='USB USBMUX query'
        ;;
    usb_select)
        report="$report_dir/SyncPlay-usb-carplay-select-report.txt"
        heading='USB CarPlay Configuration'
        label='USB CarPlay configuration'
        ;;
    *) exit 2 ;;
esac

show_status() {
    printf '%s\n' "$1"
    # The installed service stays silent on screen (no FMods status line).
    if [ -z "$installed" ] && [ -d "$temp_root" ]; then
        printf '%s\n' "$1" 2>/dev/null > "$status_file" || :
    fi
}

monitor_state() {
    [ -d "$temp_root" ] || return 0
    printf 'state=%s\ndetail=%s\nrun=%s\n' "$1" "$2" "$$" 2>/dev/null > "$monitor_file.tmp" &&
        mv -f "$monitor_file.tmp" "$monitor_file" 2>/dev/null || :
}

# Revision 66: FMods' own tools, found in /fs/rwdata/dev (FMods Tools) or on
# PATH; nothing is printed when one is missing.
fmods_tool() {
    for candidate in "/fs/rwdata/dev/$1" "$(command -v "$1" 2>/dev/null)"; do
        if [ -n "$candidate" ] && [ -x "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

# Revision 66: FMods' installer screen (instutility, FMods Tools 3.2 and
# later, as fmods.net's apps autoinstall.sh sample): it shows the status
# file's lines with a progress bar while the drive installs, an "ERROR" line
# as an error, and "REBOOT" restarts SYNC. Started only on a drive that
# installs or updates something; without instutility nothing changes.
fmods_screen=
fmods_screen_start() {
    [ -z "$installed" ] && [ -z "$fmods_screen" ] || return 0
    screen_tool=$(fmods_tool instutility) || return 0
    "$screen_tool" > /dev/null 2>&1 &
    fmods_screen=1
    sleep 2
    show_status "DEV SyncPlay r66 - native CarPlay for SYNC 3"
}

fmods_progress() {
    [ -z "$fmods_screen" ] || show_status "PROGRESS $1"
}

# Ends an install drive: the result on FMods' screen, then, once the drive is
# out, SYNC restarts by itself (FMods' REBOOT). Returns at once when the
# screen is not up. It exits the script itself: once the drive is gone, no
# further line of this script can be read from it.
fmods_finish() {
    [ -n "$fmods_screen" ] || return 0
    if [ "$2" = ok ]; then
        show_status 'PROGRESS 100'
        show_status "$1"
    else
        show_status "ERROR $1"
    fi
    while [ -d "$script_dir" ]; do
        sleep 1
    done
    show_status REBOOT
    sleep 3
    exit "$3"
}

# Revision 66: detach the FMods virtual audio source if a probe attached it
# and did not reach its own end (the probe writes the flag after attach).
audio_source_release() {
    [ -f "$temp_root/syncplay-audio-source" ] || return 0
    source_tool=$(fmods_tool srcvirtutility) && "$source_tool" detach > /dev/null 2>&1
    rm -f "$temp_root/syncplay-audio-source"
    printf '%s\n' 'audio_source=released_by_wrapper'
}

cleanup() {
    # Never leave Ford's USB launcher or iPod service paused.
    resume_oem
    audio_source_release
    if [ -n "${always_lock:-}" ] && [ "$(cat "$always_lock" 2>/dev/null)" = "$$" ]; then
        rm -f "$always_lock"
    fi
    [ -n "$stage" ] || return 0
    rm -f "$stage/oem-paused" "$stage/$hello" "$stage/$socket_probe" "$stage/$http_probe" "$stage/$elf_api_probe" \
        "$stage/$signer_probe" "$stage/$usb_probe" "$stage/$dce_test" || return 1
    rmdir "$stage" || return 1
    stage=
}

run_native_probes() {
    hello_output=$("$stage/$hello")
    hello_status=$?
    printf '%s\n%s\n' "$hello_output" "hello_exit=$hello_status"
    if [ "$hello_status" -ne 0 ] || [ "$hello_output" != 'SyncPlay QNX hello' ]; then
        printf '%s\n%s\n' 'socket_probe=skipped' 'result=hello_failed'
        return 1
    fi

    "$stage/$socket_probe"
    socket_status=$?
    printf '%s\n' "socket_probe_exit=$socket_status"
    if [ "$socket_status" -ne 0 ]; then
        printf '%s\n' 'result=socket_probe_failed'
        return 1
    fi
    printf '%s\n' 'result=passed'
}

report_http_probe() {
    http_result=listener_failed
    while IFS= read -r line; do
        case "$line" in
            "Open $url")
                printf '%s\n' 'listener=opened'
                show_status "Safari: $url" >/dev/null
                http_result=no_matching_request
                ;;
            'SyncPlay: link passed')
                http_result=passed
                ;;
            'local_tcp=passed'|'local_tcp=failed'|'peer_tcp=accepted'|'peer_tcp=none'|'peer_data=received')
                printf '%s\n' "$line"
                ;;
            'open link listener: '*|'initialize link probe: '*)
                printf '%s\n' "$line"
                ;;
        esac
    done
    printf '%s\n' "result=$http_result"
    [ "$http_result" = passed ]
}

run_http_probe() {
    interfaces=$(ifconfig -a 2>/dev/null) || {
        printf '%s\n' 'result=interface_query_failed'
        return 1
    }
    address=$(printf '%s\n' "$interfaces" | awk '
        $1 == "inet" && $2 ~ /^172[.]20[.]10[.]([2-9]|1[0-4])$/ && !seen[$2]++ {
            address = $2
            count++
        }
        END {
            if (count == 1) print address
            else exit 1
        }') || {
        printf '%s\n' 'result=no_unique_hotspot_address'
        return 1
    }

    port=8099
    url="http://$address:$port/syncplay-check"
    "$stage/$http_probe" "$address" "$port" 2>&1 | report_http_probe
}

run_bluetooth_probe() {
    if ! "$stage/$socket_probe" --identity; then
        echo 'native_identity=unavailable'
    fi
    if ! sh "$script_dir/bluetooth-context.sh" "$$"; then
        echo 'bluetooth_context=incomplete'
    fi
    if ! sh "$script_dir/collect.sh" --network; then
        echo 'result=inventory_failed'
        return 1
    fi
    if ! "$stage/$socket_probe" --bluetooth; then
        echo 'result=socket_probe_failed'
        return 1
    fi
    echo 'result=completed'
}

run_bluetooth_api_probe() {
    echo 'mapping_inventory=started'
    if ! mapping_process=$(pidin -p BT_Service -F '%a' 2>/dev/null); then
        echo 'result=process_lookup_failed'
        return 1
    fi
    mapping_pid=$(echo "$mapping_process" | awk '
        NF == 1 && $1 ~ /^[0-9]+$/ && !seen[$1]++ { count++; pid = $1 }
        END { if (count == 1) print pid; else exit 1 }') || {
        echo 'result=process_not_unique_or_not_visible'
        return 1
    }
    if "$stage/$elf_api_probe" --mapped "$mapping_pid"; then
        echo 'result=completed'
    else
        echo 'result=mapping_probe_incomplete'
        return 1
    fi
}

# The self-test generates a throwaway P-256 key in memory and reads no files.
# Its own lines end with result=passed or result=failed.
run_signer_probe() {
    "$stage/$signer_probe"
    signer_status=$?
    printf '%s\n' "signer_exit=$signer_status"
    [ "$signer_status" -eq 0 ]
}

# The inventory only reads descriptors and state. The CarPlay request makes
# the iPhone re-enumerate; unplug and replug it afterwards.
run_usb_probe() {
    "$stage/$usb_probe" "$1"
    usb_status=$?
    printf '%s\n' "usb_probe_exit=$usb_status"
    [ "$usb_status" -eq 0 ]
}

# Owner-approved (2026-12-01) takeover test. The probe calls oem-pause.sh
# "stop" right before it selects the iPhone's CarPlay configuration, so
# Ford's USB launcher and iPod service cannot restore their configuration,
# and "cont" when it finishes. This wrapper calls "cont" again after the
# probe and from the exit trap, and oem-pause.sh starts a detached safety net
# that resumes everything after resume_after_seconds. The r12 run showed that
# pausing the launcher before the iPhone arrives hides the iPhone entirely.
resume_after_seconds=240
pause_hook=
pause_state=

resume_oem() {
    if [ -n "$pause_hook" ] && [ -n "$pause_state" ] && [ -f "$pause_state" ]; then
        SYNCPLAY_PAUSE_STATE=$pause_state sh "$pause_hook" cont
    fi
}

# The lockdown pairing profile keeps the pair record (with the host's
# private keys) in SyncPlayPair/ at the root of the owner's drive. It is
# never printed. Keep that folder when the drive is rewritten.
pair_record=
# The authentication profile reads the owner's MFi identity (one .pk8 key
# and one .p7b certificate) from SyncPlayIdentity/ at the drive root. The
# owner copies it there; it is never printed or copied elsewhere.
identity_dir=

# Revision 46: always-on (the drive carries SyncMyMod/always-on and stays
# in the car). No beep and no inventories: the CarPlay session starts as
# soon as the iPhone is plugged in, the player covers the whole screen
# while the SyncPlay - CarPlay app is in front, and both run until the
# iPhone is unplugged; then Ford is resumed and the loop waits for the
# next plug, until the drive is removed. Ford's pause follows the probe
# (SYNCPLAY_PAUSE_SAFETY=0), so it is never resumed mid-drive by a clock
# and always resumed when the probe ends.
run_always_on() {
    if [ -r "$payload/$dce_test" ] && cp "$payload/$dce_test" "$stage/" &&
       chmod 700 "$stage/$dce_test"; then
        :
    else
        printf '%s\n' 'always_on=player_staging_failed'
    fi
    sessions=0
    player_pid=
    next_state=waiting_iphone
    while [ -d "$script_dir" ]; do
        sessions=$((sessions + 1))
        printf 'always_on_session=%s\n' "$sessions"
        # Revision 48: after a session the iPhone stays in CarPlay mode and
        # a new start fails until it is replugged (r47's drive run looped on
        # attach_failed); the app says so unless the iPhone was unplugged.
        monitor_state "$next_state" "CarPlay: plug in or replug the iPhone"
        # Revision 60: the player waits for the probe as long as needed, so
        # it is kept across rounds that found no iPhone (r59 started and
        # killed one every 20 s, leaving gaps in which a replugged iPhone
        # went to Ford first).
        if [ -n "$player_pid" ] && ! kill -0 "$player_pid" 2>/dev/null; then
            player_pid=
        fi
        if [ -z "$player_pid" ] && [ -x "$stage/$dce_test" ]; then
            SYNCPLAY_FULLSCREEN=1 SYNCPLAY_ALWAYS_ON=1 "$stage/$dce_test" --play "$player_port" \
                > "$report_dir/SyncPlay-player-report.txt" 2>&1 &
            player_pid=$!
        fi
        # Revision 64: CarPlay audio, on unless switched off: the installed
        # copy's no-audio file, a drive with SyncPlay-no-audio, or this
        # boot's automatic fallback (an audio session that ended before
        # its first picture).
        audio_flag=1
        [ -f "$script_dir/../no-audio" ] && audio_flag=0
        [ -f "$temp_root/syncplay-no-audio" ] && audio_flag=0
        for drive in /fs/usb*; do
            [ -f "$drive/SyncPlay-no-audio" ] && audio_flag=0
        done
        # Revision 66: with audio on, CarPlay's sound also switches SYNC to
        # FMods' virtual audio source (srcvirtutility, FMods Tools 3.3 and
        # later, the way Custom Apps get their sound) from the first audio
        # packet to the end of the session. Off with the installed copy's
        # no-source file or a drive with SyncPlay-no-source.
        audio_source=
        if [ "$audio_flag" -eq 1 ]; then
            audio_source=$(fmods_tool srcvirtutility) || audio_source=
            [ -f "$script_dir/../no-source" ] && audio_source=
            for drive in /fs/usb*; do
                [ -f "$drive/SyncPlay-no-source" ] && audio_source=
            done
        fi
        printf 'audio_source_tool=%s\n' "${audio_source:-none}"
        round_start=$(wc -l < "$report" 2>/dev/null | tr -d ' ')
        case "$round_start" in ''|*[!0-9]*) round_start=0 ;; esac
        SYNCPLAY_ALWAYS_ON=1 SYNCPLAY_IDENTITY_DIR=$identity_dir SYNCPLAY_PAIR_RECORD=$pair_record \
            SYNCPLAY_PAUSE_HOOK=$pause_hook SYNCPLAY_PAUSE_STATE=$pause_state SYNCPLAY_PAUSE_SAFETY=0 \
            SYNCPLAY_AUDIO=$audio_flag SYNCPLAY_AUDIO_SOURCE=$audio_source SYNCPLAY_PLAYER=1 \
            "$stage/$usb_probe" "$1"
        usb_status=$?
        audio_source_release
        round_lines=$(tail -n "+$((round_start + 1))" "$report" 2>/dev/null)
        if [ "$audio_flag" -eq 1 ] && printf '%s\n' "$round_lines" | grep -q '^airplay_info=sent .*audio=pcm48k' &&
           ! printf '%s\n' "$round_lines" | grep -q '^airplay_screen_first_frame='; then
            : > "$temp_root/syncplay-no-audio"
            printf '%s\n' 'audio_fallback=off_until_sync_restart'
        fi
        # Revision 59: the probe now waits 20 s for an iPhone and returns
        # (no_apple_device), so the loop opens a fresh USB connection: after
        # the car is shut off and on, the SYNC wakes with its USB stack
        # restarted and r58's single connection never saw the iPhone. Such a
        # round ends at once (no player to wait for, 1 s pause).
        last_result=$(grep -E '^(airplay_live=ended|usb_probe_result=)' "$report" 2>/dev/null | tail -n 2)
        idle_round=
        case "$last_result" in *no_apple_device*) idle_round=1 ;; esac
        if [ -n "$player_pid" ] && [ -z "$idle_round" ]; then
            waited=0
            while kill -0 "$player_pid" 2>/dev/null && [ "$waited" -lt 5 ]; do
                sleep 1
                waited=$((waited + 1))
            done
            kill -0 "$player_pid" 2>/dev/null && kill -9 "$player_pid" 2>/dev/null
            wait "$player_pid" 2>/dev/null
            printf 'player_exit=%s waited_s=%s\n' "$?" "$waited"
            player_pid=
        fi
        resume_oem
        # Revision 62: make sure Ford is running even if a probe died with
        # it paused (its state file gone or never written).
        if [ -n "$pause_hook" ] && [ -n "$pause_state" ]; then
            SYNCPLAY_PAUSE_STATE=$pause_state sh "$pause_hook" unstick
        fi
        # Revision 60: each real session's report is also kept on flash
        # (installed service: its reports are otherwise in RAM only), the
        # last two, the last 1500 lines each; any SyncPlay drive takes them.
        if [ -n "$installed" ] && [ -z "$idle_round" ]; then
            keep="$script_dir/../reports"
            if mkdir -p "$keep" 2>/dev/null; then
                [ -f "$keep/session-latest.txt" ] && mv -f "$keep/session-latest.txt" "$keep/session-previous.txt"
                tail -n 1500 "$report" > "$keep/session-latest.txt" 2>/dev/null
                tail -n 200 "$report_dir/SyncPlay-player-report.txt" > "$keep/player-latest.txt" 2>/dev/null
                sync
            fi
        fi
        printf '%s\n' "usb_probe_exit=$usb_status"
        sync
        case "$last_result" in
            *iphone_removed*|*no_apple_device*) next_state=waiting_iphone ;;
            *) next_state=replug_iphone ;;
        esac
        [ -d "$script_dir" ] || break
        # Revision 49: a stop switch for the installed service: the
        # installed copy's disabled file, or a drive with SyncPlay-disable.
        [ -f "$script_dir/../disabled" ] && break
        stop=
        for drive in /fs/usb*; do
            [ -f "$drive/SyncPlay-disable" ] && stop=1
        done
        [ -n "$stop" ] && break
        if [ -n "$idle_round" ]; then sleep 1; else sleep 1; fi
    done
    if [ -n "$player_pid" ]; then
        kill -9 "$player_pid" 2>/dev/null
        wait "$player_pid" 2>/dev/null
    fi
    printf 'always_on=ended sessions:%s\n' "$sessions"
    return 0
}

run_takeover_probe() {
    sh "$script_dir/usb-context.sh" before_probe || printf '%s\n' 'before_probe=incomplete'
    pause_hook="$(cd "$script_dir" && pwd)/oem-pause.sh"
    pause_state="$stage/oem-paused"
    if [ "$1" = --lockdown-pair ] || [ "$1" = --lockdown-session ] || [ "$1" = --carkit-iap2 ] || [ "$1" = --carkit-identify ] ||
       [ "$1" = --carkit-authenticate ] || [ "$1" = --carkit-control ] ||
       [ "$1" = --carkit-ncm ]; then
        pair_dir="$(cd "$script_dir/.." && pwd)/SyncPlayPair"
        if mkdir -p "$pair_dir"; then
            pair_record="$pair_dir/iphone-pair-record.plist"
        else
            printf '%s\n' 'pair_record_directory=failed'
        fi
    fi
    if [ "$1" = --carkit-authenticate ] || [ "$1" = --carkit-control ] ||
       [ "$1" = --carkit-ncm ]; then
        identity_dir="$(cd "$script_dir/.." && pwd)/SyncPlayIdentity"
    fi
    if [ "$always_on" -eq 1 ] && [ "$1" = --carkit-ncm ]; then
        run_always_on "$1"
        return $?
    fi
    # Revision 38: the direct player (the decoder test program in --play
    # mode) runs beside the CarPlay probe, reports to SyncPlay-player-
    # report.txt, and is stopped at the end if it has not left by itself.
    player_pid=
    player_env=
    if [ "$1" = --carkit-ncm ] && [ -r "$payload/$dce_test" ] &&
       cp "$payload/$dce_test" "$stage/" && chmod 700 "$stage/$dce_test"; then
        # Revision 41: first a beep test (--tone, its own report), to learn
        # whether SyncPlay can play sound through the car. Revision 43:
        # every playback device in turn (try N plays N beeps, about 15 s
        # in all); it is stopped after 30 s at most.
        "$stage/$dce_test" --tone > "$report_dir/SyncPlay-tone-report.txt" 2>&1 &
        tone_pid=$!
        waited=0
        while kill -0 "$tone_pid" 2>/dev/null && [ "$waited" -lt 30 ]; do
            sleep 1
            waited=$((waited + 1))
        done
        kill -0 "$tone_pid" 2>/dev/null && kill -9 "$tone_pid" 2>/dev/null
        wait "$tone_pid" 2>/dev/null
        printf 'tone_exit=%s waited_s=%s\n' "$?" "$waited"
        "$stage/$dce_test" --play "$player_port" > "$report_dir/SyncPlay-player-report.txt" 2>&1 &
        player_pid=$!
        player_env=1
    fi
    SYNCPLAY_IDENTITY_DIR=$identity_dir SYNCPLAY_PAIR_RECORD=$pair_record SYNCPLAY_PAUSE_HOOK=$pause_hook SYNCPLAY_PAUSE_STATE=$pause_state \
        SYNCPLAY_PAUSE_SAFETY=$resume_after_seconds SYNCPLAY_PLAYER=$player_env "$stage/$usb_probe" "$1"
    usb_status=$?
    if [ -n "$player_pid" ]; then
        waited=0
        while kill -0 "$player_pid" 2>/dev/null && [ "$waited" -lt 5 ]; do
            sleep 1
            waited=$((waited + 1))
        done
        kill -0 "$player_pid" 2>/dev/null && kill -9 "$player_pid" 2>/dev/null
        wait "$player_pid" 2>/dev/null
        printf 'player_exit=%s waited_s=%s\n' "$?" "$waited"
    fi
    resume_oem
    printf '%s\n' "usb_probe_exit=$usb_status"
    sh "$script_dir/usb-context.sh" after_resume || printf '%s\n' 'after_resume=incomplete'
    [ "$usb_status" -eq 0 ]
}

run_probes() {
    printf '%s\n' "SyncPlay $label started."
    if [ "$(uname -s 2>/dev/null)" != QNX ]; then
        printf '%s\n' 'result=requires_qnx'
        return 1
    fi
    case "$probe_kind" in
        native) set -- "$hello" "$socket_probe" ;;
        http) set -- "$http_probe" ;;
        bluetooth) set -- "$socket_probe" ;;
        bluetooth_api) set -- "$elf_api_probe" ;;
        signer) set -- "$signer_probe" ;;
        usb_inventory|usb_carplay|usb_select|usb_usbmux|usb_takeover|usb_pair|usb_session|usb_iap2|usb_identify|usb_authenticate|usb_control|usb_ncm) set -- "$usb_probe" ;;
    esac
    for probe do
        if [ ! -r "$payload/$probe" ]; then
            printf '%s\n' 'result=payload_missing'
            return 1
        fi
    done

    candidate="$temp_root/syncplay-native-$$"
    if ! (umask 077 && mkdir "$candidate"); then
        printf '%s\n' 'result=temp_directory_failed'
        return 1
    fi
    stage=$candidate
    for probe do
        if ! cp "$payload/$probe" "$stage/" || ! chmod 700 "$stage/$probe"; then
            printf '%s\n' 'result=staging_failed'
            return 1
        fi
    done
    case "$probe_kind" in
        native) run_native_probes ;;
        http) run_http_probe ;;
        bluetooth) run_bluetooth_probe ;;
        bluetooth_api) run_bluetooth_api_probe ;;
        signer) run_signer_probe ;;
        usb_inventory) run_usb_probe --inventory ;;
        usb_carplay) run_usb_probe --carplay-request ;;
        usb_select) run_usb_probe --carplay-select ;;
        usb_usbmux) run_usb_probe --usbmux-query ;;
        usb_takeover) run_takeover_probe --usbmux-query ;;
        usb_pair) run_takeover_probe --lockdown-pair ;;
        usb_session) run_takeover_probe --lockdown-session ;;
        usb_iap2) run_takeover_probe --carkit-iap2 ;;
        usb_identify) run_takeover_probe --carkit-identify ;;
        usb_authenticate) run_takeover_probe --carkit-authenticate ;;
        usb_control) run_takeover_probe --carkit-control ;;
        usb_ncm) run_takeover_probe --carkit-ncm ;;
    esac
}

trap 'cleanup' 0
trap 'exit 1' 1 2 15
show_status "DEV SyncPlay - $heading"
monitor_state script_started "$label"
# Revision 55: a SyncPlay drive brings back the installed service's reports
# (they live in RAM, /fs/tmpfs/syncplay) to SyncPlayServiceReports/.
# Revision 60: and the per-session copies kept on flash.
service_data=/fs/images/fmods_apps_data/SyncPlay
if [ -z "$installed" ] && { [ -d "$temp_root/syncplay" ] || [ -d "$service_data/reports" ]; }; then
    mkdir -p "$report_dir/SyncPlayServiceReports" 2>/dev/null &&
        cp -f "$temp_root/syncplay/"*.txt "$report_dir/SyncPlayServiceReports/" 2>/dev/null
    cp -f "$service_data/reports/"*.txt "$report_dir/SyncPlayServiceReports/" 2>/dev/null
    sync
fi
# Revision 60: an install drive carrying what is already installed only
# collects the reports (no stop, no reinstall, no restart needed).
service_same=
if [ "$probe_kind" = usb_ncm ] && [ -z "$installed" ] && [ -f "$script_dir/install-service" ] &&
   cmp -s "$payload/syncplay-qnx-usb-host-probe" "$service_data/SyncMyMod/payload/syncplay-qnx-usb-host-probe" &&
   cmp -s "$payload/syncplay-qnx-dce-test" "$service_data/SyncMyMod/payload/syncplay-qnx-dce-test" &&
   cmp -s "$script_dir/autoinstall.sh" "$service_data/SyncMyMod/autoinstall.sh" &&
   cmp -s "$script_dir/oem-pause.sh" "$service_data/SyncMyMod/oem-pause.sh" &&
   cmp -s "$script_dir/syncplay-service.sh" /fs/mp/scripts/syncplay_service.sh; then
    service_same=1
fi
# Revision 54: an install drive says so at once, and stops the installed
# CarPlay service first: in r53's car run the running service wrote its own
# "test started / plug in the iPhone" states over the install's, and the
# owner took the install for an old test.
if [ "$probe_kind" = usb_ncm ] && [ -z "$installed" ] && [ -z "$service_same" ] &&
   { [ -f "$script_dir/install-service" ] || [ -f "$script_dir/uninstall-service" ]; }; then
    # Revision 62: the installed launcher restarts the service; stop it too.
    keeper=$(cat "$temp_root/syncplay-service.pid" 2>/dev/null)
    case "$keeper" in
        ''|*[!0-9]*) ;;
        *) kill "$keeper" 2>/dev/null ;;
    esac
    rm -f "$temp_root/syncplay-service.pid"
    holder=$(cat "$temp_root/syncplay-always-on.pid" 2>/dev/null)
    case "$holder" in
        ''|*[!0-9]*) ;;
        *) [ "$holder" != "$$" ] && kill "$holder" 2>/dev/null ;;
    esac
    fmods_screen_start
    fmods_progress 10
    monitor_state installing "Installing the CarPlay app... do not plug in the iPhone"
    show_status "SyncPlay: installing the CarPlay app. Do not plug in the iPhone."
fi
sleep 2
# Revisions 28 and 29: on an insertion where a packaged app is missing from
# Custom Apps, it is installed and no test runs (Custom Apps reads its list
# when SYNC starts, so SYNC must restart). Once the apps are there, every
# insertion runs the test. A failed install is noted and the test runs.
installed_apps=
installed_count=0
if [ "$probe_kind" = usb_ncm ]; then
    for entry in $app_entries; do
        tag=${entry%%:*}
        rest=${entry#*:}
        folder=${rest%%:*}
        app_id=${rest#*:}
        installer="$script_dir/$tag-app/autoinstall.sh"
        [ -f "$installer" ] || continue
        action=installed
        if [ -d "$custom_apps_root/apps/$folder" ] &&
           grep -q "$app_id" "$custom_apps_root/apps.json" 2>/dev/null; then
            # Revision 31: an installed app whose files differ from the
            # drive's is updated (the installer replaces only its own,
            # registered app's files).
            action=
            # Revision 50: the CarPlay app's new name counts as a change.
            [ "$tag" = carplay ] && ! grep -q '"appName" *: *"CarPlay"' "$custom_apps_root/apps.json" 2>/dev/null &&
                action=updated
            for packaged in "$script_dir/$tag-app/app/"*; do
                [ -f "$packaged" ] || continue
                cmp -s "$packaged" "$custom_apps_root/apps/$folder/${packaged##*/}" ||
                    action=updated
            done
            [ -n "$action" ] || continue
        fi
        fmods_screen_start
        fmods_progress $((20 + installed_count * 10))
        show_status "SyncPlay: installing the $tag app."
        if SYNCPLAY_FMODS_SCREEN=$fmods_screen sh "$installer" > /dev/null 2>&1; then
            installed_apps="$installed_apps $tag:$action"
            installed_count=$((installed_count + 1))
        else
            failure=install_failed
            [ "$action" = installed ] || failure=update_failed
            app_notes="$app_notes ${tag}_app=$failure"
        fi
    done
fi
# Revision 49: a drive with SyncMyMod/install-service installs the CarPlay
# service on the APIM (no drive needed afterwards); one with
# uninstall-service removes it. Either way no CarPlay session runs on that
# insertion; SYNC must restart.
# Revision 53: a drive with SyncMyMod/collect-theme first copies the SYNC's
# current theme and HMI menu files to SyncPlayTheme/ (read-only).
if [ "$probe_kind" = usb_ncm ] && [ -z "$installed" ] && [ -f "$script_dir/collect-theme" ] &&
   [ -f "$script_dir/theme-collect.sh" ]; then
    monitor_state theme "SyncPlay: copying the current theme (read-only)..."
    sh "$script_dir/theme-collect.sh" "$report_dir/SyncPlayTheme" > "$report_dir/SyncPlay-theme-report.txt" 2>&1 || :
    sync
fi
if [ "$probe_kind" = usb_ncm ] && [ -z "$installed" ] && [ -f "$script_dir/service-install.sh" ] &&
   { [ -f "$script_dir/install-service" ] || [ -f "$script_dir/uninstall-service" ]; }; then
    service_action=install
    [ -f "$script_dir/uninstall-service" ] && service_action=uninstall
    if [ "$service_action" = install ] && [ -n "$service_same" ] && [ "$installed_count" -eq 0 ]; then
        monitor_state finished "CarPlay is already up to date. Reports copied to the drive (passed)"
        show_status "SyncPlay: CarPlay already up to date. Reports copied. Remove USB."
        exit 0
    fi
    service_report="$report_dir/SyncPlay-service-report.txt"
    fmods_progress 60
    monitor_state service "SyncPlay: CarPlay service $service_action..."
    {
        for entry in $installed_apps; do printf '%s\n' "${entry%%:*}_app=${entry#*:}"; done
        sh "$script_dir/service-install.sh" "$service_action" "$script_dir"
    } > "$service_report" 2>&1
    service_status=$?
    sync
    if grep -q '^service=installed' "$service_report" 2>/dev/null; then
        monitor_state finished "CarPlay service installed: remove the drive and restart SYNC (passed)"
        fmods_finish "CarPlay installed. Remove the USB drive: SYNC restarts by itself." ok "$service_status"
        show_status "SyncPlay: CarPlay service installed. Remove USB and restart SYNC."
    elif grep -q '^service=removed' "$service_report" 2>/dev/null; then
        monitor_state finished "CarPlay service uninstalled: remove the drive and restart SYNC (passed)"
        fmods_finish "CarPlay removed. Remove the USB drive: SYNC restarts by itself." ok "$service_status"
        show_status "SyncPlay: CarPlay service removed. Remove USB and restart SYNC."
    else
        monitor_state finished "CarPlay service: failed, see SyncPlay-service-report.txt (stopped)"
        fmods_finish "CarPlay $service_action failed: see SyncPlay-service-report.txt on the drive." error "$service_status"
        show_status "SyncPlay: service $service_action failed. Remove USB and check the report."
    fi
    exit "$service_status"
fi
if [ "$installed_count" -gt 0 ]; then
    name=apps
    [ "$installed_count" -gt 1 ] || { name=${installed_apps# }; name="${name%%:*}_app"; }
    {
        printf '%s\n' 'SyncPlay apps installed.'
        for entry in $installed_apps; do printf '%s\n' "${entry%%:*}_app=${entry#*:}"; done
        for note in $app_notes; do printf '%s\n' "$note"; done
        printf '%s\n' "result=${name}_installed_restart_sync"
    } > "$report" 2>/dev/null || :
    sync
    monitor_state finished "${name}_installed: remove the drive, restart SYNC, then insert the drive again (passed)"
    fmods_finish "SyncPlay app installed. Remove the USB drive: SYNC restarts by itself." ok 0
    show_status "SyncPlay: app installed ($name). Remove USB and restart SYNC."
    exit 0
fi
# Revision 66: the installer screen is up but nothing was installed (every
# app install failed): say so there rather than run a test under it.
if [ -n "$fmods_screen" ]; then
    {
        printf '%s\n' 'SyncPlay app install failed.'
        for note in $app_notes; do printf '%s\n' "$note"; done
        printf '%s\n' 'result=apps_install_failed'
    } > "$report" 2>/dev/null || :
    sync
    monitor_state finished "SyncPlay app install failed (stopped)"
    fmods_finish "SyncPlay app install failed. Remove the USB drive." error 1
fi
# Revision 35: the direct decoder test. When the drive carries dce-only, the
# insertion decodes the synthetic test clip with the APIM's hardware decoder
# (syncplay-qnx-dce-test: TI DCE through dlopen, apart from Ford's
# processes, nothing shown, stopped after 40 s at most) into
# SyncPlay-dce-report.txt, and runs no CarPlay test. Revision 36: pictures 0,
# 1 and 30 of the synthetic clip are also written to SyncPlayDce/ on the
# drive (decoded test pattern only) to check their layout on the desktop.
# Revision 37: --show also plays the decoded clip (three times, about 6 s)
# in a QNX Screen window of its own over the screen, then closes it.
dce_test=syncplay-qnx-dce-test
dce_seconds=40
player_port=7101
always_on=0
[ "$probe_kind" = usb_ncm ] && [ -f "$script_dir/always-on" ] && always_on=1
if [ "$probe_kind" = usb_ncm ] && [ -f "$script_dir/dce-only" ]; then
    dce_report="$report_dir/SyncPlay-dce-report.txt"
    monitor_state dce_test "Testing the video decoder (about 30 s)"
    dce_exit=1
    dce_dir="$temp_root/syncplay-dce-$$"
    if [ -r "$payload/$dce_test" ] && [ -r "$script_dir/dce-clip.h264" ] &&
       (umask 077 && mkdir "$dce_dir") && cp "$payload/$dce_test" "$dce_dir/" &&
       chmod 700 "$dce_dir/$dce_test"; then
        "$dce_dir/$dce_test" --show "$script_dir/dce-clip.h264" "$script_dir/../SyncPlayDce" \
            > "$dce_report" 2>&1 &
        dce_pid=$!
        waited=0
        while kill -0 "$dce_pid" 2>/dev/null && [ "$waited" -lt "$dce_seconds" ]; do
            sleep 1
            waited=$((waited + 1))
        done
        if kill -0 "$dce_pid" 2>/dev/null; then
            kill -9 "$dce_pid" 2>/dev/null
            printf 'dce_test=killed_after_%ss\n' "$dce_seconds" >> "$dce_report"
        fi
        wait "$dce_pid" 2>/dev/null
        dce_exit=$?
        printf 'dce_exit=%s waited_s=%s\n' "$dce_exit" "$waited" >> "$dce_report"
    else
        printf '%s\n' 'dce_test=staging_failed' > "$dce_report"
    fi
    rm -f "$dce_dir/$dce_test" 2>/dev/null
    rmdir "$dce_dir" 2>/dev/null
    sync
    outcome=stopped
    [ "$dce_exit" -eq 0 ] && outcome=passed
    monitor_state finished "$(grep '^dce_test=' "$dce_report" 2>/dev/null | tail -n 1) ($outcome)"
    show_status "SyncPlay: decoder test $outcome. Remove USB."
    exit 0
fi
# Revision 48: one always-on instance. r46's drive run started twice (the
# first report holds one line): a second start of this script waits until
# the first one and its probe are gone instead of running a second session.
always_lock="$temp_root/syncplay-always-on.pid"
if [ "$always_on" -eq 1 ]; then
    while :; do
        holder=$(cat "$always_lock" 2>/dev/null)
        case "$holder" in ''|*[!0-9]*) holder= ;; esac
        if [ -n "$holder" ] && [ "$holder" != "$$" ] && kill -0 "$holder" 2>/dev/null; then
            sleep 3
            continue
        fi
        if pidin -p "$usb_probe" -F '%a' 2>/dev/null |
           awk 'NF == 1 && $1 ~ /^[0-9]+$/ { found = 1 } END { exit !found }'; then
            sleep 3
            continue
        fi
        break
    done
    printf '%s\n' "$$" > "$always_lock" 2>/dev/null || :
fi
# Revision 42: a run with the iPhone is kept as SyncPlay-previous-*.txt
# when the drive goes in again (the r41 car run was overwritten by a
# second insertion without the iPhone). One generation; a run that found
# no iPhone is not kept.
if [ "$probe_kind" = usb_ncm ] && [ -f "$report" ] &&
   ! grep -q '^usb_probe_result=no_apple_device' "$report" 2>/dev/null; then
    for kept in usb-carkit-ncm player tone; do
        if [ -f "$report_dir/SyncPlay-$kept-report.txt" ]; then
            mv -f "$report_dir/SyncPlay-$kept-report.txt" \
                "$report_dir/SyncPlay-previous-$kept-report.txt" 2>/dev/null || :
        fi
    done
fi
# Revision 30: the media inventory (names only, read-only) runs in the
# background into its own report, at low priority, while the test runs;
# r29 ran it after the test and the drive was removed before it finished.
if [ "$probe_kind" = usb_ncm ] && [ "$always_on" -eq 0 ] && [ -f "$script_dir/media-context.sh" ]; then
    media_report="$report_dir/SyncPlay-media-report.txt"
    if command -v nice >/dev/null 2>&1; then
        nice -n 10 sh "$script_dir/media-context.sh" media > "$media_report" 2>&1 &
    else
        sh "$script_dir/media-context.sh" media > "$media_report" 2>&1 &
    fi
fi
# Revision 34: a read-only copy of the decoder and display libraries to the
# drive (SyncPlayLibs/), for the direct decoder; files are read, never run.
if [ "$probe_kind" = usb_ncm ] && [ "$always_on" -eq 0 ] && [ -f "$script_dir/lib-copy.sh" ]; then
    libs_report="$report_dir/SyncPlay-libs-report.txt"
    if command -v nice >/dev/null 2>&1; then
        nice -n 10 sh "$script_dir/lib-copy.sh" "$script_dir/../SyncPlayLibs" > "$libs_report" 2>&1 &
    else
        sh "$script_dir/lib-copy.sh" "$script_dir/../SyncPlayLibs" > "$libs_report" 2>&1 &
    fi
fi
result=0
run_probes > "$report" 2>&1 || result=1
for note in $app_notes; do printf '%s\n' "$note" >> "$report" 2>/dev/null || :; done
if ! cleanup >> "$report" 2>&1; then
    printf '%s\n' 'cleanup=failed' >> "$report" 2>/dev/null || :
    result=1
fi
sync
# The Monitor shows green only for a detail containing "completed" or
# "passed"; r24's airplay_request_received succeeded but showed red. Mark
# the outcome from the exit status instead of relying on the result name.
outcome=stopped
[ "$result" -eq 0 ] && outcome=passed
monitor_state finished "$(grep -E '^(usb_probe_result|result)=' "$report" 2>/dev/null | tail -n 1) ($outcome)"
if [ "$result" -eq 0 ] && { [ "$probe_kind" = bluetooth ] || [ "$probe_kind" = bluetooth_api ]; }; then
    show_status "SyncPlay: $label completed. Remove USB."
elif [ "$result" -eq 0 ]; then
    show_status "SyncPlay: $label passed. Remove USB."
else
    show_status "SyncPlay: $label stopped. Remove USB and check the report."
fi
exit "$result"
