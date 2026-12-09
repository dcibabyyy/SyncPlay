#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Revision 49: install or remove the SyncPlay CarPlay service on the APIM,
# from a USB drive (the owner's request, 2026-12-04: CarPlay without the
# drive). Usage: sh service-install.sh install|uninstall DRIVE_SYNCMYMOD_DIR
#
# Install, the way the Quake II mod installs its launcher, with its gaps
# closed: FMods' tools open /fs/mp for writing (remount_rw.sh) and always
# close it again (remount_ro.sh, also on failure); the service files go to
# /fs/images/fmods_apps_data/SyncPlay (the probe, the player, the wrapper,
# Ford's pause hook, and the owner's MFi identity and pairing records from
# the drive's SyncPlayIdentity/ and SyncPlayPair/, readable by root only);
# the start script goes to /fs/mp/scripts/syncplay_service.sh and one line
# starting it in the background is added to /fs/mp/scripts/startup_gf.sh,
# only if absent. startup_gf.sh is saved first next to the service files.
# Uninstall stops the service, removes that line, the start script and every
# installed file. Nothing of Ford's is changed otherwise.
set -u
PATH=/fs/rwdata/dev:$PATH
export PATH

action=${1:-}
src=${2:-}
data=/fs/images/fmods_apps_data/SyncPlay
boot=/fs/mp/scripts/startup_gf.sh
launcher=/fs/mp/scripts/syncplay_service.sh
line="/fs/mp/scripts/syncplay_service.sh &"
lock=/fs/tmpfs/syncplay-always-on.pid
remounted=no

finish() {
    rc=$?
    trap - 0
    if [ "$remounted" = yes ]; then
        sync
        if remount_ro.sh; then
            echo 'service_mount=read_only'
        else
            echo 'service_mount=remount_ro_failed'
            rc=1
        fi
    fi
    echo "service_exit=$rc"
    exit "$rc"
}
trap finish 0

stop_running() {
    # Ask the loop to stop, then end the running instance; its probe ends
    # with the iPhone and Ford's pause follows it.
    mkdir -p "$data" 2>/dev/null && : > "$data/disabled"
    # Revision 62: the launcher now restarts the service; end it first.
    keeper=$(cat /fs/tmpfs/syncplay-service.pid 2>/dev/null)
    case "$keeper" in
        ''|*[!0-9]*) ;;
        *) kill "$keeper" 2>/dev/null && echo "service_supervisor_stopped=pid:$keeper" ;;
    esac
    rm -f /fs/tmpfs/syncplay-service.pid
    holder=$(cat "$lock" 2>/dev/null)
    case "$holder" in
        ''|*[!0-9]*) ;;
        *) kill "$holder" 2>/dev/null && echo "service_stopped=pid:$holder" ;;
    esac
}

if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo 'service=requires_qnx'
    exit 1
fi
if [ ! -f "$boot" ]; then
    echo 'service=no_fmods_startup_script'
    exit 1
fi
for tool in remount_rw.sh remount_ro.sh; do
    if ! command -v "$tool" > /dev/null 2>&1; then
        echo "service=tool_missing name:$tool"
        exit 1
    fi
done

case "$action" in
    install)
        for need in autoinstall.sh oem-pause.sh usb-context.sh always-on syncplay-service.sh \
                    payload/syncplay-qnx-usb-host-probe payload/syncplay-qnx-dce-test; do
            if [ ! -f "$src/$need" ]; then
                echo "service=file_missing name:$need"
                exit 1
            fi
        done
        identity_files=$(ls "$src/../SyncPlayIdentity" 2>/dev/null | wc -l)
        if [ "$identity_files" -lt 2 ] || [ ! -d "$src/../SyncPlayPair" ]; then
            echo 'service=identity_or_pairing_missing'
            exit 1
        fi
        remounted=yes
        if ! remount_rw.sh; then
            echo 'service=remount_rw_failed'
            exit 1
        fi
        stop_running
        mkdir -p "$data/SyncMyMod/payload" "$data/SyncPlayIdentity" "$data/SyncPlayPair" || {
            echo 'service=mkdir_failed'
            exit 1
        }
        [ -f "$data/startup_gf.sh.before" ] || cp "$boot" "$data/startup_gf.sh.before"
        for f in autoinstall.sh oem-pause.sh usb-context.sh always-on; do
            cp "$src/$f" "$data/SyncMyMod/$f" || { echo "service=copy_failed name:$f"; exit 1; }
        done
        for f in syncplay-qnx-usb-host-probe syncplay-qnx-dce-test; do
            cp "$src/payload/$f" "$data/SyncMyMod/payload/$f" || { echo "service=copy_failed name:$f"; exit 1; }
            chmod 700 "$data/SyncMyMod/payload/$f"
        done
        rm -f "$data/SyncPlayIdentity/"*
        cp "$src/../SyncPlayIdentity/"* "$data/SyncPlayIdentity/" || { echo 'service=copy_failed name:identity'; exit 1; }
        cp "$src/../SyncPlayPair/"* "$data/SyncPlayPair/" 2>/dev/null || :
        chmod 700 "$data/SyncPlayIdentity" "$data/SyncPlayPair"
        chmod 600 "$data/SyncPlayIdentity/"* "$data/SyncPlayPair/"* 2>/dev/null || :
        cp "$src/syncplay-service.sh" "$launcher" || { echo 'service=copy_failed name:launcher'; exit 1; }
        chmod 755 "$launcher"
        if grep -q 'syncplay_service\.sh' "$boot"; then
            echo 'service_startup_line=present'
        else
            # A leading newline: the file may not end with one.
            printf '\n%s\n' "$line" >> "$boot" || { echo 'service=startup_edit_failed'; exit 1; }
            echo 'service_startup_line=added'
        fi
        grep -q 'syncplay_service\.sh' "$boot" || { echo 'service=startup_line_missing'; exit 1; }
        rm -f "$data/disabled"
        echo "service=installed identity_files:$identity_files"
        ;;
    uninstall)
        remounted=yes
        if ! remount_rw.sh; then
            echo 'service=remount_rw_failed'
            exit 1
        fi
        stop_running
        if grep -q 'syncplay_service\.sh' "$boot"; then
            tmp=/fs/tmpfs/syncplay-startup.$$
            grep -v 'syncplay_service\.sh' "$boot" > "$tmp" && cat "$tmp" > "$boot" &&
                echo 'service_startup_line=removed' || echo 'service_startup_line=remove_failed'
            rm -f "$tmp"
        else
            echo 'service_startup_line=absent'
        fi
        rm -f "$launcher"
        rm -rf "$data"
        [ -e "$data" ] && echo 'service_files=remove_failed' || echo 'service_files=removed'
        echo 'service=removed'
        ;;
    *)
        echo 'service=usage'
        exit 2
        ;;
esac
exit 0
