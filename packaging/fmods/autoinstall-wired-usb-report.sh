#!/bin/sh
set -u

script_dir=$(cd "${0%/*}" && pwd) || exit 1
report="$script_dir/../SyncPlay-wired-usb-r3.txt"
temp_root=/fs/tmpfs
pps_root=/pps/qnx/device

usb_state() {
    # PPS opens these published snapshots in nonblocking mode by default.
    (
        for object in "$pps_root"/usb-[0-9]*.[0-9]*; do
            [ -f "$object" ] && [ -r "$object" ] || continue
            cat "$object" 2>/dev/null
            echo
        done
    ) | awk '
        BEGIN { FS = ":" }
        function usb_id(value) {
            return value ~ /^0x[0-9a-f][0-9a-f][0-9a-f][0-9a-f]$/
        }
        function record_device() {
            if (vendor == "0x05ac") {
                apple_seen = 1
                if (iap2) apple_iap2 = 1
                if (role == "AppleDevice") apple_swap = 1
                if (role != "") apple_role_status = 1
                if (match(role, /^-?[0-9]+([[:space:]]|$)/)) {
                    apple_role_code[substr(role, 1, RLENGTH) + 0] = 1
                }
            }
            if (role == "DigitaliPodOut") carplay_swap = 1
            if (device_class ~ /^(0x0?9|9)$/ && usb_id(vendor) && usb_id(product)) {
                hub[vendor ":" product] = 1
            }
            vendor = product = device_class = role = ""
            iap2 = 0
        }
        /^$/ { record_device(); next }
        $1 == "vendor_id" { vendor = tolower($3); objects = 1 }
        $1 == "product_id" { product = tolower($3) }
        $1 == "device_class" { device_class = tolower($3) }
        $1 == "iap" && $3 == "2" { iap2 = 1 }
        $1 == "role_swap" { role = $3; objects = 1 }
        END {
            record_device()
            print "usb_pps=" (objects ? "observed" : "not_observed")
            print "apple_usb=" (apple_seen ? "observed" : "not_observed")
            print "apple_iap2=" (apple_iap2 ? "reported" : "not_observed")
            print "apple_device_role_swap=" (apple_swap ? "reported" : "not_observed")
            print "carplay_role_swap=" (carplay_swap ? "reported" : "not_observed")
            print "apple_role_status_field=" (apple_role_status ? "observed" : "not_observed")
            for (code in apple_role_code) print "apple_role_status_code=" code
            for (pair in hub) print "hub_vid_pid=" pair
        }'
}

save_checkpoint() {
    # Keep the previous complete USB checkpoint if the drive is temporarily unavailable.
    [ -f "$script_dir/autoinstall.sh" ] &&
        cp "$trace" "$report.part" 2>/dev/null &&
        mv -f "$report.part" "$report" 2>/dev/null
}

run_trace() {
    sample=0
    previous=
    while [ "$sample" -le 24 ]; do
        echo "sample_started=$sample" >> "$trace"
        save_checkpoint || :
        if current=$(usb_state); then
            if [ "$current" != "$previous" ]; then
                echo "$current" >> "$trace"
                previous=$current
            fi
            echo "sample_completed=$sample" >> "$trace"
        else
            echo 'sample_status=pps_query_failed' >> "$trace"
        fi
        save_checkpoint || :
        sample=$((sample + 1))
        [ "$sample" -gt 24 ] || sleep 2
    done
    echo 'result=completed' >> "$trace"
}

echo 'DEV SyncPlay - Wired USB Report'
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo 'result=requires_qnx' > "$report"
    exit 1
fi
if ! command -v awk >/dev/null 2>&1; then
    echo 'result=awk_missing' > "$report"
    exit 1
fi

echo 'result=started' > "$report" || exit 1
stage="$temp_root/syncplay-wired-usb-$$"
if ! (umask 077 && mkdir "$stage"); then
    echo 'result=temp_directory_failed' > "$report"
    exit 1
fi
trace="$stage/trace.txt"
trap 'rm -f "$trace"; rmdir "$stage"' EXIT
{
    echo 'SyncPlay Wired USB Report'
    echo 'sample_interval_seconds=2'
} > "$trace"
run_trace

# A role change can temporarily disconnect the flash drive. Keep the capture in RAM until it returns.
attempt=0
while [ "$attempt" -lt 6 ]; do
    if save_checkpoint; then
        exit 0
    fi
    attempt=$((attempt + 1))
    sleep 2
done
exit 1
