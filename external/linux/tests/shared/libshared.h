/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Public interface of the small shared library used to verify dynamic linking,
 * constructors, destructors, thread-local storage and binary128 arithmetic.
 */

#ifndef MP1_TEST_LIBSHARED_H
#define MP1_TEST_LIBSHARED_H

int shared_ctor_count(void);
int shared_tls_get(void);
void shared_tls_set(int next_value);
long double shared_quad_combine(long double left, long double right);

#endif
