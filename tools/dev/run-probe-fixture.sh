#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Run the USB host probe fixture on Linux or WSL:
#   sh tools/dev/run-probe-fixture.sh plain
# plain is enough for most revisions; san (ASan/UBSan) and tsan for
# threading or memory changes. The fixture takes about 10 to 15 minutes.
set -e
cd "$(dirname "$0")/../.."
which=${1:-plain}
if [ "$which" = all ] || [ "$which" = plain ]; then
    sh tests/usb-host-probe-fixture.sh && echo "plain ok"
fi
if [ "$which" = all ] || [ "$which" = san ]; then
    SYNCPLAY_FIXTURE_CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -g" sh tests/usb-host-probe-fixture.sh && echo "san ok"
fi
if [ "$which" = all ] || [ "$which" = tsan ]; then
    SYNCPLAY_FIXTURE_CFLAGS="-fsanitize=thread -g" setarch "$(uname -m)" -R sh tests/usb-host-probe-fixture.sh && echo "tsan ok"
fi
