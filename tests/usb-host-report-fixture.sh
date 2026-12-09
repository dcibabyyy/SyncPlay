#!/bin/sh
# Host simulation of packaging/fmods/autoinstall-usb-host-report.sh with
# synthetic QNX command responses. Checks parsing, redaction and refusal.
set -eu

root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/usb/SyncMyMod"
cp "$root/packaging/fmods/autoinstall-usb-host-report.sh" "$work/usb/SyncMyMod/autoinstall.sh"
report="$work/usb/SyncPlay-usb-host-report.txt"

cat > "$work/rules.cfg" <<'EOF'
# synthetic rules
device(0x05ac, 0x12a8) { driver"mm-ipod -d iap2 -t usbhost"; }
device(0x05ac, 0x12a8, config=6) { carplay ncm usbmux }
EOF

cat > "$work/bin/uname" <<'EOF'
#!/bin/sh
echo "${SYNCPLAY_FIXTURE_OS:-QNX}"
EOF
cat > "$work/bin/pidin" <<EOF
#!/bin/sh
case "\$*" in
    *"-p io-usb -F %a"*) echo 4100 ;;
    *"-p usblauncher -F %a"*) echo 4200 ;;
    *"-p usblauncher -F %A"*) echo "usblauncher -c $work/rules.cfg -S secret-arg" ;;
    *"-p mm-ipod -F %a"*) exit 1 ;;
    *) exit 1 ;;
esac
EOF
cat > "$work/bin/usb" <<'EOF'
#!/bin/sh
if [ "${SYNCPLAY_FIXTURE_USB:-}" = unknown ]; then
    printf 'Bus Number: 1\nSomething Else: value\n'
    exit 0
fi
cat <<'LIST'
USB 0 (EHCI) v1.10, v1.01 DDK, v1.01 HCD
Device Address             : 1
Upstream Host Controller   : 0
Vendor                     : 0x0424 (Microchip)
Product                    : 0x2514 (USB2514B)
Class                      : 0x09 (Hub)
Device Address             : 2
Vendor                     : 0x05ac (Apple Inc.)
Product                    : 0x12a8 (iPhone)
Serial Number              : 00008101SECRETSERIAL
Class                      : 0x00 (Independent per interface)
Configurations             : 4
  Configuration            : 1 (PTP)
    Interface              : 0 / 0
      Class                : 0x06 (Image)
      Subclass             : 0x01
      Protocol             : 0x01
  Configuration            : 4 (PTP + Apple Mobile Device)
    Interface              : 1 / 0
      Class                : 0xff (Vendor-specific)
      Subclass             : 0xfe
      Protocol             : 0x02
    Interface              : 2 / 0
      Class                : 0xff (Vendor-specific)
      Subclass             : 0xf0
      Protocol             : 0x00
LIST
EOF
chmod +x "$work/bin/uname" "$work/bin/pidin" "$work/bin/usb"

PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
grep -qx 'SyncPlay USB Host Report' "$report"
grep -qx 'result=completed' "$report"
grep -qx 'io_usb_process=running' "$report"
grep -qx 'usblauncher_process=running' "$report"
grep -qx 'mm_ipod_process=not_observed' "$report"
grep -qx 'usblauncher_rules=readable' "$report"
grep -qx 'usblauncher_rule_apple_lines=2' "$report"
grep -qx 'usblauncher_rule_carplay_lines=1' "$report"
grep -qx 'usblauncher_rule_usbmux_lines=1' "$report"
grep -qx 'usblauncher_rule_ipod_lines=1' "$report"
grep -qx 'usb_utility=found' "$report"
grep -qx 'usb_query=completed' "$report"
grep -qx 'usb_devices_recognized=yes' "$report"
grep -qx 'apple_devices=1' "$report"
grep -qx 'apple_device_product=0x12a8' "$report"
grep -qx 'apple_device_configurations=4' "$report"
grep -qx 'apple_interface=cfg1/if0 0x06/0x01/0x01' "$report"
grep -qx 'apple_interface=cfg4/if1 0xff/0xfe/0x02' "$report"
grep -qx 'apple_interface=cfg4/if2 0xff/0xf0/0x00' "$report"
grep -qx 'hub_vid_pid=0x0424:0x2514' "$report"
if grep -Eq 'SECRET|secret|rules\.cfg|iPhone|Apple Inc|Microchip' "$report"; then
    echo 'USB host report leaked a serial, argument, path or name.' >&2
    exit 1
fi

SYNCPLAY_FIXTURE_USB=unknown PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null
grep -qx 'usb_devices_recognized=no' "$report"
grep -qx 'usb_field_name=Bus Number' "$report"
grep -qx 'apple_devices=0' "$report"

status=0
SYNCPLAY_FIXTURE_OS=Linux PATH="$work/bin:$PATH" sh "$work/usb/SyncMyMod/autoinstall.sh" >/dev/null || status=$?
grep -qx 'result=requires_qnx' "$report"

echo 'USB host report fixture passed parsing, redaction, unknown-format and refusal checks.'
