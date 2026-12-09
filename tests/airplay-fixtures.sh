#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build and run the AirPlay unit fixtures (crypto, pairing, receiver) on the
# host with OpenSSL 3, optimised with -Wconversion and under ASan/UBSan.
# The AES legacy path (AES_encrypt, as with the QNX SDK's OpenSSL 0.9.8m) is
# built and run too. Python's plistlib, when present, reads the plists the
# receiver fixture writes (tests/airplay-plist-check.py); set AIRPLAY_PLIST_OUT
# to a directory to keep them for a Python elsewhere.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc=${CC:-cc}
base="-std=c99 -Wall -Wextra -Werror -pedantic -I$root/core -I$root/tests"

for flags in "-O2 -Wconversion" "-g -fsanitize=address,undefined -fno-sanitize-recover=all"; do
    # shellcheck disable=SC2086
    $cc $base $flags "$root/core/airplay-crypto.c" "$root/tests/airplay-crypto-fixture.c" \
        -lcrypto -o "$work/crypto"
    "$work/crypto"
    # shellcheck disable=SC2086
    $cc $base $flags -Wno-deprecated-declarations "$root/core/airplay-crypto.c" \
        "$root/core/airplay-pairing.c" "$root/tests/airplay-controller.c" \
        "$root/tests/airplay-pairing-fixture.c" -lcrypto -o "$work/pairing"
    "$work/pairing"
    for aes in "" "-DSYNCPLAY_OPENSSL_LEGACY_AES"; do
        # shellcheck disable=SC2086
        $cc $base $flags $aes -Wno-deprecated-declarations "$root/core/airplay-crypto.c" \
            "$root/core/bplist.c" "$root/core/airplay-receiver.c" "$root/core/accessory-auth.c" \
            "$root/core/local-identity-provider.c" "$root/tests/airplay-controller.c" \
            "$root/tests/airplay-receiver-fixture.c" -lcrypto -o "$work/receiver"
        "$work/receiver" "$work/sample.plist" "$work/info.plist" "$work/setup.plist"
    done
    # shellcheck disable=SC2086
    $cc $base $flags -Wno-deprecated-declarations "$root/core/airplay-crypto.c" \
        "$root/core/airplay-screen.c" "$root/core/mp4-writer.c" "$root/tests/h264-sample.c" \
        "$root/tests/airplay-controller.c" "$root/tests/airplay-screen-fixture.c" -lcrypto \
        -o "$work/screen"
    (cd "$work" && "$work/screen" "$root/tests/fixtures/screen-sample.h264" "$work/screen.mp4")
    # shellcheck disable=SC2086
    $cc $base $flags "$root/core/airplay-screen.c" "$root/core/airplay-crypto.c"         "$root/core/mpegts.c" "$root/tests/h264-sample.c" "$root/tests/mpegts-fixture.c"         -lcrypto -o "$work/mpegts"
    "$work/mpegts" "$root/tests/fixtures/screen-sample.h264" "$work/screen.ts"
done

# The MP4 must decode to the same pictures as the clip (revision 28).
if command -v ffmpeg >/dev/null 2>&1; then
    ffmpeg -hide_banner -loglevel error -i "$root/tests/fixtures/screen-sample.h264" \
        -f framecrc - | grep -v '^#' | awk -F, '{print $6}' > "$work/clip.crc"
    ffmpeg -hide_banner -loglevel error -i "$work/screen.mp4" -f framecrc - |
        grep -v '^#' | awk -F, '{print $6}' > "$work/mp4.crc"
    test "$(wc -l < "$work/clip.crc")" -eq 12
    cmp "$work/clip.crc" "$work/mp4.crc"
    ffmpeg -hide_banner -loglevel error -i "$work/screen.mp4" -f null - 2> "$work/mp4.err"
    test ! -s "$work/mp4.err"
    echo "screen MP4 decodes to the clip's 12 pictures"
    # Revision 29: so must the transport stream.
    ffmpeg -hide_banner -loglevel error -i "$work/screen.ts" -f framecrc - |
        grep -v '^#' | awk -F, '{print $6}' > "$work/ts.crc"
    cmp "$work/clip.crc" "$work/ts.crc"
    ffmpeg -hide_banner -loglevel error -i "$work/screen.ts" -f null - 2> "$work/ts.err"
    test ! -s "$work/ts.err"
    echo "screen transport stream decodes to the clip's 12 pictures"
else
    echo "ffmpeg missing: the screen MP4 decode check skipped"
fi

if [ -n "${AIRPLAY_PLIST_OUT:-}" ]; then
    cp "$work/sample.plist" "$work/info.plist" "$work/setup.plist" "$work/setup.plist.streams" \
        "$AIRPLAY_PLIST_OUT/"
fi
if command -v python3 >/dev/null 2>&1; then
    python3 "$root/tests/airplay-plist-check.py" "$work/sample.plist" "$work/info.plist" \
        "$work/setup.plist"
else
    echo "python3 missing: run tests/airplay-plist-check.py on the plists in AIRPLAY_PLIST_OUT"
fi
echo "airplay fixtures passed"
