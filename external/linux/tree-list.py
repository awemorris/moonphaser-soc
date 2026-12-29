#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Builds a gen_init_cpio root file system list from a base list and one or
more directory trees.

    tree-list.py [--base LIST]... [--tree DIR...]... [--exclude FILE]...
        --output LIST

Each --base LIST has lines in the format gen_init_cpio and rootfs-tar.py read:

    dir NAME MODE UID GID
    nod NAME MODE UID GID c|b MAJOR MINOR
    file NAME SOURCE MODE UID GID
    slink NAME TARGET MODE UID GID

Each --tree DIR is added under / with owner 0:0 and the lower nine bits of each
entry's mode.  Directories are written before their contents, in sorted name
order.  Duplicate paths fail unless both entries are directories with the same
mode.  Names with whitespace, entries other than regular files, directories and
symbolic links, and setuid or setgid modes fail.  Every path named in an
--exclude file must actually exist in the inputs, or the run fails.
"""

import argparse
import os
import stat
import sys
from pathlib import Path


class Entry:
    """One entry of the output gen_init_cpio list."""

    def __init__(self, kind, path, mode, source="", target="", dev_type="", major=0, minor=0):
        self.kind = kind
        self.path = path
        self.mode = mode
        self.source = source
        self.target = target
        self.dev_type = dev_type
        self.major = major
        self.minor = minor

    def format_line(self):
        """Returns the entry formatted as a gen_init_cpio line."""
        mode_text = "%04o" % self.mode
        if self.kind == "dir":
            return "dir %s %s 0 0" % (self.path, mode_text)
        if self.kind == "nod":
            return "nod %s %s 0 0 %s %d %d" % (self.path, mode_text, self.dev_type, self.major, self.minor)
        if self.kind == "file":
            return "file %s %s %s 0 0" % (self.path, self.source, mode_text)
        if self.kind == "slink":
            return "slink %s %s %s 0 0" % (self.path, self.target, mode_text)
        raise ValueError("unknown entry kind: %s" % self.kind)


def has_whitespace(text):
    """Returns True if text contains any whitespace character."""
    return any(ch.isspace() for ch in text)


def validate_path(path, label, errors):
    """Checks that path is a clean absolute path without whitespace."""
    if not path or not path.startswith("/"):
        errors.append("%s: path must start with '/': %r" % (label, path))
        return False
    if has_whitespace(path) or "\0" in path:
        errors.append("%s: path contains whitespace or NUL: %r" % (label, path))
        return False
    if path == "/":
        errors.append("%s: root directory '/' must not be listed" % label)
        return False
    if path.endswith("/") or "//" in path:
        errors.append("%s: path is not normalized: %s" % (label, path))
        return False
    parts = path.split("/")[1:]
    if any(part in (".", "..") for part in parts):
        errors.append("%s: path contains '.' or '..': %s" % (label, path))
        return False
    return True


def parse_mode(text, label, errors):
    """Parses an octal mode and rejects setuid and setgid bits."""
    try:
        mode = int(text, 8)
    except ValueError:
        errors.append("%s: invalid mode: %s" % (label, text))
        return None
    if mode < 0 or mode > 0o7777:
        errors.append("%s: mode out of range: %s" % (label, text))
        return None
    if mode & (stat.S_ISUID | stat.S_ISGID):
        errors.append("%s: setuid or setgid mode not allowed: %04o" % (label, mode))
        return None
    return mode


def read_excludes(paths, errors):
    """Reads --exclude files and returns the set of excluded paths."""
    excludes = set()
    for file_path in paths:
        try:
            lines = Path(file_path).read_text(encoding="utf-8").splitlines()
        except OSError as error:
            errors.append("cannot read exclude file %s: %s" % (file_path, error))
            continue
        for lineno, raw in enumerate(lines, 1):
            stripped = raw.strip()
            if not stripped or stripped.startswith("#"):
                continue
            label = "%s:%d" % (file_path, lineno)
            if not validate_path(stripped, label, errors):
                continue
            if stripped in excludes:
                errors.append("%s: duplicate exclude path: %s" % (label, stripped))
                continue
            excludes.add(stripped)
    return excludes


def is_under_excluded(path, excludes):
    """Returns the matching excluded path (exact or ancestor), or None."""
    if path in excludes:
        return path
    parent = os.path.dirname(path)
    while parent and parent != "/":
        if parent in excludes:
            return parent
        parent = os.path.dirname(parent)
    return None


def add_entry(entries, entry, origin, errors):
    """Inserts entry into entries, checking for duplicates and mode clashes."""
    existing = entries.get(entry.path)
    if existing is None:
        entries[entry.path] = entry
        return
    if existing.kind == "dir" and entry.kind == "dir":
        if existing.mode != entry.mode:
            errors.append("%s: directory %s has mode %04o, previously %04o" %
                          (origin, entry.path, entry.mode, existing.mode))
        return
    errors.append("%s: duplicate path %s" % (origin, entry.path))


def read_base(file_path, entries, excludes, matched_excludes, errors):
    """Reads a base gen_init_cpio list file."""
    try:
        lines = Path(file_path).read_text(encoding="utf-8").splitlines()
    except OSError as error:
        errors.append("cannot read base list %s: %s" % (file_path, error))
        return
    for lineno, raw in enumerate(lines, 1):
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        label = "%s:%d" % (file_path, lineno)
        words = stripped.split()
        kind = words[0]
        if kind == "dir" and len(words) == 5:
            path, mode_text, uid_text, gid_text = words[1:5]
            if not validate_path(path, label, errors):
                continue
            matched = is_under_excluded(path, excludes)
            if matched is not None:
                matched_excludes.add(matched)
                continue
            mode = parse_mode(mode_text, "%s (%s)" % (label, path), errors)
            if mode is None:
                continue
            if uid_text != "0" or gid_text != "0":
                errors.append("%s: %s owner must be 0:0, got %s:%s" % (label, path, uid_text, gid_text))
                continue
            add_entry(entries, Entry("dir", path, mode), label, errors)
        elif kind == "nod" and len(words) == 8 and words[5] in ("c", "b"):
            path, mode_text, uid_text, gid_text, dev_type, major_text, minor_text = words[1:8]
            if not validate_path(path, label, errors):
                continue
            matched = is_under_excluded(path, excludes)
            if matched is not None:
                matched_excludes.add(matched)
                continue
            mode = parse_mode(mode_text, "%s (%s)" % (label, path), errors)
            if mode is None:
                continue
            if uid_text != "0" or gid_text != "0":
                errors.append("%s: %s owner must be 0:0, got %s:%s" % (label, path, uid_text, gid_text))
                continue
            try:
                major = int(major_text)
                minor = int(minor_text)
            except ValueError:
                errors.append("%s: %s invalid device numbers %s %s" % (label, path, major_text, minor_text))
                continue
            add_entry(entries, Entry("nod", path, mode, dev_type=dev_type, major=major, minor=minor), label, errors)
        elif kind == "file" and len(words) == 6:
            path, source, mode_text, uid_text, gid_text = words[1:6]
            if not validate_path(path, label, errors):
                continue
            matched = is_under_excluded(path, excludes)
            if matched is not None:
                matched_excludes.add(matched)
                continue
            mode = parse_mode(mode_text, "%s (%s)" % (label, path), errors)
            if mode is None:
                continue
            if uid_text != "0" or gid_text != "0":
                errors.append("%s: %s owner must be 0:0, got %s:%s" % (label, path, uid_text, gid_text))
                continue
            add_entry(entries, Entry("file", path, mode, source=source), label, errors)
        elif kind == "slink" and len(words) == 6:
            path, target, mode_text, uid_text, gid_text = words[1:6]
            if not validate_path(path, label, errors):
                continue
            matched = is_under_excluded(path, excludes)
            if matched is not None:
                matched_excludes.add(matched)
                continue
            if has_whitespace(target) or "\0" in target:
                errors.append("%s: %s symlink target contains whitespace: %r" % (label, path, target))
                continue
            mode = parse_mode(mode_text, "%s (%s)" % (label, path), errors)
            if mode is None:
                continue
            if uid_text != "0" or gid_text != "0":
                errors.append("%s: %s owner must be 0:0, got %s:%s" % (label, path, uid_text, gid_text))
                continue
            add_entry(entries, Entry("slink", path, mode, target=target), label, errors)
        else:
            errors.append("%s: invalid list line: %s" % (label, stripped))


def walk_tree(tree_root, entries, excludes, matched_excludes, errors):
    """Walks a staging directory tree and adds its contents under /."""
    root_abs = os.path.abspath(tree_root)
    if not os.path.isdir(root_abs):
        errors.append("tree is not a directory: %s" % tree_root)
        return

    def descend(host_dir, dest_prefix):
        try:
            names = sorted(os.listdir(host_dir))
        except OSError as error:
            errors.append("cannot list directory %s: %s" % (host_dir, error))
            return
        for name in names:
            host_path = os.path.join(host_dir, name)
            dest_path = dest_prefix + "/" + name if dest_prefix != "/" else "/" + name
            if has_whitespace(name) or "\0" in name:
                errors.append("%s: name contains whitespace: %s" % (tree_root, dest_path))
                continue
            if dest_path in excludes:
                matched_excludes.add(dest_path)
                continue
            try:
                info = os.lstat(host_path)
            except OSError as error:
                errors.append("cannot stat %s: %s" % (host_path, error))
                continue
            raw_mode = info.st_mode
            if raw_mode & (stat.S_ISUID | stat.S_ISGID):
                errors.append("%s: setuid or setgid bit set on %s (mode %04o)" %
                              (tree_root, dest_path, stat.S_IMODE(raw_mode)))
                continue
            mode = raw_mode & 0o777
            if stat.S_ISDIR(raw_mode):
                add_entry(entries, Entry("dir", dest_path, mode), tree_root, errors)
                descend(host_path, dest_path)
            elif stat.S_ISREG(raw_mode):
                if has_whitespace(host_path) or "\0" in host_path:
                    errors.append("%s: source path contains whitespace: %r" % (tree_root, host_path))
                    continue
                add_entry(entries, Entry("file", dest_path, mode, source=host_path), tree_root, errors)
            elif stat.S_ISLNK(raw_mode):
                try:
                    target = os.readlink(host_path)
                except OSError as error:
                    errors.append("cannot readlink %s: %s" % (host_path, error))
                    continue
                if not target or has_whitespace(target) or "\0" in target:
                    errors.append("%s: symlink %s has empty or whitespace target: %r" %
                                  (tree_root, dest_path, target))
                    continue
                add_entry(entries, Entry("slink", dest_path, mode, target=target), tree_root, errors)
            else:
                errors.append("%s: unsupported file type at %s (mode %#o)" %
                              (tree_root, dest_path, raw_mode))

    descend(root_abs, "/")


def check_parents(entries, errors):
    """Checks that every entry's parent directory is present as a directory."""
    for path in sorted(entries):
        parent = os.path.dirname(path)
        if parent == "/":
            continue
        parent_entry = entries.get(parent)
        if parent_entry is None or parent_entry.kind != "dir":
            errors.append("missing parent directory %s for %s" % (parent, path))


