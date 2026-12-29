/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Test program for the shared musl sysroot and dynamic compiler wrapper.
 *
 * Checks constructor execution, per-thread TLS isolation, binary128 long
 * double arithmetic, libm functions, thread stack size reporting via
 * pthread_getattr_np, and optional re-opening of the linked shared library
 * with dlopen and dlsym.
 */

#define _GNU_SOURCE

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libshared.h"

#define TLS_INITIAL_EXPECTED 17
#define TLS_MAIN_UPDATED 101
#define TLS_WORKER_UPDATED 202

/* Function pointer types matching libshared entry points for dlsym lookups. */
typedef long double (*quad_combine_fn)(long double, long double);
typedef int (*tls_get_fn)(void);

/*
 * Result record filled in by the worker thread before it exits.
 *
 * Allocated on the main thread's stack and shared only across pthread_create
 * and pthread_join, so no mutex is needed.
 */
struct worker_outcome {
	int ok;
	size_t stack_size;
	char reason[128];
};

static int parse_size_arg(const char *text, size_t *out_size);
static void *worker_entry(void *argument);
static int verify_libm(void);
static int verify_dlopen(const char *library_path);

/*
 * Runs all runtime and dynamic-linking checks and reports the stack size.
 */
int
main(
	int argc,
	char **argv)
{
	const char *dlopen_path;
	const char *arg;
	size_t min_stack;
	size_t max_stack;
	int arg_index;
	int cmp_dlopen;
	int cmp_min;
	int cmp_max;
	int parsed;
	int ctor_count;
	int tls_before;
	int tls_after;
	long double quad_result;
	int math_ok;
	struct worker_outcome outcome;
	pthread_t worker;
	int create_error;
	int join_error;
	int dlopen_ok;

	/* Initializes optional command-line expectations to disabled. */
	dlopen_path = NULL;
	min_stack = 0;
	max_stack = 0;

	/* Parses command-line options selecting dlopen and stack-size bounds. */
	for (arg_index = 1; arg_index < argc; arg_index++) {
		arg = argv[arg_index];
		cmp_dlopen = strcmp(arg, "--dlopen");
		cmp_min = strcmp(arg, "--min-stack");
		cmp_max = strcmp(arg, "--max-stack");

		if (cmp_dlopen == 0 && arg_index + 1 < argc) {
			arg_index++;
			dlopen_path = argv[arg_index];
		} else if (cmp_min == 0 && arg_index + 1 < argc) {
			arg_index++;
			parsed = parse_size_arg(argv[arg_index], &min_stack);
			if (parsed != 0) {
				fprintf(stderr, "shared-test: invalid --min-stack\n");
				return 1;
			}
		} else if (cmp_max == 0 && arg_index + 1 < argc) {
			arg_index++;
			parsed = parse_size_arg(argv[arg_index], &max_stack);
			if (parsed != 0) {
				fprintf(stderr, "shared-test: invalid --max-stack\n");
				return 1;
			}
		} else {
			fprintf(stderr, "shared-test: unknown argument: %s\n", arg);
			return 1;
		}
	}

	/* Verifies that the library constructor ran exactly once before main. */
	ctor_count = shared_ctor_count();
	if (ctor_count != 1) {
		fprintf(stderr, "shared-test: expected constructor count 1, got %d\n", ctor_count);
		return 1;
	}

	/* Confirms the main thread starts with the library's initial TLS value. */
	tls_before = shared_tls_get();
	if (tls_before != TLS_INITIAL_EXPECTED) {
		fprintf(stderr, "shared-test: main initial tls %d != %d\n",
			tls_before,
			TLS_INITIAL_EXPECTED);
		return 1;
	}

	/* Stores a main-thread marker in TLS and reads it back. */
	shared_tls_set(TLS_MAIN_UPDATED);

	tls_after = shared_tls_get();
	if (tls_after != TLS_MAIN_UPDATED) {
		fprintf(stderr, "shared-test: main updated tls %d != %d\n",
			tls_after,
			TLS_MAIN_UPDATED);
		return 1;
	}

	/* Exercises binary128 long double arithmetic inside the library. */
	quad_result = shared_quad_combine(6.0L, 2.0L);
	if (quad_result != 15.0L) {
		fprintf(stderr, "shared-test: quad_combine(6, 2) = %.1Lf, want 15.0\n", quad_result);
		return 1;
	}

	/* Verifies math library entry points linked via -lm. */
	math_ok = verify_libm();
	if (math_ok != 0)
		return 1;

	/* Prepares the worker result structure before creating the thread. */
	memset(&outcome, 0, sizeof(outcome));

	/* Spawns a worker thread using musl's default stack attributes. */
	create_error = pthread_create(&worker, NULL, worker_entry, &outcome);
	if (create_error != 0) {
		fprintf(stderr, "shared-test: pthread_create failed: %d\n", create_error);
		return 1;
	}

	/* Waits for the worker thread to finish its TLS and stack checks. */
	join_error = pthread_join(worker, NULL);
	if (join_error != 0) {
		fprintf(stderr, "shared-test: pthread_join failed: %d\n", join_error);
		return 1;
	}

	/* Rejects a failed worker check with the worker's own explanation. */
	if (outcome.ok == 0) {
		fprintf(stderr, "shared-test: worker failed: %s\n", outcome.reason);
		return 1;
	}

	/* Confirms that the worker's TLS update left the main thread untouched. */
	tls_after = shared_tls_get();
	if (tls_after != TLS_MAIN_UPDATED) {
		fprintf(stderr, "shared-test: main tls clobbered: %d\n", tls_after);
		return 1;
	}

	/* Enforces the minimum worker stack size when requested. */
	if (min_stack != 0 && outcome.stack_size < min_stack) {
		fprintf(stderr, "shared-test: stack_size %zu < min %zu\n",
			outcome.stack_size,
			min_stack);
		return 1;
	}

	/* Enforces the maximum worker stack size when requested. */
	if (max_stack != 0 && outcome.stack_size > max_stack) {
		fprintf(stderr, "shared-test: stack_size %zu > max %zu\n",
			outcome.stack_size,
			max_stack);
		return 1;
	}

	/* Re-opens the shared library with dlopen when testing dynamic links. */
	if (dlopen_path != NULL) {
		dlopen_ok = verify_dlopen(dlopen_path);
		if (dlopen_ok != 0)
			return 1;
	}

	/* Reports success along with the observed worker thread stack size. */
	printf("shared-test: PASS stack_size=%zu\n", outcome.stack_size);
	fflush(stdout);

	/* Succeeded: all checks passed. */
	return 0;
}

