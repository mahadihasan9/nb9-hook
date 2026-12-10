#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create the compact fallback symbol maps used when kptr_restrict hides
/proc/kallsyms.

A map is only safe for the exact kernel it was generated from, so the
installer guards it with the kernel build-id.  The two earth variants
(standard APatch and Droidspaces) link at slightly different addresses, hence
one map per variant.  Each file has the System.map format and contains only
the symbols the two modules actually import.
"""
import os
import struct
import sys

import kernel_meta

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist")

SHT_SYMTAB = 2
SHN_UNDEF = 0
STB_WEAK = 2


def elf_undefined(path):
    """Return the sorted set of non-weak undefined symbol names of an ELF64."""
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        sys.exit("%s: not a little-endian ELF64 file" % path)

    e_shoff, = struct.unpack_from("<Q", data, 0x28)
    e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", data, 0x3a)
    if not e_shoff or not e_shnum:
        sys.exit("%s: no section headers" % path)

    shdrs = [struct.unpack_from("<IIQQQQIIQQ", data,
                                e_shoff + i * e_shentsize)
             for i in range(e_shnum)]

    names = set()
    for sh in shdrs:
        sh_type, sh_offset, sh_size, sh_link, sh_entsize = \
            sh[1], sh[4], sh[5], sh[6], sh[9]
        if sh_type != SHT_SYMTAB or not sh_entsize:
            continue
        str_off = shdrs[sh_link][4]
        count = sh_size // sh_entsize
        for i in range(count):
            off = sh_offset + i * sh_entsize
            st_name, st_info, _, st_shndx, _, _ = \
                struct.unpack_from("<IBBHQQ", data, off)
            if st_shndx != SHN_UNDEF or not st_name:
                continue
            if (st_info >> 4) == STB_WEAK:
                continue
            name_off = str_off + st_name
            end = data.index(b"\x00", name_off)
            names.add(data[name_off:end].decode("ascii", "replace"))
    return names


def read_sysmap(path):
    table = {}
    with open(path, "r", errors="replace") as f:
        for line in f:
            parts = line.split()
            if len(parts) != 3:
                continue
            try:
                addr = int(parts[0], 16)
            except ValueError:
                continue
            if addr and parts[2] not in table:
                table[parts[2]] = addr
    return table


def main():
    symbols = set()
    for name in ("nb9.ko", "qx.ko"):
        p = os.path.join(ROOT, name)
        if not os.path.isfile(p):
            sys.exit("missing %s (run scripts/build.sh)" % p)
        symbols |= elf_undefined(p)

    os.makedirs(DIST, exist_ok=True)
    crcs = kernel_meta.layout_crcs()
    for variant, sysmap in kernel_meta.SYSMAPS.items():
        if not os.path.isfile(sysmap):
            sys.exit("missing System.map: %s" % sysmap)
        table = read_sysmap(sysmap)
        resolved = {}
        missing = []
        for name in sorted(symbols):
            if name in table:
                resolved[name] = table[name]
            else:
                missing.append(name)

        out = os.path.join(DIST, "symbols-%s.map" % variant.lower())
        with open(out, "w") as f:
            f.write("# earth 4.19.325-cip136-st20 %s build\n" % variant)
            f.write("# loader fallback only; guarded by build-id\n")
            if crcs.get(variant) is not None:
                f.write("! module_layout_crc %08x\n" % crcs[variant])
            for name in sorted(resolved):
                f.write("%016x T %s\n" % (resolved[name], name))
        print("%s: %d symbols -> %s" % (variant, len(resolved), out))
        if missing:
            sys.exit("missing from %s: %s" % (sysmap, ", ".join(missing)))

    # Convenience copy used by interactive loaders that do not pass
    # --fallback (the standard image is the most common case).
    src = os.path.join(DIST, "symbols-apatch.map")
    with open(src, "rb") as f:
        data = f.read()
    with open(os.path.join(DIST, "symbols.map"), "wb") as f:
        f.write(data)


if __name__ == "__main__":
    main()
