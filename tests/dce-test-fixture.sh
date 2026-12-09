#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Revision 35: diagnostics/dce-test.c against tests/fake-libdce.c, a
# desktop stand-in for TI's libdce.so.1. Runs the 800x480 test clip
# through it: every picture shown once, in order, from the TILER 1D
# attempt; the shared-memory fallback when TILER allocations fail; a
# missing library; a clip without access unit delimiters. The fake checks
# every structure and buffer handed to it and reports live allocations at
# Engine_close (none expected). Revision 36: both attempts always run, the
# first picture's layout is printed, and with a dump directory pictures 0, 1
# and 30 of each attempt are written whole. SYNCPLAY_FIXTURE_CFLAGS adds
# sanitizers.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc=${CC:-cc}
flags="-std=c99 -Wall -Wextra -Werror -pedantic -D_POSIX_C_SOURCE=200809L ${SYNCPLAY_FIXTURE_CFLAGS:-}"
inc="-I$root/diagnostics -I$root/third_party/ti-xdais"

# shellcheck disable=SC2086
"$cc" $flags $inc -shared -fPIC "$root/tests/fake-libdce.c" -o "$work/libdce.so.1"
# shellcheck disable=SC2086
"$cc" $flags $inc -shared -fPIC "$root/tests/fake-libscreen.c" -o "$work/libscreen.so.1"
# shellcheck disable=SC2086
"$cc" $flags $inc -shared -fPIC "$root/tests/fake-libasound.c" -o "$work/libasound.so.2"
# shellcheck disable=SC2086
"$cc" $flags "$root/tests/player-feed.c" -o "$work/player-feed"
# shellcheck disable=SC2086
"$cc" $flags $inc -DSYNCPLAY_DCE_LIBRARY="\"$work/libdce.so.1\"" -DSYNCPLAY_DCE_SECONDS=20 \
    -DSYNCPLAY_SCREEN_LIBRARY="\"$work/libscreen.so.1\"" -DSYNCPLAY_MEMMGR_LIBRARY="\"$work/libdce.so.1\"" \
    -DSYNCPLAY_ASOUND_LIBRARY="\"$work/libasound.so.2\"" -DSYNCPLAY_TONE_GAP_MS=20 \
    "$root/diagnostics/dce-test.c" -ldl -o "$work/dce-test"
# shellcheck disable=SC2086
"$cc" $flags $inc -DSYNCPLAY_DCE_LIBRARY="\"$work/libdce.so.1\"" -DSYNCPLAY_DCE_SECONDS=20 \
    -DSYNCPLAY_SCREEN_LIBRARY="\"$work/no-screen.so.1\"" -DSYNCPLAY_MEMMGR_LIBRARY="\"$work/libdce.so.1\"" \
    "$root/diagnostics/dce-test.c" -ldl -o "$work/dce-test-noscreen"
# shellcheck disable=SC2086
"$cc" $flags $inc -DSYNCPLAY_DCE_LIBRARY="\"$work/missing.so.1\"" \
    -DSYNCPLAY_ASOUND_LIBRARY="\"$work/missing-asound.so.2\"" \
    "$root/diagnostics/dce-test.c" -ldl -o "$work/dce-test-missing"

fail() {
    echo "dce fixture: $*" >&2
    cat "$work/out" >&2
    exit 1
}
has() { grep -qx -- "$1" "$work/out" || fail "missing line: $1"; }
matches() { grep -q -- "$1" "$work/out" || fail "no line matching: $1"; }
count() { test "$(grep -c -- "$1" "$work/out")" -eq "$2" || fail "expected $2 lines matching $1"; }

clip="$root/tests/fixtures/dce-clip.h264"

