#!/bin/sh
# Host check of the usb_takeover wrapper profile. Stand-in "usblauncher_otg"
# and "mm-ipod" processes must be paused while the probe runs and resumed
# afterwards, after a probe failure, and by the detached safety net when the
# wrapper itself is killed. Needs a Linux host with ps.
set -eu

root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
oem=
launcher=
cleanup() {
    for pid in $oem $launcher; do
        kill -s CONT "$pid" 2>/dev/null || :
        kill "$pid" 2>/dev/null || :
    done
    rm -rf "$work"
}
# Keep the failing status: dash otherwise exits with the trap's last status
# (found in revision 30: a failure here used to end with status 0).
trap 'status=$?; cleanup; exit $status' EXIT

sleep 600 &
oem=$!
sleep 600 &
launcher=$!
mkdir -p "$work/bin" "$work/tmpfs"
printf '#!/bin/sh\necho QNX\n' > "$work/bin/uname"
{
    echo '#!/bin/sh'
    echo 'case "$*" in'
    echo "    '-p mm-ipod -F %a') echo $oem ;;"
    echo "    '-p usblauncher_otg -F %a') echo $launcher ;;"
    echo "    '-F %a %80n %o')"
    echo "        echo '$oem /fs/mp/apps/mm-ipod'"
    echo "        echo '  3 $oem rw 0 /dev/otg/io-usb-otg'"
    echo "        echo '4200 /proc/boot/io-usb-otg'"
    echo "        echo '  0 4200 MP 0 /dev/otg/io-usb-otg'"
    echo "        echo '$launcher /proc/boot/usblauncher_otg'"
    echo "        echo '  4 $launcher rw 0 /dev/otg/io-usb-otg' ;;"
    echo '    *) exit 1 ;;'
    echo 'esac'
} > "$work/bin/pidin"
chmod +x "$work/bin/uname" "$work/bin/pidin"

state() { ps -o stat= -p "$1" 2>/dev/null | cut -c1; }

