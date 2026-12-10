#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify dist/ without a device or a compiler.

Checks that:
  * every self-extracting installer's embedded payload is byte-identical to the
    file it was built from,
  * the shell header of each installer parses with `sh -n`,
  * the fallback maps resolve every non-weak undefined symbol of both .ko files,
  * dist/SHA256SUMS.txt matches the files on disk.

Run it after scripts/build-all.sh (or by hand):
    python3 scripts/verify_dist.py
"""
import hashlib
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")
sys.path.insert(0, os.path.join(ROOT, "scripts"))

import mkmap  # noqa: E402

FAIL = []


def fail(msg):
    FAIL.append(msg)
    print("FAIL:", msg)


def read(name):
    with open(os.path.join(DIST, name), "rb") as f:
        return f.read()


def parse_header(data):
    text = data[:20000].decode("latin1")
    vals = {}
    for key in ("PAYLOAD_OFFSET", "LOADER_LEN", "KO_LEN", "QXD_LEN"):
        m = re.search(r"^%s= *(\d+)" % key, text, re.M)
        if not m:
            return None, text
        vals[key] = int(m.group(1))
    return vals, text


def check_installer(name, blobs):
    data = read(name)
    vals, text = parse_header(data)
    if vals is None:
        fail("%s: header variables not found" % name)
        return
    off = vals["PAYLOAD_OFFSET"]
    pos = off
    lengths = [vals["LOADER_LEN"], vals["KO_LEN"], vals["QXD_LEN"]]
    for fname, length in zip(blobs, lengths):
        if not fname:
            continue
        blob = data[pos:pos + length]
        pos += length
        if blob != read(fname):
            fail("%s: embedded %s differs from dist/%s" % (name, fname, fname))
    if pos != len(data):
        fail("%s: %d trailing bytes after the payload"
             % (name, len(data) - pos))
    if len(data[:off].decode("latin1")) != len(data[:off]):
        fail("%s: header is not pure ASCII" % name)
    rc = subprocess.run(["sh", "-n"], input=data[:off],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if rc.returncode != 0:
        fail("%s: sh -n rejected the header: %s"
             % (name, rc.stderr.decode("latin1").strip()))
    else:
        print("ok: %s (header %d B, payload %d B)" % (name, off, len(data) - off))


def check_download():
    dl = os.path.join(ROOT, "download")
    if not os.path.isdir(dl):
        fail("download/ folder missing (run scripts/mkdownload.py)")
        return
    bad = 0
    for name in sorted(os.listdir(dl)):
        p = os.path.join(dl, name)
        if not os.path.isfile(p) or name in ("README.md", "SHA256SUMS.txt"):
            continue
        src = os.path.join(DIST, name)
        if not os.path.exists(src):
            fail("download/%s is not in dist/" % name)
            bad += 1
            continue
        if open(p, "rb").read() != open(src, "rb").read():
            fail("download/%s differs from dist/%s (rerun mkdownload.py)"
                 % (name, name))
            bad += 1
    if not bad:
        print("ok: download/ matches dist/")
    sums = os.path.join(dl, "SHA256SUMS.txt")
    if not os.path.exists(sums):
        fail("download/SHA256SUMS.txt missing")
        return
    bad = 0
    for line in open(sums):
        parts = line.split()
        if len(parts) != 2:
            continue
        want, fname = parts
        p = os.path.join(dl, fname)
        if not os.path.exists(p):
            fail("download/SHA256SUMS.txt lists missing %s" % fname)
            bad += 1
            continue
        if hashlib.sha256(open(p, "rb").read()).hexdigest() != want:
            fail("download/SHA256SUMS.txt: hash mismatch for %s" % fname)
            bad += 1
    if not bad:
        print("ok: download/SHA256SUMS.txt")


def map_names(path):
    names = set()
    for line in read(path).decode("ascii", "replace").splitlines():
        parts = line.split()
        if len(parts) == 3 and not parts[0].startswith("#"):
            names.add(parts[2])
    return names


def main():
    check_installer("install-rt.sh", ["loader", "nb9.ko", None])
    check_installer("install-qx.sh", ["loader", "qx.ko", "qxd"])

    if os.path.exists(os.path.join(DIST, "uninstall-nb9qx.sh")):
        rc = subprocess.run(["sh", "-n", os.path.join(DIST,
                                                     "uninstall-nb9qx.sh")])
        if rc.returncode != 0:
            fail("uninstall-nb9qx.sh: sh -n failed")
        else:
            print("ok: uninstall-nb9qx.sh")

    needed = set()
    for ko in ("nb9.ko", "qx.ko"):
        needed |= mkmap.elf_undefined(os.path.join(DIST, ko))
    for m in ("symbols-apatch.map", "symbols-droidspaces.map"):
        have = map_names(m)
        missing = sorted(needed - have)
        if missing:
            fail("%s: missing %s" % (m, ", ".join(missing)))
        else:
            print("ok: %s covers all %d imported symbols"
                  % (m, len(needed)))

    sums = os.path.join(DIST, "SHA256SUMS.txt")
    if not os.path.exists(sums):
        fail("SHA256SUMS.txt missing")
    else:
        bad = 0
        for line in open(sums):
            parts = line.split()
            if len(parts) != 2:
                continue
            want, fname = parts
            p = os.path.join(DIST, fname)
            if not os.path.exists(p):
                fail("SHA256SUMS.txt lists missing %s" % fname)
                bad += 1
                continue
            got = hashlib.sha256(open(p, "rb").read()).hexdigest()
            if got != want:
                fail("SHA256SUMS.txt: hash mismatch for %s" % fname)
                bad += 1
        if not bad:
            print("ok: SHA256SUMS.txt")

    check_download()

    if FAIL:
        print("\n%d problem(s)" % len(FAIL))
        sys.exit(1)
    print("\nall checks passed")


if __name__ == "__main__":
    main()