# Revision 39: the clip through TILER 2D picture buffers (MemMgr_Alloc,
# 8-bit luma and 16-bit chroma, read at the TILER stride), then TILER 1D,
# then shared memory, with dumps of the 1D attempts.
status=0
"$work/dce-test" "$clip" "$work/dumps" > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "exit $status"
matches '^dce_test=started revision:64 seconds:20$'
has "dce_clip=bytes:$(wc -c < "$clip" | tr -d ' ') units:60"
matches '^dce_library=loaded name:.*libdce.so.1 symbols:10 missing:0$'
has 'dce_attempt=tiler2d region:0 memtype:4'
has 'dce_attempt=tiler1d region:0 memtype:4'
has 'dce_attempt=shared region:4 memtype:0'
count '^dce_attempt=' 3
count '^dce_engine=open ec:0 ms:[0-9]*$' 3
count '^dce_codec=created name:ivahd_h264dec ms:[0-9]*$' 3
count '^dce_control=setparams rc:0 ext:0x0$' 3
count '^dce_bufinfo=rc:0 in_bufs:1 out_bufs:2 in_bytes:384000 out0:896,576 type0:1 out1:896,288 type1:2 sets:1$' 3
has 'dce_tiler2d=luma:896x576 stride:1024 chroma:896x288 stride:1024'
has 'dce_buffers=allocated input:1048576 pictures:12 luma:589824 chroma:294912'
count '^dce_buffers=allocated input:1048576 pictures:12 luma:516096 chroma:516096$' 2
has 'dce_pitch=n:0 codec:1024/1024 used:1024/1024 shift:0'
has 'dce_pitch=n:0 codec:896/896 used:896/896 shift:12'
has 'dce_pitch=n:0 codec:896/896 used:896/896 shift:0'
count '^dce_frame=n:[0-9]* id:[0-9]* size:800x480 at:32,24 pitch:1024/1024 crc_y:[0-9a-f]* crc_uv:[0-9a-f]* ms:[0-9]* ext:0x0$' 60
count '^dce_frame=n:[0-9]* id:[0-9]* size:800x480 at:32,24 pitch:896/896 crc_y:[0-9a-f]* crc_uv:[0-9a-f]* ms:[0-9]* ext:0x0$' 120
count '^dce_layout=n:0 planes:2 layout:0 image:0,0-0,0 active:32,24-832,504 frame_type:0 chroma_format:0 content:0 plane0_type:0 plane1_type:0$' 3
for v in tiler1d shared; do
    for n in 00 01 30; do
        has "dce_dump=$v n:${n#0} luma:516096 chroma:516096 written"
        test "$(wc -c < "$work/dumps/$v-$n-y.raw")" -eq 516096 || fail "dump $v $n"
        test "$(wc -c < "$work/dumps/$v-$n-uv.raw")" -eq 516096 || fail "dump $v $n"
    done
done
if grep -q '^dce_dump=tiler2d' "$work/out"; then fail "2D buffers dumped"; fi
cmp "$work/dumps/tiler1d-30-y.raw" "$work/dumps/shared-30-y.raw" || fail "the two attempts differ"
test "$(ls "$work/dumps" | wc -l)" -eq 12 || fail "dump count"
# The same pictures whatever the buffers (only the pitch differs).
grep '^dce_frame=' "$work/out" | sed 's/ ms:[0-9]*//; s/ pitch:[0-9]*\/[0-9]*//' > "$work/frames"
head -n 60 "$work/frames" > "$work/f2d"
sed -n '61,120p' "$work/frames" | cmp - "$work/f2d" || fail "2D and 1D pictures differ"
# Shown in order, one per unit; ids cycle through the pool as the
# reference picture is freed.
matches '^dce_frame=n:0 id:1 size:800x480 at:32,24 '
for n in 0 1 30 59; do matches "^dce_frame=n:$n id:"; done
for v in tiler2d tiler1d shared; do
    matches "^dce_summary=variant:$v units:60 input_bytes:[1-9][0-9]* shown:60 errors:0 fatal:0 first_ms:[0-9]* max_ms:[0-9]* total_ms:[0-9]*\$"
