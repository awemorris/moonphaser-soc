#!/usr/bin/python3
# Lumiere GPU
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Looks in riscv64 ELF files for compressed instructions, which the harts of
Moonphaser SoC v1 do not have.

    no-compressed.py [--data SECTION]... ELF...

A file fails when its e_flags have the RVC bit, or when a word of an
executable section is not a 32-bit instruction.  A word of zeros is the
padding the linker puts between its input sections.  The executable sections
must hold instructions only, except those named by --data, whose words are not
looked at: their code has to be checked in the object files they come from.
The status is 1 when a file fails or cannot be judged.
"""

import struct
import sys

EM_RISCV = 243
EF_RISCV_RVC = 0x1
SHT_PROGBITS = 1
SHF_EXECINSTR = 0x4
HEADER_BYTES = 64
SECTION_BYTES = 64


def section_name(data, table, entry_size, strings, name_offset):
    """Returns the name of a section from the section name table, or None."""
    header = table + strings * entry_size
    if header + SECTION_BYTES > len(data):
        return None
    offset, size = struct.unpack_from("<QQ", data, header + 24)
    end = data.find(b"\0", offset + name_offset, offset + size)
    if name_offset >= size or end < 0:
        return None
    return data[offset + name_offset:end].decode("ascii", "replace")


def problem(data, data_sections=()):
    """Returns what is wrong with an ELF file, or None."""
    if len(data) < HEADER_BYTES or data[:6] != b"\x7fELF\x02\x01":
        return "not a little-endian ELF64 file"
    if struct.unpack_from("<H", data, 18)[0] != EM_RISCV:
        return "not a RISC-V file"
    if struct.unpack_from("<I", data, 48)[0] & EF_RISCV_RVC:
        return "e_flags has the RVC bit"
    table = struct.unpack_from("<Q", data, 40)[0]
    entry_size, count = struct.unpack_from("<HH", data, 58)
    if count == 0 or entry_size < SECTION_BYTES or table + count * entry_size > len(data):
        return "no section table"

    words = 0
    for index in range(count):
        name, kind, flags, address, offset, size = struct.unpack_from("<IIQQQQ", data, table + index * entry_size)
        if kind != SHT_PROGBITS or not flags & SHF_EXECINSTR:
            continue
        if data_sections:
            strings = struct.unpack_from("<H", data, 62)[0]
            if section_name(data, table, entry_size, strings, name) in data_sections:
                continue
        if offset + size > len(data):
            return "a section lies outside the file"
        if address % 4 != 0 or size % 4 != 0:
            return "the section at %#x is not made of whole words" % address
        for position in range(0, size, 4):
            word = struct.unpack_from("<I", data, offset + position)[0]
            if word != 0 and word & 3 != 3:
                return "a compressed instruction at %#x" % (address + position)
        words += size // 4
    if words == 0:
        return "no instructions"
    return None


def main(arguments):
    """Checks every file and returns the exit status."""
    data_sections = set()
    paths = list(arguments)
    while len(paths) >= 2 and paths[0] == "--data":
        data_sections.add(paths[1])
        del paths[:2]
    if not paths or paths[0] == "--data":
        print("usage: no-compressed.py [--data SECTION]... ELF...", file=sys.stderr)
        return 1
    status = 0
    for path in paths:
        try:
            with open(path, "rb") as stream:
                found = problem(stream.read(), data_sections)
        except OSError as error:
            found = str(error)
        if found is not None:
            print("no-compressed.py: %s: %s" % (path, found), file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
