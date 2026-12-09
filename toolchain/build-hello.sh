#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 || -z $1 ]]; then
    printf 'Usage: bash toolchain/build-hello.sh /path/to/output-directory\n' >&2
    exit 2
fi

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
source "$toolchain_dir/qnx-compiler.sh"
bash "$toolchain_dir/verify-qnx.sh"
configure_qnx_compiler

mkdir -p -- "$1"
output_dir=$(cd -- "$1" && pwd)
staging=$(mktemp -d "$output_dir/.syncplay-hello.XXXXXX")
trap 'rm -f -- "$staging/syncplay-qnx-hello" "$staging/syncplay-qnx-hello.elf.txt"; rmdir -- "$staging"' EXIT

"${qnx_compile[@]}" -Os \
    "$toolchain_dir/../platform/qnx/hello.c" -o "$staging/syncplay-qnx-hello"

(
    cd -- "$staging"
    bash "$toolchain_dir/inspect-elf.sh" syncplay-qnx-hello | tee syncplay-qnx-hello.elf.txt
)
mv -- "$staging/syncplay-qnx-hello.elf.txt" "$output_dir/syncplay-qnx-hello.elf.txt"
mv -- "$staging/syncplay-qnx-hello" "$output_dir/syncplay-qnx-hello"