done
has 'fake_dce=closed live:0 engines:0 codecs:0 calls:60'
has 'fake_dce=closed live:0 engines:0 codecs:0 calls:180'
count '^dce_closed=ms:[0-9]*$' 3
has 'dce_test=decoded shown:60'
# The same clip gives the same pictures on a second run.
grep '^dce_frame=' "$work/out" | sed 's/ ms:[0-9]*//' > "$work/first"
"$work/dce-test" "$clip" > "$work/out" 2>&1
grep '^dce_frame=' "$work/out" | sed 's/ ms:[0-9]*//' | cmp - "$work/first" || fail "pictures differ between runs"
if grep -q '^dce_dump=' "$work/out"; then fail "dumps without a directory"; fi
tail -n 60 "$work/first" > "$work/shared"
sed -n '61,120p' "$work/first" > "$work/tiler1d"

# No TILER 2D memory: the 2D attempt cannot make its pictures, the others run.
status=0
FAKE_DCE_NO_TILER2D=1 "$work/dce-test" "$clip" > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "no 2D exit $status"
has 'dce_buffers=failed input:1048576 pictures:0 luma:516096 chroma:516096'
matches '^dce_summary=variant:tiler1d units:60 input_bytes:[1-9][0-9]* shown:60 errors:0 fatal:0 '
count '^fake_dce=closed live:0 engines:0 codecs:0 ' 3

# No TILER memory at all: the shared-memory attempt decodes the clip.
status=0
FAKE_DCE_NO_TILER=1 "$work/dce-test" "$clip" > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "fallback exit $status"
count '^dce_buffers=failed input:1048576 pictures:0 luma:516096 chroma:516096$' 2
matches '^dce_summary=variant:shared units:60 input_bytes:[1-9][0-9]* shown:60 errors:0 fatal:0 '
count '^fake_dce=closed live:0 engines:0 codecs:0 ' 3
has 'dce_test=decoded shown:60'
grep '^dce_frame=' "$work/out" | sed 's/ ms:[0-9]*//' | cmp - "$work/shared" || fail "fallback pictures differ"

# No library: reported, nothing else tried.
status=0
"$work/dce-test-missing" "$clip" > "$work/out" 2>&1 || status=$?
test "$status" -eq 1 || fail "missing library exit $status"
matches '^dce_library=unavailable name:.*missing.so.1 reason:'
has 'dce_test=stopped'

# A clip with no access unit delimiter.
head -c 1000 /dev/zero > "$work/zero.h264"
status=0
"$work/dce-test" "$work/zero.h264" > "$work/out" 2>&1 || status=$?
test "$status" -eq 1 || fail "empty clip exit $status"
has 'dce_clip=bytes:1000 units:0'
has 'dce_test=stopped'

# Revision 37: --show plays the clip three times in a Screen window (NV12),
# about 30 pictures a second, then destroys it; only the first attempt that
# starts (r39: TILER 2D) shows.
status=0
"$work/dce-test" --show "$clip" > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "show exit $status"
matches '^dce_test=started revision:64 '
has 'screen_library=loaded symbols:12 missing:0'
has 'screen_context=created errno:0'
has 'screen_window=ready format:nv12 stride:832 offsets:0,399360 step:planar_offsets errno:0'
matches '^screen_post=first copy_ms:[0-9]*$'
matches '^screen_closed=posted:180 failed:0 copy_ms:[0-9]* max_copy_ms:[0-9]* ms:[0-9]*$'
matches '^fake_screen=closed contexts:0 windows:0 posts:180 pictures:180 visibility_changes:0 touch_through:0 geometry:0,0,800,480$'
matches '^dce_summary=variant:tiler2d units:180 input_bytes:[1-9][0-9]* shown:180 errors:0 fatal:0 '
matches '^dce_summary=variant:tiler1d units:60 '
matches '^dce_summary=variant:shared units:60 '
count '^screen_context=' 1
has 'fake_dce=closed live:0 engines:0 codecs:0 calls:180'
# The window refuses NV12: RGBX with the software conversion.
FAKE_SCREEN_NO_NV12=1 "$work/dce-test" --show "$clip" > "$work/out" 2>&1 || fail "rgbx exit"
has 'screen_window=failed format:nv12 stride:0 offsets:0,0 step:format errno:0'
matches '^screen_window=ready format:rgbx stride:3328 offsets:0,0 step:'
matches '^fake_screen=closed contexts:0 windows:0 posts:180 pictures:180 '
# No libscreen: the clip is still decoded once, nothing shown.
"$work/dce-test-noscreen" --show "$clip" > "$work/out" 2>&1 || fail "noscreen exit"
matches '^screen_library=unavailable reason:'
matches '^dce_summary=variant:tiler2d units:60 input_bytes:[1-9][0-9]* shown:60 errors:0 fatal:0 '
has 'dce_test=decoded shown:60'
if grep -q '^screen_closed=' "$work/out"; then fail "a window without libscreen"; fi

