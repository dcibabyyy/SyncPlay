#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Revision 34: a read-only copy of the APIM libraries a direct decoder would
# use (TI DCE for the IVA-HD H.264 decoder, its MmRpc/IPC and memory
# helpers, QNX Screen for a window, and Qt's QNX platform plugin, which
# shows how this Screen version is driven), so their exported functions and
# versions can be read on the owner's computer. Files are read with cat and
# written to the drive only (DEST, normally SyncPlayLibs/ next to the
# report); nothing on the APIM is written, opened as a device or run. The
# report lists each copied file with its size, the names (only) of running
# processes, firmware images and device nodes that look IPC/codec related.
# The copies stay with the owner: never in the repository or a package.
LC_ALL=C
export LC_ALL

dest=${1:-}
label=libs
if [ -z "$dest" ]; then
    echo "${label}=no_destination"
    exit 2
fi
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo "${label}=requires_qnx"
    exit 1
fi
mkdir -p "$dest" 2>/dev/null || { echo "${label}=destination_failed"; exit 1; }
echo "${label}_os=$(uname -r 2>/dev/null) $(uname -m 2>/dev/null)"

# At most 40 files, 8 MB each, 48 MB in all.
count=0
total=0
copy_one() {
    src=$1
    [ -f "$src" ] || return 0
    case "$src" in *[!A-Za-z0-9_./+-]*) return 0 ;; esac
    [ "$count" -lt 40 ] || { echo "${label}_skipped=$src reason:count"; return 0; }
    [ "$total" -lt 50331648 ] || { echo "${label}_skipped=$src reason:total"; return 0; }
    name=$(printf '%s' "${src#/}" | tr '/' '_')
    if cat "$src" > "$dest/$name" 2>/dev/null; then
        # The size of the copy (ls on the drive; the APIM has a small
        # userland: no cut, tr without ranges).
        size=$(ls -l "$dest/$name" 2>/dev/null | { read -r _ _ _ _ s _; echo "${s:-0}"; })
        case "$size" in *[!0-9]*|'') size=0 ;; esac
        if [ "$size" -gt 8388608 ]; then
            rm -f "$dest/$name" 2>/dev/null
            echo "${label}_skipped=$src reason:size bytes:$size"
            return 0
        fi
        count=$((count + 1))
        total=$((total + size))
        echo "${label}_copied=$src as:$name bytes:$size"
    else
        rm -f "$dest/$name" 2>/dev/null
        echo "${label}_failed=$src"
    fi
}

for dir in /usr/lib /lib /fs/mp/usr/lib /fs/mp/lib /proc/boot; do
    [ -d "$dir" ] || continue
    for f in "$dir"/libdce* "$dir"/libmmrpc* "$dir"/libscreen* "$dir"/libmemmgr* \
             "$dir"/libtiler* "$dir"/libsharedmemallocator* "$dir"/libshmemallocator* \
             "$dir"/libmemplugin* "$dir"/libipc* "$dir"/libtiipc* "$dir"/libticodec* \
             "$dir"/librpmsg* "$dir"/libomap* "$dir"/libWFD* "$dir"/libwfd* "$dir"/libgf* \
             "$dir"/libimg.so* "$dir"/libasound*; do
        [ -L "$f" ] && continue
        copy_one "$f"
    done
done
copy_one /fs/mp/qt5/plugins/platforms/libqqnx.so
echo "${label}_files=$count bytes:$total"

# Names only: processes, firmware images, device nodes.
(pidin -F '%a %80n' 2>/dev/null) | while read -r pid name rest; do
    case "$pid" in *[!0-9]*|'') continue ;; esac
    case "$name" in *[!A-Za-z0-9_./+-]*|'') continue ;; esac
    base=${name##*/}
    case "$base" in
        *ipc*|*IPC*|*rpmsg*|*dce*|*DCE*|*tiler*|*memmgr*|*remote*|*ipu*|*IPU*|*dsp*|*codec*|screen|*omap*|*syslink*|*resmgr*)
            echo "${label}_process=$name" ;;
    esac
done
for root in /lib/firmware /usr/lib/firmware /fs/mp/firmware /fs/mp/lib/firmware /firmware /proc/boot /usr/firmware; do
    [ -d "$root" ] || continue
    for f in "$root"/*; do
        [ -f "$f" ] || continue
        case "${f##*/}" in
            *[!A-Za-z0-9_.+-]*) ;;
            *.xem3|*.xem4|*.xe64T|*.xe66|*.xe674|*ipu*|*IPU*|*dsp*|*ducati*|*dce*|*fw*)
                echo "${label}_firmware=$f" ;;
        esac
    done
done
for node in /dev/*; do
    name=${node##*/}
    case "$name" in *[!A-Za-z0-9_.-]*) continue ;; esac
    case "$name" in
        *rpmsg*|*ipc*|*dce*|*tiler*|*shmem*|*remote*|*ipu*|*dsp*|screen|*mmrpc*|*omx*)
            echo "${label}_dev=$name" ;;
    esac
done
sync
echo "${label}=completed"
