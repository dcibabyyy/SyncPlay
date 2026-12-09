#!/bin/sh
set -u

# Read-only inventory of the QNX USB host stack for the host-mode wired
# CarPlay question. It sends no request to any USB device and changes no
# driver or configuration. Its only USB query is the QNX usb utility's
# descriptor listing from io-usb. It reports only allowlisted
# fields: file presence, process presence, USB class triplets and IDs. It
# never writes serial numbers, names, process arguments or file contents.

script_dir=${0%/*}
report="$script_dir/../SyncPlay-usb-host-report.txt"
LC_ALL=C
export LC_ALL

presence() {
    key=$1
    shift
    for file do
        if [ -e "$file" ]; then
            echo "$key=seen"
            return
        fi
    done
    echo "$key=not_seen_at_checked_paths"
}

process_presence() {
    if pids=$(pidin -p "$1" -F '%a' 2>/dev/null) &&
        echo "$pids" | awk 'NF == 1 && $1 ~ /^[0-9]+$/ { found = 1 } END { exit !found }'; then
        echo "$2=running"
    else
        echo "$2=not_observed"
    fi
}

# usblauncher names its rule file with -c. Report only whether a plain
# absolute path was named and readable, and which allowlisted words its
# rules mention, never the path or the rule text.
usblauncher_rules() {
    config=$(
        (pidin -p usblauncher -F '%A' 2>/dev/null || :) | awk '
            {
                for (i = 1; i <= NF; i++) {
                    if ($i == "-c" && i < NF) { print $(i + 1); exit }
                    if (substr($i, 1, 2) == "-c" && length($i) > 2) { print substr($i, 3); exit }
                }
            }'
    )
    case "$config" in
        '') echo 'usblauncher_rules=not_named'; return ;;
        /*) ;;
        *) echo 'usblauncher_rules=not_absolute'; return ;;
    esac
    if printf '%s\n' "$config" | awk '/[^A-Za-z0-9_.\/-]/ || /\.\./ { bad = 1 } END { exit !bad }'; then
        echo 'usblauncher_rules=unexpected_path'
        return
    fi
    if [ ! -f "$config" ] || [ ! -r "$config" ]; then
        echo 'usblauncher_rules=not_readable'
        return
    fi
    echo 'usblauncher_rules=readable'
    awk '
        {
            line = tolower($0)
            if (line ~ /0x0?5ac|05ac/) apple++
            if (line ~ /iap2/) iap2++
            if (line ~ /carplay/) carplay++
            if (line ~ /ncm/) ncm++
            if (line ~ /usbmux/) usbmux++
            if (line ~ /role|swap/) role++
            if (line ~ /mm-ipod|io-fs-media|ipod/) ipod++
        }
        END {
            print "usblauncher_rule_apple_lines=" (apple + 0)
            print "usblauncher_rule_iap2_lines=" (iap2 + 0)
            print "usblauncher_rule_carplay_lines=" (carplay + 0)
            print "usblauncher_rule_ncm_lines=" (ncm + 0)
            print "usblauncher_rule_usbmux_lines=" (usbmux + 0)
            print "usblauncher_rule_role_lines=" (role + 0)
            print "usblauncher_rule_ipod_lines=" (ipod + 0)
        }' "$config"
}

# Parse the QNX usb utility's verbose listing. Each device starts with a
# "Device Address" line. Only hex IDs and class/subclass/protocol triplets
# of Apple devices and hubs are reported; serial and string fields are
# dropped. Unknown formats still report which field names appeared.
usb_descriptors() {
    if ! command -v usb >/dev/null 2>&1; then
        echo 'usb_utility=not_found'
        return
    fi
    echo 'usb_utility=found'
    (usb -vvv 2>/dev/null || echo 'SYNCPLAY_USB_QUERY_FAILED') | awk '
        function hex(value) {
            if (match(value, /0[xX][0-9a-fA-F]+/)) return tolower(substr(value, RSTART, RLENGTH))
            return ""
        }
        function flush_interface() {
            if (apple && interface != "" && class != "")
                print "apple_interface=cfg" configuration "/if" interface " " class "/" subclass "/" protocol
            class = subclass = protocol = ""
        }
        function flush_device() {
            flush_interface()
            if (vendor == "0x05ac") {
                apple_devices++
                print "apple_device_product=" (product != "" ? product : "unknown")
                print "apple_device_configurations=" (configurations != "" ? configurations : "unknown")
            }
            if (device_class == "0x09" && vendor != "" && product != "")
                hubs[vendor ":" product] = 1
            vendor = product = device_class = configurations = configuration = interface = ""
            apple = 0
        }
        $0 == "SYNCPLAY_USB_QUERY_FAILED" { failed = 1; next }
        {
            lines++
            split($0, part, ":")
            key = part[1]
            gsub(/^[ \t]+|[ \t]+$/, "", key)
            if (key == "" || key ~ /[^A-Za-z ]/ || length(key) > 32) next
            keys[key] = 1
            value = substr($0, index($0, ":") + 1)
            lkey = tolower(key)
        }
        lkey == "device address" { if (seen_device) flush_device(); seen_device = 1; next }
        lkey == "vendor" { vendor = hex(value); apple = (vendor == "0x05ac"); next }
        lkey == "product" { product = hex(value); next }
        lkey == "configurations" { configurations = value + 0; next }
        lkey == "configuration" { flush_interface(); configuration = value + 0; next }
        lkey == "interface" { flush_interface(); interface = value + 0; next }
        lkey == "class" {
            if (interface == "") device_class = hex(value)
            else class = hex(value)
            next
        }
        lkey == "subclass" { subclass = hex(value); next }
        lkey == "protocol" { protocol = hex(value); next }
        END {
            if (seen_device) flush_device()
            print "usb_query=" (failed ? "failed" : "completed")
            print "usb_listing_lines=" (lines + 0)
            print "usb_devices_recognized=" (seen_device ? "yes" : "no")
            print "apple_devices=" (apple_devices + 0)
            for (pair in hubs) print "hub_vid_pid=" pair
            if (!seen_device) for (k in keys) print "usb_field_name=" k
        }'
}

run_report() {
    echo 'SyncPlay USB Host Report'
    if [ "$(uname -s 2>/dev/null)" != QNX ]; then
        echo 'result=requires_qnx'
        return 1
    fi
    if ! command -v awk >/dev/null 2>&1; then
        echo 'result=awk_missing'
        return 1
    fi

    presence usbdi_library /lib/libusbdi.so* /usr/lib/libusbdi.so* /fs/mp/usr/lib/libusbdi.so* \
        /fs/mp/lib/libusbdi.so*
    presence io_usb_binary /sbin/io-usb /usr/sbin/io-usb /fs/mp/sbin/io-usb /fs/mp/usr/sbin/io-usb
    presence io_usb_node /dev/io-usb/io-usb /dev/io-usb
    presence usblauncher_binary /usr/sbin/usblauncher /sbin/usblauncher /fs/mp/usr/sbin/usblauncher \
        /fs/mp/sbin/usblauncher /fs/mp/apps/usblauncher
    presence ncm_network_driver /lib/dll/devnp-ncm.so /fs/mp/lib/dll/devnp-ncm.so \
        /lib/dll/devnp-cdc*.so /fs/mp/lib/dll/devnp-cdc*.so
    presence tun_network_driver /lib/dll/devnp-tun.so /fs/mp/lib/dll/devnp-tun.so /dev/tun /dev/tap
    process_presence io-usb io_usb_process
    process_presence usblauncher usblauncher_process
    process_presence mm-ipod mm_ipod_process
    usblauncher_rules
    usb_descriptors
    echo 'result=completed'
}

echo 'DEV SyncPlay - USB Host Report'
run_report > "$report" 2>/dev/null
