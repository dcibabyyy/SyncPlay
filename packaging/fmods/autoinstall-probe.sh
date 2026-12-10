#!/bin/sh
set -eu

PATH=/fs/rwdata/dev:$PATH
custom_root=/fs/mp/fordhmi/qml/hmicustomapps
installed_mods=/fs/mp/etc/installed_mods.txt
script_dir=${0%/*}
payload="$script_dir/app"
status_file=/fs/tmpfs/status
app_package=screen
case "$app_package" in
    screen)
        app_id=com.syncplay.screenprobe
        app_folder=SyncPlayProbe
        app_name='SyncPlay - Screen Test'
        app_test='screen test'
        files='SyncPlayProbe.qml GraphicsProbe.qml Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-install.log"
        ;;
    media)
        app_id=com.syncplay.mediaprobe
        app_folder=SyncPlayMediaProbe
        app_name='SyncPlay - Media Test'
        app_test='media test'
        files='SyncPlayMediaProbe.qml MediaPlaybackProbe.qml MediaVideoOutput.qml Icon_active.png Icon_activepressed.png test-video.mp4 test-tone.wav'
        usb_log="$script_dir/../SyncPlay-media-install.log"
        ;;
    network)
        app_id=com.syncplay.networkprobe
        app_folder=SyncPlayNetworkProbe
        app_name='SyncPlay - Link Test'
        app_test='link test'
        files='SyncPlayNetworkProbe.qml NetworkListener.qml wifi-snapshot.sh Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-link-install.log"
        ;;
    video)
        app_id=com.syncplay.carplayvideo
        app_folder=SyncPlayVideo
        app_name='SyncPlay - Video CarPlay'
        app_test='CarPlay video app'
        files='SyncPlayVideo.qml CarPlayVideoPlayback.qml MediaVideoOutput.qml Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-video-install.log"
        ;;
    live)
        app_id=com.syncplay.carplaylive
        app_folder=SyncPlayLive
        app_name='SyncPlay - CarPlay Direct'
        app_test='CarPlay live app'
        files='SyncPlayLive.qml CarPlayLivePlayback.qml MediaVideoOutput.qml Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-live-install.log"
        ;;
    carplay)
        app_id=com.syncplay.carplay
        app_folder=SyncPlayCarPlay
        # Revision 50 (owner): named CarPlay, with its own icon. Revision 51
        # (owner): Ford's title bar hidden, as the Quake II app does; the
        # app leaves through the loader's back() (a 1.5 s hold in the
        # top-left corner, or the iPhone unplugged).
        app_name='CarPlay'
        app_hide_title=true
        app_test='CarPlay app'
        files='SyncPlayCarPlay.qml CarPlayScreen.qml MediaVideoOutput.qml Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-carplay-install.log"
        ;;
    monitor)
        app_id=com.syncplay.monitor
        app_folder=SyncPlayMonitor
        app_name='SyncPlay Monitor'
        app_test='monitor'
        files='SyncPlayMonitor.qml Icon_active.png Icon_activepressed.png'
        usb_log="$script_dir/../SyncPlay-monitor-install.log"
        ;;
    *) exit 2 ;;
esac
app_file="$app_folder/$app_folder.qml"
apps_dir="$custom_root/apps"
app_dir="$apps_dir/$app_folder"
registry="$custom_root/apps.json"
stage=
remount_attempted=no

status() {
    printf '%s\n' "$1"
    printf '%s\n' "$1" 2>/dev/null >> "$usb_log" || :
    if [ -d "${status_file%/*}" ]; then
        printf '%s\n' "$1" 2>/dev/null > "$status_file" || :
    fi
}

fail() {
    status "SyncPlay: $1"
    exit 1
}

finish() {
    result=$?
    trap - 0
    if [ -n "$stage" ]; then
        for file in $files; do
            rm -f "$stage/app/$file"
        done
        rm -f "$stage/registry-before.json" "$stage/registry-next.json"
        rmdir "$stage/app" 2>/dev/null || :
        rmdir "$stage" 2>/dev/null || :
    fi
    if [ "$remount_attempted" = yes ]; then
        if ! sync; then
            status 'SyncPlay: could not flush app file changes. Check Custom Apps after restart.'
            result=1
        fi
        if ! remount_ro.sh; then
            status 'SyncPlay: could not restore read-only mount. Remove USB and restart SYNC.'
            exit 1
        fi
    fi
    if [ "$result" -eq 0 ]; then
        # Revision 66: under the wrapper's FMods screen the wrapper owns the
        # progress bar and the title line.
        if [ -z "${SYNCPLAY_FMODS_SCREEN:-}" ] && [ -d "${status_file%/*}" ]; then
            printf '%s\n' 'PROGRESS 100' 2>/dev/null > "$status_file" || :
        fi
        status "SyncPlay: $app_test installed. Remove USB and restart SYNC."
    fi
    exit "$result"
}

if [ -z "${SYNCPLAY_FMODS_SCREEN:-}" ]; then
    status "DEV $app_name v0.1"
    sleep 2
fi
status "SyncPlay: checking Custom Apps Loader and $app_test files."
grep -Fxq CUSTOM_APPS_LOADER "$installed_mods" ||
    fail 'Custom Apps Loader is missing. Installation stopped.'
for tool in jq cmp remount_rw.sh remount_ro.sh; do
    command -v "$tool" >/dev/null ||
        fail 'A required FMods tool is missing. Installation stopped.'
done
for file in $files; do
    [ -s "$payload/$file" ] || fail 'The USB package is incomplete. Installation stopped.'
done
if [ -L "$custom_root" ] || [ -L "$apps_dir" ] || [ ! -f "$registry" ] || [ -L "$registry" ] ||
   ! jq -es 'length == 1 and (.[0].apps | type == "array" and all(.[]; type == "object"))' "$registry" >/dev/null; then
    fail 'The Custom Apps list could not be validated. Installation stopped.'
fi
registry_snapshot=$(jq -c . "$registry") ||
    fail 'Could not read the Custom Apps list. Installation stopped.'

app_hide_title=${app_hide_title:-false}
# Revision 50: our own entry (same id and file) with another name or title
# setting is renamed in place ("rename"); anything else that matches is
# still a conflict.
registration=$(jq -r --arg id "$app_id" --arg legacy "$app_folder" --arg name "$app_name" --arg file "$app_file" \
    --arg hide "$app_hide_title" '
    [.apps[] | select(.appId == $id or .appId == $legacy or .appName == $name or .appFile == $file)] |
    if length == 0 then "new"
    elif length == 1 and (.[0].appId == $id or .[0].appId == $legacy) and .[0].appFile == $file
    then (if .[0].appName == $name and (((.[0].appHideTitle // false) | tostring) == $hide) then "present"
          else "rename" end)
    else "conflict" end
' "$registry")
[ "$registration" != conflict ] || fail 'Conflicting Custom Apps entry. Installation stopped.'
# Revision 52: anything but a known answer (jq failing included) stops here.
case "$registration" in
    new|present|rename) ;;
    *) fail 'Could not read the Custom Apps entry. Installation stopped.' ;;
esac

if [ -e "$app_dir" ] || [ -L "$app_dir" ]; then
    [ -d "$app_dir" ] && [ ! -L "$app_dir" ] ||
        fail 'Conflicting app folder. Installation stopped.'
    copy_app=no
    for file in $files; do
        [ ! -L "$app_dir/$file" ] || fail "Existing $app_test files differ. Installation stopped."
        cmp -s "$payload/$file" "$app_dir/$file" || copy_app=update
    done
    # Revision 31: a SyncPlay app already registered under its own id, name
    # and file may be updated in place; files in a folder that is not ours
    # (or not registered) are still never replaced.
    # Revision 52: our own entry being renamed counts as ours (r50 and r51
    # refused to update it: "Existing CarPlay app files differ").
    [ "$copy_app" = no ] || [ "$registration" = present ] || [ "$registration" = rename ] ||
        fail "Existing $app_test files differ. Installation stopped."
else
    copy_app=yes
fi

if [ "$registration" = present ] && [ "$copy_app" = no ]; then
    status "SyncPlay: $app_test already installed. Remove USB."
    exit 0
fi

trap finish 0
trap 'exit 1' HUP INT TERM
status "SyncPlay: registering the $app_test."
remount_attempted=yes
remount_rw.sh || fail 'FMods could not open the app area for writing. Installation stopped.'

stage_candidate="$custom_root/.syncplay-probe-$$"
if mkdir "$stage_candidate"; then
    stage=$stage_candidate
else
    fail 'Could not stage the app files. Installation stopped.'
fi

if [ "$registration" = new ] || [ "$registration" = rename ]; then
    cp -p "$registry" "$stage/registry-before.json" &&
        cp -p "$registry" "$stage/registry-next.json" ||
        fail 'Could not stage the Custom Apps list. Installation stopped.'
    staged_snapshot=$(jq -c . "$stage/registry-before.json") ||
        fail 'Could not validate the staged Custom Apps list. Installation stopped.'
    [ "$staged_snapshot" = "$registry_snapshot" ] ||
        fail 'The Custom Apps list changed. Installation stopped.'
    if [ "$registration" = new ]; then
        jq --arg id "$app_id" --arg name "$app_name" --arg file "$app_file" --arg icon "$app_folder/Icon" \
            --arg hide "$app_hide_title" '
            .apps += [{appId: $id, appName: $name, appFile: $file,
                       appIcon: $icon, appVersion: "0.1", appHideTitle: ($hide == "true")}]
        ' "$stage/registry-before.json" > "$stage/registry-next.json" ||
            fail 'Could not prepare the Custom Apps entry. Installation stopped.'
    else
        jq --arg id "$app_id" --arg legacy "$app_folder" --arg name "$app_name" --arg hide "$app_hide_title" '
            .apps |= map(if .appId == $id or .appId == $legacy
                         then .appName = $name | .appHideTitle = ($hide == "true") else . end)
        ' "$stage/registry-before.json" > "$stage/registry-next.json" ||
            fail 'Could not prepare the Custom Apps entry. Installation stopped.'
    fi
fi

if [ "$copy_app" = yes ]; then
    mkdir "$stage/app" || fail 'Could not stage the app. Installation stopped.'
    for file in $files; do
        cp "$payload/$file" "$stage/app/$file" ||
            fail 'Could not copy the app from USB. Installation stopped.'
    done
    if [ "$app_package" = network ]; then
        chmod 755 "$stage/app/wifi-snapshot.sh" ||
            fail 'Could not enable the Wi-Fi report helper. Installation stopped.'
    fi
    mkdir -p "$apps_dir" && [ ! -e "$app_dir" ] && [ ! -L "$app_dir" ] &&
        mv "$stage/app" "$app_dir" ||
        fail 'Could not place the app files. Installation stopped.'
elif [ "$copy_app" = update ]; then
    status "SyncPlay: updating the $app_test files."
    mkdir "$stage/app" || fail 'Could not stage the app. Installation stopped.'
    for file in $files; do
        cp "$payload/$file" "$stage/app/$file" ||
            fail 'Could not copy the app from USB. Installation stopped.'
    done
    for file in $files; do
        mv "$stage/app/$file" "$app_dir/$file" ||
            fail 'Could not update the app files. Installation stopped.'
    done
fi
if [ "$registration" = new ] || [ "$registration" = rename ]; then
    cmp -s "$registry" "$stage/registry-before.json" &&
        mv "$stage/registry-next.json" "$registry" ||
        fail 'Could not register the app. Other Custom Apps entries were left in place.'
fi
