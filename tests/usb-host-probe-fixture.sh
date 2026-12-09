#!/bin/sh
# Builds diagnostics/usb-host-probe.c against the scripted fake USB library
# and checks each scenario's report. Needs a C99 compiler with pthreads.
set -eu

root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc=${CC:-cc}
# Revisions 29 and 30: the live control server's port, apart for each run.
live_port=$((20000 + $$ % 20000))
# Revision 38: the direct player's port.
player_port=$((live_port + 20000))
"$cc" -std=c99 -Wall -Wextra -Werror -pedantic ${SYNCPLAY_FIXTURE_CFLAGS:-} \
    -I"$root/tests/fake-usbdi" -I"$root/core" -D_POSIX_C_SOURCE=200809L \
    -DSYNCPLAY_USB_INSERTION_WAIT_SECONDS=2 -DSYNCPLAY_USB_ATTACH_WINDOW_MS=600 -DSYNCPLAY_USB_REATTACH_WINDOW_MS=600 \
    -DSYNCPLAY_USB_PAIR_WINDOW_MS=3500 -DSYNCPLAY_USB_STATUS_PATH="\"$work/monitor.txt\"" \
    -DSYNCPLAY_VIDEO_PATH="\"$work/carplay.mp4\"" -DSYNCPLAY_VIDEO_INFO_PATH="\"$work/carplay-info.txt\""     -DSYNCPLAY_LIVE_SECONDS=4 -DSYNCPLAY_LIVE_READY_MS=300 -DSYNCPLAY_LIVE_PORT=$live_port -DSYNCPLAY_PLAYER_PORT=$player_port -DSYNCPLAY_LIVE_FILE_PREFIX="\"$work/live\"" \
    -DSYNCPLAY_FAKE_H264="\"$root/tests/fixtures/screen-sample.h264\"" -I"$root/tests" \
    -DSYNCPLAY_IAP2_LISTEN_MS=3000 -DSYNCPLAY_MFI_AFTER_SUCCESS_MS=3000 -DSYNCPLAY_CONTROL_LISTEN_MS=5000 -DSYNCPLAY_NCM_LISTEN_MS=11000 \
    "$root/diagnostics/usb-host-probe.c" "$root/tests/fake-usbdi.c" "$root/core/usbmux.c" \
    "$root/core/lockdown-pair.c" "$root/core/lockdown-tls.c" "$root/core/iap2-link.c" "$root/core/iap2-link-frame.c" "$root/core/iap2-control.c" "$root/core/identity-loader.c" "$root/core/local-identity-provider.c" "$root/core/accessory-auth.c" "$root/core/ncm.c" "$root/core/airplay-crypto.c" "$root/core/airplay-pairing.c" "$root/core/bplist.c" "$root/core/airplay-receiver.c" "$root/core/airplay-screen.c" "$root/core/mp4-writer.c" "$root/core/mpegts.c" "$root/tests/h264-sample.c" "$root/tests/airplay-controller.c" -DSYNCPLAY_FAKE_LIVE_OUT="\"$work/live-http.ts\"" -lssl -lcrypto -lpthread -o "$work/probe"

run() { # scenario mode -> output in $work/out, status in $status
    status=0
    SYNCPLAY_FAKE_USB=$1 "$work/probe" "$2" > "$work/out" || status=$?
}
has() { grep -qx "$1" "$work/out" || { echo "missing: $1" >&2; cat "$work/out" >&2; exit 1; }; }
lacks() { if grep -q "$1" "$work/out"; then echo "unexpected: $1" >&2; exit 1; fi; }

run accept --inventory
test "$status" -eq 0
has 'usb_probe_mode=inventory'
has 'apple_attach=ok via=callback config=0x2 iface=0x0'
has 'usb_probe_revision=64'
has 'control_completion=callback'
has 'before_product=0x12a8'
has 'before_configurations=4'
has 'before_interface=cfg2/if2/alt0 0x03/0x00/0x00 endpoints=1'
has 'before_interface=cfg4/if2/alt2 0xff/0xfd/0x01 endpoints=2'
has 'before_usbmux=listed'
has 'before_ncm=not_listed'
has 'active_configuration=2'
has 'usb_mode=3:3:3:0 length=4'
has 'usb_probe_result=inventory_completed'
lacks 'carplay_request'

run accept --carplay-request
test "$status" -eq 0
has 'carplay_request=answered length=1 byte0=0x01'
has 'reenumeration=observed removals=1'
has 'reenumerated_attach=ok via=callback config=0x2 iface=0x0'
has 'after_configurations=6'
has 'after_interface=cfg6/if3/alt0 0x02/0x0d/0x00 endpoints=1'
has 'after_ncm=listed'
has 'usb_mode=5:3:3:0 length=4'
has 'usb_probe_result=carplay_configuration_listed'

run reject --carplay-request
test "$status" -eq 1
has 'carplay_request=rejected reason=stall'
has 'reenumeration=not_observed'
has 'usb_probe_result=no_reenumeration'

run noreenum --carplay-request
test "$status" -eq 1
has 'carplay_request=answered length=1 byte0=0x01'
has 'usb_probe_result=no_reenumeration'

run none --inventory
test "$status" -eq 1
has 'apple_device=not_found'

run busy --inventory
test "$status" -eq 1
has 'apple_try=path1/dev1 gen0 config=0x2 iface=0x2 alternate=0x0 status=busy_passes=13'
has 'apple_attach=failed errno=16 (Device or resource busy) passes=13 window_ms=600 instances=3'
grep -q '^apple_state=gen0 config=0x2 iface=0x2 status=Device or resource busy t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing busy state line' >&2; exit 1; }
test "$(grep -c '^apple_state=' "$work/out")" -eq 3
has 'usb_probe_result=attach_failed'

run busyonce --inventory
test "$status" -eq 0
has 'apple_attach=ok pass=1 elapsed_ms=0 instances=3'

run late --carplay-request
test "$status" -eq 0
has 'apple_device=found'
has 'apple_attach=ok via=callback config=0x2 iface=0x0'
has 'usb_probe_result=carplay_configuration_listed'

run nocallback --carplay-request
test "$status" -eq 0
has 'control_completion=status_poll'
has 'active_configuration=2'
has 'carplay_request=answered length=1 byte0=0x01'
has 'usb_probe_result=carplay_configuration_listed'

# Monitor states: the last state each scenario leaves for the on-screen app.
monitor_is() { grep -qx "state=$1" "$work/monitor.txt" || { echo "monitor not $1:" >&2; cat "$work/monitor.txt" >&2; exit 1; }; }
rm -f "$work/monitor.txt"; run none --inventory; monitor_is waiting_iphone
rm -f "$work/monitor.txt"; run busy --inventory; monitor_is replug_iphone
rm -f "$work/monitor.txt"; run accept --inventory; monitor_is attached
rm -f "$work/monitor.txt"; run accept --carplay-request; monitor_is request_sent
test ! -e "$work/monitor.txt.tmp"

run accept --carplay-request
for milestone in connected apple_found attached state_read sending_carplay_request \
    carplay_request_done detached reenumerated finished; do
    grep -q "^milestone=$milestone t_ms=[0-9][0-9]*\$" "$work/out" ||
        { echo "missing milestone: $milestone" >&2; exit 1; }
done

# USBMUX and lockdown over the selected configuration (revision 9).
run accept --usbmux-query
test "$status" -eq 0
has 'usb_probe_mode=usbmux_query'
lacks 'usb_probe_result=select_config_completed'
pipes_route() {
    grep -q "^usbmux_pipes=opened route=$1 out=0x02 in=0x81 t_ms=[0-9]*\$" "$work/out" ||
        { echo "missing pipes via $1" >&2; cat "$work/out" >&2; exit 1; }
}
pipes_route callback_cfg6
grep -q '^usbmux_callback_attach=ok t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing callback attach' >&2; cat "$work/out" >&2; exit 1; }
grep -q '^after_select_announced=gen[0-9]* dev1 config=6 iface=6 t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing announcement log' >&2; exit 1; }
grep -q '^usbmux_version=2 t_ms=[0-9]*$' "$work/out" || { echo 'missing usbmux version' >&2; exit 1; }
grep -q '^lockdown_connect=ok t_ms=[0-9]*$' "$work/out" || { echo 'missing lockdown connect' >&2; exit 1; }
has 'lockdown_type=com.apple.mobile.lockdown'
has 'ios_version=18.1'
has 'usb_probe_result=usbmux_query_completed'

# The callback attach is busy: fall back to the selecting handle.
run usbmux_ebusy --usbmux-query
test "$status" -eq 0
grep -q '^usbmux_callback_attach=Device or resource busy t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing busy callback attach' >&2; cat "$work/out" >&2; exit 1; }
pipes_route selector_handle
has 'usb_probe_result=usbmux_query_completed'