# Revision 38: the player (--play PORT) against a stand-in for the probe's
# player port: the view arrives (the window moves to 57,68 686x412 and shows),
# every picture is decoded and posted, the view goes off (the window hides),
# the probe closes and the player cleans up. The window lets touches through.
# Revision 39: TILER 2D buffers.
port=$((21000 + $$ % 20000))
"$work/player-feed" "$port" "$clip" 300 > "$work/feed" 2>&1 &
feed=$!
status=0
"$work/dce-test" --play "$port" > "$work/out" 2>&1 || status=$?
wait "$feed" || fail "feed failed"
test "$status" -eq 0 || fail "player exit $status"
grep -qx 'feed=sent frames:60' "$work/feed" || fail "feed"
matches "^player=connected port:$port tries:[0-9]*$"
has 'dce_engine=open ec:0 ms:0'
has 'player_variant=tiler2d'
has 'screen_window=ready format:nv12 stride:832 offsets:0,399360 step:planar_offsets errno:0'
has 'player_view=placed x:57 y:68 w:686 h:412'
has 'player_view=shown'
matches '^player_first_frame=bytes:[1-9][0-9]* id:1 rc:0 ext:0x0 ms:[0-9]* t_ms=[0-9]*$'
has 'player_view=hidden'
matches '^player_summary=reason:probe_closed frames:60 shown:60 posted:60 errors:0 fatal:0 views:2 '
has 'fake_screen=closed contexts:0 windows:0 posts:60 pictures:60 visibility_changes:2 touch_through:1 geometry:57,68,686,412'
has 'fake_dce=closed live:0 engines:0 codecs:0 calls:60'
# The codec refusing 2D buffers: after three fatal pictures the player
# reopens with TILER 1D, asks the probe for a key frame ('K'), and goes on.
port=$((port + 1))
"$work/player-feed" "$port" "$clip" 300 > "$work/feed" 2>&1 &
feed=$!
status=0
FAKE_DCE_REFUSE_2D=1 "$work/dce-test" --play "$port" > "$work/out" 2>&1 || status=$?
wait "$feed" || fail "feed failed"
test "$status" -eq 0 || fail "player fallback exit $status"
has 'player_variant=tiler2d'
has 'player_variant=tiler1d reason:tiler2d_refused'
matches '^player_summary=reason:probe_closed frames:60 shown:57 posted:57 errors:3 fatal:3 views:2 '
count '^fake_dce=closed live:0 engines:0 codecs:0 ' 2
grep -qx 'feed=sent frames:60 asked:1' "$work/feed" || fail "no key frame request"

