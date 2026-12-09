#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Revisions 29 and 30: a read-only inventory of the APIM's media pieces, to
# find the decoder behind Qt Multimedia (QNX mm-renderer, r29) and the Qt
# version. Reports names only: media, display and HMI processes (with their
# paths), library and plugin files by path, the Qt version from the library
# names, media device nodes, and the names (not the contents) of PPS
# objects, where QNX media services publish their state. It opens no device
# and reads no other file content. Revision 30 runs it in the background into its
# own report, and every line is written as soon as it is found (r29's run
# was cut off with its findings still buffered). Revision 32 adds the text
# of mm-renderer.conf (printable characters only, at most 150 lines of 160
# characters), to see the player's buffer settings. Revision 33 prints
# them with printf (the APIM has no cut) and drops the df line (QNX df gave
# nothing usable; the probe reports the free space itself).
LC_ALL=C
export LC_ALL

label=${1:-media}
case "$label" in
    *[!a-z_]*) exit 2 ;;
esac
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo "${label}=requires_qnx"
    exit 1
fi
echo "${label}_os=$(uname -r 2>/dev/null) $(uname -m 2>/dev/null)"

# Processes whose names look media, display or HMI related, with the path
# pidin gives (it shows where Qt and mm-renderer are installed).
(pidin -F '%a %80n' 2>/dev/null || echo 'SYNCPLAY_PIDIN_INCOMPLETE') | while read -r pid name rest; do
    if [ "$pid" = SYNCPLAY_PIDIN_INCOMPLETE ]; then
        echo "${label}_processes=incomplete"
        continue
    fi
    case "$pid" in *[!0-9]*|'') continue ;; esac
    case "$name" in *[!A-Za-z0-9_./+-]*|'') continue ;; esac
    base=${name##*/}
    case "$base" in
        *mm*|*media*|*Media*|*render*|screen|*display*|*gfx*|*gpu*|*omx*|*codec*|*video*|*Video*|*gst*|qml*|*hmi*|*HMI*|*qt*|*Qt*|*camera*|*Camera*|*Projection*|*Gal*|*audio*|*Audio*|io-*)
            case " $seen " in
                *" $base "*) ;;
                *)
                    seen="$seen $base"
                    echo "${label}_process=$name"
                    ;;
            esac
            ;;
    esac
done

# Library and plugin files by name. find is started in the background and
# stopped after 90 seconds; each path is written as it comes.
roots=
for root in /proc/boot /lib /usr/lib /usr/qt5 /opt /fs/mp; do
    [ -d "$root" ] && roots="$roots $root"
done
if [ -n "$roots" ]; then
    count=0
    # shellcheck disable=SC2086
    (find $roots \( -name 'libQt5Core.so*' -o -name 'libQt5Multimedia*' -o -name 'libQt5Gui.so*' \
        -o -name '*mediaservice*' -o -name 'libqqnx*' -o -name 'libqtmedia*' -o -name 'libqgst*' \
        -o -name 'libgst*' -o -name 'libmmrnd*' -o -name 'mm-renderer*' -o -name 'libmmr*' \
        -o -name 'libscreen*' -o -name 'libOMX*' -o -name 'libomx*' -o -name 'libdce*' \
        -o -name 'libvdec*' -o -name 'libcodec*' -o -name 'libstrm*' -o -name 'mmf*' \
        -o -name 'libmmf*' -o -name 'mm-*' -o -name 'qt.conf' -o -name 'libipu*' \
        -o -name 'libsyslink*' -o -name 'libh264*' -o -name 'libavcodec*' \) 2>/dev/null &
     finder=$!
     (waited=0
      while kill -0 "$finder" 2>/dev/null && [ "$waited" -lt 90 ]; do
          sleep 1
          waited=$((waited + 1))
      done
      [ "$waited" -ge 90 ] && kill "$finder" 2>/dev/null) &
     wait "$finder") | while read -r path; do
        case "$path" in /*) ;; *) continue ;; esac
        case "$path" in *[!A-Za-z0-9_./+-]*) continue ;; esac
        count=$((count + 1))
        [ "$count" -le 300 ] || continue
        echo "${label}_file=$path"
        case "${path##*/}" in
            libQt5Core.so.[0-9]*.[0-9]*.[0-9]*) echo "${label}_qt_core=${path##*/libQt5Core.so.}" ;;
        esac
    done
    echo "${label}_files=done"