def write_output(output_path, entries):
    """Writes the sorted list atomically to output_path."""
    ordered = sorted(entries.keys(), key=lambda path: path.split("/"))
    content = "".join(entries[path].format_line() + "\n" for path in ordered)
    output = Path(output_path)
    output.parent.mkdir(parents=True, exist_ok=True)
    partial = output.with_name(output.name + ".partial")
    partial.write_text(content, encoding="utf-8")
    os.replace(partial, output)


def main():
    """Builds the list and returns the exit status."""
    parser = argparse.ArgumentParser(
        usage="tree-list.py [--base LIST]... [--tree DIR...]... [--exclude FILE]... --output LIST"
    )
    parser.add_argument("--base", action="append", default=[])
    parser.add_argument("--tree", action="append", nargs="+", default=[])
    parser.add_argument("--exclude", action="append", default=[])
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    trees = [directory for group in args.tree for directory in group]
    if not args.base and not trees:
        parser.error("give at least one --base or --tree")

    errors = []
    entries = {}
    excludes = read_excludes(args.exclude, errors)
    matched_excludes = set()

    for base_path in args.base:
        read_base(base_path, entries, excludes, matched_excludes, errors)

    for tree_path in trees:
        walk_tree(tree_path, entries, excludes, matched_excludes, errors)

    for missing in sorted(excludes - matched_excludes):
        errors.append("excluded path not found in inputs: %s" % missing)

    check_parents(entries, errors)

    if errors:
        for message in errors:
            print("tree-list: %s" % message, file=sys.stderr)
        return 1

    try:
        write_output(args.output, entries)
    except OSError as error:
        print("tree-list: cannot write %s: %s" % (args.output, error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
