#!/usr/bin/env python3
# The release zip, the same from the same files: fixed order, times and rights. zip.py <folder> <out.zip>
import os
import sys
import zipfile

root, out = sys.argv[1:]
files = sorted(os.path.relpath(os.path.join(d, f), root) for d, _, names in os.walk(root) for f in names)
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name in files:
        info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
        info.compress_type, info.create_system = zipfile.ZIP_DEFLATED, 3
        info.external_attr = (0o755 if name.endswith(".so") else 0o644) << 16
        with open(os.path.join(root, name), "rb") as f:
            z.writestr(info, f.read())
