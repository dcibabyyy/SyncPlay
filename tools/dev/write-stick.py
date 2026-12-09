# SPDX-License-Identifier: GPL-3.0-or-later
"""Rewrite a dedicated SyncPlay USB drive with a package.
Usage: python -I tools/dev/write-stick.py PACKAGE.zip DRIVE   (e.g. E:/)
WARNING: everything else on DRIVE is deleted.
Back up the drive's reports first.
 Keeps System Volume Information,
SyncPlayPair and SyncPlayIdentity (never opened: only names, sizes and
times are compared before and after), deletes the rest, extracts the
package and checks every file against SHA256SUMS."""
import hashlib
import os
import shutil
import sys
import zipfile

package = sys.argv[1]
if len(sys.argv) != 3:
    sys.exit("usage: write-stick.py PACKAGE.zip DRIVE (everything else on DRIVE is deleted)")
drive = sys.argv[2]
keep = {"System Volume Information", "SyncPlayPair", "SyncPlayIdentity"}


def listing(name):
    out = []
    base = os.path.join(drive, name)
    for d, _, files in os.walk(base):
        for f in files:
            st = os.stat(os.path.join(d, f))
            out.append((os.path.relpath(os.path.join(d, f), base), st.st_size, int(st.st_mtime)))
    return sorted(out)


before = {n: listing(n) for n in ("SyncPlayPair", "SyncPlayIdentity")}
for entry in os.listdir(drive):
    if entry in keep:
        continue
    path = os.path.join(drive, entry)
    if os.path.isdir(path):
        shutil.rmtree(path)
    else:
        os.remove(path)
with zipfile.ZipFile(package) as z:
    z.extractall(drive)
    names = [n for n in z.namelist() if not n.endswith("/")]
sums = {}
for line in open(os.path.join(drive, "SHA256SUMS"), encoding="ascii"):
    digest, name = line.strip().split(None, 1)
    sums[name.lstrip("*")] = digest
ok = 0
for name, digest in sums.items():
    data = open(os.path.join(drive, name), "rb").read()
    if hashlib.sha256(data).hexdigest() == digest:
        ok += 1
    else:
        print("MISMATCH", name)
print("files in package:", len(names), "hashes checked:", ok, "of", len(sums))
after = {n: listing(n) for n in ("SyncPlayPair", "SyncPlayIdentity")}
print("SyncPlayPair unchanged:", before["SyncPlayPair"] == after["SyncPlayPair"],
      "files:", len(after["SyncPlayPair"]))
print("SyncPlayIdentity unchanged:", before["SyncPlayIdentity"] == after["SyncPlayIdentity"],
      "files:", len(after["SyncPlayIdentity"]))
print(sorted(os.listdir(drive)))
