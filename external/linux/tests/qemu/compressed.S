/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A program with compressed instructions.  A hart that has them ends it with
 * the status 0; one that has none, as those of mp1, stops at the first.
 */

	.option	arch, +c
	.globl	_start
_start:
	c.li	a0, 0
	c.nop
	li	a7, 93
	ecall
