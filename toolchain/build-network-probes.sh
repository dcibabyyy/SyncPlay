#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 || -z $1 ]]; then
    printf 'Usage: bash toolchain/build-network-probes.sh /path/to/output-directory\n' >&2
    exit 2
fi

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
source "$toolchain_dir/qnx-compiler.sh"
bash "$toolchain_dir/verify-qnx.sh"
configure_qnx_compiler

mkdir -p -- "$1"
output_dir=$(cd -- "$1" && pwd)
staging=$(mktemp -d "$output_dir/.syncplay-network.XXXXXX")
probes=(syncplay-qnx-socket-probe syncplay-qnx-http-link syncplay-qnx-elf-api-probe)
cleanup() {
    local binary
    for binary in "${probes[@]}"; do
        rm -f -- "$staging/$binary" "$staging/$binary.elf.txt"
    done
    rmdir -- "$staging"
}
trap cleanup EXIT

"${qnx_compile[@]}" -D_QNX_SOURCE -Os \
    "$toolchain_dir/../diagnostics/socket-probe.c" -lsocket -o "$staging/syncplay-qnx-socket-probe"
"${qnx_compile[@]}" -D_QNX_SOURCE -Os \
    "$toolchain_dir/../platform/posix/http-link-probe.c" "$toolchain_dir/../platform/posix/lan-listener.c" \
    -lsocket -o "$staging/syncplay-qnx-http-link"

"${qnx_compile[@]}" -D_QNX_SOURCE -Os \
    "$toolchain_dir/../diagnostics/elf-api-probe.c" -o "$staging/syncplay-qnx-elf-api-probe"

(
    cd -- "$staging"
    for binary in "${probes[@]}"; do
        bash "$toolchain_dir/inspect-elf.sh" "$binary" > "$binary.elf.txt"
    done
)
for binary in "${probes[@]}"; do
    mv -- "$staging/$binary.elf.txt" "$staging/$binary" "$output_dir/"
    printf '%s\n' "$output_dir/$binary"
done
