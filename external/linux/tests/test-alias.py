#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Tries the addresses and the memory types of page table entries with the
uncached alias of the RAM, on the host.

    test-alias.py --tree DIR --autoconf F --work DIR [--cc CC]

The functions and macros under test are taken out of the headers of the patched
kernel tree DIR and compiled with the configuration F of the build, so that
this file holds no copy of them.  What it expects comes from the memory map of
mp1: 1 GiB of RAM at 0x80000000, seen again without the caches at
0x840000000.  DIR of --work is where a new directory is made and left.
"""

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

# What is taken from each header, in an order that compiles.
MACROS_64 = ("_PAGE_PFN_MASK", "_PAGE_NOCACHE_SVPBMT", "_PAGE_IO_SVPBMT", "_PAGE_MTMASK_SVPBMT",
             "_PAGE_NOCACHE", "_PAGE_IO", "_PAGE_MTMASK", "_PAGE_CHG_MASK")
FUNCTIONS_64 = ("pfn_pud", "_pud_pfn", "pfn_pmd", "_pmd_pfn")
MACROS = ("__page_val_to_pfn", "_PAGE_KERNEL")
FUNCTIONS = ("pte_pfn", "pfn_pte", "pte_pgprot", "pte_modify", "pgprot_noncached", "pgprot_writecombine")

# The parts of the kernel that the code above needs.
STUBS = """
#include <stdbool.h>
#include <stdio.h>

#define PAGE_SHIFT 12
#define GENMASK(h, l) (((2UL << (h)) - 1) & ~((1UL << (l)) - 1))
#define __always_inline inline
#define ALT_THEAD_PMA(value)
typedef unsigned long u64;
typedef struct { unsigned long pte; } pte_t;
typedef struct { unsigned long pmd; } pmd_t;
typedef struct { unsigned long pud; } pud_t;
typedef struct { unsigned long pgprot; } pgprot_t;
#define __pte(x) ((pte_t) { (x) })
#define __pmd(x) ((pmd_t) { (x) })
#define __pud(x) ((pud_t) { (x) })
#define __pgprot(x) ((pgprot_t) { (x) })
#define pte_val(x) ((x).pte)
#define pmd_val(x) ((x).pmd)
#define pud_val(x) ((x).pud)
#define pgprot_val(x) ((x).pgprot)

static inline bool has_svnapot(void) { return false; }
static inline unsigned long pte_napot(pte_t pte) { (void)pte; return 0; }
"""

# Every number here is from the memory map and the Sv39 entry format: bits 10
# to 53 hold the page, bits 61 and 62 the memory type of Svpbmt, and 0xe7 is
# valid, readable, writable, global, accessed and dirty.
CHECKS = r"""
#define ALIAS_OFFSET	0x7c0000000UL
#define KERNEL_BITS	0xe7UL
#define READ_ONLY_BITS	0xe3UL
#define NOCACHE_BIT	(1UL << 61)
#define IO_BIT		(1UL << 62)
#define PAGE_FIELD(e)	(((e) >> 10) & ((1UL << 44) - 1))

static unsigned long done;
static int failed;

static void check(int good, const char *what, unsigned long address, int type)
{
	done++;
	if (!good) {
		failed = 1;
		fprintf(stderr, "test-alias: FAIL: %s at 0x%lx, type %d\n", what, address, type);
	}
}

static const struct {
	unsigned long address;
	bool ram;
} places[] = {
	{ 0x80000000UL, true },		/* the first page of the RAM */
	{ 0x80001000UL, true },
	{ 0x9234a000UL, true },
	{ 0xbffff000UL, true },		/* the last one */
	{ 0x7ffff000UL, false },	/* just below the RAM */
	{ 0xc0000000UL, false },	/* just above it */
	{ 0x10000000UL, false },	/* the UART */
	{ 0x10010000UL, false },	/* the system registers */
	{ 0x30000000UL, false },	/* the configuration space of PCIe */
	{ 0x40000000UL, false },	/* the 32 bit window of PCIe */
	{ 0x5ffff000UL, false },
	{ 0x400000000UL, false },	/* the 64 bit window of PCIe */
	{ 0x7fffff000UL, false },
	{ 0x83ffff000UL, false },	/* just below the alias */
	{ 0x880000000UL, false },	/* just above it */
};

