#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Writes the tar archive from which mke2fs makes the root file system.

    rootfs-tar.py LIST TIME OUTPUT

LIST has the lines that the kernel's gen_init_cpio reads, of which these are
taken:

    dir NAME MODE UID GID
    nod NAME MODE UID GID c|b MAJOR MINOR
    file NAME SOURCE MODE UID GID
    slink NAME TARGET MODE UID GID

The entries keep the order of the list, so a directory comes before what it
holds, and every entry has the time TIME, in seconds since 1970.
"""

import sys
import tarfile


class ListError(Exception):
    """A line of the list that cannot be taken."""


def member(name, kind, mode, uid, gid, time):
    """Returns a header of the archive."""
    header = tarfile.TarInfo(name.lstrip("/"))
    header.type = kind
    header.mode = int(mode, 8)
    header.uid = int(uid)
    header.gid = int(gid)
    header.uname = header.gname = ""
    header.mtime = time
    return header


def add(archive, words, time):
    """Adds the entry of one line."""
    kind = words[0]
    if kind == "dir" and len(words) == 5:
        archive.addfile(member(words[1], tarfile.DIRTYPE, words[2], words[3], words[4], time))
    elif kind == "nod" and len(words) == 8 and words[5] in ("c", "b"):
        header = member(words[1], tarfile.CHRTYPE if words[5] == "c" else tarfile.BLKTYPE,
                        words[2], words[3], words[4], time)
        header.devmajor = int(words[6])
        header.devminor = int(words[7])
        archive.addfile(header)
    elif kind == "file" and len(words) == 6:
        header = member(words[1], tarfile.REGTYPE, words[3], words[4], words[5], time)
        with open(words[2], "rb") as stream:
            stream.seek(0, 2)
            header.size = stream.tell()
            stream.seek(0)
            archive.addfile(header, stream)
    elif kind == "slink" and len(words) == 6:
        header = member(words[1], tarfile.SYMTYPE, words[3], words[4], words[5], time)
        header.linkname = words[2]
        archive.addfile(header)
    else:
        raise ListError("not a line of the list: %s" % " ".join(words))


def main(arguments):
    if len(arguments) != 3:
        print("usage: rootfs-tar.py LIST TIME OUTPUT", file=sys.stderr)
        return 1
    list_path, time, output = arguments
    try:
        with open(list_path) as lines, tarfile.open(output, "w", format=tarfile.GNU_FORMAT) as archive:
            for line in lines:
                words = line.split()
                if words and not words[0].startswith("#"):
                    add(archive, words, int(time))
    except (OSError, ValueError, ListError) as error:
        print("rootfs-tar: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
