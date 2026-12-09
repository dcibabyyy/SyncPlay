#!/bin/sh
set -eu

root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
sh "$root/tests/diagnostics-fixture.sh" --json | node -e '
const assert = require("node:assert/strict");
const fs = require("node:fs");
const raw = fs.readFileSync(0, "utf8");
const snapshot = JSON.parse(raw);
assert.equal(snapshot.schema, "1");
assert.equal(snapshot.os, "QNX");
assert.equal(snapshot.os_release, "6.5.0");
assert.equal(snapshot.free_memory, "128M");
assert.equal(snapshot.current_filesystem_free_kib, "1047576");
assert.equal(snapshot.network_service, "seen");
assert.equal(snapshot.wifi_interface_hint, "seen");
assert.equal(snapshot.mdns_service, "not_seen");
assert.equal(snapshot.authorized_carplay_interface, "unknown");
assert.doesNotMatch(raw, /private|secret|wlan0/);
'

plain=$(sh "$root/tests/diagnostics-fixture.sh" --text)
printf '%s\n' "$plain" | awk '
    NR == 1 && $0 == "SyncPlay read-only QNX capability snapshot" { title = 1 }
    $0 == "os=QNX" { os = 1 }
    /private|secret|wlan0/ { leak = 1 }
    END { exit !(title && os && !leak) }'

network=$(sh "$root/tests/diagnostics-fixture.sh" --network)
printf '%s\n' "$network" | awk '
    $0 == "SyncPlay network capability report" { title = 1 }
    $0 == "private_wifi_ipv4=seen" { wifi = 1 }
    $0 == "network_service=seen" { stack = 1 }
    $0 == "bluetooth_service=seen" { bluetooth = 1 }
    $0 == "bluetooth_hci_driver=seen" { hci = 1 }
    /^bluetooth_(pps_control|pps_spp|hci_device|resource)=(seen|not_seen)$/ { endpoints++ }
    /^busybox_applet_(nc|httpd|timeout)=(seen|not_seen|unknown)$/ { applets++ }
    /172[.]20[.]10[.]2|10[.]5[.]6[.]7|fe80::|secret|wlan0/ { leak = 1 }
    END { exit !(title && wifi && stack && bluetooth && hci && endpoints == 4 && applets == 3 && !leak) }'

limited=$(SYNCPLAY_FIXTURE_NO_AWK=1 sh "$root/tests/diagnostics-fixture.sh" --network)
printf '%s\n' "$limited" | awk '
    $0 == "private_wifi_ipv4=unknown" { wifi = 1 }
    $0 == "network_service=seen" { stack = 1 }
    $0 == "bluetooth_service=seen" { bluetooth = 1 }
    END { exit !(wifi && stack && bluetooth) }'

status=0
sh "$root/diagnostics/collect.sh" --invalid >/dev/null 2>&1 || status=$?
test "$status" -eq 2
if [ "$(uname -s)" != QNX ]; then
    status=0
    sh "$root/diagnostics/collect.sh" --json >/dev/null 2>&1 || status=$?
    test "$status" -eq 1
fi
sh "$root/tests/usb-host-report-fixture.sh" >/dev/null
printf '%s\n' 'Diagnostics fixtures and refusal checks passed.'
