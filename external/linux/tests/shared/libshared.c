/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared library exercised by the dynamic-linking test.
 *
 * Verifies that ELF constructors and destructors run without host crtbegin or
 * crtend objects, that thread-local storage keeps an initial value per thread,
 * and that binary128 long double arithmetic uses the hidden PIC runtime.
 */

#include <stdio.h>

#include "libshared.h"

/* Initial value stored in each thread's local slot before any update. */
#define SHARED_TLS_INITIAL 17

/*
 * Number of times the library constructor has run in this process.
 *
 * Updated once during startup before main runs and read afterward by the test
 * program to verify that loading the library again via dlopen does not re-run
 * the constructor.
 */
static int shared_constructor_runs;

/*
 * Per-thread integer slot held in initialized thread-local storage.
 *
 * Each thread begins with SHARED_TLS_INITIAL and updates its own copy without
 * affecting any other thread.
 */
static __thread int shared_tls_slot = SHARED_TLS_INITIAL;

static void shared_on_load(void) __attribute__((constructor));
static void shared_on_unload(void) __attribute__((destructor));

/*
 * Reports how many times the library constructor has executed.
 */
int
shared_ctor_count(void)
{
	/* Succeeded: reports the observed constructor count. */
	return shared_constructor_runs;
}

/*
 * Reads the calling thread's local storage slot.
 */
int
shared_tls_get(void)
{
	/* Succeeded: reports the current thread's local value. */
	return shared_tls_slot;
}

/*
 * Updates the calling thread's local storage slot.
 */
void
shared_tls_set(
	int next_value)
{
	/* Stores the new value in the calling thread's slot. */
	shared_tls_slot = next_value;
}

/*
 * Combines two binary128 values using multiplication, division and addition.
 *
 * Volatile locals prevent constant folding so the compiler emits calls to the
 * hidden software floating-point helpers in the PIC runtime archive.
 */
long double
shared_quad_combine(
	long double left,
	long double right)
{
	volatile long double lhs;
	volatile long double rhs;
	volatile long double product;
	volatile long double quotient;
	long double combined;

	/* Keeps both operands opaque so binary128 helpers are invoked. */
	lhs = left;
	rhs = right;

	/* Computes the product, quotient and sum in binary128 precision. */
	product = lhs * rhs;
	quotient = lhs / rhs;
	combined = product + quotient;

	/* Succeeded: reports the binary128 sum of product and quotient. */
	return combined;
}

/* Records library initialization before main begins. */
static void
shared_on_load(void)
{
	/* Increments the process-wide constructor counter once on load. */
	shared_constructor_runs++;
}

/* Prints a marker line when the library destructor runs at process exit. */
static void
shared_on_unload(void)
{
	/* Writes and flushes the marker that the test runner checks for. */
	puts("libshared: destructor ok");
	fflush(stdout);
}
