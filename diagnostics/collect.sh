#!/bin/sh

PATH="${PATH:+$PATH:}/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/fs/rwdata/dev"
LC_ALL=C
export PATH LC_ALL

report_lines() {
    for report_line do
        echo "$report_line" || return 1
    done
}

case "${1:---text}:$#" in
    --text:0|--text:1) report_format=text ;;
    --json:1) report_format=json ;;
    --network:1) report_format=network ;;
    *) echo 'Usage: sh collect.sh [--text | --json | --network]' >&2; exit 2 ;;
esac

if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo 'SyncPlay diagnostics require a QNX target.' >&2
    exit 1
fi
awk_available=no
if command -v awk >/dev/null 2>&1; then
    awk_available=yes
elif [ "$report_format" != network ]; then
    echo 'SyncPlay diagnostics require awk.' >&2
    exit 1
fi

safe_match() {
    awk -v pattern="$1" 'NR == 1 && length($0) < 48 && $0 ~ pattern { print }'
}

version=
architecture=
if [ "$awk_available" = yes ]; then
    version=$(uname -r 2>/dev/null | safe_match '^[0-9]+([.][0-9]+)+$')
    architecture=$(uname -p 2>/dev/null | safe_match '^(arm[a-zA-Z0-9_+-]*|aarch64|x86[a-zA-Z0-9_]*|i[3-6]86|powerpc|ppc|mips|sh)$')
fi
# The default short-name column can truncate a driver name before the exact match.
processes=$(pidin -F '%80n' 2>/dev/null) || processes=

has_process() {
    if [ -z "$processes" ]; then
        echo unknown
        return
    fi
    while read -r process extra; do
        [ -n "$process" ] && [ -z "$extra" ] || continue
        for expected do
            if [ "${process##*/}" = "$expected" ]; then
                echo seen
                return
            fi
        done
    done <<EOF
$processes
EOF
    echo not_seen
}

has_library() {
    for library do
        if [ -f "$library" ]; then
            echo seen
            return
        fi
    done
    echo not_seen
}

find_tool() {
    for directory in /proc/boot /bin /sbin /usr/bin /usr/sbin /fs/rwdata/dev; do
        if [ -f "$directory/$1" ] && [ -x "$directory/$1" ]; then
            echo "$directory/$1"
            return
        fi
    done
    return 1
}

has_tool() {
    if find_tool "$1" >/dev/null; then
        echo seen
    else
        echo not_seen
    fi
}

busybox_has_applet() {
    if [ -z "$busybox_path" ]; then
        echo not_seen
    elif [ "$busybox_list_status" != 0 ]; then
        echo unknown
    else
        while IFS= read -r applet; do
            if [ "$applet" = "$1" ]; then
                echo seen
                return
            fi
        done <<EOF
$busybox_list
EOF
        echo not_seen
    fi
}

has_endpoint() {
    for endpoint do
        if [ -e "$endpoint" ]; then
            echo seen
            return
        fi
    done
    echo not_seen
}

private_wifi_ipv4() {
    if [ "$awk_available" != yes ]; then
        echo unknown
        return
    fi
    output=$(ifconfig -a 2>/dev/null) || {
        echo unknown
        return
    }
    awk '
        /^[^[:space:]]/ {
            name = tolower($1)
            sub(/:$/, "", name)
            wifi = (name ~ /^(wl(an)?|mlan|ath|wifi|tiw|sta)[_[:alnum:]-]*$/)
        }
        wifi && $1 == "inet" {
            if (split($2, ip, ".") != 4) next
            for (i = 1; i <= 4; i++) {
                if (ip[i] !~ /^[0-9]+$/ || length(ip[i]) > 3 || ip[i] > 255) next
            }
            if (ip[1] == 10 || (ip[1] == 172 && ip[2] >= 16 && ip[2] <= 31) ||
                (ip[1] == 192 && ip[2] == 168)) seen = 1
        }
        END { print seen ? "seen" : "not_seen" }' <<EOF
$output
EOF
}

has_wifi_name() {
    if [ -z "$interfaces" ]; then
        echo unknown
        return
    fi
    awk '
        { for (i = 1; i <= NF; i++) if ($i ~ /^(wlan|wifi|wl)[0-9]+$/) found = 1 }
        END { print found ? "seen" : "not_seen" }' <<EOF
$interfaces
EOF
}

emit_fields() {
    report_lines \
        "schema=1" \
        "os=QNX" \
        "os_release=${version:-unknown}" \
        "architecture=${architecture:-unknown}" \
        "cpu_count=${cpu_count:-unknown}" \
        "cpu_features=unknown" \
        "free_memory=${free_memory:-unknown}" \
        "current_filesystem_free_kib=${storage_kib:-unknown}" \
        "qt_libraries=$(has_library /lib/libQtCore.so* /usr/lib/libQtCore.so* /lib/libQt5Core.so* /usr/lib/libQt5Core.so*)" \
        "qt_version=unknown" \
        "graphics_libraries=$(has_library /lib/libEGL.so* /usr/lib/libEGL.so* /lib/libscreen.so* /usr/lib/libscreen.so*)" \
        "display_service=$(has_process screen io-display)" \
        "display_resolution=unknown" \
        "audio_service=$(has_process io-audio)" \
        "microphone_api=unknown" \
        "bluetooth_service=$(has_process BtStack bluetoothd io-bluetooth btmanager)" \
        "bluetooth_profiles=unknown" \
        "wifi_interface_hint=$(has_wifi_name)" \
        "wifi_bands=unknown" \
        "wifi_ap_mode=unknown" \
        "wifi_concurrency=unknown" \
        "network_service=$(has_process io-pkt io-pkt-v4 io-pkt-v6 io-pkt-v4-hc io-pkt-v6-hc)" \
        "network_socket_permissions=unknown" \
        "mdns_service=$(has_process mDNSResponder mdnsd avahi-daemon)" \
        "media_renderer=$(has_process mm-renderer)" \
        "h264_decode=unknown" \
        "authorized_carplay_interface=unknown"
}

