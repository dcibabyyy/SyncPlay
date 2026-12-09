#!/usr/bin/env bash
set -euo pipefail

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
source "$toolchain_dir/qnx-compiler.sh"
configure_qnx_compiler

printf 'Candidate APIM: %s / %s, SYNC %s\n' "$apim_assembly" "$apim_hardware" "$apim_sync_build"
printf 'Compiler target: %s\n' "$qnx_compiler_target"
printf 'Sysroot: %s\n' "$qnx_sysroot"
staging=$(mktemp -d)
trap 'rm -f -- "$staging/check.c" "$staging/check.o"; rmdir -- "$staging"' EXIT
cat > "$staging/check.c" <<'EOF'
#include <stdio.h>
#include <sys/socket.h>
#if !defined(__QNXNTO__) || !defined(__arm__)
#error Expected an ARM QNX Neutrino compiler
#endif
EOF
printf 'Checking target macros and compiling portable sources against QNX headers.\n'
for source in "$staging/check.c" \
    "$toolchain_dir/../core/accessory-auth.c" "$toolchain_dir/../core/iap2-link-frame.c" \
    "$toolchain_dir/../core/iap2-link.c" "$toolchain_dir/../core/usbmux.c" "$toolchain_dir/../core/local-identity-provider.c" \
    "$toolchain_dir/../platform/posix/lan-listener.c" "$toolchain_dir/../platform/posix/http-link-probe.c" \
    "$toolchain_dir/../diagnostics/socket-probe.c"; do
    "${qnx_compile[@]}" -D_QNX_SOURCE -c "$source" -o "$staging/check.o"
done
