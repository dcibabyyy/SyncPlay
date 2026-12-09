# SPDX-License-Identifier: GPL-3.0-or-later
"""Write artifacts/SyncPlay-qnx-usb-probe-build.zip (the packager's
-QnxProbeArchive) from a QNX build output directory, keeping the previous
archive once as artifacts/KEEP_AS.
Usage: python -I tools/dev/build-probe-archive.py PROJECT_ROOT BUILD_OUT KEEP_AS
Example: ... "$PWD" <scratch>/qnx63 SyncPlay-qnx-usb-probe-build-r62.zip"""
import hashlib
import os
import shutil
import sys
import zipfile

root, src, keep_as = sys.argv[1], sys.argv[2], sys.argv[3]
archive = os.path.join(root, 'artifacts', 'SyncPlay-qnx-usb-probe-build.zip')
backup = os.path.join(root, 'artifacts', keep_as)
if not os.path.exists(backup):
    shutil.copyfile(archive, backup)
names = ['syncplay-qnx-usb-host-probe', 'syncplay-qnx-usb-host-probe.elf.txt',
         'syncplay-qnx-dce-test', 'syncplay-qnx-dce-test.elf.txt']
data = {n: open(os.path.join(src, n), 'rb').read() for n in names}
sums = ''.join('%s  %s\n' % (hashlib.sha256(data[n]).hexdigest(), n) for n in names).encode()
with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED) as z:
    for name, body in [('SHA256SUMS', sums)] + [(n, data[n]) for n in names]:
        info = zipfile.ZipInfo(name, (2000, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        z.writestr(info, body)
probe = data[names[0]]
import re
print('probe', re.search(rb'usb_probe_revision=\d+', probe).group().decode(), 'player', re.search(rb'dce_test=started revision:\d+', data[names[2]]).group().decode())
print(sums.decode())
