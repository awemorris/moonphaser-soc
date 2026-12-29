#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Checks a gen_init_cpio root file system list and every file it references.

    check-root.py --list LIST --licenses FILE [--exclude FILE]...
        [--cross PREFIX] [--kernel-release RELEASE]
        [--forbid-path PATH]... [--root-mib N] [--keiland-model 0|1]

All checks run to completion and every problem is reported before returning 1:

  1. Every ELF program and library resolves its PT_INTERP and DT_NEEDED entries
     within the list using musl's search order (RUNPATH, /lib, /usr/local/lib,
     /usr/lib), following symbolic links.
  2. Runtime dlopen dependencies: /usr/lib/libGLESv2.so must resolve to an ELF
     file in the list; optional libraries (libxkbcommon.so.0, libasound.so.2)
     are checked against an allow-list and reported on one line.
  3. No compressed RISC-V instructions in any ELF (via no-compressed.py for
     executables and shared libraries, and check-objects.py for .ko objects).
  4. Every symbolic link target and every #! script interpreter resolves within
     the list.
  5. Kernel modules under /lib/modules/<release>/ have matching vermagic,
     license "GPL and additional rights", and ikvf_ghci depends on ikvf.
  6. Forbidden files are absent, /opt/keiland-ikvf/sbin/passkey has mode 0500,
     /etc/passwd has no password login, and every regular file is covered by
     --licenses with all required license texts present and non-empty.
  7. No regular file contains any path named by --forbid-path.
  8. A per-group and per-module size table is printed, and the total must not
     exceed 70% of --root-mib MiB.
