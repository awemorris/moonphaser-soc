#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Writes the sources of what the card image holds into one archive, and checks
the files of that archive.

    source-bundle.py write|check --root DIR --kernel-tree DIR --kernel-config F
        --busybox-config F --runtime-deps F --output ARCHIVE
        [--ghci-source DIR --ghci-file NAME...]

write takes the patched kernel tree, busybox and musl at their commits, the
files of zedBSD that the compiler runtime is compiled from (--runtime-deps, the
output of gcc -MM), the Makefiles and scripts of this repository that make the
image, the two configurations and a list of the commits.  A kernel with the
driver of the GPU also has the files of that driver, which are copied into the
tree and are not in its commits: each --ghci-file is one of them, under
drivers/gpu/drm/ghci of the kernel tree, and --ghci-source is the tree of
lumiere-gpu they came from, whose commit the list has.  The same sources give
the same archive: the files are in a fixed order, with the time of the commit of
the kernel and the owner 0.

check compares the files of ARCHIVE with the files of the trees as git lists
them.  It fails on a file that is missing or one that should not be there.

A tree with changes that are not committed is refused, as the archive would not
hold what was built.  The Makefiles and scripts of this repository are taken as
they are on the disk.
"""

import argparse
import gzip
import io
import os
import subprocess
import sys
import tarfile
from pathlib import Path

# The directory of this repository in the archive.
TOP = "moonphaser-soc/"

# What of this repository makes the image.
OWN_PATHS = ("external/linux", "fw", "LICENSE")

# Where the build copies the driver of the GPU, in the kernel tree.
GHCI_DIR = "drivers/gpu/drm/ghci/"

# A submodule in the list of git ls-files.
GITLINK = "160000"


class BundleError(Exception):
    """A failure that is reported as one line."""


def git(tree, *arguments):
    """Runs git in tree and returns its output."""
    result = subprocess.run(["git", "-C", str(tree), *arguments], capture_output=True)
    if result.returncode != 0:
        lines = result.stderr.decode(errors="replace").strip().splitlines()
        raise BundleError("git %s in %s failed: %s" % (arguments[0], tree, lines[-1] if lines else result.returncode))
    return result.stdout


def names(output):
    """Splits the NUL separated output of git into names."""
    return [name.decode("utf-8", "surrogateescape") for name in output.split(b"\0") if name]


def clean(tree, paths=()):
    """Refuses a tree, or files of it, with changes that are not committed."""
    if git(tree, "status", "--porcelain", "--", *paths).strip():
        raise BundleError("%s has changes that are not committed" % tree)


def commit(tree):
    """Returns the commit the tree is at."""
    return git(tree, "rev-parse", "HEAD").decode().strip()


def driver_commit(source):
    """Returns what the list of commits says of the tree of the driver of the
    GPU, which may be a git checkout or a plain directory."""
    result = subprocess.run(["git", "-C", str(source), "rev-parse", "--show-toplevel"], capture_output=True)
    if result.returncode != 0 or os.path.realpath(result.stdout.decode().strip()) != os.path.realpath(source):
        return "not a git checkout"
    changed = git(source, "status", "--porcelain", "--", "drivers/linux-dri", "include").strip()
    return commit(source) + (" with changes" if changed else "")


def own_files(root):
    """Returns the files of this repository that make the image."""
    found = []
    for line in names(git(root, "ls-files", "-z", "--stage", "--", *OWN_PATHS)):
        information, name = line.split("\t", 1)
        if information.split()[0] != GITLINK:
            found.append(name)
    return found


def runtime_files(root, deps):
    """Returns the files of zedBSD that the runtime is compiled from, with its
    license, as paths from its directory."""
    zedbsd = root / "external/zedBSD"
    found = {"LICENSE"}
    for word in Path(deps).read_text().replace("\\\n", " ").split():
        if word.endswith(":"):
            continue
        path = os.path.relpath(os.path.normpath(word), zedbsd)
        if path.startswith(".."):
            raise BundleError("%s is not a file of zedBSD" % word)
        found.add(path)
    return sorted(found)


class Trees:
    """The trees the archive is made from."""

    def __init__(self, args):
        root = Path(args.root)
        self.root = root
        self.zedbsd = root / "external/zedBSD"
        # The trees that go in whole, by their places in the archive.
        self.whole = [("external/linux/linux/", Path(args.kernel_tree)),
                      ("external/linux/busybox/", root / "external/linux/busybox"),
                      ("external/linux/musl/", root / "external/linux/musl")]
        self.runtime = runtime_files(root, args.runtime_deps)
        # The files of the driver of the GPU, by their places in the archive.
        self.ghci_source = args.ghci_source
        self.ghci = [("external/linux/linux/" + GHCI_DIR + name, Path(args.kernel_tree) / GHCI_DIR / name)
                     for name in args.ghci_file]
        self.configs = [("config/linux.config", Path(args.kernel_config)),
                        ("config/busybox.config", Path(args.busybox_config))]
        for _, tree in self.whole:
            clean(tree)
        clean(self.zedbsd, self.runtime)

    def commits(self):
        """Returns the text of the list of commits."""
        linux_base = git(self.root, "rev-parse", ":external/linux/linux").decode().strip()
        lines = ["moonphaser-soc %s" % commit(self.root),
                 "linux %s" % linux_base,
                 "linux-patched %s" % commit(self.whole[0][1]),
                 "busybox %s" % commit(self.whole[1][1]),
                 "musl %s" % commit(self.whole[2][1]),
                 "zedBSD %s" % commit(self.zedbsd)]
        if self.ghci_source:
            lines.append("lumiere-gpu %s" % driver_commit(self.ghci_source))
        return "".join(line + "\n" for line in lines).encode()

    def expected(self):
        """Returns the names the archive should have, from the lists of git."""
        found = {"COMMITS"}
        found.update(TOP + name for name in own_files(self.root))
        for prefix, tree in self.whole:
            found.update(TOP + prefix + name for name in names(git(tree, "ls-tree", "-r", "-z", "--name-only", "HEAD")))
        found.update(TOP + "external/zedBSD/" + name for name in self.runtime)
        found.update(TOP + name for name, _ in self.ghci)
        found.update(name for name, _ in self.configs)
        return found


def entry(name, epoch, mode, kind=tarfile.REGTYPE, size=0, link=""):
    """Returns a header of the archive with the fixed owner and time."""
    header = tarfile.TarInfo(name)
    header.type = kind
    header.size = size
    header.linkname = link
    header.mtime = epoch
    header.mode = mode
    header.uid = header.gid = 0
    header.uname = header.gname = ""
    return header


def add_bytes(archive, name, data, epoch, executable=False):
    """Adds a file of these bytes."""
    archive.addfile(entry(name, epoch, 0o755 if executable else 0o644, size=len(data)), io.BytesIO(data))


def add_disk_file(archive, name, path, epoch):
    """Adds a file or a link as it is on the disk."""
    if os.path.islink(path):
        archive.addfile(entry(name, epoch, 0o777, tarfile.SYMTYPE, link=os.readlink(path)))
        return
    with open(path, "rb") as stream:
        data = stream.read()
    add_bytes(archive, name, data, epoch, bool(os.stat(path).st_mode & 0o111))


def add_tree(archive, prefix, tree, epoch):
    """Adds the files of the commit of tree, as git archive gives them."""
    command = ["git", "-C", str(tree), "archive", "--format=tar", "HEAD"]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as process:
        with tarfile.open(fileobj=process.stdout, mode="r|") as source:
            for member in source:
                if member.issym():
                    archive.addfile(entry(prefix + member.name, epoch, 0o777, tarfile.SYMTYPE, link=member.linkname))
                elif member.isfile():
                    header = entry(prefix + member.name, epoch, 0o755 if member.mode & 0o111 else 0o644,
                                   size=member.size)
                    archive.addfile(header, source.extractfile(member))
                elif not member.isdir():
                    raise BundleError("%s has %s, which is not a file or a link" % (tree, member.name))
        process.stdout.read()
    if process.returncode != 0:
        raise BundleError("git archive in %s failed" % tree)


def write(args):
    """Writes the archive."""
    trees = Trees(args)
    epoch = int(git(trees.root / "external/linux/linux", "log", "-1", "--format=%ct").decode())
    output = Path(args.output)
    partial = output.with_name(output.name + ".partial")
    with partial.open("wb") as stream:
        with gzip.GzipFile(filename="", mode="wb", fileobj=stream, mtime=0, compresslevel=6) as compressed:
            with tarfile.open(fileobj=compressed, mode="w|", format=tarfile.GNU_FORMAT) as archive:
                add_bytes(archive, "COMMITS", trees.commits(), epoch)
                for name, path in trees.configs:
                    add_disk_file(archive, name, path, epoch)
                for name in own_files(trees.root):
                    add_disk_file(archive, TOP + name, trees.root / name, epoch)
                for name in trees.runtime:
                    add_disk_file(archive, TOP + "external/zedBSD/" + name, trees.zedbsd / name, epoch)
                for name, path in trees.ghci:
                    add_disk_file(archive, TOP + name, path, epoch)
                for prefix, tree in trees.whole:
                    add_tree(archive, TOP + prefix, tree, epoch)
    os.replace(partial, output)
    print("source-bundle: %s, %d bytes" % (output, output.stat().st_size))


def check(args):
    """Compares the names in the archive with those of the trees."""
    trees = Trees(args)
    expected = trees.expected()
    found = []
    with tarfile.open(args.output, mode="r|gz") as archive:
        for member in archive:
            if not member.isdir():
                found.append(member.name)
    status = 0
    if len(found) != len(set(found)):
        print("source-bundle: a name is in the archive twice", file=sys.stderr)
        status = 1
    for what, difference in (("missing", expected - set(found)), ("not expected", set(found) - expected)):
        if difference:
            print("source-bundle: %d files %s, the first %s" % (len(difference), what, sorted(difference)[0]),
                  file=sys.stderr)
            status = 1
    if status == 0:
        print("source-bundle: %d files, as the trees list them" % len(found))
    return status


def main():
    """Runs a command and returns the exit status."""
    parser = argparse.ArgumentParser(usage="source-bundle.py write|check options")
    parser.add_argument("command", choices=("write", "check"))
    for option in ("root", "kernel-tree", "kernel-config", "busybox-config", "runtime-deps", "output"):
        parser.add_argument("--" + option, required=True)
    parser.add_argument("--ghci-source")
    parser.add_argument("--ghci-file", action="append", default=[])
    args = parser.parse_args()
    if bool(args.ghci_source) != bool(args.ghci_file):
        parser.error("give --ghci-source and --ghci-file together")
    try:
        if args.command == "write":
            write(args)
            return 0
        return check(args)
    except (BundleError, OSError, tarfile.TarError) as error:
        print("source-bundle: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
