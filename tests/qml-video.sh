#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Desktop check of the SyncPlay - Video CarPlay app (revision 28): build the
# screen fixture, write its 12-picture MP4 and the summary the USB probe
# writes, then run tests/qml/tst_carplay_video.qml offscreen with Qt 5.15 and
# GStreamer. QT_ROOT is an extracted Debian root holding qmltestrunner,
# QtMultimedia and the GStreamer libav plugin (default: the project's
# host-tools/qt-media/root).
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qt=${QT_ROOT:-$root/../../work/host-tools/qt-media/root}
lib="$qt/usr/lib/x86_64-linux-gnu"
out=/tmp/syncplay-video-test
rm -rf "$out"
mkdir -p "$out"
cc -std=c99 -Wall -Wextra -Werror -pedantic -Wno-deprecated-declarations -I"$root/core" \
    -I"$root/tests" "$root/core/airplay-crypto.c" "$root/core/airplay-screen.c" \
    "$root/core/mp4-writer.c" "$root/tests/h264-sample.c" "$root/tests/airplay-controller.c" \
    "$root/tests/airplay-screen-fixture.c" -lcrypto -o "$out/screen"
(cd "$out" && ./screen "$root/tests/fixtures/screen-sample.h264" "$out/carplay.mp4")
printf 'state=recorded\nframes=12\nduration_ms=399\nbytes=4566\nwidth=170\nheight=90\nprofile=100\nlevel=11\n' \
    > "$out/carplay-info.txt"
# Revision 29: the CarPlay Direct app plays the clip as the probe's live
# transport stream file (written by the MPEG-TS fixture); revision 30's
# SyncPlay - CarPlay app plays the file live_path names.
cc -std=c99 -Wall -Wextra -Werror -pedantic -I"$root/core" -I"$root/tests" \
    "$root/core/airplay-crypto.c" "$root/core/airplay-screen.c" "$root/core/mpegts.c" \
    "$root/tests/h264-sample.c" "$root/tests/mpegts-fixture.c" -lcrypto -o "$out/mpegts"
"$out/mpegts" "$root/tests/fixtures/screen-sample.h264" "$out/live.ts"
printf '%s\n' state=recording frames=0 width=170 height=90 live=ready live_http=listening \
    live_port=7123 live_file=writing live_path=/tmp/syncplay-video-test/live.ts > "$out/live-info.txt"
# Revision 33: a refused live file once the recording exists: the app must
# play the recorded MP4 once to check the player.
printf '%s\n' state=recorded frames=12 width=170 height=90 live=ready live_http=listening \
    live_port=7123 live_file=writing live_path=/tmp/syncplay-video-test/bogus.ts > "$out/recorded-info.txt"
printf '%s\n' 'not a transport stream' > "$out/bogus.ts"
# Revision 38: the probe runs the direct player: the app plays nothing and
# keeps the touch surface.
printf '%s\n' state=recording frames=0 width=800 height=480 live=ready live_http=listening \
    live_port=7123 live_file=writing live_path=/tmp/syncplay-video-test/live.ts player=listening \
    > "$out/direct-info.txt"
# Revision 65: status files for the Monitor, as the drive's script writes them.
printf 'state=script_started
detail=USB CarKit network
run=1
' > "$out/monitor-started.txt"
printf 'state=finished
detail=CarPlay service installed: remove the drive and restart SYNC (passed)
run=1
'     > "$out/monitor-installed.txt"
printf 'state=finished
detail=CarPlay service uninstalled: remove the drive and restart SYNC (passed)
run=1
'     > "$out/monitor-uninstalled.txt"
printf 'state=finished
detail=CarPlay is already up to date. Reports copied to the drive (passed)
run=1
'     > "$out/monitor-current.txt"
printf 'state=trust_iphone
detail=On the iPhone, tap Trust, then enter your passcode.
run=1
' > "$out/monitor-trust.txt"
runner="$lib/qt5/bin/qmltestrunner"
LD_LIBRARY_PATH="$lib:$qt/lib/x86_64-linux-gnu" \
QT_PLUGIN_PATH="$lib/qt5/plugins" QML2_IMPORT_PATH="$lib/qt5/qml" \
GST_PLUGIN_SYSTEM_PATH="$lib/gstreamer-1.0" \
GST_PLUGIN_SCANNER="$lib/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner" \
QT_QPA_PLATFORM=offscreen \
    "$runner" -input "$root/tests/qml/tst_carplay_video.qml"
LD_LIBRARY_PATH="$lib:$qt/lib/x86_64-linux-gnu" QT_PLUGIN_PATH="$lib/qt5/plugins" QML2_IMPORT_PATH="$lib/qt5/qml" GST_PLUGIN_SYSTEM_PATH="$lib/gstreamer-1.0" GST_PLUGIN_SCANNER="$lib/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner" QT_QPA_PLATFORM=offscreen     "$runner" -input "$root/tests/qml/tst_carplay_live.qml"
# Revision 30: the SyncPlay - CarPlay app.
LD_LIBRARY_PATH="$lib:$qt/lib/x86_64-linux-gnu" \
QT_PLUGIN_PATH="$lib/qt5/plugins" QML2_IMPORT_PATH="$lib/qt5/qml" \
GST_PLUGIN_SYSTEM_PATH="$lib/gstreamer-1.0" \
GST_PLUGIN_SCANNER="$lib/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner" \
QT_QPA_PLATFORM=offscreen \
    "$runner" -input "$root/tests/qml/tst_carplay_app.qml"
LD_LIBRARY_PATH="$lib:$qt/lib/x86_64-linux-gnu" QT_PLUGIN_PATH="$lib/qt5/plugins" QML2_IMPORT_PATH="$lib/qt5/qml" QT_QPA_PLATFORM=offscreen     "$runner" -input "$root/tests/qml/tst_monitor.qml"