# Revision 43: the tone sweep. Try N = 2 x card + device + 1 plays N
# beeps (180 ms in every 400 ms, 48 kHz stereo, 76,800 bytes each) on its
# own device: card 0 device 0 (1), card 0 device 1 is busy (2, skipped),
# card 1 devices 0 and 1 (3 and 4). Every write after a prepare, every
# device closed before the next.
status=0
"$work/dce-test" --tone > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "tone exit $status"
has 'dce_test=started revision:64 seconds:20'
has 'tone=started rate:48000 voices:2 beep_ms:180 every_ms:400 frequency:660 sweep:1'
has 'tone_library=loaded symbols:11 missing:0'
has 'tone_cards=2'
has 'tone_card=0 name:omap-mcbsp1 voice'
has 'tone_card=1 name:omap-mcbsp3 media_out'
has 'tone_preferred=card:1 device:0'
has 'tone_beep=peak:5999'
matches '^tone_try=1 card:0 device:0 open:ok rate:48000 voices:2 frag:4096 frags:4 prepare:0 bytes:76800 of:76800 short_writes:0 underruns:0 flush:0 close:0 t_ms:[0-9]* ms:[0-9]*$'
matches '^tone_try=2 card:0 device:1 open:failed rc:-16 t_ms:[0-9]*$'
matches '^tone_try=3 card:1 device:0 open:ok .* bytes:230400 of:230400 short_writes:0 underruns:0 flush:0 close:0 '
matches '^tone_try=4 card:1 device:1 open:ok .* bytes:307200 of:307200 short_writes:0 underruns:0 flush:0 close:0 '
count '^tone_try=' 4
matches '^tone=played tries:4 played:3 ms:[0-9]*$'
has 'fake_asound=closed card:1 device:0 bytes:0 writes:0 peak:0'
has 'fake_asound=closed card:0 device:0 bytes:76800 writes:19 peak:5999'
has 'fake_asound=closed card:1 device:0 bytes:230400 writes:57 peak:5999'
has 'fake_asound=closed card:1 device:1 bytes:307200 writes:76 peak:5999'
grep -q 'write_before_prepare\|unexpected_params' "$work/out" && fail "tone call order"
# An underrun on each device: the short write is noticed, the channel
# prepared again, and the rest still goes out.
status=0
SYNCPLAY_FAKE_ASOUND=underrun "$work/dce-test" --tone > "$work/out" 2>&1 || status=$?
test "$status" -eq 0 || fail "tone underrun exit $status"
matches '^tone_try=3 card:1 device:0 open:ok .* bytes:230400 of:230400 short_writes:1 underruns:1 '
has 'fake_asound=closed card:1 device:0 bytes:230400 writes:58 peak:5999'
# No device anywhere, a refused format, no library: reported, nothing left open.
status=0
SYNCPLAY_FAKE_ASOUND=noopen "$work/dce-test" --tone > "$work/out" 2>&1 || status=$?
test "$status" -eq 1 || fail "tone noopen exit $status"
has 'tone_preferred=none rc:-19'
matches '^tone_try=4 card:1 device:1 open:failed rc:-19 '
matches '^tone=silent tries:4 played:0 ms:[0-9]*$'
status=0
SYNCPLAY_FAKE_ASOUND=params "$work/dce-test" --tone > "$work/out" 2>&1 || status=$?
test "$status" -eq 1 || fail "tone params exit $status"
matches '^tone_try=1 card:0 device:0 open:ok params:failed rc:-22 why:5 t_ms:[0-9]*$'
has 'fake_asound=closed card:1 device:1 bytes:0 writes:0 peak:0'
grep -q 'fake_asound=closed .* bytes:[1-9]' "$work/out" && fail "tone params wrote"
status=0
"$work/dce-test-missing" --tone > "$work/out" 2>&1 || status=$?
test "$status" -eq 1 || fail "tone missing exit $status"
has 'tone_library=missing'

# The reference checksums: one line per picture of the clip.
test "$(wc -l < "$root/tests/fixtures/dce-clip.crc")" -eq 60 || fail "reference checksums"
echo "DCE test fixture passed: the clip through TILER 2D, TILER 1D and shared buffers (all run, same pictures), missing 2D memory, the layout line and picture dumps, the Screen window (NV12, RGBX fallback, no libscreen), the player (view, decode, show, hide, probe closing, 2D refused then 1D with a key frame request), the reference and pool handling, cleanup, a missing library and a clip without delimiters; the tone sweep (every card and device, a busy device skipped, an underrun, no device, a refused format, no library)."
