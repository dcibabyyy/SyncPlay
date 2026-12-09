#!/bin/sh
# Report which processes look USB or iPod related and which hold io-usb open,
# so a report can name the client that restores Ford's iPhone configuration.
# Reports process basenames, PIDs and allowlisted device paths only.
LC_ALL=C
export LC_ALL

label=${1:-usb_context}
case "$label" in
    *[!a-z_]*) exit 2 ;;
esac
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo "${label}=requires_qnx"
    exit 1
fi
if ! command -v awk >/dev/null 2>&1; then
    echo "${label}=awk_missing"
    exit 1
fi

(pidin -F '%a %80n %o' 2>/dev/null || echo 'SYNCPLAY_PIDIN_INCOMPLETE') | awk -v label="$label" '
    function report_once(key, value) {
        if (!seen[key SUBSEP value]++) print label "_" key "=" value
    }
    $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
    NF == 2 && $1 ~ /^[0-9]+$/ && $2 ~ /^[A-Za-z0-9_./+-]+$/ {
        pid = $1
        name = $2
        sub(/^.*\//, "", name)
        if (tolower(name) ~ /usb|ipod|iap|enum|launch|carplay|mtp|devmgr|mcd/)
            report_once("process", name ",pid=" pid)
        next
    }
    NF == 5 && $1 ~ /^[0-9]+s?$/ && $3 ~ /^(MP|[r-][w-])$/ {
        rows = 1
        if (pid == "" || name == "") next
        path = $5
        # The r11 run showed io-usb-otg, whose node is not /dev/io-usb.
        if (path ~ /^\/dev\/(io-usb|otg|usb)[A-Za-z0-9_-]*(\/[A-Za-z0-9_-]+)?$/) {
            if ($3 == "MP") report_once("io_usb_mount", name ",pid=" pid ",path=" path)
            else report_once("io_usb_client", name ",pid=" pid)
        }
    }
    END {
        print label "_descriptor_rows=" (rows ? "observed" : "not_observed")
        print label "=" (incomplete ? "incomplete" : "completed")
    }'
