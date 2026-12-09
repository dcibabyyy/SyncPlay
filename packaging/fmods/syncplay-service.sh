#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Revision 49: the installed SyncPlay CarPlay service. FMods' startup script
# (/fs/mp/scripts/startup_gf.sh) starts this file in the background at every
# SYNC start, as the Quake II mod does with its launcher. It waits for Ford
# to finish starting, then runs the always-on CarPlay loop from the installed
# copy (/fs/images/fmods_apps_data/SyncPlay): plug the iPhone in, CarPlay
# starts; unplug it, Ford gets the USB port back. No USB drive is needed.
#
# It does nothing when the installed copy is missing or
# /fs/images/fmods_apps_data/SyncPlay/disabled exists, or when a USB drive
# with a file named SyncPlay-disable at its root is plugged in at start.
# Reports go to RAM (/fs/tmpfs/syncplay), never to flash.

data=/fs/images/fmods_apps_data/SyncPlay
wrapper="$data/SyncMyMod/autoinstall.sh"

[ -f "$wrapper" ] || exit 0
[ -f "$data/disabled" ] && exit 0
# Let Ford's own services (USB launcher, iPod service, HMI) start first.
# Revision 56 (owner): 5 s (15 in r55, 40 in r49 to r54). If io-usb is not
# up yet the probe fails to connect and the loop retries 5 s later.
sleep 5
[ -f "$data/disabled" ] && exit 0
for drive in /fs/usb*; do
    [ -f "$drive/SyncPlay-disable" ] && exit 0
done
mkdir -p /fs/tmpfs/syncplay 2>/dev/null || exit 0
# Revision 62: supervise the service. In the r60 car run the service ended
# mid-drive and nothing restarted it: the app kept its last "replug the
# iPhone" message and replugging did nothing until SYNC was reset. Now the
# loop starts it again 2 s after it ends, resumes Ford's USB launcher and
# iPod service in between (a dead probe may have left them paused), and
# stops on the same switches. Installing or removing the service stops
# this loop first (its pid is in /fs/tmpfs/syncplay-service.pid).
supervisor=/fs/tmpfs/syncplay-service.pid
echo "$$" > "$supervisor" 2>/dev/null
runs=0
while [ -f "$wrapper" ] && [ ! -f "$data/disabled" ]; do
    holder=$(cat "$supervisor" 2>/dev/null)
    [ "$holder" = "$$" ] || exit 0
    stop=
    for drive in /fs/usb*; do
        [ -f "$drive/SyncPlay-disable" ] && stop=1
    done
    [ -n "$stop" ] && break
    runs=$((runs + 1))
    echo "service_run=$runs" >> /fs/tmpfs/syncplay/SyncPlay-service-runs.txt 2>/dev/null
    SYNCPLAY_INSTALLED=1 SYNCPLAY_REPORT_DIR=/fs/tmpfs/syncplay sh "$wrapper" > /dev/null 2>&1
    [ -f "$data/SyncMyMod/oem-pause.sh" ] &&
        SYNCPLAY_PAUSE_STATE=/fs/tmpfs/syncplay/oem-unstick sh "$data/SyncMyMod/oem-pause.sh" unstick > /dev/null 2>&1
    sleep 2
done
[ "$(cat "$supervisor" 2>/dev/null)" = "$$" ] && rm -f "$supervisor"
exit 0