"""

import argparse
import importlib.util
import os
import re
import stat
import struct
import subprocess
import sys
from pathlib import Path

ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
ET_REL = 1
ET_EXEC = 2
ET_DYN = 3
EM_RISCV = 243

PT_LOAD = 1
PT_DYNAMIC = 2
PT_INTERP = 3

DT_NULL = 0
DT_NEEDED = 1
DT_STRTAB = 5
DT_STRSZ = 10
DT_RPATH = 15
DT_RUNPATH = 29

SHT_DYNAMIC = 6

MUSL_DEFAULT_SEARCH = ("/lib", "/usr/local/lib", "/usr/lib")
REQUIRED_DLOPEN = (("/usr/lib/libGLESv2.so", "libGLESv2.so"),)
OPTIONAL_DLOPEN = ("libxkbcommon.so.0", "libasound.so.2")

FORBIDDEN_BASENAMES = ("Birch-Lake.png", "Lakeside.png")
FORBIDDEN_SECRET_NAMES = ("wpa_supplicant.conf", "id_rsa", "id_ed25519", "id_ecdsa", "shadow")
REQUIRED_MODULES = ("ikvf.ko", "ikvf_ghci.ko")
REQUIRED_MODULE_LICENSE = "GPL and additional rights"

MAX_SYMLINK_HOPS = 40
SCAN_CHUNK_BYTES = 1024 * 1024
SHEBANG_READ_BYTES = 512


class ListEntry:
    """One parsed line of the gen_init_cpio root list."""

    def __init__(self, kind, path, mode, source="", target=""):
        self.kind = kind
        self.path = path
        self.mode = mode
        self.source = source
        self.target = target


ROOT_DIR_ENTRY = ListEntry("dir", "/", 0o755)


def load_helper_module(module_name, file_path):
    """Loads a sibling Python helper module by absolute path."""
    spec = importlib.util.spec_from_file_location(module_name, str(file_path))
    if spec is None or spec.loader is None:
        raise RuntimeError("cannot load helper module %s" % file_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def parse_list(list_path, errors):
    """Reads a gen_init_cpio list and returns a dict mapping path to ListEntry."""
    entries = {}
    try:
        lines = Path(list_path).read_text(encoding="utf-8").splitlines()
    except OSError as error:
        errors.append("cannot read list %s: %s" % (list_path, error))
        return entries

    for lineno, raw in enumerate(lines, 1):
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        label = "%s:%d" % (list_path, lineno)
        words = stripped.split()
        kind = words[0]
        if kind == "dir" and len(words) == 5:
            path, mode_text = words[1], words[2]
            entry = ListEntry("dir", path, 0)
        elif kind == "nod" and len(words) == 8 and words[5] in ("c", "b"):
            path, mode_text = words[1], words[2]
            entry = ListEntry("nod", path, 0)
        elif kind == "file" and len(words) == 6:
            path, source, mode_text = words[1], words[2], words[3]
            entry = ListEntry("file", path, 0, source=source)
        elif kind == "slink" and len(words) == 6:
            path, target, mode_text = words[1], words[2], words[3]
            entry = ListEntry("slink", path, 0, target=target)
        else:
            errors.append("%s: invalid list line: %s" % (label, stripped))
            continue

        try:
            mode = int(mode_text, 8)
        except ValueError:
            errors.append("%s: invalid mode %s for %s" % (label, mode_text, path))
            continue
        if mode & (stat.S_ISUID | stat.S_ISGID):
            errors.append("%s: setuid or setgid bit set on %s (mode %04o)" % (label, path, mode))
        entry.mode = mode

        if path in entries:
            errors.append("%s: duplicate path in list: %s" % (label, path))
            continue
        entries[path] = entry
    return entries


def resolve_path(entries, path):
    """Resolves an absolute path within entries, following symbolic links.

    Returns (resolved_path, entry, error_text).  On success error_text is None;
    on failure resolved_path and entry are None.
    """
    if not path or not path.startswith("/"):
        return None, None, "path is not absolute: %r" % (path,)
    remaining = [part for part in path.split("/") if part]
    resolved = []
    hops = 0

    while remaining:
        comp = remaining.pop(0)
        if comp == ".":
            continue
        if comp == "..":
            if resolved:
                resolved.pop()
            continue
        current = "/" + "/".join(resolved + [comp])
        entry = entries.get(current)
        if entry is None:
            return None, None, "missing %s" % current
        if entry.kind == "slink":
            hops += 1
            if hops > MAX_SYMLINK_HOPS:
                return None, None, "too many symbolic links at %s" % current
            target = entry.target
            if not target:
                return None, None, "empty symbolic link target at %s" % current
            if target.startswith("/"):
                resolved = []
            target_parts = [part for part in target.split("/") if part]
            remaining = target_parts + remaining
        else:
            if remaining and entry.kind != "dir":
                return None, None, "not a directory: %s" % current
            resolved.append(comp)

    if not resolved:
        return "/", ROOT_DIR_ENTRY, None
    final = "/" + "/".join(resolved)
    entry = entries.get(final)
    if entry is None:
        return None, None, "missing %s" % final
    return final, entry, None


def read_cstr(data, offset, limit):
    """Reads a NUL-terminated UTF-8 string starting at offset within limit."""
    if offset < 0 or offset >= limit or limit > len(data):
        return None
    end = data.find(b"\0", offset, limit)
    if end < 0:
        return None
    return data[offset:end].decode("utf-8", "replace")


def parse_elf_sections(data):
    """Returns a list of (name, sh_type, sh_offset, sh_size, sh_link) for ELF64."""
    if len(data) < 64:
        return []
    shoff = struct.unpack_from("<Q", data, 40)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 58)
    if shoff == 0 or shentsize < 64 or shoff + shentsize > len(data):
        return []
    if shnum == 0:
        shnum = struct.unpack_from("<Q", data, shoff + 32)[0]
    if shstrndx == 0xffff:
        shstrndx = struct.unpack_from("<I", data, shoff + 40)[0]
    if shnum == 0 or shoff + shnum * shentsize > len(data) or shstrndx >= shnum:
        return []

    str_hdr = shoff + shstrndx * shentsize
    str_off, str_size = struct.unpack_from("<QQ", data, str_hdr + 24)
    str_end = str_off + str_size
    if str_end > len(data):
        return []

    sections = []
    for index in range(shnum):
        hdr = shoff + index * shentsize
        sh_name, sh_type = struct.unpack_from("<II", data, hdr)
        sh_offset, sh_size = struct.unpack_from("<QQ", data, hdr + 24)
        sh_link = struct.unpack_from("<I", data, hdr + 40)[0]
        name = read_cstr(data, str_off + sh_name, str_end) or ""
        sections.append((name, sh_type, sh_offset, sh_size, sh_link))
    return sections


def parse_elf(data):
    """Parses ELF64 little-endian metadata, PT_INTERP, DT_NEEDED, RUNPATH and .modinfo."""
    if len(data) < 64 or data[:4] != ELF_MAGIC:
        return None, "truncated ELF header"
    if data[4] != ELFCLASS64 or data[5] != ELFDATA2LSB:
        return None, "not a little-endian ELF64 file"
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)

    info = {
        "type": e_type,
        "machine": e_machine,
        "interp": None,
        "needed": [],
        "runpath": None,
        "rpath": None,
        "modinfo": None,
    }

    loads = []
    dynamic_segment = None
    if e_phoff != 0 and e_phnum != 0:
        if e_phentsize < 56 or e_phoff + e_phnum * e_phentsize > len(data):
            return None, "program header table lies outside file"
        for index in range(e_phnum):
            hdr = e_phoff + index * e_phentsize
            p_type, _, p_offset, p_vaddr, _, p_filesz, _, _ = struct.unpack_from("<IIQQQQQQ", data, hdr)
            if p_offset + p_filesz > len(data):
                return None, "program segment lies outside file"
            if p_type == PT_LOAD:
                loads.append((p_vaddr, p_offset, p_filesz))
            elif p_type == PT_INTERP:
                raw = data[p_offset:p_offset + p_filesz]
                nul = raw.find(b"\0")
                if nul >= 0:
                    raw = raw[:nul]
                info["interp"] = raw.decode("utf-8", "replace")
            elif p_type == PT_DYNAMIC:
                dynamic_segment = (p_offset, p_filesz)

    if dynamic_segment is not None:
        dyn_off, dyn_size = dynamic_segment
        needed_offsets = []
        strtab_vaddr = None
        strtab_size = None
        runpath_off = None
        rpath_off = None
        pos = dyn_off
        while pos + 16 <= dyn_off + dyn_size:
            d_tag, d_val = struct.unpack_from("<qQ", data, pos)
            pos += 16
            if d_tag == DT_NULL:
                break
            if d_tag == DT_NEEDED:
                needed_offsets.append(d_val)
            elif d_tag == DT_STRTAB:
                strtab_vaddr = d_val
            elif d_tag == DT_STRSZ:
                strtab_size = d_val
            elif d_tag == DT_RUNPATH:
                runpath_off = d_val
            elif d_tag == DT_RPATH:
                rpath_off = d_val

        strtab_file_off = None
        if strtab_vaddr is not None:
            for p_vaddr, p_offset, p_filesz in loads:
                if p_vaddr <= strtab_vaddr < p_vaddr + p_filesz:
                    strtab_file_off = p_offset + (strtab_vaddr - p_vaddr)
                    break
        if strtab_file_off is None or strtab_size is None:
            sections = parse_elf_sections(data)
            for _, sh_type, _, _, sh_link in sections:
                if sh_type == SHT_DYNAMIC and sh_link < len(sections):
                    _, _, strtab_file_off, strtab_size, _ = sections[sh_link]
                    break

        if needed_offsets or runpath_off is not None or rpath_off is not None:
            if strtab_file_off is None or strtab_size is None or strtab_file_off + strtab_size > len(data):
                return None, "missing or invalid dynamic string table"
            strtab_limit = strtab_file_off + strtab_size
            for off in needed_offsets:
                name = read_cstr(data, strtab_file_off + off, strtab_limit)
                if name is None:
                    return None, "invalid DT_NEEDED string offset %d" % off
                info["needed"].append(name)
            if runpath_off is not None:
                info["runpath"] = read_cstr(data, strtab_file_off + runpath_off, strtab_limit)
            if rpath_off is not None:
                info["rpath"] = read_cstr(data, strtab_file_off + rpath_off, strtab_limit)

    if e_type == ET_REL:
        sections = parse_elf_sections(data)
        for name, _, sh_offset, sh_size, _ in sections:
            if name == ".modinfo" and sh_offset + sh_size <= len(data):
                modinfo = {}
                for item in data[sh_offset:sh_offset + sh_size].split(b"\0"):
                    if not item:
                        continue
                    text = item.decode("utf-8", "replace")
                    if "=" in text:
                        key, value = text.split("=", 1)
                        modinfo.setdefault(key, []).append(value)
                info["modinfo"] = modinfo
                break

    return info, None


def expand_rpath(rpath_text, elf_dir):
    """Splits a colon-separated RUNPATH/RPATH and expands $ORIGIN."""
    dirs = []
    if not rpath_text:
        return dirs
    for item in rpath_text.split(":"):
        if not item:
            continue
        expanded = item.replace("${ORIGIN}", elf_dir).replace("$ORIGIN", elf_dir)
        expanded = os.path.normpath(expanded)
        if not expanded.startswith("/"):
            expanded = os.path.normpath(os.path.join(elf_dir, expanded))
        dirs.append(expanded)
    return dirs


def find_library(entries, elf_paths, soname, search_dirs):
    """Finds a shared library using musl's search path, returning its resolved path or None."""
    if "/" in soname:
        resolved, entry, _ = resolve_path(entries, soname)
        if resolved is not None and entry.kind == "file" and resolved in elf_paths:
            return resolved
        return None
    for directory in search_dirs:
        candidate = "/" + soname if directory == "/" else directory.rstrip("/") + "/" + soname
        resolved, entry, _ = resolve_path(entries, candidate)
        if resolved is not None and entry.kind == "file" and resolved in elf_paths:
            return resolved
    return None


