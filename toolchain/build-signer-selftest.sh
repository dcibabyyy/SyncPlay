#!/usr/bin/env bash
set -euo pipefail

# Builds the synthetic signer self-test for QNX 6.5 ARMv7. The local identity
# provider and its OpenSSL dependency are linked statically from the SDK's
# libcrypto.a, because the APIM inventory did not show a shared libcrypto. The
# executable generates a throwaway P-256 key at run time and reads no files.
# The SDK's rand_egd.o references socket/connect, so it also links libsocket.so.3,
# which the APIM inventory confirmed.

if [[ $# -ne 1 || -z $1 ]]; then
    printf 'Usage: bash toolchain/build-signer-selftest.sh /path/to/output-directory\n' >&2
    exit 2
fi

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source_dir=$(cd -- "$toolchain_dir/.." && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
source "$toolchain_dir/qnx-compiler.sh"
bash "$toolchain_dir/verify-qnx.sh"
configure_qnx_compiler

libcrypto=${SYNCPLAY_QNX_LIBCRYPTO:-}
if [[ -z $libcrypto ]]; then
    for candidate in "$qnx_sysroot/armle-v7/usr/lib/libcrypto.a" \
                     "$qnx_sysroot/../armle-v7/usr/lib/libcrypto.a" \
                     "${QNX_TARGET:-/nonexistent}/armle-v7/usr/lib/libcrypto.a"; do
        if [[ -f $candidate ]]; then
            libcrypto=$candidate
            break
        fi
    done
fi
if [[ -z $libcrypto || ! -f $libcrypto ]]; then
    printf 'Missing the SDK armle-v7 libcrypto.a. Set SYNCPLAY_QNX_LIBCRYPTO.\n' >&2
    exit 1
fi

mkdir -p -- "$1"
output_dir=$(cd -- "$1" && pwd)
binary=syncplay-qnx-signer-selftest
staging=$(mktemp -d "$output_dir/.syncplay-signer.XXXXXX")
cleanup() {
    rm -f -- "$staging/$binary" "$staging/$binary.elf.txt"
    rmdir -- "$staging"
}
trap cleanup EXIT

"${qnx_compile[@]}" -pedantic -D_QNX_SOURCE -Os -I"$source_dir/core" \
    "$source_dir/core/accessory-auth.c" \
    "$source_dir/core/local-identity-provider.c" \
    "$source_dir/tests/signer-selftest.c" \
    "$libcrypto" -lsocket -o "$staging/$binary"

(
    cd -- "$staging"
    bash "$toolchain_dir/inspect-elf.sh" "$binary" > "$binary.elf.txt"
    if grep -Eq 'NEEDED.*libcrypto' "$binary.elf.txt"; then
        printf 'The self-test must not need a shared libcrypto on the APIM.\n' >&2
        exit 1
    fi
)
mv -- "$staging/$binary.elf.txt" "$staging/$binary" "$output_dir/"
printf '%s\n' "$output_dir/$binary"
