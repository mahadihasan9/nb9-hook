#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the build-ids of the two earth kernel images.

The fallback symbol map is only valid for the exact vmlinux it came from.
The installers embed these ids and compare them with /sys/kernel/notes before
they ever point the loader at the map.
"""
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EARTH = os.path.join(os.path.dirname(ROOT), "earth-kernel-fix-apatch")

VMLINUX = {
    "APATCH": os.path.join(EARTH, "out", "vmlinux"),
    "DROIDSPACES": os.path.join(EARTH, "out-droidspaces", "vmlinux"),
}

SYSMAPS = {
    "APATCH": os.path.join(EARTH, "out", "System.map"),
    "DROIDSPACES": os.path.join(EARTH, "out-droidspaces", "System.map"),
}

# modpost writes the module_layout CRC (struct module ABI) here.
SYMVERS = {
    "APATCH": os.path.join(EARTH, "out", "Module.symvers"),
    "DROIDSPACES": os.path.join(EARTH, "out-droidspaces", "Module.symvers"),
}

UNKNOWN_ID = "unknown-kernel-build"


def build_id(path):
    """Return the lowercase GNU build-id of an ELF64 file, or None."""
    try:
        data = open(path, "rb").read()
    except OSError:
        return None
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None

    e_shoff, = struct.unpack_from("<Q", data, 0x28)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 0x3a)
    if not e_shoff or not e_shnum:
        return None

    shdrs = [struct.unpack_from("<IIQQQQIIQQ", data,
                                e_shoff + i * e_shentsize)
             for i in range(e_shnum)]
    if e_shstrndx >= e_shnum:
        return None
    strtab_off = shdrs[e_shstrndx][4]

    for sh in shdrs:
        name_off = strtab_off + sh[0]
        end = data.index(b"\x00", name_off)
        if data[name_off:end] != b".notes":
            continue
        off, size = sh[4], sh[5]
        p = off
        while p + 12 <= off + size:
            namesz, descsz, ntype = struct.unpack_from("<III", data, p)
            p += 12
            name = data[p:p + namesz]
            p += (namesz + 3) & ~3
            desc = data[p:p + descsz]
            p += (descsz + 3) & ~3
            if name.rstrip(b"\x00") == b"GNU" and ntype == 3:
                return desc.hex()
    return None


def ids():
    out = {}
    for key, path in VMLINUX.items():
        out[key] = build_id(path) or UNKNOWN_ID
    return out


def layout_crcs():
    """Return the module_layout CRC of each variant, or None if unavailable."""
    out = {}
    for key, path in SYMVERS.items():
        crc = None
        try:
            with open(path, "r", errors="replace") as f:
                for line in f:
                    parts = line.split()
                    if len(parts) >= 2 and parts[1] == "module_layout":
                        crc = int(parts[0], 16)
                        break
        except OSError:
            pass
        out[key] = crc
    return out