def compile_glob(pattern):
    """Compiles a path glob where '*' and '?' do not cross '/'."""
    parts = ["^"]
    for ch in pattern:
        if ch == "*":
            parts.append("[^/]*")
        elif ch == "?":
            parts.append("[^/]")
        else:
            parts.append(re.escape(ch))
    parts.append("$")
    return re.compile("".join(parts))


def read_exclude_paths(paths, errors):
    """Reads --exclude files and returns the set of excluded paths."""
    excluded = set()
    for file_path in paths:
        try:
            lines = Path(file_path).read_text(encoding="utf-8").splitlines()
        except OSError as error:
            errors.append("cannot read exclude file %s: %s" % (file_path, error))
            continue
        for raw in lines:
            stripped = raw.strip()
            if not stripped or stripped.startswith("#"):
                continue
            excluded.add(stripped)
    return excluded


def read_licenses_table(file_path, errors):
    """Reads licenses.txt and returns (always_required, rules)."""
    always = []
    rules = []
    try:
        lines = Path(file_path).read_text(encoding="utf-8").splitlines()
    except OSError as error:
        errors.append("cannot read licenses table %s: %s" % (file_path, error))
        return always, rules

    for lineno, raw in enumerate(lines, 1):
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        words = stripped.split()
        if len(words) < 2:
            errors.append("%s:%d: expected PATTERN LICENSE_FILE..." % (file_path, lineno))
            continue
        pattern = words[0]
        lic_files = words[1:]
        for lic in lic_files:
            if not lic.startswith("/"):
                errors.append("%s:%d: license path must be absolute: %s" % (file_path, lineno, lic))
        if pattern == "@always":
            always.extend(lic_files)
        else:
            if not pattern.startswith("/"):
                errors.append("%s:%d: pattern must be absolute: %s" % (file_path, lineno, pattern))
                continue
            rules.append((pattern, compile_glob(pattern), lic_files))
    return always, rules


