#!/bin/sh
# Report selected process metadata. Keep raw pidin output out of the USB log.
LC_ALL=C
export LC_ALL

case "${1:-}" in
    ''|*[!0-9]*) exit 2 ;;
esac
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo 'bluetooth_context=requires_qnx'
    exit 1
fi
if ! command -v awk >/dev/null 2>&1; then
    echo 'bluetooth_context=awk_missing'
    exit 1
fi

launcher_pid=$1
pidin_rows() {
    if ! pidin -F "$1" 2>/dev/null; then
        echo 'SYNCPLAY_PIDIN_INCOMPLETE'
    fi
}

pidin_rows '%a %W %X %80n' | awk -v launcher="$launcher_pid" '
    $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
    NF == 4 && $1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ && $3 ~ /^[0-9]+$/ {
        if ($1 == launcher) {
            print "usb_shell_euid=" $2
            print "usb_shell_egid=" $3
            shell_seen = 1
        }
        name = $4
        sub(/^.*\//, "", name)
        if (name == "fordhmi" || name == "qml2shell")
            print "hmi_process_identity=" name ",euid=" $2 ",egid=" $3
    }
    END {
        if (!shell_seen) print "usb_shell_identity=not_observed"
        print "process_inventory=" (incomplete ? "incomplete" : "completed")
    }'

echo 'descriptor_inventory=started'
pidin_rows '%a %W %80n %o' | awk '
    function report_once(key, value) {
        if (!seen[key SUBSEP value]++) print key "=" value
    }
    $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
    NF == 3 && $1 ~ /^[0-9]+$/ &&
        $3 ~ /^[A-Za-z0-9_./+-]+$/ && $3 !~ /^[0-9]+$/ {
        pid = $1
        euid = ($2 ~ /^[0-9]+$/ ? $2 : "unknown")
        name = $3
        sub(/^.*\//, "", name)
        next
    }
    NF == 5 && $1 ~ /^[0-9]+s?$/ && $2 ~ /^[0-9]+$/ &&
        $3 ~ /^(MP|[r-][w-])$/ {
        descriptors = 1
        if (pid == "" || name == "") next
        path = tolower($5)
        owner = name ",pid=" pid ",euid=" euid ",path=" $5
        if (path ~ /^\/dev\/serbt[0-9]+$/) {
            if ($3 == "MP") report_once("hci_device_mount", owner)
            else {
                report_once("hci_descriptor_holder", owner)
                holder = 1
            }
        } else if ($3 == "MP" &&
            (path ~ /^\/dev\/(io[-_])?(bluetooth|bluego|btmgr|btmanager|rfcomm|spp|iap2?|hci)([-_](ctrl|control|status|service|sdp|stream))?[0-9]*$/ ||
             path ~ /^\/pps\/services\/(bluetooth|bluego|bt|iap2?)(\/(spp\/)?(control|status|spp|rfcomm|sdp|stream))?$/)) {
            report_once("bluetooth_service_mount_hint", owner)
            service = 1
        }
    }
    END {
        print "descriptor_rows=" (descriptors ? "observed" : "not_observed")
        if (!holder) print "hci_descriptor_holder=not_observed"
        if (!service) print "bluetooth_service_mount_hint=not_observed"
        print "descriptor_inventory=" (incomplete ? "incomplete" : "completed")
    }'