# With a callback attach, a selecting handle that cannot open pipes is not
# needed at all.
run selectorfail --usbmux-query
test "$status" -eq 0
pipes_route callback_cfg6
lacks 'route=selector_handle'
has 'usb_probe_result=usbmux_query_completed'

run selectorfail_enoent --usbmux-query
test "$status" -eq 0
grep -q '^usbmux_attach_try=cfg6/if1 gen[0-9]* status=No such file or directory$' "$work/out" ||
    { echo 'missing ENOENT try' >&2; cat "$work/out" >&2; exit 1; }
pipes_route cfg6/if0
has 'usb_probe_result=usbmux_query_completed'

run muxrefuse --usbmux-query
test "$status" -eq 1
has 'lockdown_connect=refused'
has 'usb_probe_result=lockdown_connect_failed'

run muxsilent --usbmux-query
test "$status" -eq 1
has 'usbmux_version=no_reply'
has 'usb_probe_result=usbmux_version_failed'

# Selecting the CarPlay configuration after the request.
run accept --carplay-select
test "$status" -eq 0
has 'usb_probe_mode=carplay_select'
has 'after_ncm=listed'
grep -q '^select_configuration=6 status=ok errno=0 t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing configuration selection' >&2; cat "$work/out" >&2; exit 1; }
has 'active_configuration=6'
has 'usbmux_endpoint=cfg6/if1 address=0x02 attributes=0x02 max_packet=512'
has 'usbmux_endpoint=cfg6/if1 address=0x81 attributes=0x02 max_packet=512'
has 'announced_after_select=7 in_target_configuration=7'
has 'usb_probe_result=select_config_completed'

run selectbusy --carplay-select
test "$status" -eq 1
grep -q '^select_configuration=6 status=Device or resource busy errno=16 t_ms=[0-9]*$' "$work/out" ||
    { echo 'missing busy selection' >&2; cat "$work/out" >&2; exit 1; }
has 'usb_probe_result=select_config_failed'

# The OEM pause hook runs "stop" right before the configuration switch and
# "cont" at the end, only in the USBMUX mode, and rejects unsafe paths.
printf '#!/bin/sh\necho "$1" >> "%s/hook.log"\necho "hook_said=$1"\n' "$work" > "$work/hook.sh"
rm -f "$work/hook.log"
status=0
SYNCPLAY_PAUSE_HOOK="$work/hook.sh" SYNCPLAY_FAKE_USB=accept "$work/probe" --usbmux-query > "$work/out" || status=$?
test "$status" -eq 0
test "$(cat "$work/hook.log")" = "$(printf 'stop\ncont')"
has 'hook_said=stop'
has 'hook_said=cont'
grep -q '^oem_pause_hook=stop status=0 t_ms=[0-9]*$' "$work/out" || { echo 'missing hook stop' >&2; exit 1; }
grep -q '^oem_pause_hook=cont status=0 t_ms=[0-9]*$' "$work/out" || { echo 'missing hook cont' >&2; exit 1; }
stop_line=$(grep -n '^oem_pause_hook=stop' "$work/out" | cut -d: -f1)
select_line=$(grep -n '^select_configuration=6' "$work/out" | cut -d: -f1)
test "$stop_line" -lt "$select_line"
has 'usb_probe_result=usbmux_query_completed'
rm -f "$work/hook.log"
SYNCPLAY_PAUSE_HOOK="$work/hook.sh" SYNCPLAY_FAKE_USB=accept "$work/probe" --carplay-select > "$work/out"
test ! -e "$work/hook.log"
SYNCPLAY_PAUSE_HOOK='/tmp/x;touch' SYNCPLAY_FAKE_USB=accept "$work/probe" --usbmux-query > "$work/out" || :
has 'oem_pause_hook=rejected_path'