def check_elf_deps_and_instructions(entries, elf_data, elf_infos, cross, no_compressed, check_objects, errors):
    """Runs checks 1 (NEEDED/PT_INTERP), 2 (dlopen), and 3 (no compressed instructions)."""
    elf_paths = set(elf_infos.keys())

    for path in sorted(elf_infos):
        entry = entries[path]
        info = elf_infos[path]
        e_type = info["type"]

        # Check 3: RISC-V architecture and no compressed instructions.
        if info["machine"] != EM_RISCV:
            errors.append("%s: not a RISC-V ELF (e_machine=%d)" % (path, info["machine"]))
        elif e_type == ET_REL:
            try:
                found, instructions = check_objects.problem(cross, entry.source, [])
            except (OSError, subprocess.CalledProcessError) as error:
                found, instructions = str(error), 0
            if found is not None:
                errors.append("%s: %s" % (path, found))
            elif instructions == 0:
                errors.append("%s: no instructions found in object" % path)
        else:
            found = no_compressed.problem(elf_data[path])
            if found is not None:
                errors.append("%s: %s" % (path, found))

        if e_type not in (ET_EXEC, ET_DYN):
            continue

        # Check 1: PT_INTERP and DT_NEEDED.
        interp = info["interp"]
        if interp is not None:
            resolved, target_entry, reason = resolve_path(entries, interp)
            if resolved is None:
                errors.append("%s: PT_INTERP %s not found (%s)" % (path, interp, reason))
            elif target_entry.kind != "file" or resolved not in elf_paths:
                errors.append("%s: PT_INTERP %s does not resolve to an ELF file" % (path, interp))

        rpath_raw = info["runpath"] if info["runpath"] is not None else info["rpath"]
        search_dirs = expand_rpath(rpath_raw, os.path.dirname(path)) + list(MUSL_DEFAULT_SEARCH)
        for needed in info["needed"]:
            if find_library(entries, elf_paths, needed, search_dirs) is None:
                errors.append("%s: NEEDED %s not found (searched %s)" %
                              (path, needed, ":".join(search_dirs)))

    # Check 2: runtime dlopen libraries.
    for req_path, req_name in REQUIRED_DLOPEN:
        resolved, target_entry, reason = resolve_path(entries, req_path)
        if resolved is None:
            errors.append("required dlopen library %s (%s) not found (%s)" % (req_name, req_path, reason))
        elif target_entry.kind != "file" or resolved not in elf_paths:
            errors.append("required dlopen library %s (%s) is not an ELF file" % (req_name, req_path))

    optional_notes = []
    for opt_name in OPTIONAL_DLOPEN:
        found_at = find_library(entries, elf_paths, opt_name, MUSL_DEFAULT_SEARCH)
        if found_at is None:
            optional_notes.append("%s (absent, allowed)" % opt_name)
        else:
            optional_notes.append("%s (present: %s)" % (opt_name, found_at))
    print("check-root: optional dlopen: %s" % ", ".join(optional_notes))