if [ "$report_format" = network ]; then
    busybox_path=$(find_tool busybox) || busybox_path=
    busybox_list_status=0
    busybox_list=
    if [ -n "$busybox_path" ]; then
        busybox_list=$("$busybox_path" --list 2>/dev/null) || busybox_list_status=$?
    fi
    report_lines \
        'SyncPlay network capability report' \
        'schema=1' \
        'os=QNX' \
        "os_release=${version:-unknown}" \
        "architecture=${architecture:-unknown}" \
        "private_wifi_ipv4=$(private_wifi_ipv4)" \
        "network_service=$(has_process io-pkt io-pkt-v4 io-pkt-v6 io-pkt-v4-hc io-pkt-v6-hc)" \
        "libsocket=$(has_library /proc/boot/libsocket.so* /lib/libsocket.so* /usr/lib/libsocket.so*)" \
        "libcrypto_so_1=$(has_library /proc/boot/libcrypto.so.1 /lib/libcrypto.so.1 /usr/lib/libcrypto.so.1 /apps/lib/libcrypto.so.1 /fs/mp/apps/lib/libcrypto.so.1)" \
        "libcrypto_so_2=$(has_library /proc/boot/libcrypto.so.2 /lib/libcrypto.so.2 /usr/lib/libcrypto.so.2 /apps/lib/libcrypto.so.2 /fs/mp/lib/libcrypto.so.2 /fs/mp/apps/lib/libcrypto.so.2)" \
        "bluetooth_service=$(has_process BtStack bluetoothd io-bluetooth btmanager blueGO pps-spp pps-bluetooth)" \
        "bluetooth_hci_driver=$(has_process devc-seromap_hci-pasa devc-seromap_hci)" \
        "bluetooth_hci_device=$(has_endpoint /dev/serbt[0-9]*)" \
        "bluetooth_resource=$(has_endpoint /dev/io-bluetooth)" \
        "bluetooth_pps_control=$(has_endpoint /pps/services/bluetooth/control)" \
        "bluetooth_pps_spp=$(has_endpoint /pps/services/bluetooth/spp/spp)" \
        "qt_bluetooth_library=$(has_library /proc/boot/libQt5Bluetooth.so* /lib/libQt5Bluetooth.so* /usr/lib/libQt5Bluetooth.so* /apps/lib/libQt5Bluetooth.so* /fs/mp/lib/libQt5Bluetooth.so*)" \
        "qt_websockets_library=$(has_library /proc/boot/libQt5WebSockets.so* /lib/libQt5WebSockets.so* /usr/lib/libQt5WebSockets.so* /fs/mp/lib/libQt5WebSockets.so*)" \
        "qt_websockets_qml=$(has_library /usr/lib/qt5/qml/QtWebSockets/qmldir /fs/mp/fordhmi/qml/QtWebSockets/qmldir)" \
        "fmods_qml_helper=$(has_tool qml2shell)" \
        "fmods_qml_helper_process=$(has_process qml2shell)" \
        "usb_installer_process=$(has_process usb_installer.sh)" \
        "tool_nc=$(has_tool nc)" \
        "tool_netcat=$(has_tool netcat)" \
        "tool_socat=$(has_tool socat)" \
        "tool_httpd=$(has_tool httpd)" \
        "tool_busybox=$(has_tool busybox)" \
        "busybox_applet_nc=$(busybox_has_applet nc)" \
        "busybox_applet_httpd=$(busybox_has_applet httpd)" \
        "busybox_applet_timeout=$(busybox_has_applet timeout)" \
        "tool_python3=$(has_tool python3)"
    exit $?
fi

# Report selected scalars only. Never emit raw command output.
free_memory=$(
    pidin info 2>/dev/null | awk '
        /^[[:space:]]*FreeMem:[[:space:]]/ {
            split($2, memory, "/")
            if (memory[1] ~ /^[0-9]+([.][0-9]+)?[KMG]?$/) { print memory[1]; exit }
        }'
)
cpu_count=$(getconf _NPROCESSORS_ONLN 2>/dev/null | safe_match '^[1-9][0-9]*$')
interfaces=$(ifconfig -l 2>/dev/null) || interfaces=
storage_kib=$(
    df -kP . 2>/dev/null | awk 'NR == 2 && $4 ~ /^[0-9]+$/ && $5 ~ /^[0-9]+%$/ { print $4 }'
)

if [ "$report_format" = json ]; then
    # All emitted values are fixed tokens or validated scalars before serialization.
    emit_fields | awk -F= '
        BEGIN { print "{" }
        { printf "%s  \"%s\": \"%s\"", NR == 1 ? "" : ",\n", $1, $2 }
        END { print "\n}" }'
else
    echo 'SyncPlay read-only QNX capability snapshot'
    emit_fields
    echo 'seen = allowlisted hint; not_seen = no match; unknown = unverified.'
fi