fi

# Media and display device nodes.
for node in /dev/*; do
    name=${node##*/}
    case "$name" in *[!A-Za-z0-9_.-]*) continue ;; esac
    case "$name" in
        *screen*|*gfx*|*gpu*|*omx*|*ipu*|*dce*|*syslink*|mm*|*video*|*disp*|snd|*audio*|*codec*)
            echo "${label}_dev=$name" ;;
    esac
done

# PPS object names (no contents), up to three levels, at most 300. Names
# holding 12 hexadecimal digits in a row (a device address) are left out.
if [ -d /pps ]; then
    shown=0
    skipped=0
    for entry in /pps/* /pps/*/* /pps/*/*/*; do
        [ -e "$entry" ] || continue
        name=${entry#/pps/}
        case "$name" in *[!A-Za-z0-9_./-]*) continue ;; esac
        case "$name" in
            *[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]*)
                skipped=$((skipped + 1))
                continue
                ;;
        esac
        shown=$((shown + 1))
        [ "$shown" -le 300 ] && echo "${label}_pps=$name"
    done
    echo "${label}_pps_names=$shown skipped:$skipped"
fi
# Revision 32: the media player's configuration.
for conf in /fs/mp/etc/mm/mm-renderer.conf /etc/mm/mm-renderer.conf; do
    [ -f "$conf" ] || continue
    echo "${label}_conf_file=$conf"
    # Revision 34: lines are kept or left out whole by a shell pattern (the
    # APIM's tr takes no ranges: r33 printed punctuation only).
    {
        lines=0
        skipped=0
        while IFS= read -r line; do
            lines=$((lines + 1))
            [ "$lines" -le 150 ] || continue
            case "$line" in
                *[!A-Za-z0-9\ _./:=,\;+#\(\)\{\}\<\>\"\[\]\	-]*) skipped=$((skipped + 1)); continue ;;
            esac
            printf '%s_conf=%.160s\n' "$label" "$line"
        done
        echo "${label}_conf_lines=$lines skipped:$skipped"
    } < "$conf"
    break
done
# Revision 40: what a CarPlay audio path would use, names only: sound device
# nodes, io-audio's arguments (its driver and configuration names), audio
# libraries and drivers by path, and audio PPS object names.
for node in /dev/snd/*; do
    [ -e "$node" ] || continue
    name=${node##*/}
    case "$name" in *[!A-Za-z0-9_.-]*) continue ;; esac
    echo "${label}_snd=$name"
done
(pidin -p io-audio arg 2>/dev/null) | while IFS= read -r line; do
    case "$line" in *[!A-Za-z0-9\ _./=,:-]*) continue ;; esac
    printf '%s_io_audio=%.200s\n' "$label" "$line"
done
for dir in /lib/dll /usr/lib /lib /fs/mp/lib/dll /fs/mp/usr/lib /fs/mp/lib /proc/boot; do
    [ -d "$dir" ] || continue
    for f in "$dir"/deva-* "$dir"/libasound* "$dir"/libaudio* "$dir"/*audiomgr* "$dir"/*audio_manager* \
             "$dir"/libcsm* "$dir"/libsndfile*; do
        [ -e "$f" ] || continue
        case "$f" in *[!A-Za-z0-9_./+-]*) continue ;; esac
        echo "${label}_audio_file=$f"
    done
done
if [ -d /pps ]; then
    for entry in /pps/services/audio* /pps/services/audio*/* /pps/services/audio*/*/* \
                 /pps/services/multimedia/audio* /pps/system/audio*; do
        [ -e "$entry" ] || continue
        name=${entry#/pps/}
        case "$name" in *[!A-Za-z0-9_./-]*) continue ;; esac
        echo "${label}_audio_pps=$name"
    done
fi
echo "${label}=completed"