# Lockdown pairing (revision 13). The fake iPhone answers Pair twice with
# PairingDialogResponsePending, then checks the certificates against its
# own key and accepts. Large frames must never need a zero-length packet.
mkdir "$work/drive"
record="$work/drive/SyncPlay-pair-record.plist"
run_pair() { # scenario -> output in $work/out, fake stderr in $work/err
    status=0
    SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 "$work/probe" --lockdown-pair \
        > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
matches() { grep -q "$1" "$work/out" || { echo "missing: $1" >&2; cat "$work/out" >&2; exit 1; }; }
record_value() { sed -n "/<key>$1<\/key>/{n;s/.*<string>\(.*\)<\/string>.*/\1/p;}" "$record"; }
private() { # nothing secret or identifying reaches the report
    lacks 'BEGIN'; lacks 'PrivateKey'; lacks '02:00:00:00:00:02'; lacks 'F00D'
    lacks "$(record_value HostID)"; lacks "$(record_value SystemBUID)"
}

rm -f "$work/monitor.txt"
run_pair pair
test "$status" -eq 0
has 'usb_probe_mode=lockdown_pair'
has 'usb_probe_revision=64'
has 'pair_record_path=set'
has 'pair_record=none'
matches '^pair_random=ready source=[a-z]*$'
matches '^pair_keys=generated elapsed_ms=[0-9]*$'
has 'lockdown_type=com.apple.mobile.lockdown'
matches '^device_public_key=received bytes=[0-9]*$'
has 'wifi_address=received'
has 'pair_record=built'
matches '^pair_request_bytes=[0-9]*$'
matches '^lockdown_pair=waiting_for_trust attempt=1 t_ms=[0-9]*$'
matches '^lockdown_pair=accepted attempt=3 t_ms=[0-9]*$'
has 'escrow_bag=received'
has 'pair_record_saved=yes'
matches '^lockdown_session=started record=new ssl=required t_ms=[0-9]*$'
has 'lockdown_pair_attempts=3'
has 'usb_probe_result=lockdown_pair_completed'
for milestone in pair_keys_ready lockdown_queried pair_start pair_pending pair_accepted \
    pair_record_saved lockdown_session finished; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
keys_line=$(grep -n '^pair_keys=generated' "$work/out" | cut -d: -f1)
connect_line=$(grep -n '^usbd_connect=ok' "$work/out" | cut -d: -f1)
test "$keys_line" -lt "$connect_line"
test -s "$record"
test ! -e "$record.tmp"
for key in DeviceCertificate EscrowBag HostCertificate HostPrivateKey RootCertificate \
    RootPrivateKey SystemBUID WiFiMACAddress; do
    grep -q "<key>$key</key>" "$record" || { echo "record lacks $key" >&2; exit 1; }
done
first_host=$(record_value HostID)
printf '%s\n' "$first_host" | grep -Eq '^[0-9A-F]{8}-[0-9A-F]{4}-4[0-9A-F]{3}-[89AB][0-9A-F]{3}-[0-9A-F]{12}$'
private
monitor_is attached

# A saved record that the iPhone still trusts is reused without Pair.
SYNCPLAY_FAKE_PAIRED_HOST=$first_host
export SYNCPLAY_FAKE_PAIRED_HOST
run_pair pair
unset SYNCPLAY_FAKE_PAIRED_HOST
test "$status" -eq 0
has 'pair_record=found'
matches '^lockdown_session=started record=existing ssl=required t_ms=[0-9]*$'
has 'pair_record=accepted_by_iphone'
lacks 'lockdown_pair='
lacks 'pair_record_saved'
has 'usb_probe_result=lockdown_pair_completed'
test "$(record_value HostID)" = "$first_host"
private

# A saved record that the iPhone no longer trusts is replaced.
run_pair pair
test "$status" -eq 0
has 'pair_record=found'
has 'lockdown_session=refused record=existing'
has 'lockdown_session_error=InvalidHostID'
has 'pair_record=rejected_by_iphone'
matches '^lockdown_pair=accepted attempt=3 t_ms=[0-9]*$'
has 'pair_record_saved=yes'
has 'usb_probe_result=lockdown_pair_completed'
test "$(record_value HostID)" != "$first_host"
private

# A locked iPhone: PasswordProtected, then pending, then accepted.
rm -f "$record"
run_pair pairlocked
test "$status" -eq 0
matches '^lockdown_pair=iphone_locked attempt=1 t_ms=[0-9]*$'
matches '^lockdown_pair=waiting_for_trust attempt=2 t_ms=[0-9]*$'
matches '^lockdown_pair=accepted attempt=3 t_ms=[0-9]*$'
has 'usb_probe_result=lockdown_pair_completed'

# The owner taps Don't Trust.
rm -f "$record"
run_pair pairdeny
test "$status" -eq 1
has 'lockdown_pair=denied attempt=1'
has 'usb_probe_result=lockdown_pair_denied'
test ! -e "$record"

# The record cannot be built: the probe names the stage, exits cleanly
# (the r13 APIM run crashed here) and still resumes through the hook.
run_pair pairbadwifi
test "$status" -eq 1
has 'pair_record=build_failed'
has 'pair_record_failed_stage=wifi_address'
has 'pair_record_openssl_error=0x00000000'
has 'usb_probe_result=lockdown_pair_failed'
matches '^milestone=finished t_ms=[0-9]*$'
test ! -e "$record"

# Nobody taps Trust before the (shortened) window ends.
rm -f "$work/monitor.txt"
run_pair pairtimeout
test "$status" -eq 1
matches '^lockdown_pair=timeout attempts=[0-9]* pending=[0-9]* locked=0$'
has 'usb_probe_result=lockdown_pair_timeout'
test ! -e "$record"
monitor_is trust_iphone
grep -qx "detail=Sur l'iPhone : touchez Se fier, puis entrez le code." "$work/monitor.txt"

# Without a safe record path, pairing stops before touching USB.
for bad in '' 'relative/path.plist' '/tmp/a;touch.plist'; do
    status=0
    SYNCPLAY_PAIR_RECORD=$bad SYNCPLAY_FAKE_USB=pair "$work/probe" --lockdown-pair > "$work/out" || status=$?
    test "$status" -eq 1
    has 'pair_record_path=missing'
    has 'usb_probe_result=pair_record_path_missing'
    lacks 'usbd_connect'
done

# Lockdown session (revision 15): after StartSession the probe runs TLS with
# the record's root identity, asks ProductVersion through it, starts
# com.apple.carkit.service, connects to its port and runs the service TLS.
# The fake iPhone only accepts a client certificate with the paired root key.
run_session() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 "${2:-$work/probe}" --lockdown-session \
        > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record"
run_session pair
test "$status" -eq 0
has 'usb_probe_mode=lockdown_session'
matches '^lockdown_pair=accepted attempt=3 t_ms=[0-9]*$'
matches '^lockdown_session=started record=new ssl=required t_ms=[0-9]*$'
matches '^tls_session=established version=TLSv1[.0-9]* cipher=[A-Z0-9_-]* t_ms=[0-9]*$'
has 'tls_ios_version=18.1-tls'
matches '^carkit_service=started port=49321 ssl=required t_ms=[0-9]*$'
matches '^carkit_connect=ok t_ms=[0-9]*$'
matches '^carkit_tls=established version=TLSv1[.0-9]* cipher=[A-Z0-9_-]* t_ms=[0-9]*$'
has 'usb_probe_result=carkit_service_completed'
for milestone in tls_start tls_established carkit_started carkit_checked finished; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
private
session_host=$(record_value HostID)

# The saved record goes straight to StartSession and TLS: no new Trust.
SYNCPLAY_FAKE_PAIRED_HOST=$session_host
export SYNCPLAY_FAKE_PAIRED_HOST
run_session pair
test "$status" -eq 0
has 'pair_record=found'
has 'pair_record=accepted_by_iphone'
matches '^lockdown_session=started record=existing ssl=required t_ms=[0-9]*$'
lacks 'lockdown_pair='
matches '^tls_session=established '
has 'usb_probe_result=carkit_service_completed'
private

run_session carkitrefuse
test "$status" -eq 1
has 'carkit_service=refused'
has 'carkit_service_error=InvalidService'
has 'usb_probe_result=carkit_service_refused'

run_session carkitplain
test "$status" -eq 0
matches '^carkit_service=started port=49321 ssl=not_required t_ms=[0-9]*$'
has 'carkit_tls=not_required'
has 'usb_probe_result=carkit_service_completed'

unset SYNCPLAY_FAKE_PAIRED_HOST

# A record whose root key the iPhone does not trust: the fake trusts the
# root of an older record instead, so it refuses the client certificate.
cp "$record" "$work/record.older"
rm -f "$record"
run_session pair
test "$status" -eq 0
SYNCPLAY_FAKE_PAIRED_HOST=$(record_value HostID)
SYNCPLAY_FAKE_TRUSTED_RECORD=$work/record.older
export SYNCPLAY_FAKE_PAIRED_HOST SYNCPLAY_FAKE_TRUSTED_RECORD
run_session pair
unset SYNCPLAY_FAKE_PAIRED_HOST SYNCPLAY_FAKE_TRUSTED_RECORD
test "$status" -eq 1
has 'pair_record=accepted_by_iphone'
lacks 'tls_ios_version='
lacks 'carkit_service='
# TLS 1.3 clients finish before the server checks their certificate, so
# the refusal shows up in the handshake or in the first request.
matches '^usb_probe_result=tls_\(session\|query\)_failed$'

# The TLS 1.0 path that the QNX SDK's OpenSSL 0.9.8m uses, built against
# OpenSSL 3 at security level 0. tls12only refuses TLS 1.0 with a
# protocol_version alert (70), as a current iPhone might.
"$cc" -std=c99 -Wall -Wextra -Werror -pedantic ${SYNCPLAY_FIXTURE_CFLAGS:-} \
    -DSYNCPLAY_OPENSSL_LEGACY_TLS -Wno-deprecated-declarations \
    -I"$root/tests/fake-usbdi" -I"$root/core" -D_POSIX_C_SOURCE=200809L \
    -DSYNCPLAY_USB_INSERTION_WAIT_SECONDS=2 -DSYNCPLAY_USB_ATTACH_WINDOW_MS=600 -DSYNCPLAY_USB_REATTACH_WINDOW_MS=600 \
    -DSYNCPLAY_USB_PAIR_WINDOW_MS=3500 -DSYNCPLAY_USB_STATUS_PATH="\"$work/monitor.txt\"" \
    -DSYNCPLAY_VIDEO_PATH="\"$work/carplay.mp4\"" -DSYNCPLAY_VIDEO_INFO_PATH="\"$work/carplay-info.txt\""     -DSYNCPLAY_LIVE_SECONDS=4 -DSYNCPLAY_LIVE_READY_MS=300 -DSYNCPLAY_LIVE_PORT=$live_port -DSYNCPLAY_PLAYER_PORT=$player_port -DSYNCPLAY_LIVE_FILE_PREFIX="\"$work/live\"" \
    -DSYNCPLAY_FAKE_H264="\"$root/tests/fixtures/screen-sample.h264\"" -I"$root/tests" \
    -DSYNCPLAY_IAP2_LISTEN_MS=3000 -DSYNCPLAY_MFI_AFTER_SUCCESS_MS=3000 -DSYNCPLAY_CONTROL_LISTEN_MS=5000 -DSYNCPLAY_NCM_LISTEN_MS=11000 \
    "$root/diagnostics/usb-host-probe.c" "$root/tests/fake-usbdi.c" "$root/core/usbmux.c" \
    "$root/core/lockdown-pair.c" "$root/core/lockdown-tls.c" "$root/core/iap2-link.c" "$root/core/iap2-link-frame.c" "$root/core/iap2-control.c" "$root/core/identity-loader.c" "$root/core/local-identity-provider.c" "$root/core/accessory-auth.c" "$root/core/ncm.c" "$root/core/airplay-crypto.c" "$root/core/airplay-pairing.c" "$root/core/bplist.c" "$root/core/airplay-receiver.c" "$root/core/airplay-screen.c" "$root/core/mp4-writer.c" "$root/core/mpegts.c" "$root/tests/h264-sample.c" "$root/tests/airplay-controller.c" -lssl -lcrypto -lpthread -o "$work/legacy"
rm -f "$record"
run_session pair "$work/legacy"
test "$status" -eq 0
matches '^tls_session=established version=TLSv1 cipher=[A-Z0-9-]* t_ms=[0-9]*$'
matches '^carkit_tls=established version=TLSv1 cipher=[A-Z0-9-]* t_ms=[0-9]*$'
has 'usb_probe_result=carkit_service_completed'
private
rm -f "$record"
run_session tls12only "$work/legacy"
test "$status" -eq 1
matches '^tls_session=failed received_alert=70 sent_alert=-1 openssl_error=0x[0-9a-f]* t_ms=[0-9]*$'
has 'usb_probe_result=tls_session_failed'
lacks 'carkit_service='

# iAP2 over carkit (revision 16): the wired link as DiPlay opens it. The
# fake iPhone checks for zero retransmissions and acknowledgements, answers
# SYN+ACK and sends StartIdentification (0x1D00).
run_iap2() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 "${2:-$work/probe}" --carkit-iap2 \
        > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record"
run_iap2 pair
test "$status" -eq 0
has 'usb_probe_mode=carkit_iap2'
matches '^carkit_tls=established '
matches '^iap2_link=connected t_ms=[0-9]*$'
has 'iap2_peer=window:5 max_packet:65535 retransmit_ms:0 ack_ms:0 retransmissions:0 acks:0 sessions:10/0/2,11/2/1,12/1/2'
# As on the APIM (r16), the iPhone opens with StartIdentification.
matches '^iap2_control_message=0x1d00 length=6 t_ms=[0-9]*$'
# The six discarded bytes are the iPhone's echo of the detect sequence.
has 'iap2_control_messages=1 other_packets=0 dropped=0 discarded_bytes=6'
has 'usb_probe_result=iap2_link_completed'
for milestone in iap2_start iap2_connected; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
private
run_iap2 iap2silent
test "$status" -eq 1
lacks 'iap2_link=connected'
matches '^iap2_link=failed reason=[a-z_]* stream=[a-z]* t_ms=[0-9]*$'
has 'usb_probe_result=iap2_link_failed'
rm -f "$record"
run_iap2 pair "$work/legacy"
test "$status" -eq 0
matches '^carkit_tls=established version=TLSv1 '
has 'usb_probe_result=iap2_link_completed'

# Identification (revision 17): the probe answers StartIdentification with
# a wired CarPlay IdentificationInformation (generic SyncPlay strings,
# CarPlay on USB interface 3). The fake iPhone checks it, accepts and sends
# RequestAuthenticationCertificate, which the probe records and stops at.
run_identify() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 "${2:-$work/probe}" --carkit-identify \
        > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record"
run_identify pair
test "$status" -eq 0
has 'usb_probe_mode=carkit_identify'
has 'usb_probe_revision=64'
matches '^iap2_link=connected t_ms=[0-9]*$'
matches '^identification=sent attempt=1 bytes=[0-9]* omitted=0 t_ms=[0-9]*$'
matches '^identification=accepted attempt=1 t_ms=[0-9]*$'
matches '^iap2_control_message=0x1d00 '
matches '^iap2_control_message=0x1d02 '
matches '^iap2_control_message=0xaa00 '
has 'identification_next=recorded'
has 'identification_next_message=0xaa00'
has 'usb_probe_result=identification_completed'
for milestone in identification_sent identification_accepted; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
private
lacks 'SyncPlay APIM'

# Older iOS: the CarPlay pair is rejected once and left out of the retry.
run_identify identretry
test "$status" -eq 0
matches '^identification=rejected attempt=1 malformed=0 t_ms=[0-9]*$'
has 'identification_rejected_parameters=0x0006,0x0007'
has 'identification_unsupported_messages=0x4301,0x4300'
matches '^identification=sent attempt=2 bytes=[0-9]* omitted=2 t_ms=[0-9]*$'
matches '^identification=accepted attempt=2 t_ms=[0-9]*$'
has 'identification_next_message=0xaa00'
has 'usb_probe_result=identification_completed'

# A rejection that omission cannot fix ends the test.
run_identify identrefuse
test "$status" -eq 1
has 'identification_rejected_parameters=0x0000'
has 'identification_unsupported_messages=none'
lacks 'attempt=2'
has 'usb_probe_result=identification_rejected'

run_identify identsilent
test "$status" -eq 1
matches '^identification=sent attempt=1 '
lacks 'identification=accepted'
has 'usb_probe_result=identification_no_answer'

rm -f "$record"
run_identify pair "$work/legacy"
test "$status" -eq 0
matches '^carkit_tls=established version=TLSv1 '
has 'usb_probe_result=identification_completed'

# MFi authentication (revision 18) with a synthetic identity made here:
# a P-256 PKCS#8 key (.pk8) and a certificates-only PKCS#7 (.p7b), the
# owner's file types. The fake iPhone verifies the signature of its random
# challenge with the certificate's key.
identity="$work/drive/SyncPlayIdentity"
mkdir -p "$identity" "$work/other-identity"
make_identity() { # directory
    openssl ecparam -name prime256v1 -genkey -noout -out "$work/id-key.pem" 2>/dev/null
    openssl pkcs8 -topk8 -nocrypt -in "$work/id-key.pem" -outform DER -out "$1/accessory.pk8"
    openssl req -new -x509 -key "$work/id-key.pem" -subj "/CN=Synthetic accessory" -days 1 \
        -out "$work/id-cert.pem" 2>/dev/null
    openssl crl2pkcs7 -nocrl -certfile "$work/id-cert.pem" -outform DER -out "$1/accessory.p7b"
    rm -f "$work/id-key.pem" "$work/id-cert.pem"
}
make_identity "$identity"
make_identity "$work/other-identity"
run_auth() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_IDENTITY_DIR=$identity SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 SYNCPLAY_PLAYER=1 \
        "${2:-$work/probe}" --carkit-authenticate > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record"
run_auth pair
test "$status" -eq 0
has 'usb_probe_mode=carkit_authenticate'
has 'usb_probe_revision=64'
has 'identity_directory=set'
matches '^identity=loaded certificate_bytes=[0-9]*$'
matches '^identity_self_check=passed sign_ms=[0-9]*$'
matches '^identification=accepted attempt=1 '
matches '^mfi_certificate=sent bytes=[0-9]* t_ms=[0-9]*$'
matches '^mfi_challenge=received bytes=32 t_ms=[0-9]*$'
matches '^mfi_response=sent bytes=64 sign_ms=[0-9]* t_ms=[0-9]*$'
matches '^mfi_authentication=succeeded t_ms=[0-9]*$'
matches '^iap2_control_message=0xaa00 '
matches '^iap2_control_message=0xaa02 '
matches '^iap2_control_message=0xaa05 '
has 'mfi_summary=certificates:1 responses:1 succeeded:1 failed:0'
has 'usb_probe_result=mfi_authentication_completed'
for milestone in identity_ready mfi_certificate_sent mfi_response_sent mfi_succeeded; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
keys_line=$(grep -n '^identity=loaded' "$work/out" | cut -d: -f1)
connect_line=$(grep -n '^usbd_connect=ok' "$work/out" | cut -d: -f1)
test "$keys_line" -lt "$connect_line"
private
lacks 'Synthetic accessory'

run_auth authfail
test "$status" -eq 1
matches '^mfi_response=sent bytes=64 '
matches '^mfi_authentication=failed t_ms=[0-9]*$'
has 'usb_probe_result=mfi_authentication_failed'

run_auth authsilent
test "$status" -eq 1
matches '^mfi_certificate=sent '
lacks 'mfi_response='
has 'usb_probe_result=mfi_no_challenge'

# A key that does not match the certificate stops before USB.
cp "$work/other-identity/accessory.p7b" "$work/swap.p7b"
mv "$identity/accessory.p7b" "$work/own.p7b"
cp "$work/swap.p7b" "$identity/accessory.p7b"
run_auth pair
test "$status" -eq 1
has 'identity_self_check=failed problem=signature_mismatch'
has 'usb_probe_result=identity_unusable'
lacks 'usbd_connect'
mv "$work/own.p7b" "$identity/accessory.p7b"

# A missing folder, or no folder given at all, also stops before USB.
status=0
SYNCPLAY_IDENTITY_DIR=$work/drive/NoIdentity SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=pair \
    "$work/probe" --carkit-authenticate > "$work/out" || status=$?
test "$status" -eq 1
has 'identity=unusable problem=directory_missing'
lacks 'usbd_connect'
status=0
SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=pair "$work/probe" --carkit-authenticate > "$work/out" || status=$?
test "$status" -eq 1
has 'identity_directory=missing'
has 'usb_probe_result=identity_unusable'
lacks 'usbd_connect'

rm -f "$record"
run_auth pair "$work/legacy"
test "$status" -eq 0
matches '^carkit_tls=established version=TLSv1 '
has 'usb_probe_result=mfi_authentication_completed'

# Wired control bring-up (revision 19): after AuthenticationSucceeded the
# probe sends PowerSourceUpdate (1,000 mA, charging) and the five
# subscriptions, decodes CarPlayAvailability and records what follows. The
# fake answers 0xAE00 with PowerUpdate only after a correct power update, and
# 0x5000 with a NowPlayingUpdate whose title must not reach the report.
run_control() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_IDENTITY_DIR=$identity SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 SYNCPLAY_PLAYER=1 \
        "${2:-$work/probe}" --carkit-control > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record"
run_control pair
test "$status" -eq 0
has 'usb_probe_mode=carkit_control'
has 'usb_probe_revision=64'
matches '^mfi_authentication=succeeded t_ms=[0-9]*$'
matches '^control_power=sent current_ma=1000 charging=1 t_ms=[0-9]*$'
has 'control_subscriptions=sent count=5 ids=0x5000,0x5200,0xae00,0x4157,0x4154'
matches '^carplay_availability=received wired:1 usb_identifier_bytes:11 wireless:-1 theme_assets:-1 malformed:0 t_ms=[0-9]*$'
matches '^iap2_control_message=0x4300 length=30 '
matches '^iap2_control_message=0xae01 '
matches '^iap2_control_message=0x5001 '
matches '^control_summary=bring_up:1 availability:1 messages:[0-9]*$'
has 'usb_probe_result=carplay_control_completed'
for milestone in control_bring_up_sent carplay_availability; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
lacks 'Secret Song'
lacks 'FAKE-USB'
lacks '0x4301'
private

run_control noavail
test "$status" -eq 1
has 'control_subscriptions=sent count=5 ids=0x5000,0x5200,0xae00,0x4157,0x4154'
lacks 'carplay_availability='
has 'usb_probe_result=carplay_control_no_availability'

rm -f "$record"
run_control pair "$work/legacy"
test "$status" -eq 0
matches '^carkit_tls=established version=TLSv1 '
has 'usb_probe_result=carplay_control_completed'

# The CarPlay USB network (revision 20): on CarPlayAvailability the probe
# activates NCM (interfaces 3 and 4, alternate 1) and sends
# CarPlayStartSession for fe80::2 port 7000. The fake iPhone then sends an
# MLD report, an mDNS packet and a neighbour solicitation; only a correct
# advertisement makes it send a TCP SYN to port 7000.
run_ncm() { # scenario [binary] -> output in $work/out
    status=0
    SYNCPLAY_IDENTITY_DIR=$identity SYNCPLAY_PAIR_RECORD=$record SYNCPLAY_FAKE_USB=$1 SYNCPLAY_PLAYER=1 \
        "${2:-$work/probe}" --carkit-ncm > "$work/out" 2> "$work/err" || status=$?
    if [ -s "$work/err" ]; then cat "$work/err" >&2; exit 1; fi
}
rm -f "$record" "$work/drive/airplay-accessory.bin"
run_ncm pair
test "$status" -eq 0
has 'usb_probe_mode=carkit_ncm'
has 'usb_probe_revision=64'
matches '^carplay_availability=received wired:1 '
has 'ncm_control_attach=ok'
has 'ncm_select_alternate=ok'
matches '^ncm=active data=cfg6/if4/alt1 in=0x83 out=0x03 max_packet=512 t_ms=[0-9]*$'
# Revision 22 opens the network after CarPlayAvailability again, one step
# at a time, with a USBMUX check before and after each step.
active_line=$(grep -n '^ncm=active ' "$work/out" | head -n 1 | cut -d: -f1)
availability_line=$(grep -n '^carplay_availability=received ' "$work/out" | head -n 1 | cut -d: -f1)
test "$availability_line" -lt "$active_line"
for step in baseline attach_data attach_control select_alternate open_pipes ncm_read ncm_write after_start_session; do
    matches "^usbmux_check=alive step=$step ms=[0-9]* carkit_pending_bytes=[0-9]* t_ms=[0-9]*\$"
done
has 'ncm_first_write=refused'
has 'usbmux_checks=8 dead:0 broken_step=none recovered_by=not_needed'
lacks 'usbmux_check=dead'
matches '^carplay_start_session=sent attempt=1 bytes=[0-9]* address=fe80::2 port=7000 device_identifier=iphone_mac public_key=ed25519 source_version=950.7.1 t_ms=[0-9]*$'
# Revision 23: the iPhone's NCM function from its own descriptors, and the
# MAC from the iMACAddress string as the head unit's MAC and identifier.
matches '^ncm_descriptor=read bytes=[0-9]* first_control=if3$'
has 'ncm_interface=cfg6/if3 name=NCM_Control'
has 'ncm_interface=cfg6/if4 name=NCM_Data'
has 'ncm_interface=cfg6/if5 name=NCM_Control_2'
has 'ncm_interface=cfg6/if6 name=NCM_Data_2'
has 'ncm_host_mac=from_iphone locally_administered=1 multicast=0'
lacks 'ncm_control_interface=unexpected'
has 'ncm_status_endpoint=0x87'
matches '^ncm_notification=code:0x00 value:0 t_ms=[0-9]*$'
matches '^ncm_notification=code:0x00 value:1 t_ms=[0-9]*$'
matches '^ncm_status=reads:[0-9]* notifications:2$'
lacks '36:a1'
lacks '36A1'
matches '^ncm_airplay_syn=seen t_ms=[0-9]*$'
matches '^ncm_summary=transfers:[1-9][0-9]* bad_blocks:0 frames:[1-9][0-9]* ipv6:[1-9][0-9]* other_ethertype:0 to_head_unit:[1-9][0-9]* first_frame_ms:[0-9]*$'
# Revision 40: the NTB16 stream (one whole block per read from the fake).
matches '^ncm_stream=blocks:[1-9][0-9]* bad:0 resyncs:0 pads:0 skipped_bytes:0 overflows:0$'
has 'usb_in_partial=reads:0 bytes:0 kept:0 rejected:0 full:0 ignored:0 suspect:0 disabled:0'
lacks 'usb_in_partial_event='
# Revision 43: how every NCM read ended, and the screen connection's TCP.
matches '^usb_in_reads=complete:[1-9][0-9]* timeout_empty:[1-9][0-9]* no_status:0 no_status_with_bytes:0 no_status_bytes:0 header_unreported:0 full:0$'
lacks 'usb_in_nostatus_event='
lacks 'ncm_resync_event='
matches '^airplay_screen_tcp_summary=segments:[1-9][0-9]* out_of_order:0 kept:0 filled:0 filled_bytes:0 dropped:0 duplicates:0 max_kept:0 left:0 acks_sent:[1-9][0-9]* bytes_in:[1-9][0-9]* event_out_of_order:0$'
has 'ncm_icmpv6=135:1,143:1'
has 'ncm_neighbor=solicitations_for_head_unit:1 advertisements_sent:1 failures:0'
has 'ncm_tcp_syn_ports=7000:1,7010:1,7020:1'
matches '^ncm_udp_ports=5353:1,7011:[1-9][0-9]*$'
matches '^ncm_link=opened first_accepted_out t_ms=[0-9]*$'
matches '^ncm_reads=polls:[0-9]* data:[1-9][0-9]* empty:[0-9]* failed:0 max_ms:[0-9]* total_ms:[0-9]*$'
matches '^ncm_out=attempts:[1-9][0-9]* accepted:[1-9][0-9]* refused:1 announcement_rounds:1 link_opened_ms:[1-9][0-9]*$'
matches '^ncm_loop=passes:[1-9][0-9]* max_pass_ms:[0-9]* max_drained:[1-9][0-9]*$'
matches '^ncm_start_sessions=1 iap2_messages_after_start=[0-9]*$'
lacks 'attempt=2'
lacks 'ncm_read=slow'
# Revision 24: the probe answers the SYN itself and reports only the first
# request's shape: method, path without the query, protocol, header names
# and the content type. Revision 25: it pairs as the accessory (pair-setup
# M1 to M6, pair-verify M1 to M4) with a new Ed25519 identity saved next to
# the pair record, against the fake's independent controller. M1 arrives
# twice (a retransmission). Revision 26: on the encrypted channel it answers
# POST /auth-setup with the identity's certificate and signature (the fake
# verifies both) and GET /info with the display plist. Revision 27: it
# answers the session SETUP (timing port 7011, event port 7010, the enabled
# features), serves the encrypted event channel and the timing exchange on
# UDP both ways, answers /info, and reports the stream SETUP by shape and
# plist key names only, without answering it. Numeric path segments are N.
# Revision 28: it answers the stream SETUP for the main screen (type 110,
# data port 7020), receives the fake's 12-picture clip sealed with the
# screen key, and records it into an MP4 (in RAM on the APIM) that must
# decode to the clip's pictures; the summary for the video app is written
# next to it. Command "type" values that are one plain word are printed.
# Revision 30: the live file opens with the first picture for
# SYNCPLAY_LIVE_SECONDS. The fake's app thread asks the control server for a
# fresh file (/start: a forceKeyFrame command to the iPhone; revision 32:
# the fake answers it with the clip's last 6 pictures again, the new file
# begins at that IDR and must decode to them, and the answer waits for
# SYNCPLAY_LIVE_READY_MS of content), sends
# three touches (HID reports on the event channel, answered 200 by the fake)
# and one malformed touch, and asks for /live.ts, which is no longer served.
# (Revision 29 served the video over HTTP too; the APIM's player blocked on
# it.)
# the transport stream file in RAM gets all 12. All three must decode to
# the clip's pictures.
has 'airplay_identity_saved=ok'
has 'airplay_identity=created controllers=0'
matches '^airplay_crypto_selftest=passed ed25519_ms=[0-9]* total_ms=[0-9]*$'
test -s "$work/drive/airplay-accessory.bin"
matches '^airplay_tcp=syn_ack_sent t_ms=[0-9]*$'
matches '^airplay_tcp=established t_ms=[0-9]*$'
matches '^airplay_request=received n:1 t_ms=[0-9]* bytes=258 method:POST path:/pair-setup query:no protocol:RTSP/1.0$'
has 'airplay_request_headers=X-Apple-AbsoluteTime,X-Apple-HKP,X-Apple-Client-Name,X-Apple-Client-ID,Content-Length,Content-Type,CSeq,User-Agent'
has 'airplay_request_content_type=application/x-apple-binary-plist'
has 'airplay_request_body=declared:6 received:6'
has 'airplay_pair_setup_m1=method:0 flags:none'
for event in setup_m2_sent setup_m4_sent setup_m6_sent verify_m2_sent verify_m4_sent; do
    matches "^airplay_pairing=$event compute_ms=[0-9]* t_ms=[0-9]*\$"
done
has 'airplay_identity_saved=ok controllers=1'
matches '^airplay_control=encrypted t_ms=[0-9]*$'
matches '^airplay_control_request=received n:6 t_ms=[0-9]* bytes=278 method:POST path:/auth-setup query:no protocol:RTSP/1.0$'
has 'airplay_control_request_content_type=application/octet-stream'
has 'airplay_control_request_body=declared:33 received:33'
has 'airplay_control_request_plist=none'
matches '^airplay_auth_setup=sent bytes=[1-9][0-9]* certificate_bytes=[1-9][0-9]* compute_ms=[0-9]* t_ms=[0-9]*$'
matches '^airplay_control_request=received n:7 t_ms=[0-9]* bytes=567 method:SETUP path:rtsp//fe802/N query:no protocol:RTSP/1.0$'
has 'airplay_control_request_plist=keys:9 statsCollectionEnabled:b,updateSessionRequest:b,features:a,osName:s,sessionUUID:s,timingPort:i,model:s,name:s,macAddress:s'
matches '^airplay_setup_session=answered bytes=125 timing_port=7011 event_port=7010 keep_alive=no peer_timing=yes features=iAPChannel,viewAreas t_ms=[0-9]*$'
matches '^airplay_event_tcp=syn_ack_sent t_ms=[0-9]*$'
matches '^airplay_event_tcp=established t_ms=[0-9]*$'
matches '^airplay_event=connected t_ms=[0-9]*$'
matches '^airplay_event_request=received n:1 t_ms=[0-9]* bytes=162 method:POST path:/command query:no protocol:RTSP/1.0$'
has 'airplay_event_request_headers=Content-Length,Content-Type,CSeq'
has 'airplay_event_request_plist=keys:1 type:s'
matches '^airplay_timing=peer_request_answered t_ms=[0-9]*$'
matches '^airplay_timing=first_response rtt_us=[0-9]* t_ms=[0-9]*$'
matches '^airplay_control_request=received n:8 t_ms=[0-9]* bytes=316 method:GET path:/info query:no protocol:RTSP/1.0$'
has 'airplay_control_request_plist=keys:1 qualifier:a'
matches '^airplay_info=sent bytes=2588 display=800x480 fps=30 audio=none hid=4 t_ms=[0-9]*$'
matches '^airplay_control_request=received n:9 t_ms=[0-9]* bytes=436 method:SETUP path:rtsp//fe802/N query:no protocol:RTSP/1.0$'
has 'airplay_control_request_plist=keys:1 streams:a'
has 'airplay_control_request_streams=count:1 types:110'
has 'airplay_control_request_stream=n:0 keys:4 streamConnectionID:i,latencyMs:i,type:i,uuid:s'
has 'airplay_event_request_type=fakeEvent'
matches '^airplay_setup_streams=received t_ms=[0-9]*$'
matches '^airplay_setup_streams=answered types:110 data_port=7020 t_ms=[0-9]*$'
matches '^airplay_screen_tcp=established t_ms=[0-9]*$'
matches '^airplay_screen=connected t_ms=[0-9]*$'
matches '^airplay_screen_config=h264 bytes:39 profile:100 level:11 width:170 height:90 chroma:1 length_size:4 sps_bytes:24 pps_bytes:4 t_ms=[0-9]*$'
matches '^airplay_screen_first_frame=bytes:2133 nals:2 idr:1 t_ms=[0-9]*$'
# Revision 32: the 12 pictures and the 6 sent again for the key frame.
matches '^airplay_video=recorded frames:18 duration_ms:599 bytes:6560 stop:end place:ram t_ms=[0-9]*$'
matches '^airplay_screen_summary=set_up:1 connected:1 configs:1 frames:18 idr:3 bytes:6560 max_frame:2133 bad_frames:0 others:0 failed:0 first_to_last_ms:[0-9]* sender_span_ms:566 record:recorded$'
test -s "$work/carplay.mp4"
grep -qx 'state=recorded' "$work/carplay-info.txt"
grep -qx 'frames=18' "$work/carplay-info.txt"
grep -qx 'width=170' "$work/carplay-info.txt"
if command -v ffmpeg >/dev/null 2>&1; then
    ffmpeg -hide_banner -loglevel error -i "$root/tests/fixtures/screen-sample.h264" -f framecrc - |
        grep -v '^#' | awk -F, '{print $6}' > "$work/clip.crc"
    ffmpeg -hide_banner -loglevel error -i "$work/carplay.mp4" -f framecrc - |
        grep -v '^#' | awk -F, '{print $6}' > "$work/mp4.crc"
    test "$(wc -l < "$work/clip.crc")" -eq 12
    { cat "$work/clip.crc"; tail -n 6 "$work/clip.crc"; } | cmp - "$work/mp4.crc"
    ffmpeg -hide_banner -loglevel error -i "$work/live-2.ts" -fps_mode passthrough -f framecrc - |
        grep -v '^#' | awk -F, '{print $6}' > "$work/live-file.crc"
    test "$(wc -l < "$work/live-file.crc")" -eq 6
    tail -n 6 "$work/clip.crc" | cmp - "$work/live-file.crc"
fi
test ! -e "$work/live-1.ts"
matches '^airplay_live=open seconds:4 file:ram t_ms=[0-9]*$'
matches "^airplay_live_http=listening port:$live_port serves:control t_ms=[0-9]*\$"
matches '^airplay_live_start=first user_agent:TestApp/1.0_(fixture) t_ms=[0-9]*$'
matches '^airplay_touch=first_report_sent t_ms=[0-9]*$'
matches '^airplay_live=ended reason:time t_ms=[0-9]*$'
matches '^airplay_live_summary=listening:1 clients:8 refused:0 others:1 starts:1 store_frames:6 store_bytes:2024 store_overflows:0 file:closed files:2 file_frames:6 file_catchup:1 file_bytes:[1-9][0-9]* padded:[1-9][0-9]* app_events:1 start_waits:1 start_timeouts:0 rerequests:0 pad_rate:62500$'
# Revision 32: each file is printed as it starts and ends; the second
# begins at the key frame the /start asked for.
matches '^airplay_live_space=free_kb:[0-9-]* pad_rate:[1-9][0-9]* file_max:[1-9][0-9]* t_ms=[0-9]*$'
matches '^airplay_live_file=n:1 why:first catchup:1 catchup_bytes:[1-9][0-9]* free_kb:[0-9-]* t_ms=[0-9]*$'
matches '^airplay_live_file_end=n:1 reason:replaced bytes:[1-9][0-9]* frames:12 padded:[1-9][0-9]* age_ms:[0-9]* errno:0 t_ms=[0-9]*$'
matches '^airplay_live_file=n:2 why:idr catchup:1 catchup_bytes:[1-9][0-9]* free_kb:[0-9-]* t_ms=[0-9]*$'
matches '^airplay_live_file_end=n:2 reason:closed bytes:[1-9][0-9]* frames:6 padded:[1-9][0-9]* age_ms:[1-9][0-9]* errno:0 t_ms=[0-9]*$'
# Revision 31: the app's player events are printed (decoded, cleaned).
matches '^airplay_app_event=n:1 status:lecture code:0 position_ms:1234 file:2 error:mmr_ok:_test t_ms=[0-9]*$'
# Null packets pad the file: 256 kB at once after the key frame (revision
# 33, as r31's live-2), then over time.
test "$(wc -c < "$work/live-2.ts")" -gt 262144
matches '^airplay_touch_summary=requests:4 bad:1 reports_sent:3 report_failures:0 keyframes:1 command_failures:0 responses:4 ok:4 first_touch_ms:[1-9][0-9]*$'
grep -qx "/start HTTP/1.0 200 OK|file=$work/live-2.ts" "$work/live-http.ts.app"
grep -qx '/touch?p=0,1,400,240 HTTP/1.0 200 OK|ok' "$work/live-http.ts.app"
# Revision 38: the direct player connected before /start: the 6 pictures
# since the last IDR, then the 6 the fake sends for the key frame; the
# app's view; closed at the end of the live window.
grep -qx '/view?on=1&x=57&y=68&w=686&h=412 HTTP/1.0 200 OK|ok' "$work/live-http.ts.app"
matches "^airplay_player=listening port:$player_port t_ms=[0-9]*\$"
matches '^airplay_player=connected n:1 catchup:6 waiting_idr:0 t_ms=[0-9]*$'
matches '^airplay_player=closed reason:end frames:12 dropped:0 t_ms=[0-9]*$'
matches '^airplay_player_summary=enabled:1 connects:1 refused:0 frames:12 catchup:6 dropped:0 resyncs:0 asked:0 views:1 view_requests:1 closes:1 bytes:[1-9][0-9]*$'
grep -qx 'frames:12 first_idr_with_sps:1 views:1 last_view:1,57,68,686,412' "$work/live-http.ts.player"
grep -q '^player=' "$work/carplay-info.txt"
grep -qx '/live.ts HTTP/1.0 404 Not Found|' "$work/live-http.ts.app"
cat > "$work/commands.expected" <<'EOF'
forceKeyFrame e5f7a68d-7b0f-4305-984b-974f677a150b
hidSendReport 2a2a2a2a 00019001f000010000000000
hidSendReport 2a2a2a2a 00009001f000010000000000
hidSendReport 2a2a2a2a 00010a00140001011603d601
EOF
cmp "$work/commands.expected" "$work/live-http.ts.commands"
grep -qx 'live=ended' "$work/carplay-info.txt"
grep -qx 'live_file=closed' "$work/carplay-info.txt"
grep -qx 'live_http=closed' "$work/carplay-info.txt"
matches '^airplay_tcp_summary=syns:1 syn_acks:1 established_ms:[1-9][0-9]* data_segments:13 acks_sent:14 out_of_order:1 resets:0 refused:0 send_failures:0 resent:0 bytes_in:3740 bytes_out:[1-9][0-9]*$'
has 'airplay_rtsp_summary=requests:9 responses:9 unanswered:0 encrypted_requests:4 bad_messages:0 decrypt_failures:0'
has 'airplay_session_summary=auth_setups:1 auth_setup_failures:0 info:1 setups:2 session_setups:1 stream_setups:1 other_answered:0'
# Revision 30: our commands (a key frame request, three touch reports) and
# the fake's four answers are on this channel too.
has 'airplay_event_summary=connected:yes requests:1 responses:1 decrypt_failures:0 bytes_in:442 bytes_out:1008 resets:0'
# The fake's clock is 1.5 s ahead and answers at once: offset 1495 to 1505 ms.
matches '^airplay_timing_summary=peer_port:yes requests_sent:[1-9][0-9]* responses:[1-9][0-9]* peer_requests:1 answered:1 rtt_min_us:[0-9]* rtt_max_us:[0-9]* offset_ms:1[45][0-9][0-9] bad:0 keep_alive:0$'
has 'airplay_pairing_summary=setup_state:6 verified:1 controllers:1 last:verify_m4_sent'
has 'usb_probe_result=airplay_touch_answered'
lacks 'NTP'
lacks 'media'
lacks 'iPhone OS'
lacks 'iPhone99'
lacks 'BEEF'
lacks '1234567890'
lacks '8861512672873105722'
for milestone in ncm_active carplay_start_session ncm_link_opened ncm_airplay_syn airplay_tcp_established airplay_request airplay_pair_setup airplay_pair_verify airplay_control_request airplay_auth_setup airplay_setup airplay_setup_session airplay_event airplay_timing airplay_info airplay_stream_setup airplay_screen airplay_screen_frame airplay_video airplay_live_start airplay_touch; do
    matches "^milestone=$milestone t_ms=[0-9]*\$"
done
lacks 'txtAirPlay'
lacks 'Fake'
lacks '0123456789ABCDEF'
lacks 'C0FFEE'
lacks 'AirPlay/950'
lacks '02:11:22'
lacks 'fe80::1'
private

run_ncm ncmnoconnect
test "$status" -eq 1
has 'ncm_neighbor=solicitations_for_head_unit:1 advertisements_sent:1 failures:0'
has 'ncm_tcp_syn_ports=none'
matches '^carplay_start_session=sent attempt=2 '
matches '^ncm_start_sessions=2 '
has 'usb_probe_result=ncm_traffic_no_connect'

# The iPhone answers only a start that follows the opened link: the probe
# starts once more three seconds after the link opened.
run_ncm ncmlate
test "$status" -eq 0
matches '^carplay_start_session=sent attempt=1 '
matches '^ncm_link=opened first_accepted_out t_ms=[0-9]*$'
matches '^carplay_start_session=sent attempt=2 '
matches '^ncm_start_sessions=2 '
has 'ncm_tcp_syn_ports=7000:1,7010:1,7020:1'
has 'usb_probe_result=airplay_touch_answered'

# Without an iMACAddress the probe falls back to 02:00:00:00:00:02, as
# DiPlay does; the fake then expects that identifier.
run_ncm nomac
test "$status" -eq 0
has 'ncm_host_mac=fallback reason=no_imac'
matches '^carplay_start_session=sent attempt=1 .* device_identifier=fallback '
has 'usb_probe_result=airplay_touch_answered'

# The iPhone completes the handshake but sends nothing.
run_ncm apnodata
test "$status" -eq 1
matches '^airplay_tcp=established t_ms=[0-9]*$'
lacks 'airplay_request='
matches '^airplay_tcp_summary=syns:1 syn_acks:1 established_ms:[1-9][0-9]* data_segments:0 acks_sent:0 '
has 'usb_probe_result=airplay_tcp_no_request'

# Paired by the first run: the fake goes straight to pair-verify with the
# controller the accessory saved, and the key it got in 0x4301.
run_ncm apverify
test "$status" -eq 0
matches '^airplay_identity=loaded controllers=[1-4]$'
lacks 'airplay_pairing=setup_'
matches '^airplay_pairing=verify_m4_sent '
matches '^airplay_control_request=received n:3 '
# This fake iPhone asks for keepAliveLowPower: the answer offers port 7012.
matches '^airplay_setup_session=answered bytes=[0-9]* timing_port=7011 event_port=7010 keep_alive=offered '
has 'usb_probe_result=airplay_touch_answered'

# The wrong setup code: the accessory refuses the SRP proof (error 2).
run_ncm apbadcode
test "$status" -eq 1
matches '^airplay_pairing=setup_proof_rejected '
lacks 'airplay_control='
has 'usb_probe_result=airplay_pairing_failed'

# A malformed /auth-setup (version 2) gets 400 Bad Request.
run_ncm apauthbad
test "$status" -eq 0
matches '^airplay_control_request=received n:6 .* method:POST path:/auth-setup '
matches '^airplay_auth_setup=failed reason=malformed t_ms=[0-9]*$'
lacks 'airplay_info='
has 'airplay_session_summary=auth_setups:0 auth_setup_failures:1 info:0 setups:0 session_setups:0 stream_setups:0 other_answered:0'
has 'usb_probe_result=airplay_auth_setup_failed'

# The session is set up but the iPhone asks for no stream: /feedback gets
# 200 with no body, and the run ends when the session listen runs out.
run_ncm apnostreams
test "$status" -eq 0
matches '^airplay_control_request=received n:9 .* method:POST path:/feedback '
has 'airplay_session_summary=auth_setups:1 auth_setup_failures:0 info:1 setups:1 session_setups:1 stream_setups:0 other_answered:1'
lacks 'airplay_setup_streams='
has 'airplay_screen_summary=set_up:0 connected:0 configs:0 frames:0 idr:0 bytes:0 max_frame:0 bad_frames:0 others:0 failed:0 first_to_last_ms:0 sender_span_ms:0 record:none'
has 'usb_probe_result=airplay_session_setup_answered'

# Revision 41: NCM reads that time out with half a block in keep those
# bytes; the stream joins them with the rest and the session goes as before.
SYNCPLAY_FAKE_NCM_PARTIAL=1
export SYNCPLAY_FAKE_NCM_PARTIAL
run_ncm pair
test "$status" -eq 0
matches '^usb_in_partial=reads:[1-9][0-9]* bytes:[1-9][0-9]* kept:[1-9][0-9]* rejected:0 full:0 ignored:0 suspect:0 disabled:0$'
matches '^usb_in_partial_event=transferred:[1-9][0-9]* length:32768 status:0x'
test "$(grep -c '^usb_in_partial_event=' "$work/out")" -le 8
matches '^ncm_stream=blocks:[1-9][0-9]* bad:0 resyncs:0 pads:0 skipped_bytes:0 overflows:0$'
matches '^ncm_summary=transfers:[1-9][0-9]* bad_blocks:0 frames:[1-9][0-9]* '
has 'ncm_tcp_syn_ports=7000:1,7010:1,7020:1'
matches '^usb_probe_result=airplay_'
# Revision 42 (r41 lost the car's connection): timeouts that claim bytes
# which do not start a block are refused, a whole buffer on a timeout is
# not believed, and kept reads that damage the stream turn the feature off
# after three; the session goes through each time.
SYNCPLAY_FAKE_NCM_PARTIAL=junk
run_ncm pair
test "$status" -eq 0
matches '^usb_in_partial=reads:[1-9][0-9]* bytes:[1-9][0-9]* kept:0 rejected:[1-9][0-9]* full:0 ignored:0 suspect:0 disabled:0$'
matches '^ncm_stream=blocks:[1-9][0-9]* bad:0 resyncs:0 pads:0 skipped_bytes:0 overflows:0$'
has 'ncm_tcp_syn_ports=7000:1,7010:1,7020:1'
matches '^usb_probe_result=airplay_'
SYNCPLAY_FAKE_NCM_PARTIAL=full
run_ncm pair
test "$status" -eq 0
matches '^usb_in_partial=reads:0 bytes:0 kept:0 rejected:0 full:[1-9][0-9]* ignored:0 suspect:0 disabled:0$'
matches '^usb_in_partial_event=transferred:32768 length:32768 status:0x'
matches '^ncm_stream=blocks:[1-9][0-9]* bad:0 resyncs:0 pads:0 skipped_bytes:0 overflows:0$'
matches '^usb_probe_result=airplay_'
SYNCPLAY_FAKE_NCM_PARTIAL=damage
run_ncm pair
test "$status" -eq 0
matches '^usb_in_partial=disabled reason:stream_damage kept:[1-9][0-9]*$'
matches '^usb_in_partial=reads:[1-9][0-9]* bytes:[1-9][0-9]* kept:[1-9][0-9]* rejected:[0-9]* full:0 ignored:[0-9]* suspect:[3-9] disabled:1$'
has 'ncm_tcp_syn_ports=7000:1,7010:1,7020:1'
matches '^usb_probe_result=airplay_'
# Revision 43 (r42's car run: no partial read, yet 46 resyncs): reads whose
# status cannot be read (QNX reported 0x06000000) are counted. Revision 44:
# counted only. Revision 45: kept again (r44 showed they are real blocks).
SYNCPLAY_FAKE_NCM_PARTIAL=nostatus
run_ncm pair
matches '^usb_in_reads=complete:[1-9][0-9]* timeout_empty:0 no_status:[1-9][0-9]* no_status_with_bytes:[1-9][0-9]* no_status_bytes:[1-9][0-9]* header_unreported:0 full:0$'
matches '^usb_in_nostatus_event=transferred:[1-9][0-9]* length:32768 status:0x06000000$'
test "$(grep -c '^usb_in_nostatus_event=' "$work/out")" -le 8
matches '^usb_in_partial=reads:[1-9][0-9]* bytes:[1-9][0-9]* kept:[1-9][0-9]* rejected:0 full:0 ignored:0 suspect:0 disabled:0$'
matches '^ncm_stream=blocks:[1-9][0-9]* bad:0 resyncs:0 pads:0 skipped_bytes:0 overflows:0$'
unset SYNCPLAY_FAKE_NCM_PARTIAL
# Revision 43: a screen segment that arrives after the one behind it (as
# after a lost read and its resend) is kept and handed over once the gap
# is filled; every picture still arrives.
SYNCPLAY_FAKE_SCREEN_SWAP=1
export SYNCPLAY_FAKE_SCREEN_SWAP
run_ncm pair
test "$status" -eq 0
matches '^airplay_screen_tcp_summary=segments:[1-9][0-9]* out_of_order:1 kept:1 filled:1 filled_bytes:[1-9][0-9]* dropped:0 duplicates:0 max_kept:1 left:0 acks_sent:[1-9][0-9]* bytes_in:[1-9][0-9]* event_out_of_order:0$'
matches '^airplay_screen_summary=set_up:1 connected:1 configs:1 frames:18 idr:3 bytes:6560 max_frame:2133 bad_frames:0 '
matches '^usb_probe_result=airplay_'
unset SYNCPLAY_FAKE_SCREEN_SWAP

# The iPhone never takes a frame: ten announcement rounds, then nothing.
run_ncm ncmnak
test "$status" -eq 1
lacks 'ncm_link=opened'
lacks 'attempt=2'
matches '^ncm_out=attempts:31 accepted:0 refused:31 announcement_rounds:10 link_opened_ms:0$'
matches '^ncm_start_sessions=1 '
has 'usb_probe_result=ncm_silent'

run_ncm ncmsilent
test "$status" -eq 1
matches '^carplay_start_session=sent '
matches '^ncm_summary=transfers:0 bad_blocks:0 frames:0 '
matches '^ncm_link=opened first_accepted_out '
matches '^ncm_start_sessions=2 '
has 'usb_probe_result=ncm_silent'

run_ncm noavail
test "$status" -eq 1
lacks 'carplay_start_session='
lacks 'ncm=active'
lacks 'usbmux_check='
has 'usb_probe_result=carplay_control_no_availability'

# Revision 22: when a step stops USBMUX, the probe names the step, stops
# the activation, and tries releasing NCM, then reopening the USBMUX pipes.
run_ncm ncmbreak
test "$status" -eq 1
matches '^usbmux_check=alive step=attach_control '
matches '^usbmux_check=dead step=select_alternate '
has 'ncm=stopped_after step=select_alternate'
matches '^usbmux_check=dead step=after_ncm_release '
matches '^usbmux_pipes=opened route=reopen_after_ncm '
matches '^usbmux_check=alive step=after_usbmux_reopen '
lacks 'step=open_pipes'
lacks 'carplay_start_session='
has 'usbmux_checks=6 dead:2 broken_step=select_alternate recovered_by=usbmux_reopen'
has 'usb_probe_result=ncm_breaks_usbmux'

run_ncm ncmbreakread
test "$status" -eq 1
matches '^usbmux_check=alive step=open_pipes '
matches '^usbmux_check=dead step=ncm_read '
matches '^usbmux_check=alive step=after_usbmux_reopen '
has 'usbmux_checks=8 dead:2 broken_step=ncm_read recovered_by=usbmux_reopen'
has 'usb_probe_result=ncm_breaks_usbmux'

rm -f "$record"
run_ncm pair "$work/legacy"
test "$status" -eq 0
matches '^carkit_tls=established version=TLSv1 '
# No app connects in this build: the live file is the result.
has 'usb_probe_result=airplay_live_file_written'

# The watchdog stops a probe that is still waiting and keeps the lines
# already written, as when the drive is removed early on the vehicle.
"$cc" -std=c99 -Wall -Wextra -Werror -pedantic ${SYNCPLAY_FIXTURE_CFLAGS:-} \
    -I"$root/tests/fake-usbdi" -I"$root/core" -D_POSIX_C_SOURCE=200809L \
    -DSYNCPLAY_USB_INSERTION_WAIT_SECONDS=5 -DSYNCPLAY_USB_WATCHDOG_SECONDS=1 \
    "$root/diagnostics/usb-host-probe.c" "$root/tests/fake-usbdi.c" "$root/core/usbmux.c" \
    "$root/core/lockdown-pair.c" "$root/core/lockdown-tls.c" "$root/core/iap2-link.c" "$root/core/iap2-link-frame.c" "$root/core/iap2-control.c" "$root/core/identity-loader.c" "$root/core/local-identity-provider.c" "$root/core/accessory-auth.c" "$root/core/ncm.c" "$root/core/airplay-crypto.c" "$root/core/airplay-pairing.c" "$root/core/bplist.c" "$root/core/airplay-receiver.c" "$root/core/airplay-screen.c" "$root/core/mp4-writer.c" "$root/core/mpegts.c" "$root/tests/h264-sample.c" "$root/tests/airplay-controller.c" -lssl -lcrypto -lpthread -o "$work/watchdog"
status=0
SYNCPLAY_FAKE_USB=none "$work/watchdog" --carplay-request > "$work/out" || status=$?
test "$status" -eq 3
has 'usbd_connect=ok'
has 'usb_probe_result=watchdog_timeout'

status=0
"$work/probe" --bogus > "$work/out" 2>/dev/null || status=$?
test "$status" -eq 2
echo 'USB host probe fixture passed inventory, accepted, rejected, silent, absent, busy, transient-busy and callback-less and late-plug scenarios, milestones, configuration selection, USBMUX and lockdown, lockdown pairing, the TLS session and carkit service (TLS 1.3 and 1.0), the wired iAP2 link, identification, MFi authentication, the control bring-up, the NCM network, the AirPlay TCP endpoint and pipe release order, AirPlay pairing and the encrypted control channel, /auth-setup, /info, the session SETUP with its event channel and timing exchange, the screen stream and its MP4 recording, the live file with its control server, touch reports on the event channel, and the watchdog.'
