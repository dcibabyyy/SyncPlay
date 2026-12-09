#!/bin/sh
set -u

script_dir=${0%/*}
report="$script_dir/../SyncPlay-btstack-clients-report.txt"
LC_ALL=C
export LC_ALL

pidin_rows() {
    if ! pidin "$@" 2>/dev/null; then
        echo 'SYNCPLAY_PIDIN_INCOMPLETE'
    fi
}

run_report() {
    echo 'SyncPlay BtStack Report'
    if [ "$(uname -s 2>/dev/null)" != QNX ]; then
        echo 'result=requires_qnx'
        return 1
    fi
    if ! command -v awk >/dev/null 2>&1; then
        echo 'result=awk_missing'
        return 1
    fi

    if ! query=$(pidin -p BtStack -F '%a %120n' 2>/dev/null); then
        echo 'result=btstack_query_failed'
        return 1
    fi
    target=$(echo "$query" | awk '
        NF == 2 && $1 ~ /^[0-9]+$/ && $2 ~ /(^|\/)BtStack$/ && !seen[$1]++ {
            count++
            pid = $1
        }
        END {
            if (count == 1) print pid
            else exit 1
        }') || {
        echo 'result=btstack_not_unique_or_not_visible'
        return 1
    }
    echo "btstack_pid=$target"
    echo "$query" | awk -v target="$target" '
        $1 == target && NF == 2 {
            path = $2
            if (path ~ /^\/?(fs\/mp|proc\/boot|apps|usr\/bin|usr\/sbin|bin|sbin)\/[A-Za-z0-9_./+-]+$/) {
                print "btstack_image=" path
                exit
            }
        }'

    echo 'btstack_library_inventory=started'
    pidin_rows -p "$target" mapinfo | awk '
        $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
        {
            library = $1
            sub(/^.*\//, "", library)
            if (library ~ /^[A-Za-z0-9_+.-]+[.]so([.][0-9]+)*$/ && !seen[library]++) {
                print "btstack_mapped_library=" library
                found = 1
            }
        }
        END {
            if (!found) print "btstack_mapped_library=not_observed"
            print "btstack_library_inventory=" (incomplete ? "incomplete" : "completed")
        }'

    echo 'btstack_connection_inventory=started'
    pidin_rows -F '%a %120n %o' | awk -v target="$target" '
        BEGIN {
            octet = "[0-9a-f][0-9a-f]"
            address = octet
            for (i = 0; i < 5; i++) address = address "[_.-]?" octet
        }
        function redact_address(value,  start) {
            if (match(tolower(value), "(^|[/_.-])" address)) {
                start = RSTART
                if (index("/_.-", substr(value, start, 1)) != 0) start++
                return substr(value, 1, start - 1) "<redacted>"
            }
            if (match(tolower(value), address))
                return substr(value, 1, RSTART - 1) "<redacted>"
            return value
        }
        function report_once(key, value) {
            if (!seen[key SUBSEP value]++) print key "=" value
        }
        $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
        NF == 2 && $1 ~ /^[0-9]+$/ &&
            $2 ~ /^[A-Za-z0-9_./+-]+$/ && $2 !~ /^[0-9]+$/ {
            pid = $1
            name = $2
            sub(/^.*\//, "", name)
            next
        }
        NF >= 2 && $1 ~ /^[0-9]+s?$/ && $2 ~ /^[0-9]+$/ {
            if (pid != "" && pid != target && $2 == target) {
                report_once("btstack_client_process", name)
                client = 1
            }
            if (pid != "" && (name == "BT_Service" || name == "mm-ipod") &&
                    NF == 5 && $3 ~ /^[r-][w-]$/ && $5 ~ /^\/dev\/btspp[0-9]+$/) {
                report_once("ford_spp_holder", name ",path=" $5)
                spp = 1
            }
            if (pid != "" && (name == "BT_Service" || name == "mm-ipod") &&
                    NF == 5 && $3 == "MP" &&
                    ($5 ~ /^\/dev\/name\/(local|global)\/[A-Za-z0-9_.+-]+(\/[A-Za-z0-9_.+-]+)?$/ ||
                     $5 ~ /^\/dev\/[A-Za-z][A-Za-z0-9_.+-]*$/)) {
                report_once("ford_client_mount", name ",path=" redact_address($5))
            }
            if (pid == target && NF == 5 && $3 == "MP") {
                if ($5 ~ /^\/dev\/name\/(local|global)\/[A-Za-z0-9_.+-]+(\/[A-Za-z0-9_.+-]+)?$/ ||
                    $5 ~ /^\/dev\/[A-Za-z][A-Za-z0-9_.+-]*$/) {
                    report_once("btstack_mount_path", redact_address($5))
                    mount = 1
                }
            }
        }
        END {
            if (!client) print "btstack_client_process=not_observed"
            if (!mount) print "btstack_mount_path=not_observed"
            if (!spp) print "ford_spp_holder=not_observed"
            print "btstack_connection_inventory=" (incomplete ? "incomplete" : "completed")
        }'

    for client in BT_Service mm-ipod; do
        echo "ford_client_inventory_started=$client"
        pidin_rows -p "$client" -F '%a %120n' | awk -v client="$client" '
            NF == 2 && $1 ~ /^[0-9]+$/ && $2 ~ /^\/?(fs\/mp|proc\/boot|apps|usr\/bin|usr\/sbin|bin|sbin)\/[A-Za-z0-9_./+-]+$/ {
                path = $2
                sub(/^.*\//, "", path)
                if (path == client) {
                    print "ford_client_image=" client ",path=" $2
                    exit
                }
            }'
        pidin_rows -p "$client" mapinfo | awk -v client="$client" '
            $0 == "SYNCPLAY_PIDIN_INCOMPLETE" { incomplete = 1; next }
            {
                library = $1
                sub(/^.*\//, "", library)
                if (library ~ /^[A-Za-z0-9_+.-]+[.]so([.][0-9]+)*$/ && !seen[library]++) {
                    print "ford_client_library=" client ",name=" library
                }
            }
            END { print "ford_client_inventory=" client "," (incomplete ? "incomplete" : "completed") }'
    done

    for service in /dev/name/local/* /dev/name/global/*; do
        [ -e "$service" ] || continue
        echo "$service"
    done | awk '
        {
            name = $0
            sub(/^.*\//, "", name)
            if (tolower(name) ~ /^(bt(stack|mgr|manager)?|bluetooth|bluego|iap2?|iapdevice|carplay|rfcomm|spp)([-_](ctrl|control|service|server|client|manager|stack|sdp|status|stream))?$/) {
                print "qnx_named_service_hint=" $0
                found = 1
            }
        }
        END { if (!found) print "qnx_named_service_hint=not_observed" }'
    echo 'result=completed'
}

echo 'DEV SyncPlay - BtStack Report'
run_report > "$report"
