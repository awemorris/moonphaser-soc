/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A program that mp1-linux-cc builds and that calls the functions of the
 * compiler runtime: the bit counts, the division of 128-bit integers, the
 * conversions between those and floating point, the multiplication and
 * division of complex numbers, integer powers and the arithmetic of long
 * double.  It runs on mp1, not on the host, and checks every value against
 * one worked out by hand: the status is 0 when all agree.
 */

#include <complex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static int failures;

static void expect(const char *what, int ok)
{
	if (!ok) {
		printf("sample: wrong: %s\n", what);
		failures++;
	}
}

/* 0x0123456789abcd00 has 1+3+3+5+3+5+5 = 25 bits set. */
static volatile uint64_t word = 0x0123456789abcd00ULL;
/* 0x00f0a700 has 4+5 = 9 bits set. */
static volatile uint32_t half = 0x00f0a700U;

static void bits(void)
{
	expect("popcount of 64 bits", __builtin_popcountll(word) == 25);
	expect("parity of 64 bits", __builtin_parityll(word) == 1);
	expect("clz of 64 bits", __builtin_clzll(word) == 7);
	expect("ctz of 64 bits", __builtin_ctzll(word) == 8);
	expect("ffs of 64 bits", __builtin_ffsll((long long)word) == 9);
	expect("bswap of 64 bits", __builtin_bswap64(word) == 0x00cdab8967452301ULL);

	expect("popcount of 32 bits", __builtin_popcount(half) == 9);
	expect("parity of 32 bits", __builtin_parity(half) == 1);
	expect("clz of 32 bits", __builtin_clz(half) == 8);
	expect("ctz of 32 bits", __builtin_ctz(half) == 8);
	expect("ffs of 32 bits", __builtin_ffs((int)half) == 9);
	expect("bswap of 32 bits", __builtin_bswap32(half) == 0x00a7f000U);
}

/* 2^100 + 12345 is 6 more than a multiple of 7. */
static void division(void)
{
	volatile unsigned __int128 large = ((unsigned __int128)1 << 100) + 12345;
	volatile unsigned __int128 seven = 7;
	volatile unsigned __int128 wide = (unsigned __int128)1 << 65;
	volatile __int128 negative = -(((__int128)1 << 100) + 12345);
	unsigned __int128 quotient = large / seven;
	unsigned __int128 remainder = large % seven;

	expect("remainder of a division by 7", remainder == 6);
	expect("quotient of a division by 7", quotient * 7 + 6 == large);
	expect("quotient of a division by 2^65", large / wide == (unsigned __int128)1 << 35);
	expect("remainder of a division by 2^65", large % wide == 12345);
	expect("signed remainder", negative % (__int128)seven == -6);
	expect("signed quotient", negative / (__int128)seven == -(__int128)quotient);
}

static void conversions(void)
{
	volatile __int128 signed_value = (__int128)1 << 100;
	volatile unsigned __int128 unsigned_value = (unsigned __int128)1 << 127;
	volatile float single = 0x1p100f;
	volatile double twice = 0x1p100;
	volatile long double quad = 0x1p100L;

	expect("__int128 to float", (float)signed_value == 0x1p100f);
	expect("__int128 to double", (double)signed_value == 0x1p100);
	expect("__int128 to long double", (long double)signed_value == 0x1p100L);
	expect("float to __int128", (__int128)single == signed_value);
	expect("double to __int128", (__int128)-twice == -signed_value);
	expect("long double to __int128", (__int128)quad == signed_value);

	expect("unsigned __int128 to float", (float)unsigned_value == 0x1p127f);
	expect("unsigned __int128 to double", (double)unsigned_value == 0x1p127);
	expect("unsigned __int128 to long double", (long double)unsigned_value == 0x1p127L);
	single = 0x1p127f;
	twice = 0x1p127;
	quad = 0x1p127L;
	expect("float to unsigned __int128", (unsigned __int128)single == unsigned_value);
	expect("double to unsigned __int128", (unsigned __int128)twice == unsigned_value);
	expect("long double to unsigned __int128", (unsigned __int128)quad == unsigned_value);
}