def check_links_and_scripts(entries, shebangs, errors):
    """Runs check 4: symbolic link targets and #! script interpreters."""
    for path in sorted(entries):
        entry = entries[path]
        if entry.kind == "slink":
            resolved, _, reason = resolve_path(entries, path)
            if resolved is None:
                errors.append("broken symlink %s -> %s (%s)" % (path, entry.target, reason))
        elif entry.kind == "file" and path in shebangs:
            first_line = shebangs[path]
            text = first_line.decode("utf-8", "replace").lstrip(" \t")
            parts = text.split()
            if not parts:
                errors.append("%s: empty #! interpreter" % path)
                continue
            interp = parts[0]
            if "\r" in interp:
                errors.append("%s: #! interpreter contains CR: %r" % (path, interp))
                continue
            resolved, target_entry, reason = resolve_path(entries, interp)
            if resolved is None:
                errors.append("%s: #! interpreter %s not found (%s)" % (path, interp, reason))
            elif target_entry.kind != "file":
                errors.append("%s: #! interpreter %s is not a regular file" % (path, interp))
            elif (target_entry.mode & 0o111) == 0:
                errors.append("%s: #! interpreter %s is not executable (mode %04o)" %
                              (path, interp, target_entry.mode))


def check_kernel_modules(entries, elf_infos, expected_release, errors):
    """Runs check 5: .ko vermagic, license, and module dependencies."""
    releases = set()
    modules = {}

    for path in sorted(entries):
        entry = entries[path]
        if entry.kind != "file" or not path.endswith(".ko"):
            continue
        parts = path.split("/")
        if len(parts) < 5 or parts[1] != "lib" or parts[2] != "modules":
            errors.append("kernel module outside /lib/modules/<release>/: %s" % path)
            continue
        release = parts[3]
        releases.add(release)
        if expected_release is not None and release != expected_release:
            errors.append("%s: module release directory %s does not match %s" %
                          (path, release, expected_release))
        basename = parts[-1]
        if basename in modules:
            errors.append("duplicate kernel module %s (%s and %s)" %
                          (basename, modules[basename][0], path))
            continue
        modules[basename] = (path, release)

    if len(releases) > 1:
        errors.append("multiple kernel release directories under /lib/modules: %s" %
                      ", ".join(sorted(releases)))

    target_release = expected_release
    if target_release is None and len(releases) == 1:
        target_release = next(iter(releases))

    for required in REQUIRED_MODULES:
        if required not in modules:
            errors.append("required kernel module %s is missing under /lib/modules/" % required)

    present_names = {os.path.splitext(name)[0].replace("-", "_") for name in modules}

    for basename in sorted(modules):
        path, dir_release = modules[basename]
        info = elf_infos.get(path)
        if info is None or info["type"] != ET_REL:
            errors.append("%s: kernel module is not an ELF relocatable object" % path)
            continue
        modinfo = info["modinfo"]
        if modinfo is None:
            errors.append("%s: missing .modinfo section" % path)
            continue

        vermagics = modinfo.get("vermagic", [])
        if len(vermagics) != 1:
            errors.append("%s: expected one vermagic entry, found %d" % (path, len(vermagics)))
        else:
            words = vermagics[0].split()
            mod_release = words[0] if words else ""
            want_release = target_release if target_release is not None else dir_release
            if mod_release != want_release:
                errors.append("%s: vermagic release %r does not match %r" %
                              (path, mod_release, want_release))

        licenses = modinfo.get("license", [])
        if REQUIRED_MODULE_LICENSE not in licenses:
            errors.append("%s: module license %r is not %r" %
                          (path, licenses, REQUIRED_MODULE_LICENSE))

        dep_entries = modinfo.get("depends", [])
        deps = []
        for raw_dep in dep_entries:
            for item in raw_dep.split(","):
                cleaned = item.strip().replace("-", "_")
                if cleaned:
                    deps.append(cleaned)
        if basename == "ikvf_ghci.ko" and "ikvf" not in deps:
            errors.append("%s: ikvf_ghci must depend on ikvf (depends=%r)" % (path, deps))
        for dep in deps:
            if dep not in present_names:
                errors.append("%s: depends on missing module %s" % (path, dep))


