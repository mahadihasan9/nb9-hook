#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Populate the in-repo download/ folder from dist/.

GitHub releases need a tag and a manual upload, so the drivers are also
published as plain files in download/ next to the README.  Anyone can fetch
them with the "Download raw file" button, or with wget/curl using the raw URL:

    https://github.com/mahadihasan9/nb9-hook/raw/main/download/nb9.ko

This script only copies files that already exist in dist/ and writes
download/SHA256SUMS.txt, so a fresh clone can verify what it downloaded.

    python3 scripts/mkdownload.py
"""
import hashlib
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")
OUT = os.path.join(ROOT, "download")

# Files a user needs on the phone.  Keep this list in sync with README.md.
FILES = [
    "loader",
    "qxd",
    "nb9.ko",
    "qx.ko",
    "symbols-apatch.map",
    "symbols-droidspaces.map",
    "install-rt.sh",
    "install-qx.sh",
    "uninstall-nb9qx.sh",
    "nb9-rt-module.zip",
    "nb9-qx-module.zip",
]

# Never publish dist/README.md or dist/SHA256SUMS.txt unchanged: download/
# gets its own checksum file.
SUMS = "SHA256SUMS.txt"


def main():
    os.makedirs(OUT, exist_ok=True)
    missing = [f for f in FILES if not os.path.isfile(os.path.join(DIST, f))]
    if missing:
        sys.exit("mkdownload: missing dist/%s" % ", dist/".join(missing))

    lines = []
    for name in FILES:
        src = os.path.join(DIST, name)
        dst = os.path.join(OUT, name)
        shutil.copyfile(src, dst)
        os.chmod(dst, 0o755 if name in ("loader", "qxd") or
                 name.endswith(".sh") else 0o644)
        digest = hashlib.sha256(open(dst, "rb").read()).hexdigest()
        lines.append("%s  %s\n" % (digest, name))

    with open(os.path.join(OUT, SUMS), "w") as f:
        f.writelines(lines)

    print("download/:")
    for line in lines:
        print("  " + line.rstrip())
    print("%d files + %s" % (len(FILES), SUMS))


if __name__ == "__main__":
    main()
