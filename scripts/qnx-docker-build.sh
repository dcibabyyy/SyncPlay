#!/bin/sh
# Stage an allowlist of SyncPlay sources (LF line endings) and run a command
# in the local network-disabled QNX 6.5 ARMv7 build image. Outputs land in
# the directory given as the first argument (mounted at /out).
#
# Usage (Git Bash on Windows, Docker Desktop running):
#   sh scripts/qnx-docker-build.sh OUTPUT_DIR 'bash /src/toolchain/build-usb-host-probe.sh /out'
#   sh scripts/qnx-docker-build.sh OUTPUT_DIR 'bash /src/toolchain/build-signer-selftest.sh /out'
#
# The image syncplay-qnx65-gcc85:9591788 was built from Luka-dev's toolchain
# commit 95917883440213f3b96b67cd5795df0f9d16afd4 (see docs/QNX_TOOLCHAIN.md).
set -eu

if [ $# -ne 2 ]; then
    echo 'Usage: sh scripts/qnx-docker-build.sh OUTPUT_DIR CONTAINER_COMMAND' >&2
    exit 2
fi
root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
out=$(CDPATH='' cd "$1" && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

cd "$root"
for f in core/accessory-auth.c core/accessory-auth.h core/local-identity-provider.c \
    core/local-identity-provider.h core/iap2-link-frame.c core/iap2-link-frame.h \
    core/iap2-link.c core/iap2-link.h core/iap2-control.c core/iap2-control.h core/identity-loader.c core/identity-loader.h core/ncm.c core/ncm.h core/airplay-crypto.c core/airplay-crypto.h core/airplay-pairing.c core/airplay-pairing.h core/bplist.c core/bplist.h core/airplay-receiver.c core/airplay-receiver.h core/airplay-screen.c core/airplay-screen.h core/mp4-writer.c core/mp4-writer.h core/mpegts.c core/mpegts.h core/usbmux.c core/usbmux.h core/lockdown-pair.c core/lockdown-pair.h core/lockdown-tls.c core/lockdown-tls.h \
    tests/signer-selftest.c tests/iap2-link-fixture.c tests/iap2-link-frame-fixture.c \
    platform/posix/lan-listener.c platform/posix/lan-listener.h platform/posix/http-link-probe.c \
    diagnostics/socket-probe.c diagnostics/elf-api-probe.c diagnostics/usb-host-probe.c \
    diagnostics/dce-test.c diagnostics/dce-api.h diagnostics/screen-api.h third_party/ti-xdais/ti/xdais/xdas.h \
    third_party/ti-xdais/ti/xdais/ialg.h third_party/ti-xdais/ti/xdais/dm/xdm.h \
    third_party/ti-xdais/ti/xdais/dm/ivideo.h third_party/ti-xdais/ti/xdais/dm/ividdec3.h \
    toolchain/qnx-compiler.sh toolchain/verify-qnx.sh toolchain/inspect-elf.sh \
    toolchain/targets/edge-2016-g-series.sh toolchain/build-signer-selftest.sh \
    toolchain/build-usb-host-probe.sh toolchain/build-network-probes.sh; do
    [ -f "$f" ] || continue
    mkdir -p "$stage/$(dirname "$f")"
    tr -d '\r' < "$f" > "$stage/$f"
done

# Docker Desktop on Windows needs Windows paths for bind mounts.
to_host() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s\n' "$1"; fi
}
MSYS_NO_PATHCONV=1 docker run --rm --network none \
    -v "$(to_host "$stage"):/src:ro" -v "$(to_host "$out"):/out" \
    -e SYNCPLAY_QNX_CC=/opt/qnx650/host/linux/x86/usr/bin/arm-unknown-nto-qnx6.5.0eabi-gcc \
    syncplay-qnx65-gcc85:9591788 \
    bash -c "export PATH=/opt/qnx650/host/linux/x86/usr/bin:\$PATH; $2"
