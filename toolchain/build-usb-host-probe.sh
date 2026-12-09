#!/usr/bin/env bash
set -euo pipefail

# Builds the QNX 6.5 ARMv7 USB host probe. The USB client library is linked
# statically from the SDK's libusbdi.a, because the APIM report did not find
# a shared libusbdi at the checked paths. Since revision 13 the probe also
# pairs with lockdownd, so it links the SDK's static libcrypto.a (OpenSSL
# 0.9.8m) too; its rand_egd.o needs libsocket.so.3, which the APIM has.
# Revision 15 adds the SDK's static libssl.a (TLS 1.0) for lockdown TLS.

if [[ $# -ne 1 || -z $1 ]]; then
    printf 'Usage: bash toolchain/build-usb-host-probe.sh /path/to/output-directory\n' >&2
    exit 2
fi

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source_dir=$(cd -- "$toolchain_dir/.." && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
source "$toolchain_dir/qnx-compiler.sh"
bash "$toolchain_dir/verify-qnx.sh"
configure_qnx_compiler

libusbdi=${SYNCPLAY_QNX_LIBUSBDI:-}
if [[ -z $libusbdi ]]; then
    for candidate in "$qnx_sysroot/armle-v7/lib/libusbdi.a" \
                     "${QNX_TARGET:-/nonexistent}/armle-v7/lib/libusbdi.a"; do
        if [[ -f $candidate ]]; then
            libusbdi=$candidate
            break
        fi
    done
fi
if [[ -z $libusbdi || ! -f $libusbdi ]]; then
    printf 'Missing the SDK armle-v7 libusbdi.a. Set SYNCPLAY_QNX_LIBUSBDI.\n' >&2
    exit 1
fi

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
binary=syncplay-qnx-usb-host-probe
staging=$(mktemp -d "$output_dir/.syncplay-usb.XXXXXX")
cleanup() {
    rm -f -- "$staging/$binary" "$staging/$binary.elf.txt" "$staging/syncplay-qnx-dce-test" \
        "$staging/syncplay-qnx-dce-test.elf.txt"
    rmdir -- "$staging"
}
trap cleanup EXIT

"${qnx_compile[@]}" -D_QNX_SOURCE -Os -I"$source_dir/core" \
    "$source_dir/diagnostics/usb-host-probe.c" "$source_dir/core/usbmux.c" \
    "$source_dir/core/lockdown-pair.c" "$source_dir/core/lockdown-tls.c" \
    "$source_dir/core/iap2-link.c" "$source_dir/core/iap2-link-frame.c" "$source_dir/core/iap2-control.c" \
    "$source_dir/core/identity-loader.c" "$source_dir/core/local-identity-provider.c" \
    "$source_dir/core/accessory-auth.c" "$source_dir/core/ncm.c" "$source_dir/core/airplay-crypto.c" "$source_dir/core/airplay-pairing.c" "$source_dir/core/bplist.c" "$source_dir/core/airplay-receiver.c" "$source_dir/core/airplay-screen.c" "$source_dir/core/mp4-writer.c" "$source_dir/core/mpegts.c" "$libusbdi" \
    "${libcrypto%/libcrypto.a}/libssl.a" "$libcrypto" -lsocket -o "$staging/$binary"

(
    cd -- "$staging"
    bash "$toolchain_dir/inspect-elf.sh" "$binary" > "$binary.elf.txt"
    if grep -Eq 'NEEDED.*(libusbdi|libcrypto|libssl)' "$binary.elf.txt"; then
        printf 'The probe must not need a shared libusbdi or OpenSSL on the APIM.\n' >&2
        exit 1
    fi
)
mv -- "$staging/$binary.elf.txt" "$staging/$binary" "$output_dir/"

# Revision 35: the direct decoder test (TI DCE through dlopen; no link-time
# dependency on the APIM's libdce).
dce_binary=syncplay-qnx-dce-test
# Revision 41: the tone test takes its structure layouts from the SDK's own
# <sys/asoundlib.h>; libasound is loaded with dlopen like the others.
"${qnx_compile[@]}" -D_QNX_SOURCE -DSYNCPLAY_SDK_ASOUND -Os -I"$source_dir/diagnostics" \
    -I"$source_dir/third_party/ti-xdais" "$source_dir/diagnostics/dce-test.c" -lsocket \
    -o "$staging/$dce_binary"
(
    cd -- "$staging"
    bash "$toolchain_dir/inspect-elf.sh" "$dce_binary" > "$dce_binary.elf.txt"
    if grep -Eq 'NEEDED.*(libdce|libscreen|libasound)' "$dce_binary.elf.txt"; then
        printf 'The decoder test must load libdce, libscreen and libasound with dlopen.\n' >&2
        exit 1
    fi
)
mv -- "$staging/$dce_binary.elf.txt" "$staging/$dce_binary" "$output_dir/"
printf '%s\n' "$output_dir/$dce_binary"
printf '%s\n' "$output_dir/$binary"
