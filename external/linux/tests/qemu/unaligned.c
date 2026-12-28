/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loads and stores of every width at every place in a word, and across two
 * pages.  The status is 0 when every value is right.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static _Alignas(4096) unsigned char memory[8192];
static int failures;

/* Stores value at p with one instruction and loads it with another. */
#define TRY(store, load, bytes) do { \
	uint64_t got, wanted = 0; \
	unsigned char *p = memory + place; \
	memset(memory + place - 8, 0xEE, 24); \
	__asm__ volatile(store " %1, 0(%0)" : : "r"(p), "r"(value) : "memory"); \
	memcpy(&wanted, &value, bytes); \
	if (memcmp(p, &value, bytes) != 0 || p[-1] != 0xEE || p[bytes] != 0xEE) { \
		printf("unaligned: %s at %u is wrong\n", store, place); \
		failures++; \
	} \
	__asm__ volatile(load " %0, 0(%1)" : "=r"(got) : "r"(p) : "memory"); \
	if (got != wanted) { \
		printf("unaligned: %s at %u is wrong\n", load, place); \
		failures++; \
	} \
} while (0)

int main(void)
{
	const uint64_t value = 0x0123456789ABCDEFULL;
	unsigned int place;

	/* From before a page's end to after it. */
	for (place = 4080; place < 4104; place++) {
		TRY("sd", "ld", 8);
		TRY("sw", "lwu", 4);
		TRY("sh", "lhu", 2);
	}
	printf("unaligned: %d wrong\n", failures);
	return failures != 0;
}
