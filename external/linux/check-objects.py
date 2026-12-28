#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Looks in riscv64 object files and archives for compressed instructions,
which the harts of Moonphaser SoC v1 do not have.

    check-objects.py --cross PREFIX FILE...
    check-objects.py --cross PREFIX --tree DIR --section NAME...

The first form looks at all the executable sections of each FILE, an object,
an archive or a program.  The second looks at the sections NAME, and those
whose names begin with NAME and a dot, in every object file under DIR that has
code in one of them.

This is for code that fw/mp1-common/no-compressed.py cannot judge word by
word: the objects mark their data, which objdump then does not decode.  A file
fails when its e_flags have the RVC bit or when an instruction is compressed.
The status is 1 when a file fails, when nothing was looked at, or, with --tree,
when no object has code in one of the sections.
"""

import argparse
import os
import re
import struct
import subprocess
import sys

SHT_PROGBITS = 1
SHF_EXECINSTR = 0x4

# An instruction line of objdump: the address, the bytes and the mnemonic.
LINE = re.compile(r"^\s*[0-9a-f]+:\t([0-9a-f ]+?)\s*\t(\S+)")


def code_sections(path, names):
    """Returns the sections of an ELF64 object that have code and that one of
    the names selects, as (name asked for, name of the section)."""
    with open(path, "rb") as stream:
        data = stream.read()
    if data[:6] != b"\x7fELF\x02\x01":
        return []
    table = struct.unpack_from("<Q", data, 40)[0]
    entry_size, count, strings = struct.unpack_from("<HHH", data, 58)
    if table == 0:
        return []
    # A file with many sections keeps their number in the first header.
    if count == 0:
        count = struct.unpack_from("<Q", data, table + 32)[0]
    if strings == 0xffff:
        strings = struct.unpack_from("<I", data, table + 40)[0]
    names_offset = struct.unpack_from("<Q", data, table + strings * entry_size + 24)[0]
    found = []
    for index in range(count):
        name_offset, kind, flags, _, _, size = struct.unpack_from("<IIQQQQ", data, table + index * entry_size)
        if kind != SHT_PROGBITS or not flags & SHF_EXECINSTR or size == 0:
            continue
        start = names_offset + name_offset
        section = data[start:data.index(b"\0", start)].decode("ascii", "replace")
        for wanted in names:
            if section == wanted or section.startswith(wanted + "."):
                found.append((wanted, section))
    return found


def run(command):
    """Runs a tool of the toolchain and returns its output."""
    environment = dict(os.environ, LC_ALL="C")
    return subprocess.run(command, env=environment, check=True, capture_output=True, text=True,
                          errors="replace").stdout


def problem(cross, path, sections):
    """Returns (what is wrong or None, the number of instructions seen)."""
    for line in run([cross + "readelf", "-h", path]).splitlines():
        if line.strip().startswith("Flags:") and "RVC" in line:
            return "e_flags has the RVC bit", 0

    command = [cross + "objdump", "-d", "-M", "no-aliases"]
    for section in sections:
        command += ["-j", section]
    instructions = 0
    for line in run(command + [path]).splitlines():
        match = LINE.match(line)
        if match is None:
            continue
        digits = match.group(1).replace(" ", "")
        mnemonic = match.group(2)
        # A halfword of zeros is padding, as the words of zeros are.
        if digits == "0000":
            continue
        if mnemonic.startswith("c.") or (len(digits) == 4 and mnemonic in (".insn", ".2byte")):
            return "a compressed instruction: %s" % line.strip(), instructions
        if not mnemonic.startswith("."):
            instructions += 1
    return None, instructions


def main():
    """Checks the files and returns the exit status."""
    parser = argparse.ArgumentParser(usage="check-objects.py --cross PREFIX (FILE... | --tree DIR --section NAME...)")
    parser.add_argument("--cross", required=True)
    parser.add_argument("--tree")
    parser.add_argument("--section", action="append", default=[])
    parser.add_argument("files", nargs="*")
    arguments = parser.parse_args()
    if bool(arguments.tree) != bool(arguments.section) or bool(arguments.tree) == bool(arguments.files):
        parser.error("give either files, or --tree and --section")

    status = 0
    targets = [(path, []) for path in arguments.files]
    if arguments.tree:
        seen = set()
        for directory, _, names in sorted(os.walk(arguments.tree)):
            for name in sorted(names):
                path = os.path.join(directory, name)
                if not name.endswith(".o") or os.path.islink(path):
                    continue
                found = code_sections(path, arguments.section)
                if found:
                    seen.update(wanted for wanted, _ in found)
                    targets.append((path, [section for _, section in found]))
        for wanted in arguments.section:
            if wanted not in seen:
                print("check-objects.py: %s: no object has code in %s" % (arguments.tree, wanted), file=sys.stderr)
                status = 1

    total = 0
    for path, sections in targets:
        try:
            found, instructions = problem(arguments.cross, path, sections)
        except (OSError, subprocess.CalledProcessError) as error:
            found, instructions = str(error), 0
        total += instructions
        if found is not None:
            print("check-objects.py: %s: %s" % (path, found), file=sys.stderr)
            status = 1
    if total == 0:
        print("check-objects.py: no instruction was looked at", file=sys.stderr)
        status = 1
    if status == 0:
        print("check-objects.py: %d files, %d instructions, none compressed" % (len(targets), total))
    return status


if __name__ == "__main__":
    sys.exit(main())