/* Parses an unsigned byte count from a command-line argument. */
static int
parse_size_arg(
	const char *text,
	size_t *out_size)
{
	char *end_ptr;
	unsigned long parsed;

	/* Rejects an empty argument string. */
	if (text == NULL || text[0] == '\0')
		return -1;

	/* Converts the string allowing decimal or hexadecimal notation. */
	end_ptr = NULL;
	parsed = strtoul(text, &end_ptr, 0);
	if (end_ptr == NULL || *end_ptr != '\0')
		return -1;

	/* Stores the validated size for the caller. */
	*out_size = (size_t)parsed;

	/* Succeeded: parsed a valid unsigned byte count. */
	return 0;
}

/* Runs TLS, long double and stack-size checks inside a worker thread. */
static void *
worker_entry(
	void *argument)
{
	struct worker_outcome *outcome;
	int tls_before;
	int tls_after;
	long double quad_result;
	pthread_t self_thread;
	pthread_attr_t attr;
	int attr_error;
	size_t stack_size;
	int size_error;

	/* Recovers the caller-owned result record. */
	outcome = argument;

	/* Confirms the new thread starts with the initial TLS value. */
	tls_before = shared_tls_get();
	if (tls_before != TLS_INITIAL_EXPECTED) {
		snprintf(outcome->reason,
			 sizeof(outcome->reason),
			 "worker initial tls %d != %d",
			 tls_before,
			 TLS_INITIAL_EXPECTED);
		return NULL;
	}

	/* Updates the worker's TLS slot and reads it back. */
	shared_tls_set(TLS_WORKER_UPDATED);

	tls_after = shared_tls_get();
	if (tls_after != TLS_WORKER_UPDATED) {
		snprintf(outcome->reason,
			 sizeof(outcome->reason),
			 "worker updated tls %d != %d",
			 tls_after,
			 TLS_WORKER_UPDATED);
		return NULL;
	}

	/* Checks binary128 arithmetic on the worker thread. */
	quad_result = shared_quad_combine(8.0L, 4.0L);
	if (quad_result != 34.0L) {
		snprintf(outcome->reason,
			 sizeof(outcome->reason),
			 "worker quad_combine(8, 4) != 34");
		return NULL;
	}

	/* Queries the running worker thread's actual attributes. */
	self_thread = pthread_self();
	attr_error = pthread_getattr_np(self_thread, &attr);
	if (attr_error != 0) {
		snprintf(outcome->reason,
			 sizeof(outcome->reason),
			 "pthread_getattr_np failed: %d",
			 attr_error);
		return NULL;
	}

	/* Extracts the allocated stack size from the thread attributes. */
	stack_size = 0;
	size_error = pthread_attr_getstacksize(&attr, &stack_size);
	pthread_attr_destroy(&attr);
	if (size_error != 0) {
		snprintf(outcome->reason,
			 sizeof(outcome->reason),
			 "pthread_attr_getstacksize failed: %d",
			 size_error);
		return NULL;
	}

	/* Publishes the worker's measured stack size and success flag. */
	outcome->stack_size = stack_size;
	outcome->ok = 1;

	/* Succeeded: worker thread completed all checks. */
	return NULL;
}

