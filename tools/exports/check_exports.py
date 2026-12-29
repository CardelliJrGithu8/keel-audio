#!/usr/bin/env python3
"""Lists the symbols a plug-in module exports and compares them with the format's entry points.

    check_exports.py <module> --expect <symbol>[,<symbol>...]      exit 0 when the two sets are equal
    check_exports.py <module>                                       prints the exported symbols

A plug-in module is loaded into a host beside other modules, some of them built from other versions of
the same libraries. Whatever it exports beyond its entry points can be bound to, or take the place of,
another module's symbols when a loader resolves names globally (docs/PLUGIN_FORMATS.md, "What a module
exports"). The check is two-sided: a symbol missing from the table fails as surely as an extra one, so an
export list that hid an entry point would not pass.

Reads the file itself, with no toolchain: the export directory of a PE (Windows), the dynamic symbol table
of an ELF (Linux: defined, global or weak, default or protected visibility) and the external defined
symbols of a Mach-O (macOS, thin or universal; the leading underscore is dropped). Standard library only.
"""
from __future__ import annotations

import argparse
import struct
import sys

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def pe_exports(data: bytes) -> set[str]:
    (pe,) = struct.unpack_from("<I", data, 0x3C)
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a PE image")
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directories = optional + (96 if magic == 0x10B else 112)
    export_rva, export_size = struct.unpack_from("<II", data, directories)
    if export_rva == 0 or export_size == 0:
        return set()
    table = optional + optional_size
    spans = []
    for i in range(sections):
        s = table + 40 * i
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, s + 8)
        spans.append((va, max(vsize, rsize), raw))

    def offset(rva: int) -> int:
        for va, size, raw in spans:
            if va <= rva < va + size:
                return raw + rva - va
        raise ValueError(f"RVA {rva:#x} is in no section")

    d = offset(export_rva)
    count, names_rva = struct.unpack_from("<I", data, d + 24)[0], struct.unpack_from("<I", data, d + 32)[0]
    names = set()
    for i in range(count):
        at = offset(struct.unpack_from("<I", data, offset(names_rva) + 4 * i)[0])
        names.add(data[at:data.index(b"\0", at)].decode("ascii"))
    return names


def elf_exports(data: bytes) -> set[str]:
    wide = data[4] == 2
    endian = "<" if data[5] == 1 else ">"
    if wide:
        shoff = struct.unpack_from(endian + "Q", data, 0x28)[0]
        shentsize, shnum = struct.unpack_from(endian + "HH", data, 0x3A)
    else:
        shoff = struct.unpack_from(endian + "I", data, 0x20)[0]
        shentsize, shnum = struct.unpack_from(endian + "HH", data, 0x2E)

    def section(i: int) -> tuple[int, int, int, int, int]:
        s = shoff + i * shentsize
        if wide:
            _, kind, _, _, off, size, link, _, _, entsize = struct.unpack_from(endian + "IIQQQQIIQQ", data, s)
        else:
            _, kind, _, _, off, size, link, _, _, entsize = struct.unpack_from(endian + "IIIIIIIIII", data, s)
        return kind, off, size, link, entsize

    names = set()
    for i in range(shnum):
        kind, off, size, link, entsize = section(i)
        if kind != 11:  # SHT_DYNSYM
            continue
        _, strings, _, _, _ = section(link)
        for at in range(off + entsize, off + size, entsize):  # entry 0 is the null symbol
            if wide:
                name, info, other, shndx = struct.unpack_from(endian + "IBBH", data, at)
            else:
                name, _, _, info, other, shndx = struct.unpack_from(endian + "IIIBBH", data, at)
            binding, visibility = info >> 4, other & 3
            if shndx != 0 and binding in (1, 2) and visibility in (0, 3):  # defined; GLOBAL/WEAK; DEFAULT/PROTECTED
                end = data.index(b"\0", strings + name)
                names.add(data[strings + name:end].decode("ascii"))
    return names


def macho_exports(data: bytes, base: int = 0) -> set[str]:
    magic = struct.unpack_from("<I", data, base)[0]
    if magic in (0xCAFEBABE, 0xBEBAFECA) and base == 0:  # universal: every slice must agree
        endian = ">" if magic == 0xCAFEBABE else "<"
        (count,) = struct.unpack_from(endian + "I", data, 4)
        slices = [macho_exports(data, struct.unpack_from(endian + "I", data, 8 + 20 * i + 8)[0]) for i in range(count)]
        return set.union(*slices) if slices else set()
    wide = magic == 0xFEEDFACF
    if magic not in (0xFEEDFACE, 0xFEEDFACF):
        raise ValueError("not a little-endian Mach-O image")
    ncmds = struct.unpack_from("<I", data, base + 16)[0]
    at = base + (32 if wide else 28)
    names = set()
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, at)
        if cmd == 0x2:  # LC_SYMTAB
            symoff, nsyms, stroff, _ = struct.unpack_from("<IIII", data, at + 8)
            entry = 16 if wide else 12
            for i in range(nsyms):
                strx, n_type = struct.unpack_from("<IB", data, base + symoff + i * entry)
                # N_EXT set, N_PEXT clear, N_STAB clear, defined in a section (N_SECT)
                if n_type & 0x01 and not n_type & 0x10 and not n_type & 0xE0 and n_type & 0x0E == 0x0E:
                    s = base + stroff + strx
                    name = data[s:data.index(b"\0", s)].decode("ascii")
                    names.add(name[1:] if name.startswith("_") else name)
        at += size
    return names


def exports(path: str) -> set[str]:
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] == b"MZ":
        return pe_exports(data)
    if data[:4] == b"\x7fELF":
        return elf_exports(data)
    return macho_exports(data)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("module")
    parser.add_argument("--expect", help="comma-separated entry points the module must export, and nothing else")
    args = parser.parse_args()
    try:
        found = exports(args.module)
    except (OSError, ValueError, struct.error) as error:
        print(f"check_exports: {args.module}: {error}", file=sys.stderr)
        return 2
    if args.expect is None:
        for name in sorted(found):
            print(name)
        return 0
    expected = {s for s in args.expect.split(",") if s}
    extra, missing = sorted(found - expected), sorted(expected - found)
    print(f"{args.module}: {len(found)} exported, expected {len(expected)} ({', '.join(sorted(expected))})")
    for name in missing:
        print(f"  missing: {name}")
    for name in extra[:40]:
        print(f"  extra:   {name}")
    if len(extra) > 40:
        print(f"  ... and {len(extra) - 40} more")
    return 0 if not extra and not missing else 1


if __name__ == "__main__":
    sys.exit(main())
