#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 || ! -f $1 ]]; then
    printf 'Usage: bash toolchain/inspect-elf.sh /path/to/qnx-executable\n' >&2
    exit 2
fi

toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
readelf=${SYNCPLAY_QNX_READELF:-${target}-readelf}
if [[ -z ${SYNCPLAY_QNX_READELF:-} ]] && ! command -v "$readelf" >/dev/null; then
    readelf=readelf
fi
if ! command -v "$readelf" >/dev/null; then
    printf 'Install GNU readelf in the development environment or set SYNCPLAY_QNX_READELF.\n' >&2
    exit 1
fi

binary=$1
export LC_ALL=C
# Recent readelf versions can reject the shorter QNX note in legacy images.
report=$("$readelf" --wide --file-header --program-headers --dynamic --arch-specific -- "$binary")
printf '%s\n' "$report"
printf '\nCandidate APIM: %s / %s, SYNC %s\n' "$apim_assembly" "$apim_hardware" "$apim_sync_build"
printf '\nExecutable size: %s bytes\n' "$(wc -c < "$binary")"
printf 'SHA-256: '
sha256sum -- "$binary"

if ! grep -Eq 'Class:[[:space:]]+ELF32' <<< "$report" ||
   ! grep -Eq 'Data:.*little endian' <<< "$report" ||
   ! grep -Eq 'Machine:[[:space:]]+ARM[[:space:]]*$' <<< "$report" ||
   ! grep -Eq 'Flags:.*Version5 EABI' <<< "$report" ||
   ! grep -Fq '[Requesting program interpreter: /usr/lib/ldqnx.so.2]' <<< "$report" ||
   grep -Eq 'Flags:.*hard-float ABI|Tag_ABI_VFP_args:[[:space:]]+VFP registers' <<< "$report"; then
    printf '\nELF check failed for the candidate QNX ARM EABI5 profile.\n' >&2
    exit 1
fi

printf '\nCandidate QNX ARM EABI5 profile matched. Review ISA attributes and NEEDED entries against the APIM inventory.\n'
