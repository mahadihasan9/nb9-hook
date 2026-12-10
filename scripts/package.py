#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the self-extracting RT and QX installers.

The generated .sh files are:

    <shell header with fixed-width offsets>
    <loader binary (static aarch64)>
    <driver .ko>
    [<qxd helper>]        # QX only

The header extracts each blob with dd using byte offsets.  All offset fields
are formatted with a fixed width so that the header length (and therefore
PAYLOAD_OFFSET) can be computed before the binaries are concatenated.
"""
import hashlib
import os
import stat
import sys

import kernel_meta

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")


def read(path):
    with open(path, "rb") as f:
        return f.read()


def check(path):
    if not os.path.isfile(path):
        sys.exit("missing %s (run scripts/build.sh and scripts/build-loader.sh)" % path)
    return read(path)


def fmt(n):
    return "%20d" % n


def build_installer(template, out, blobs, uninstall, maps, buildids):
    """blobs: list of (name, bytes); name is unused except for diagnostics."""
    text = read(template).decode()
    text = (text.replace("@UNINSTALL@", uninstall)
                .replace("@SYMBOLMAP_APATCH@", maps["APATCH"])
                .replace("@SYMBOLMAP_DROIDSPACES@", maps["DROIDSPACES"])
                .replace("@BUILDID_APATCH@", buildids["APATCH"])
                .replace("@BUILDID_DROIDSPACES@", buildids["DROIDSPACES"]))

    # Header length is independent of the actual numbers because every
    # offset substitution has the same width.
    draft = (text.replace("@OFF@", fmt(0))
                 .replace("@LL@", fmt(0))
                 .replace("@LK@", fmt(0))
                 .replace("@LQ@", fmt(0)))
    header_len = len(draft.encode())

    off = header_len
    lengths = [len(b) for _, b in blobs]
    while len(lengths) < 3:
        lengths.append(0)
    ll, lk, lq = lengths[:3]

    header = (text.replace("@OFF@", fmt(off))
                  .replace("@LL@", fmt(ll))
                  .replace("@LK@", fmt(lk))
                  .replace("@LQ@", fmt(lq)))
    hbytes = header.encode()
    assert len(hbytes) == header_len, (len(hbytes), header_len)

    with open(out, "wb") as f:
        f.write(hbytes)
        total = 0
        for _, b in blobs:
            f.write(b)
            total += len(b)
    os.chmod(out, os.stat(out).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    print("  %-28s header=%d payload=%d total=%d" %
          (os.path.basename(out), header_len, total, header_len + total))


def main():
    os.makedirs(DIST, exist_ok=True)

    loader = check(os.path.join(ROOT, "loader", "loader"))
    qxd = check(os.path.join(ROOT, "loader", "qxd"))
    nb9 = check(os.path.join(ROOT, "nb9.ko"))
    qx = check(os.path.join(ROOT, "qx.ko"))

    uninstall = read(os.path.join(ROOT, "scripts", "uninstall.sh")).decode()
    maps = {
        "APATCH": read(os.path.join(DIST, "symbols-apatch.map")).decode(),
        "DROIDSPACES": read(os.path.join(DIST,
                                         "symbols-droidspaces.map")).decode(),
    }
    buildids = kernel_meta.ids()
    print("kernel build-ids: apatch=%s droidspaces=%s"
          % (buildids["APATCH"][:12], buildids["DROIDSPACES"][:12]))

    print("packaging:")
    build_installer(os.path.join(ROOT, "scripts", "install-rt.sh.in"),
                    os.path.join(DIST, "install-rt.sh"),
                    [("loader", loader), ("nb9.ko", nb9)],
                    uninstall, maps, buildids)
    build_installer(os.path.join(ROOT, "scripts", "install-qx.sh.in"),
                    os.path.join(DIST, "install-qx.sh"),
                    [("loader", loader), ("qx.ko", qx), ("qxd", qxd)],
                    uninstall, maps, buildids)

    # Plain copies for manual/advanced use and for the kernel-image builds.
    for name, data in (("loader", loader), ("qxd", qxd),
                       ("nb9.ko", nb9), ("qx.ko", qx)):
        p = os.path.join(DIST, name)
        with open(p, "wb") as f:
            f.write(data)
        os.chmod(p, 0o755)

    with open(os.path.join(DIST, "uninstall-nb9qx.sh"), "wb") as f:
        f.write(uninstall.encode())
    os.chmod(os.path.join(DIST, "uninstall-nb9qx.sh"), 0o755)

    sums = []
    for name in sorted(os.listdir(DIST)):
        if name == "SHA256SUMS.txt":
            continue
        p = os.path.join(DIST, name)
        if not os.path.isfile(p):
            continue
        h = hashlib.sha256(read(p)).hexdigest()
        sums.append("%s  %s\n" % (h, name))
    with open(os.path.join(DIST, "SHA256SUMS.txt"), "w") as f:
        f.writelines(sums)

    print("wrote", DIST)


if __name__ == "__main__":
    main()
