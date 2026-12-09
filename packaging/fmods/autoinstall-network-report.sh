#!/bin/sh
set -u

script_dir=${0%/*}
report="$script_dir/../SyncPlay-network-report.txt"
status_file=/fs/tmpfs/status

show_status() {
    printf '%s\n' "$1"
    if [ -d "${status_file%/*}" ]; then
        printf '%s\n' "$1" 2>/dev/null > "$status_file" || :
    fi
}

show_status 'DEV SyncPlay - Network Report'
sleep 2
if ! (
    printf '%s\n' 'SyncPlay Network Report started.'
    sh "$script_dir/collect.sh" --network
) > "$report" 2>&1; then
    sync
    show_status 'SyncPlay: report stopped. Remove USB and check the report.'
    exit 1
fi
sync
show_status 'SyncPlay: network report saved. Remove USB.'