def check_forbidden_and_licenses(entries, file_sizes, excluded, always_licenses, license_rules,
                                 keiland_model, errors):
    """Runs check 6: forbidden items, security/mode checks, and license coverage."""
    for path in sorted(entries):
        if path in excluded:
            errors.append("excluded path is present in image: %s" % path)
        parts = path.split("/")[1:]
        basename = parts[-1] if parts else ""
        if basename in FORBIDDEN_BASENAMES:
            errors.append("forbidden file is present in image: %s" % path)
        if ".ssh" in parts or basename in FORBIDDEN_SECRET_NAMES:
            errors.append("private or secret file is present in image: %s" % path)
        if not keiland_model:
            if "qs40" in parts or path == "/opt/keiland-ikvf/share/mview" or path.startswith("/opt/keiland-ikvf/share/mview/"):
                errors.append("mview model qs40 is forbidden when KEILAND_MODEL=0: %s" % path)

    passkey = entries.get("/opt/keiland-ikvf/sbin/passkey")
    if passkey is not None and (passkey.kind != "file" or passkey.mode != 0o500):
        errors.append("/opt/keiland-ikvf/sbin/passkey must be a regular file with mode 0500 (got %s %04o)" %
                      (passkey.kind, passkey.mode))

    passwd = entries.get("/etc/passwd")
    if passwd is not None and passwd.kind == "file":
        try:
            text = Path(passwd.source).read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), 1):
                if not line:
                    continue
                fields = line.split(":")
                if len(fields) != 7 or fields[1] != "*":
                    errors.append("/etc/passwd:%d: must have 7 fields with '*' password field" % lineno)
        except OSError as error:
            errors.append("cannot read /etc/passwd (%s): %s" % (passwd.source, error))

    group = entries.get("/etc/group")
    if group is not None and group.kind == "file":
        try:
            text = Path(group.source).read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), 1):
                if not line:
                    continue
                fields = line.split(":")
                if len(fields) != 4 or fields[1] != "*":
                    errors.append("/etc/group:%d: must have 4 fields with '*' password field" % lineno)
        except OSError as error:
            errors.append("cannot read /etc/group (%s): %s" % (group.source, error))

    apps_conf = entries.get("/opt/keiland-ikvf/etc/keiland/apps.conf")
    if apps_conf is not None and apps_conf.kind == "file":
        try:
            text = Path(apps_conf.source).read_text(encoding="utf-8", errors="replace")
            for lineno, line in enumerate(text.splitlines(), 1):
                stripped = line.strip()
                if not stripped or stripped.startswith("#"):
                    continue
                fields = stripped.split("|")
                if len(fields) < 2:
                    continue
                cmd_parts = fields[1].split()
                if not cmd_parts:
                    continue
                prog = cmd_parts[0]
                if not keiland_model and os.path.basename(prog) == "mview":
                    errors.append("/opt/keiland-ikvf/etc/keiland/apps.conf:%d: mview entry present while KEILAND_MODEL=0" %
                                  lineno)
                resolved, target_entry, reason = resolve_path(entries, prog)
                if resolved is None:
                    errors.append("/opt/keiland-ikvf/etc/keiland/apps.conf:%d: program %s not found (%s)" %
                                  (lineno, prog, reason))
                elif target_entry.kind != "file" or (target_entry.mode & 0o111) == 0:
                    errors.append("/opt/keiland-ikvf/etc/keiland/apps.conf:%d: program %s is not executable" %
                                  (lineno, prog))
        except OSError as error:
            errors.append("cannot read apps.conf (%s): %s" % (apps_conf.source, error))

    # License table check.
    required_licenses = {}
    for lic in always_licenses:
        required_licenses.setdefault(lic, []).append("@always")

    unmatched_files = []
    for path in sorted(entries):
        entry = entries[path]
        if entry.kind != "file":
            continue
        matched_any = False
        for _, regex, lic_files in license_rules:
            if regex.match(path):
                matched_any = True
                for lic in lic_files:
                    required_licenses.setdefault(lic, []).append(path)
        if not matched_any:
            unmatched_files.append(path)

    qs40_warned = False
    for path in unmatched_files:
        if path in required_licenses:
            continue
        if keiland_model and path.startswith("/opt/keiland-ikvf/share/mview/qs40/"):
            if not qs40_warned:
                print("check-root: warning: KEILAND_MODEL=1 includes qs40 model; do not distribute this image")
                qs40_warned = True
            continue
        errors.append("no license rule matches %s" % path)

    for lic_path in sorted(required_licenses):
        lic_entry = entries.get(lic_path)
        if lic_entry is None or lic_entry.kind != "file":
            errors.append("missing license text %s (required by %s)" %
                          (lic_path, required_licenses[lic_path][0]))
        elif file_sizes.get(lic_path, 0) == 0:
            errors.append("empty license text %s (required by %s)" %
                          (lic_path, required_licenses[lic_path][0]))


