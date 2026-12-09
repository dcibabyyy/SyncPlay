#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Revision 53: a read-only copy of the SYNC's current HMI theme and of the
# HMI files a Liquid Glass theme would change, for designing that theme
# (asset names and sizes, styles, the menu bar) and for an uninstall that
# restores exactly what is there now (another theme may already be
# installed). Nothing on the APIM is changed. The copies are Ford's files:
# they stay on the owner's drive and PC, never in the repository.
# Usage: sh theme-collect.sh OUTPUT_DIR
set -u
out=${1:-}
if [ -z "$out" ]; then
    echo 'theme_collect=usage'
    exit 2
fi
if [ "$(uname -s 2>/dev/null)" != QNX ]; then
    echo 'theme_collect=requires_qnx'
    exit 1
fi
mkdir -p "$out" || { echo 'theme_collect=mkdir_failed'; exit 1; }
echo 'theme_collect=started'

copy_one() {
    if [ -f "$1" ]; then
        cp "$1" "$out/$2" && echo "theme_file=$2 bytes:$(wc -c < "$1" | tr -d ' ')"
    else
        echo "theme_file=$2 missing"
    fi
}

copy_one /fs/mp/etc/installed_mods.txt installed_mods.txt
copy_one /fs/mp/Version.inf Version.inf
copy_one /fs/mp/fordhmi/qml/hmimedia/components/MediaAlbumArtBackground.qml MediaAlbumArtBackground.qml
copy_one /fs/mp/fordhmi/imports/Hmi/Ford/MenuBar.qml MenuBar.qml
df -k /fs/mp /fs/images /fs/tmpfs > "$out/df.txt" 2>&1
ls -R /fs/mp/qt5/qml > "$out/qt5-qml-tree.txt" 2>&1
ls -R /fs/mp/fordhmi/imports > "$out/fordhmi-imports-tree.txt" 2>&1
ls -lR /fs/mp/fordhmi/qml/themes > "$out/fordhmi-themes-tree.txt" 2>&1
find /fs/mp/fordhmi -name '*.orig' > "$out/patched-files.txt" 2>&1
echo "theme_patched_files=$(wc -l < "$out/patched-files.txt" | tr -d ' ')"

if [ -d /fs/mp/fordhmi/qml/themes/ford-MY20 ]; then
    if (cd /fs/mp/fordhmi/qml/themes && tar -czf "$out/theme-ford-MY20.tar.gz" ford-MY20); then
        echo "theme_archive=ford-MY20 bytes:$(wc -c < "$out/theme-ford-MY20.tar.gz" | tr -d ' ')"
    else
        echo 'theme_archive=failed'
    fi
else
    echo 'theme_archive=missing'
fi
# The HMI's own components (menu bar, buttons, styles): QML text only.
if (cd /fs/mp/fordhmi && tar -czf "$out/fordhmi-imports-Hmi.tar.gz" imports/Hmi); then
    echo "theme_imports=bytes:$(wc -c < "$out/fordhmi-imports-Hmi.tar.gz" | tr -d ' ')"
else
    echo 'theme_imports=failed'
fi
# Revision 63: the HMI's screens (QML text, no theme images and no custom
# apps), to find the Entertainment source list for a CarPlay source and
# the audio routing that apps use. Read only.
qml_dirs=$(cd /fs/mp/fordhmi/qml 2>/dev/null && ls | grep -v -e '^themes$' -e '^hmicustomapps$')
if [ -n "$qml_dirs" ] && (cd /fs/mp/fordhmi/qml && tar -czf "$out/fordhmi-qml.tar.gz" $qml_dirs); then
    echo "theme_hmi_qml=bytes:$(wc -c < "$out/fordhmi-qml.tar.gz" | tr -d ' ')"
else
    echo 'theme_hmi_qml=failed'
fi
ls -lR /fs/mp/fordhmi/qml > "$out/fordhmi-qml-tree.txt" 2>&1
copy_one /fs/mp/scripts/startup_gf.sh startup_gf.sh
ls -l /fs/mp/scripts /fs/mp/scripts/fmods /fs/usb* > "$out/scripts-and-drives.txt" 2>&1
sync
echo 'theme_collect=completed'