setup() { # $1 = stub behaviour, $2 = wrapper profile (default usb_takeover)
    rm -rf "$work/usb" "$work/tmpfs"/*
    mkdir -p "$work/usb/SyncMyMod/payload"
    sed -e "s/^probe_kind=native\$/probe_kind=${2:-usb_takeover}/" \
        -e "s#^temp_root=/fs/tmpfs\$#temp_root=$work/tmpfs#" -e 's/^sleep 2$/:/' \
        -e 's/^resume_after_seconds=240$/resume_after_seconds=3/' -e 's/^dce_seconds=40$/dce_seconds=2/' \
        -e "s#^custom_apps_root=/fs/mp/fordhmi/qml/hmicustomapps\$#custom_apps_root=$work/apps#" \
        "$root/packaging/fmods/autoinstall-native-probe.sh" > "$work/usb/SyncMyMod/autoinstall.sh"
    grep -q '^resume_after_seconds=3$' "$work/usb/SyncMyMod/autoinstall.sh"
    grep -q "^custom_apps_root=$work/apps\$" "$work/usb/SyncMyMod/autoinstall.sh"
    cp "$root/diagnostics/usb-context.sh" "$work/usb/SyncMyMod/usb-context.sh"
    cp "$root/diagnostics/oem-pause.sh" "$work/usb/SyncMyMod/oem-pause.sh"
    {
        echo '#!/bin/sh'
        echo 'sh "$SYNCPLAY_PAUSE_HOOK" stop'
        echo "echo \"during_state=\$(ps -o stat= -p $oem 2>/dev/null | cut -c1)\""
        echo "echo \"launcher_during_state=\$(ps -o stat= -p $launcher 2>/dev/null | cut -c1)\""
        echo 'echo "probe_argument=$1"'
        echo 'echo "pair_record_env=${SYNCPLAY_PAIR_RECORD:-none}"'
        echo 'echo "identity_dir_env=${SYNCPLAY_IDENTITY_DIR:-none}"'
        echo 'echo "player_env=${SYNCPLAY_PLAYER:-none}"'
        case "$1" in
            pair) echo 'printf "<plist/>\n" > "$SYNCPLAY_PAIR_RECORD"'
                  echo 'sh "$SYNCPLAY_PAUSE_HOOK" cont; echo usb_probe_result=lockdown_pair_completed; exit 0' ;;
            ok) echo 'sh "$SYNCPLAY_PAUSE_HOOK" cont; echo usb_probe_result=usbmux_query_completed; exit 0' ;;
            fail) echo 'echo usb_probe_result=usbmux_attach_failed; exit 1' ;;
            hang) echo 'sleep 30; exit 0' ;;
        esac
    } > "$work/usb/SyncMyMod/payload/syncplay-qnx-usb-host-probe"
}
report="$work/usb/SyncPlay-usb-takeover-report.txt"
has() { grep -qx "$1" "$report" || { echo "missing: $1" >&2; cat "$report" >&2; exit 1; }; }

setup ok
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has "oem_paused=usblauncher_otg pid=$launcher"
has "oem_paused=mm-ipod pid=$oem"
has 'during_state=T'
has 'launcher_during_state=T'
has "oem_resumed=usblauncher_otg pid=$launcher"
has "oem_resumed=mm-ipod pid=$oem"
has 'usb_probe_exit=0'
has "before_probe_process=mm-ipod,pid=$oem"
has "before_probe_process=usblauncher_otg,pid=$launcher"
has "before_probe_io_usb_client=mm-ipod,pid=$oem"
has "before_probe_io_usb_client=usblauncher_otg,pid=$launcher"
has 'before_probe_io_usb_mount=io-usb-otg,pid=4200,path=/dev/otg/io-usb-otg'
has 'after_resume=completed'
has 'probe_argument=--usbmux-query'
test "$(state "$oem")" != T
test "$(state "$launcher")" != T

# The pairing profile runs the same takeover with --lockdown-pair and gives
# the probe a record path in SyncPlayPair/ at the drive root.
setup pair usb_pair
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-lockdown-pair-report.txt"
has 'probe_argument=--lockdown-pair'
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has 'launcher_during_state=T'
has "oem_resumed=usblauncher_otg pid=$launcher"
has 'usb_probe_exit=0'
test -s "$work/usb/SyncPlayPair/iphone-pair-record.plist"
grep -qx 'state=finished' "$work/tmpfs/syncplay-usb-status.txt"
grep -qx 'detail=usb_probe_result=lockdown_pair_completed (passed)' "$work/tmpfs/syncplay-usb-status.txt"
test "$(state "$oem")" != T
test "$(state "$launcher")" != T

# The session profile passes --lockdown-session and keeps the same record.
setup pair usb_session
mkdir -p "$work/usb/SyncPlayPair"
printf 'kept\n' > "$work/usb/SyncPlayPair/iphone-pair-record.plist"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-lockdown-session-report.txt"
has 'probe_argument=--lockdown-session'
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# The iAP2 profile passes --carkit-iap2 with the same record path.
setup pair usb_iap2
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-carkit-iap2-report.txt"
has 'probe_argument=--carkit-iap2'
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# The identification profile passes --carkit-identify.
setup pair usb_identify
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-carkit-identify-report.txt"
has 'probe_argument=--carkit-identify'
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# The authentication profile also passes the identity folder at the root.
setup pair usb_authenticate
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-carkit-authenticate-report.txt"
has 'probe_argument=--carkit-authenticate'
has "identity_dir_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayIdentity"
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# The control profile passes --carkit-control with the identity folder.
setup pair usb_control
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-carkit-control-report.txt"
has 'probe_argument=--carkit-control'
has "identity_dir_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayIdentity"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# The network profile passes --carkit-ncm with the identity and the record.
setup pair usb_ncm
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
report="$work/usb/SyncPlay-usb-carkit-ncm-report.txt"
has 'probe_argument=--carkit-ncm'
has "identity_dir_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayIdentity"
has "pair_record_env=$(CDPATH='' cd "$work/usb" && pwd)/SyncPlayPair/iphone-pair-record.plist"
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$launcher")" != T

# Revision 28: with the video app's installer on the drive and the app not
# in Custom Apps, the first insertion installs it and runs no test; the
# next one (app present) runs the test. A failed install runs the test too.
video_installer() { # $1 = exit status of the stand-in installer
    mkdir -p "$work/usb/SyncMyMod/video-app"
    {
        echo '#!/bin/sh'
        echo "mkdir -p '$work/apps/apps/SyncPlayVideo'"
        echo "printf '{\"apps\":[{\"appId\":\"com.syncplay.carplayvideo\"}]}\n' > '$work/apps/apps.json'"
        echo "exit $1"
    } > "$work/usb/SyncMyMod/video-app/autoinstall.sh"
}
rm -rf "$work/apps"
setup pair usb_ncm
video_installer 0
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'video_app=installed'
has 'result=video_app_installed_restart_sync'
if grep -q 'probe_argument' "$report"; then echo 'the test ran on the install insertion' >&2; exit 1; fi
grep -qx 'detail=video_app_installed: remove the drive, restart SYNC, then insert the drive again (passed)' \
    "$work/tmpfs/syncplay-usb-status.txt"
test -d "$work/apps/apps/SyncPlayVideo"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
if grep -q 'video_app=' "$report"; then echo 'the installer ran again' >&2; exit 1; fi
rm -rf "$work/apps"
setup pair usb_ncm
video_installer 1
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
has 'video_app=install_failed'
test "$(state "$launcher")" != T
# Revision 29: the live app too. Both missing: both are installed on one
# insertion. Only the live app missing (the owner's APIM after r28): only
# it is installed. Both present: the test runs. A failed live install runs
# the test and is noted.
app_installer() { # $1 = tag, $2 = folder, $3 = app id, $4 = exit status
    mkdir -p "$work/usb/SyncMyMod/$1-app"
    {
        echo '#!/bin/sh'
        echo "mkdir -p '$work/apps/apps/$2'"
        echo "printf '%s\n' '\"appId\":\"$3\"' >> '$work/apps/apps.json'"
        echo "exit $4"
    } > "$work/usb/SyncMyMod/$1-app/autoinstall.sh"
}
rm -rf "$work/apps"
mkdir -p "$work/apps"
setup pair usb_ncm
app_installer video SyncPlayVideo com.syncplay.carplayvideo 0
app_installer live SyncPlayLive com.syncplay.carplaylive 0
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'video_app=installed'
has 'live_app=installed'
has 'result=apps_installed_restart_sync'
grep -qx 'detail=apps_installed: remove the drive, restart SYNC, then insert the drive again (passed)' \
    "$work/tmpfs/syncplay-usb-status.txt"
if grep -q 'probe_argument' "$report"; then echo 'the test ran on the install insertion' >&2; exit 1; fi
rm -rf "$work/apps/apps/SyncPlayLive"
grep -v carplaylive "$work/apps/apps.json" > "$work/apps/apps.tmp"
mv "$work/apps/apps.tmp" "$work/apps/apps.json"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'live_app=installed'
has 'result=live_app_installed_restart_sync'
if grep -q 'video_app=' "$report"; then echo 'the video app was installed again' >&2; exit 1; fi
grep -qx 'detail=live_app_installed: remove the drive, restart SYNC, then insert the drive again (passed)' \
    "$work/tmpfs/syncplay-usb-status.txt"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
if grep -q '_app=' "$report"; then echo 'an installer ran again' >&2; exit 1; fi
rm -rf "$work/apps/apps/SyncPlayLive"
app_installer live SyncPlayLive com.syncplay.carplaylive 1
grep -v carplaylive "$work/apps/apps.json" > "$work/apps/apps.tmp"
mv "$work/apps/apps.tmp" "$work/apps/apps.json"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
has 'live_app=install_failed'
test "$(state "$launcher")" != T
# Revision 30: the CarPlay app's installer alone on the drive (the r30
# package): only it is considered, and installed once.
rm -rf "$work/usb/SyncMyMod/video-app" "$work/usb/SyncMyMod/live-app"
app_installer carplay SyncPlayCarPlay com.syncplay.carplay 0
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'carplay_app=installed'
has 'result=carplay_app_installed_restart_sync'
if grep -q 'video_app=\|live_app=' "$report"; then echo 'an older app was considered' >&2; exit 1; fi
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
if grep -q '_app=' "$report"; then echo 'an installer ran again' >&2; exit 1; fi
# Revision 31: the installed app's files differ from the drive's: the
# installer runs again (an update); equal files run the test.
mkdir -p "$work/usb/SyncMyMod/carplay-app/app"
printf 'new\n' > "$work/usb/SyncMyMod/carplay-app/app/SyncPlayCarPlay.qml"
printf 'old\n' > "$work/apps/apps/SyncPlayCarPlay/SyncPlayCarPlay.qml"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'carplay_app=updated'
has 'result=carplay_app_installed_restart_sync'
cp "$work/usb/SyncMyMod/carplay-app/app/SyncPlayCarPlay.qml" "$work/apps/apps/SyncPlayCarPlay/"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
if grep -q '_app=' "$report"; then echo 'an installer ran on equal files' >&2; exit 1; fi
printf 'newer\n' > "$work/usb/SyncMyMod/carplay-app/app/SyncPlayCarPlay.qml"
app_installer carplay SyncPlayCarPlay com.syncplay.carplay 1
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
has 'carplay_app=update_failed'
# Revision 35: with dce-only on the drive, the decoder test runs (staged in
# RAM, given the clip) instead of the CarPlay test; a decoder that does not
# finish is killed after dce_seconds.
cp "$work/usb/SyncMyMod/carplay-app/app/SyncPlayCarPlay.qml" "$work/apps/apps/SyncPlayCarPlay/"
touch "$work/usb/SyncMyMod/dce-only"
printf 'clip\n' > "$work/usb/SyncMyMod/dce-clip.h264"
printf '#!/bin/sh\necho "dce_show_arg=$1"\necho "dce_clip_arg=$2"\necho "dce_dump_arg=$3"\necho "dce_test=decoded shown:60"\nexit 0\n' \
    > "$work/usb/SyncMyMod/payload/syncplay-qnx-dce-test"
rm -f "$report"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
test ! -e "$report"
dce_report="$work/usb/SyncPlay-dce-report.txt"
grep -qx 'dce_show_arg=--show' "$dce_report"
grep -q '^dce_clip_arg=.*/SyncMyMod/dce-clip.h264$' "$dce_report"
grep -qx 'dce_test=decoded shown:60' "$dce_report"
grep -q '^dce_dump_arg=.*/SyncMyMod/../SyncPlayDce$' "$dce_report"
grep -q '^dce_exit=0 waited_s=[0-9]*$' "$dce_report"
grep -qx 'detail=dce_test=decoded shown:60 (passed)' "$work/tmpfs/syncplay-usb-status.txt"
if ls "$work/tmpfs" | grep -q '^syncplay-dce-'; then echo 'decoder stage left behind' >&2; exit 1; fi
printf '#!/bin/sh\necho "dce_test=started revision:35"\nsleep 30\n' \
    > "$work/usb/SyncMyMod/payload/syncplay-qnx-dce-test"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
grep -qx 'dce_test=killed_after_2s' "$dce_report"
grep -q '^dce_exit=[1-9][0-9]* waited_s=2$' "$dce_report"
grep -qx 'detail=dce_test=killed_after_2s (stopped)' "$work/tmpfs/syncplay-usb-status.txt"
test "$(state "$launcher")" != T
rm -f "$work/usb/SyncMyMod/dce-only" "$dce_report"
# Revision 38: without dce-only, the decoder program runs beside the CarPlay
# probe as the direct player (--play 7101, its own report), the probe is
# told (SYNCPLAY_PLAYER=1), and the wrapper collects the player's exit.
printf '#!/bin/sh\nif [ "$1" = --tone ]; then echo "tone=played ms:2000"; exit 0; fi\necho "player_args=$*"\nexit 0\n' > "$work/usb/SyncMyMod/payload/syncplay-qnx-dce-test"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'probe_argument=--carkit-ncm'
has 'player_env=1'
grep -qx 'player_args=--play 7101' "$work/usb/SyncPlay-player-report.txt"
grep -q '^player_exit=0 waited_s=[0-9]$' "$report"
# Revision 41: the beep runs first, into its own report.
grep -qx 'tone=played ms:2000' "$work/usb/SyncPlay-tone-report.txt"
grep -q '^tone_exit=0 waited_s=[0-9]*$' "$report"
tone_line=$(grep -n '^tone_exit=' "$report" | cut -d: -f1)
player_line=$(grep -n '^player_exit=' "$report" | cut -d: -f1)
test "$tone_line" -lt "$player_line"
rm -f "$work/usb/SyncPlay-tone-report.txt"
rm -f "$work/usb/SyncMyMod/payload/syncplay-qnx-dce-test"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
has 'player_env=none'
if grep -q '^player_exit=' "$report"; then echo 'a player ran without its program' >&2; exit 1; fi
# Revision 42: the run before (with the player) was kept as the previous
# report, its player report too; a run that found no iPhone is not kept.
grep -q '^player_exit=0 ' "$work/usb/SyncPlay-previous-usb-carkit-ncm-report.txt"
grep -qx 'player_args=--play 7101' "$work/usb/SyncPlay-previous-player-report.txt"
test ! -e "$work/usb/SyncPlay-player-report.txt"
rm -f "$work/usb/SyncPlay-previous-"*
printf '%s\n' 'usb_probe_result=no_apple_device' >> "$report"
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
test ! -e "$work/usb/SyncPlay-previous-usb-carkit-ncm-report.txt"
has 'player_env=none'
if grep -q '^tone_exit=' "$report"; then echo 'a tone ran without its program' >&2; exit 1; fi
test ! -e "$work/usb/SyncPlay-tone-report.txt"
report="$work/usb/SyncPlay-usb-takeover-report.txt"

setup fail
status=0
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null || status=$?
test "$status" -eq 1
grep -qx 'detail=usb_probe_result=usbmux_attach_failed (stopped)' "$work/tmpfs/syncplay-usb-status.txt"
has 'launcher_during_state=T'
has "oem_resumed=usblauncher_otg pid=$launcher"
test "$(state "$oem")" != T
test "$(state "$launcher")" != T

# The wrapper is killed outright while the probe runs: only the safety net
# can resume the paused processes.
setup hang
PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null &
wrapper=$!
# Wait up to 5 s for the pause (the wrapper's start can take over a second).
waited=0
while [ "$(state "$launcher")" != T ] && [ "$waited" -lt 50 ]; do
    sleep 0.1
    waited=$((waited + 1))
done
test "$(state "$launcher")" = T
kill -9 "$wrapper"
sleep 4
test "$(state "$oem")" != T
test "$(state "$launcher")" != T
echo 'Takeover wrapper fixture passed pause, resume, failure resume, safety-net resume, process inventory and the pairing, session, iAP2, identification, authentication, control and network profiles, and the video, live and CarPlay app install and update steps, the decoder test (run and killed), the beep before the probe, the direct player beside it, and the previous report kept.'