def check_forbidden_paths_in_files(entries, forbid_paths, errors):
    """Runs check 7: ensures no build directory path remains in any file."""
    needles = []
    seen = set()
    for raw in forbid_paths:
        candidates = [raw.rstrip("/"), os.path.realpath(raw).rstrip("/")]
        for item in candidates:
            if len(item) < 2 or item in seen:
                continue
            seen.add(item)
            needles.append((item, item.encode("utf-8")))
    if not needles:
        return

    overlap = max(len(needle) for _, needle in needles) - 1
    for path in sorted(entries):
        entry = entries[path]
        if entry.kind != "file":
            continue
        found_here = set()
        try:
            with open(entry.source, "rb") as stream:
                tail = b""
                while True:
                    chunk = stream.read(SCAN_CHUNK_BYTES)
                    if not chunk:
                        break
                    window = tail + chunk
                    for text, needle in needles:
                        if text not in found_here and needle in window:
                            found_here.add(text)
                            errors.append("%s: contains forbidden build path %s" % (path, text))
                    tail = window[-overlap:] if overlap > 0 else b""
        except OSError as error:
            errors.append("cannot read %s (%s): %s" % (path, entry.source, error))


def size_bucket(path):
    """Returns the reporting bucket name for a regular file path."""
    if path.startswith("/lib/modules/") and path.endswith(".ko"):
        return path
    if path.startswith("/opt/keiland-ikvf/share/"):
        parts = path.split("/")
        if len(parts) >= 5:
            return "/opt/keiland-ikvf/share/" + parts[4]
        return "/opt/keiland-ikvf/share"
    if path.startswith("/opt/keiland-ikvf/"):
        parts = path.split("/")
        if len(parts) >= 4:
            return "/opt/keiland-ikvf/" + parts[3]
        return "/opt/keiland-ikvf"
    if path.startswith("/usr/share/"):
        parts = path.split("/")
        if len(parts) >= 4:
            return "/usr/share/" + parts[3]
        return "/usr/share"
    if path.startswith("/usr/"):
        parts = path.split("/")
        if len(parts) >= 3:
            return "/usr/" + parts[2]
        return "/usr"
    parts = path.split("/")
    if len(parts) >= 2:
        return "/" + parts[1]
    return "/"