/*
 * (1+2i)(3+4i) = -5+10i, and dividing that by 3+4i gives 1+2i back; every step
 * of both is exact.  An infinity times a finite number that is not zero is an
 * infinity (ISO C Annex G), which the ordinary formulas turn into NaNs that the
 * multiplication has to repair.
 */
static void complex_arithmetic(void)
{
	volatile float _Complex single_a = 1.0f + 2.0f * I;
	volatile float _Complex single_b = 3.0f + 4.0f * I;
	volatile double _Complex twice_a = 1.0 + 2.0 * I;
	volatile double _Complex twice_b = 3.0 + 4.0 * I;
	volatile double _Complex infinite = CMPLX(__builtin_inf(), __builtin_inf());
	volatile double _Complex one = CMPLX(1.0, 0.0);
	float _Complex single_product = single_a * single_b;
	double _Complex twice_product = twice_a * twice_b;
	float _Complex single_quotient = single_product / single_b;
	double _Complex twice_quotient = twice_product / twice_b;
	double _Complex repaired = infinite * one;

	expect("product of float complex", crealf(single_product) == -5.0f && cimagf(single_product) == 10.0f);
	expect("quotient of float complex", crealf(single_quotient) == 1.0f && cimagf(single_quotient) == 2.0f);
	expect("product of double complex", creal(twice_product) == -5.0 && cimag(twice_product) == 10.0);
	expect("quotient of double complex", creal(twice_quotient) == 1.0 && cimag(twice_quotient) == 2.0);
	expect("an infinite product", __builtin_isinf(creal(repaired)) || __builtin_isinf(cimag(repaired)));
}

/* The same numbers in long double, which is binary128. */
static void long_complex_arithmetic(void)
{
	volatile long double _Complex a = 1.0L + 2.0L * I;
	volatile long double _Complex b = 3.0L + 4.0L * I;
	volatile long double _Complex infinite = CMPLXL(__builtin_infl(), __builtin_infl());
	volatile long double _Complex one = CMPLXL(1.0L, 0.0L);
	long double _Complex product = a * b;
	long double _Complex quotient = product / b;
	long double _Complex repaired = infinite * one;

	expect("product of long double complex", creall(product) == -5.0L && cimagl(product) == 10.0L);
	expect("quotient of long double complex", creall(quotient) == 1.0L && cimagl(quotient) == 2.0L);
	expect("an infinite long double product",
	       __builtin_isinf(creall(repaired)) || __builtin_isinf(cimagl(repaired)));
}

/* 3^5 = 243, 2^-3 = 1/8, (-2)^3 = -8 and 1.5^4 = 81/16 are exact. */
static void powers(void)
{
	volatile double three = 3.0;
	volatile double two = 2.0;
	volatile double minus = -2.0;
	volatile long double long_three = 3.0L;
	volatile float half_more = 1.5f;
	volatile int five = 5;
	volatile int minus_three = -3;
	volatile int cube = 3;
	volatile int four = 4;

	expect("3 to the 5th", __builtin_powi(three, five) == 243.0);
	expect("2 to the -3rd", __builtin_powi(two, minus_three) == 0.125);
	expect("-2 to the 3rd", __builtin_powi(minus, cube) == -8.0);
	expect("1.5 to the 4th in float", __builtin_powif(half_more, four) == 5.0625f);
	expect("3 to the 5th in long double", __builtin_powil(long_three, five) == 243.0L);
}

static void *count_in_thread(void *argument)
{
	int *count = argument;

	*count = __builtin_popcountll(word);
	return NULL;
}

int main(void)
{
	volatile long double three = 3.0L;
	pthread_t thread;
	int count = 0;

	bits();
	division();
	conversions();
	complex_arithmetic();
	long_complex_arithmetic();
	powers();
	expect("long double arithmetic", three * three == 9.0L && three / three == 1.0L);

	if (pthread_create(&thread, NULL, count_in_thread, &count) != 0 || pthread_join(thread, NULL) != 0)
		count = -1;
	expect("a thread", count == 25);

	printf("sample: %d wrong, 3*3 = %.1Lf\n", failures, three * three);
	return failures != 0;
}