/* The memory types: cached, write combined and not cached at all. */
static pgprot_t with_type(unsigned long bits, int type)
{
	pgprot_t prot = __pgprot(bits);

	if (type == 1)
		return pgprot_writecombine(prot);
	if (type == 2)
		return pgprot_noncached(prot);
	return prot;
}

int main(void)
{
	unsigned long i, page, entry_page, raw;
	int type, other;
	pte_t pte, changed;
	pmd_t pmd;
	pud_t pud;
	pgprot_t prot;
	bool moved;

	check(pgprot_val(with_type(KERNEL_BITS, 1)) == (KERNEL_BITS | NOCACHE_BIT), "write combining", 0, 1);
	check(pgprot_val(with_type(KERNEL_BITS, 2)) == (KERNEL_BITS | IO_BIT), "not cached", 0, 2);
	check(_PAGE_KERNEL == KERNEL_BITS, "the bits of a kernel page", 0, 0);

	for (i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
		page = places[i].address >> 12;
		for (type = 0; type < 3; type++) {
			moved = places[i].ram && type != 0;
			entry_page = moved ? (places[i].address + ALIAS_OFFSET) >> 12 : page;
			pte = pfn_pte(page, with_type(KERNEL_BITS, type));
			check(!(pte_val(pte) & (NOCACHE_BIT | IO_BIT)), "no type in the entry", places[i].address, type);
			check(PAGE_FIELD(pte_val(pte)) == entry_page, "the page in the entry", places[i].address, type);
			check((pte_val(pte) & 0x3ff) == KERNEL_BITS, "the other bits", places[i].address, type);
			check(pte_pfn(pte) == page, "pte_pfn", places[i].address, type);
			prot = pte_pgprot(pte);
			check(pgprot_val(prot) == (KERNEL_BITS | (moved ? NOCACHE_BIT : 0)), "pte_pgprot",
			      places[i].address, type);
			check(pte_val(pfn_pte(pte_pfn(pte), prot)) == pte_val(pte), "the entry made again",
			      places[i].address, type);
			for (other = 0; other < 3; other++) {
				changed = pte_modify(pte, with_type(READ_ONLY_BITS, other));
				check(PAGE_FIELD(pte_val(changed)) == entry_page, "pte_modify moves the page",
				      places[i].address, type);
				check(pte_val(changed) == ((pte_val(pte) & ~0x3ffUL) | READ_ONLY_BITS),
				      "pte_modify", places[i].address, type);
				check(pte_pfn(changed) == page, "pte_pfn after pte_modify", places[i].address, type);
			}
			/* set_ptes() makes the next entry by adding one page. */
			if (places[i].ram && places[i].address != 0xbffff000UL)
				check(pte_pfn(__pte(pte_val(pte) + (1UL << 10))) == page + 1, "the next entry",
				      places[i].address, type);
		}
	}

	/* Entries made by hand, at the ends of the alias. */
	for (i = 0; i < 4; i++) {
		static const unsigned long entries[4][2] = {
			{ 0x83ffff000UL, 0x83ffff000UL },
			{ 0x840000000UL, 0x80000000UL },
			{ 0x87ffff000UL, 0xbffff000UL },
			{ 0x880000000UL, 0x880000000UL },
		};

		raw = ((entries[i][0] >> 12) << 10) | KERNEL_BITS;
		check(pte_pfn(__pte(raw)) == entries[i][1] >> 12, "the page of an entry", entries[i][0], 0);
	}

	/* The entries of 2 MiB and 1 GiB. */
	for (type = 0; type < 3; type++) {
		moved = type != 0;
		pmd = pfn_pmd(0x80200000UL >> 12, with_type(KERNEL_BITS, type));
		check(PAGE_FIELD(pmd_val(pmd)) == (0x80200000UL + (moved ? ALIAS_OFFSET : 0)) >> 12,
		      "the page in a pmd", 0x80200000UL, type);
		check(!(pmd_val(pmd) & (NOCACHE_BIT | IO_BIT)), "no type in a pmd", 0x80200000UL, type);
		check(_pmd_pfn(pmd) == 0x80200000UL >> 12, "_pmd_pfn", 0x80200000UL, type);
		pud = pfn_pud(0x80000000UL >> 12, with_type(KERNEL_BITS, type));
		check(PAGE_FIELD(pud_val(pud)) == (0x80000000UL + (moved ? ALIAS_OFFSET : 0)) >> 12,
		      "the page in a pud", 0x80000000UL, type);
		check(_pud_pfn(pud) == 0x80000000UL >> 12, "_pud_pfn", 0x80000000UL, type);
		pud = pfn_pud(0x400000000UL >> 12, with_type(KERNEL_BITS, type));
		check(pud_val(pud) == (((0x400000000UL >> 12) << 10) | KERNEL_BITS), "a pud outside the RAM",
		      0x400000000UL, type);
		pmd = pfn_pmd(0x40000000UL >> 12, with_type(KERNEL_BITS, type));
		check(pmd_val(pmd) == (((0x40000000UL >> 12) << 10) | KERNEL_BITS), "a pmd outside the RAM",
		      0x40000000UL, type);
	}

	if (failed)
		return 1;
	printf("test-alias: OK (%lu checks)\n", done);
	return 0;
}
"""


class TestError(Exception):
    """A failure that is reported as one line."""


def one(pattern, text, what, header):
    """Returns the one match of pattern in the header."""
    found = re.findall(pattern, text, re.MULTILINE | re.DOTALL)
    if len(found) != 1:
        raise TestError("%d of %s in %s, not one" % (len(found), what, header))
    return found[0]


def macro(text, name, header):
    """Returns the definition of a macro, with its continued lines."""
    return one(r"^(#define %s\b(?:[^\n]*\\\n)*[^\n]*\n)" % re.escape(name), text, name, header)


def function(text, name, header):
    """Returns the definition of a function of the header."""
    return one(r"^(static (?:__always_)?inline [^\n]*\b%s\([^\n]*\n\{.*?^\}\n)" % re.escape(name), text, name, header)


def source(tree, autoconf):
    """Returns the C program of the test."""
    headers = tree / "arch/riscv/include/asm"
    bits = headers / "pgtable-bits.h"
    wide = (headers / "pgtable-64.h").read_text()
    table = (headers / "pgtable.h").read_text()
    # The alias's side of the two places where pgtable-64.h chooses.
    alias = re.findall(r"^#ifdef CONFIG_RISCV_UNCACHED_ALIAS\n(.*?)^#else\n", wide, re.MULTILINE | re.DOTALL)
    if len(alias) != 2:
        raise TestError("%d blocks of the alias in pgtable-64.h, not two" % len(alias))
    parts = ['#include "%s"\n' % autoconf, STUBS, '#include "%s"\n' % bits]
    parts += [macro(wide, name, "pgtable-64.h") for name in MACROS_64]
    parts += [macro(table, name, "pgtable.h") for name in MACROS]
    parts += alias
    parts += [function(wide, name, "pgtable-64.h") for name in FUNCTIONS_64]
    parts += [function(table, name, "pgtable.h") for name in FUNCTIONS]
    parts.append(CHECKS)
    return "\n".join(parts)


def main():
    """Builds and runs the test and returns the exit status."""
    parser = argparse.ArgumentParser(usage="test-alias.py --tree DIR --autoconf F --work DIR [--cc CC]")
    parser.add_argument("--tree", required=True)
    parser.add_argument("--autoconf", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    Path(args.work).mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="alias.", dir=args.work))
    program = work / "test-alias"
    try:
        code = source(Path(args.tree).resolve(), Path(args.autoconf).resolve())
    except (OSError, TestError) as error:
        print("test-alias: %s" % error, file=sys.stderr)
        return 1
    (work / "test-alias.c").write_text(code)
    built = subprocess.run([args.cc, "-O1", "-Wall", "-Wextra", "-Werror", str(work / "test-alias.c"), "-o", str(program)],
                           check=False)
    if built.returncode != 0:
        print("test-alias: the test did not compile; it is in %s" % work, file=sys.stderr)
        return 1
    return subprocess.run([str(program)], check=False, timeout=60).returncode


if __name__ == "__main__":
    sys.exit(main())