def check_sizes(entries, file_sizes, root_mib, errors):
    """Runs check 8: prints size breakdown and checks the 70% ROOT_MIB limit."""
    buckets = {}
    total_bytes = 0
    total_files = 0
    for path in sorted(entries):
        entry = entries[path]
        if entry.kind != "file":
            continue
        size = file_sizes.get(path, 0)
        bucket = size_bucket(path)
        count, acc = buckets.get(bucket, (0, 0))
        buckets[bucket] = (count + 1, acc + size)
        total_bytes += size
        total_files += 1

    mib = 1024 * 1024
    limit_bytes = (root_mib * mib * 7) // 10
    print("check-root: size breakdown:")
    for bucket in sorted(buckets):
        count, acc = buckets[bucket]
        print("  %-44s %4d files  %10d bytes (%6.2f MiB)" %
              (bucket, count, acc, acc / mib))
    print("  %-44s %4d files  %10d bytes (%6.2f MiB)" %
          ("TOTAL", total_files, total_bytes, total_bytes / mib))
    print("  %-44s %4s        %10d bytes (%6.2f MiB, 70%% of %d MiB)" %
          ("LIMIT", "", limit_bytes, limit_bytes / mib, root_mib))

    if total_bytes > limit_bytes:
        errors.append("total size %d bytes (%.2f MiB) exceeds 70%% of %d MiB (%d bytes)" %
                      (total_bytes, total_bytes / mib, root_mib, limit_bytes))


def main():
    """Runs all root file system checks and returns the exit status."""
    parser = argparse.ArgumentParser(
        usage="check-root.py --list LIST --licenses FILE [--exclude FILE]... "
              "[--cross PREFIX] [--kernel-release RELEASE] [--forbid-path PATH]... "
              "[--root-mib N] [--keiland-model 0|1]"
    )
    parser.add_argument("--list", required=True, dest="list_path")
    parser.add_argument("--licenses", required=True)
    parser.add_argument("--exclude", action="append", default=[])
    parser.add_argument("--cross", default="riscv64-linux-gnu-")
    parser.add_argument("--kernel-release")
    parser.add_argument("--forbid-path", action="append", default=[])
    parser.add_argument("--root-mib", type=int, default=512)
    parser.add_argument("--keiland-model", choices=("0", "1"), default="0")
    args = parser.parse_args()

    if args.root_mib <= 0:
        parser.error("--root-mib must be positive")

    here = Path(__file__).resolve().parent
    repo_root = here.parents[1]
    no_compressed = load_helper_module("no_compressed", repo_root / "fw/mp1-common/no-compressed.py")
    check_objects = load_helper_module("check_objects", here / "check-objects.py")

    errors = []
    entries = parse_list(args.list_path, errors)
    excluded = read_exclude_paths(args.exclude, errors)
    always_licenses, license_rules = read_licenses_table(args.licenses, errors)

    file_sizes = {}
    elf_data = {}
    elf_infos = {}
    shebangs = {}

    for path in sorted(entries):
        entry = entries[path]
        if entry.kind != "file":
            continue
        try:
            st = os.stat(entry.source)
            if not stat.S_ISREG(st.st_mode):
                errors.append("%s: source %s is not a regular file" % (path, entry.source))
                continue
            file_sizes[path] = st.st_size
            with open(entry.source, "rb") as stream:
                head = stream.read(SHEBANG_READ_BYTES)
                if head.startswith(ELF_MAGIC):
                    data = head + stream.read()
                else:
                    data = None
        except OSError as error:
            errors.append("%s: cannot read %s: %s" % (path, entry.source, error))
            continue

        if data is not None:
            info, elf_error = parse_elf(data)
            if elf_error is not None:
                errors.append("%s: %s" % (path, elf_error))
            else:
                elf_data[path] = data
                elf_infos[path] = info
        elif head.startswith(b"#!"):
            shebangs[path] = head.split(b"\n", 1)[0][2:]

    check_elf_deps_and_instructions(entries, elf_data, elf_infos, args.cross,
                                    no_compressed, check_objects, errors)
    check_links_and_scripts(entries, shebangs, errors)
    check_kernel_modules(entries, elf_infos, args.kernel_release, errors)
    check_forbidden_and_licenses(entries, file_sizes, excluded, always_licenses, license_rules,
                                 args.keiland_model == "1", errors)
    check_forbidden_paths_in_files(entries, args.forbid_path, errors)
    check_sizes(entries, file_sizes, args.root_mib, errors)

    if errors:
        for message in errors:
            print("check-root: %s" % message, file=sys.stderr)
        print("check-root: FAIL (%d problems)" % len(errors), file=sys.stderr)
        return 1

    print("check-root: OK (%d entries, %d ELFs)" % (len(entries), len(elf_infos)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