/* Exercises standard libm functions with exact IEEE 754 inputs. */
static int
verify_libm(void)
{
	volatile double zero;
	volatile double nine;
	volatile double two;
	volatile double ten;
	double cos_value;
	double sqrt_value;
	double pow_value;

	/* Uses volatile inputs so the compiler calls libm at runtime. */
	zero = 0.0;
	nine = 9.0;
	two = 2.0;
	ten = 10.0;

	/* Checks cos(0.0) == 1.0. */
	cos_value = cos(zero);
	if (cos_value != 1.0) {
		fprintf(stderr, "shared-test: cos(0) = %g, want 1\n", cos_value);
		return -1;
	}

	/* Checks sqrt(9.0) == 3.0. */
	sqrt_value = sqrt(nine);
	if (sqrt_value != 3.0) {
		fprintf(stderr, "shared-test: sqrt(9) = %g, want 3\n", sqrt_value);
		return -1;
	}

	/* Checks pow(2.0, 10.0) == 1024.0. */
	pow_value = pow(two, ten);
	if (pow_value != 1024.0) {
		fprintf(stderr, "shared-test: pow(2, 10) = %g, want 1024\n", pow_value);
		return -1;
	}

	/* Succeeded: all libm calls returned expected values. */
	return 0;
}

/* Opens the already-loaded shared library via dlopen and checks its symbols. */
static int
verify_dlopen(
	const char *library_path)
{
	void *noload_handle;
	void *handle;
	void *quad_symbol;
	void *tls_symbol;
	const char *error_text;
	quad_combine_fn resolved_quad;
	tls_get_fn resolved_tls_get;
	long double quad_result;
	int tls_value;
	int ctor_count;
	int close_error;

	/* Confirms the dynamic loader already holds the linked library. */
	noload_handle = dlopen(library_path, RTLD_NOW | RTLD_NOLOAD);
	if (noload_handle == NULL) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlopen(RTLD_NOLOAD, %s) failed: %s\n",
			library_path,
			error_text);
		return -1;
	}

	/* Opens the shared library a second time through the dynamic loader. */
	handle = dlopen(library_path, RTLD_NOW | RTLD_LOCAL);
	if (handle == NULL) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlopen(%s) failed: %s\n", library_path, error_text);
		dlclose(noload_handle);
		return -1;
	}

	/* Verifies that both opens refer to the same loaded object instance. */
	if (handle != noload_handle) {
		fprintf(stderr, "shared-test: dlopen returned a distinct handle\n");
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Resolves shared_quad_combine from the loaded library handle. */
	quad_symbol = dlsym(handle, "shared_quad_combine");
	if (quad_symbol == NULL) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlsym(shared_quad_combine) failed: %s\n", error_text);
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Resolves shared_tls_get from the loaded library handle. */
	tls_symbol = dlsym(handle, "shared_tls_get");
	if (tls_symbol == NULL) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlsym(shared_tls_get) failed: %s\n", error_text);
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Copies resolved function pointers without violating strict aliasing. */
	resolved_quad = NULL;
	resolved_tls_get = NULL;
	memcpy(&resolved_quad, &quad_symbol, sizeof(resolved_quad));
	memcpy(&resolved_tls_get, &tls_symbol, sizeof(resolved_tls_get));

	/* Calls binary128 arithmetic through the dynamically resolved pointer. */
	quad_result = resolved_quad(6.0L, 2.0L);
	if (quad_result != 15.0L) {
		fprintf(stderr, "shared-test: resolved quad_combine returned %.1Lf\n", quad_result);
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Confirms the resolved TLS getter sees the main thread's updated slot. */
	tls_value = resolved_tls_get();
	if (tls_value != TLS_MAIN_UPDATED) {
		fprintf(stderr, "shared-test: resolved tls %d != %d\n",
			tls_value,
			TLS_MAIN_UPDATED);
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Confirms that re-opening the library did not run its constructor again. */
	ctor_count = shared_ctor_count();
	if (ctor_count != 1) {
		fprintf(stderr, "shared-test: ctor count became %d after dlopen\n", ctor_count);
		dlclose(handle);
		dlclose(noload_handle);
		return -1;
	}

	/* Releases the reference acquired by the second dlopen call. */
	close_error = dlclose(handle);
	if (close_error != 0) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlclose(handle) failed: %s\n", error_text);
		dlclose(noload_handle);
		return -1;
	}

	/* Releases the reference acquired by the RTLD_NOLOAD check. */
	close_error = dlclose(noload_handle);
	if (close_error != 0) {
		error_text = dlerror();
		fprintf(stderr, "shared-test: dlclose(noload_handle) failed: %s\n", error_text);
		return -1;
	}

	/* Succeeded: dlopen and dlsym matched the linked shared library. */
	return 0;
}
