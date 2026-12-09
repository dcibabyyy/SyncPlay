#!/bin/sh

# Source the production collector with synthetic implementations of QNX commands.
case "$#" in
    0) set -- --json ;;
    1) ;;
    *) exit 2 ;;
esac

PATH="/syncplay-fixture-launcher:$PATH"
export PATH
if [ "${SYNCPLAY_FIXTURE_NO_AWK:-0}" = 1 ]; then
    command() { return 1; }
fi

uname() {
    case "$PATH" in
        /syncplay-fixture-launcher:*) ;;
        *) return 2 ;;
    esac
    case "$1" in
        -s) printf '%s\n' QNX ;;
        -r) printf '%s\n' 6.5.0 ;;
        -p) printf '%s\n' armle-v7 ;;
        *) exit 2 ;;
    esac
}

getconf() { printf '%s\n' 2; }
df() {
    printf '%s\n' 'Filesystem 1024-blocks Used Available Capacity Mounted on' \
        '/private-mount 1048576 1000 1047576 1% /private-path'
}
ifconfig() {
    case "$1" in
        -l) printf '%s\n' 'lo0 wlan0 secret-network' ;;
        -a) printf '%s\n' 'en0: flags=1' '    inet 10.5.6.7' \
            'wlan0: flags=1' '    inet 172.20.10.2' '    inet6 fe80::ffff' ;;
        *) exit 2 ;;
    esac
}
pidin() {
    case "$1" in
        info) printf '%s\n' 'Node: secret-host' 'FreeMem: 128M/512M' ;;
        -F)
            case "$2" in
                '%80n')
                    printf '%s\n' '/proc/boot/io-pkt-v4-hc' '/usr/sbin/io-audio' '/fs/mp/bin/BtStack' \
                        '/usr/sbin/devc-seromap_hci-pasa' '/private-service'
                    ;;
                '%N')
                    printf '%s\n' '/proc/boot/io-pkt-v4-hc' '/usr/sbin/io-audio' '/usr/sbin/btmanager' \
                        'c-seromap_hci-pasa' '/private-service'
                    ;;
                *) return 2 ;;
            esac
            ;;
        *) exit 2 ;;
    esac
}

. "$(dirname "$0")/../diagnostics/collect.sh"
