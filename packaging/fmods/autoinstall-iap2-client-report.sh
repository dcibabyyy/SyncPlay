#!/bin/sh
set -u

script_dir=${0%/*}
report="$script_dir/../SyncPlay-iap2-client-report.txt"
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

run_report() {
    echo 'SyncPlay iAP2 Client Report'
    if [ "$(uname -s 2>/dev/null)" != QNX ]; then
        echo 'result=requires_qnx'
        return 1
    fi
    if ! command -v awk >/dev/null 2>&1; then
        echo 'result=awk_missing'
        return 1
    fi

    presence iap2_client_library /fs/mp/usr/lib/libiap2client.so* \
        /usr/lib/libiap2client.so* /fs/mp/apps/lib/libiap2client.so*
    presence iap2cli_file /fs/mp/usr/bin/iap2cli /usr/bin/iap2cli
    presence iap2_media_pps /pps/services/multimedia/iap2 /pps/services/multimedia/iap2-*
    presence ipod_client_nodes /dev/ipod[0-9]*

    # Parse only known option types. Never persist arguments, device addresses or PPS contents.
    (
        if ! pidin -p mm-ipod -F '%A' 2>/dev/null; then
            echo 'SYNCPLAY_ARGUMENTS_INCOMPLETE'
        fi
    ) | awk '
        $0 == "SYNCPLAY_ARGUMENTS_INCOMPLETE" { incomplete = 1; next }
        {
            for (i = 1; i <= NF; i++) {
                token = $i
                option = substr(token, 1, 2)
                if (option != "-d" && option != "-a" && option != "-t") continue
                value = substr(token, 3)
                if (value == "" && i < NF) value = $(++i)
                sub(/,.*/, "", value)
                value = tolower(value)

                if (option == "-d" && value == "iap2") driver = "iap2"
                if (option == "-a" && (value == "i2c" || value == "spi"))
                    auth = value
                if (option == "-t") {
                    if (value == "bt" || value == "bluetooth") transport = "bluetooth"
                    else if (value == "usbhost") transport = "usb_host"
                    else if (value == "usbdevice") transport = "usb_device"
                }
            }
        }
        END {
            print "mm_ipod_iap2_driver=" (driver ? driver : "not_observed")
            print "mm_ipod_auth_adapter=" (auth ? auth : "not_observed")
            print "mm_ipod_transport=" (transport ? transport : "not_observed")
            print "mm_ipod_option_query=" (incomplete ? "incomplete" : "completed")
        }'
    echo 'result=completed'
}

echo 'DEV SyncPlay - iAP2 Client Report'
run_report > "$report"
