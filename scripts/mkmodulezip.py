#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build APatch / KernelSU / Magisk module zips for both ABI families."""
import os
import sys
import zipfile

import kernel_meta

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")
MOD = os.path.join(ROOT, "scripts", "module")


def render_service(name, buildids):
    text = read(os.path.join(MOD, name)).decode()
    return (text.replace("@BUILDID_APATCH@", buildids["APATCH"])
                .replace("@BUILDID_DROIDSPACES@", buildids["DROIDSPACES"]))


def read(path):
    if not os.path.isfile(path):
        sys.exit("missing %s" % path)
    with open(path, "rb") as f:
        return f.read()


def add(z, name, data, mode=0o644):
    zi = zipfile.ZipInfo(name)
    zi.external_attr = (0o100000 | mode) << 16
    zi.compress_type = zipfile.ZIP_DEFLATED
    z.writestr(zi, data)


PROP = """id={id}
name={name}
version=1.0.0
versionCode=1
author=nb9-hook contributors
description={desc}
"""


def build(path, ident, name, desc, service, payload, buildids):
    prop = PROP.format(id=ident, name=name, desc=desc)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        add(z, "module.prop", prop)
        add(z, "service.sh", render_service(service, buildids), 0o755)
        add(z, "uninstall.sh", read(os.path.join(MOD, "uninstall.sh")), 0o755)
        for pname, src, mode in payload:
            add(z, "payload/" + pname, read(src), mode)
    print("  %-28s %d bytes" % (os.path.basename(path), os.path.getsize(path)))


def main():
    loader = os.path.join(DIST, "loader")
    smap_a = os.path.join(DIST, "symbols-apatch.map")
    smap_d = os.path.join(DIST, "symbols-droidspaces.map")
    buildids = kernel_meta.ids()
    print("module zips:")
    build(
        os.path.join(DIST, "nb9-rt-module.zip"),
        "nb9-rt",
        "NB9 RT driver (601..630)",
        "Clean-room RT/NB9 ioctl driver for 4.19.325 earth. "
        "Loads nb9.ko through a kallsyms-aware loader; safe unload and "
        "bootloop guard included.",
        "service-rt.sh",
        [("loader", loader, 0o755),
         ("nb9.ko", os.path.join(DIST, "nb9.ko"), 0o644),
         ("symbols-apatch.map", smap_a, 0o644),
         ("symbols-droidspaces.map", smap_d, 0o644)],
        buildids,
    )
    build(
        os.path.join(DIST, "nb9-qx-module.zip"),
        "nb9-qx",
        "QX driver (0x800..0x812)",
        "Clean-room QX char-device driver for 4.19.325 earth, with the "
        "hidden /data helper the QX client expects. Safe unload and "
        "bootloop guard included.",
        "service-qx.sh",
        [("loader", loader, 0o755),
         ("qx.ko", os.path.join(DIST, "qx.ko"), 0o644),
         ("qxd", os.path.join(DIST, "qxd"), 0o755),
         ("symbols-apatch.map", smap_a, 0o644),
         ("symbols-droidspaces.map", smap_d, 0o644)],
        buildids,
    )


if __name__ == "__main__":
    main()
