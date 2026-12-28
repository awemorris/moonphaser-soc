/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Processes that hold different values at the same addresses, on harts that
 * switch between them all the time.  A translation left from another process
 * would show that process' values.
 *
 *     switch SECONDS [PROCESSES]
 *
 * Each process fills its pages with values of its own, gives the hart away,
 * and reads them back.  Now and then it forks a child, which finds the same
 * values, writes others over them, and starts this program anew.  The status
 * is 0 when no value was wrong and every process did its rounds.
 */

#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PAGES		64U
#define PAGE_BYTES	4096U
#define WORDS		(PAGES * PAGE_BYTES / sizeof(uint64_t))
#define STEP		64U			/* a word in every 512 bytes */
#define PLACE		((void *)0x20000000UL)	/* the same in every process */
#define PROCESSES_MAX	256

static volatile uint64_t *memory;

/* Returns what the word at index holds in this process and round. */
static uint64_t value(uint64_t owner, uint64_t round, size_t index)
{
	return (owner << 40) ^ (round << 16) ^ index;
}

static void fill(uint64_t owner, uint64_t round)
{
	size_t i;

	for (i = 0; i < WORDS; i += STEP)
		memory[i] = value(owner, round, i);
}

/* Returns how many words are not what fill() wrote. */
static unsigned int compare(uint64_t owner, uint64_t round)
{
	unsigned int wrong = 0;
	uint64_t got;
	size_t i;

	for (i = 0; i < WORDS; i += STEP) {
		got = memory[i];
		if (got == value(owner, round, i))
			continue;
		if (wrong++ == 0)
			printf("switch: process %llu round %llu word %zu holds %#llx\n",
				(unsigned long long)owner, (unsigned long long)round, i, (unsigned long long)got);
	}
	return wrong;
}

static double now(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

/* A child sees the pages of its parent, changes its copy and runs this program again. */
static int fork_once(char *program, uint64_t owner, uint64_t round)
{
	int status;
	pid_t pid;

	fflush(stdout);
	pid = fork();
	if (pid < 0) {
		perror("switch: fork");
		return 1;
	}
	if (pid == 0) {
		if (compare(owner, round) != 0)
			_exit(1);
		fill(owner + PROCESSES_MAX, round);
		sched_yield();
		if (compare(owner + PROCESSES_MAX, round) != 0)
			_exit(1);
		execl(program, program, "0", (char *)NULL);
		_exit(1);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("switch: the child of process %llu failed\n", (unsigned long long)owner);
		return 1;
	}
	return 0;
}

/* The rounds of one process. */
static int work(char *program, uint64_t owner, double end)
{
	unsigned int wrong = 0;
	uint64_t round = 0;

	while (now() < end) {
		round++;
		fill(owner, round);
		sched_yield();
		wrong += compare(owner, round);
		if (round % 64 == owner % 64) {
			wrong += (unsigned int)fork_once(program, owner, round);
			wrong += compare(owner, round);
		}
	}
	if (round < 64)
		printf("switch: process %llu did only %llu rounds\n", (unsigned long long)owner, (unsigned long long)round);
	return wrong != 0 || round < 64;
}

int main(int argc, char **argv)
{
	int processes = argc > 2 ? atoi(argv[2]) : 32;
	int seconds = argc > 1 ? atoi(argv[1]) : 60;
	int failed = 0, status, i;
	double end;
	pid_t pid;

	/* What a child of a process starts: its pages must be new ones. */
	memory = mmap(PLACE, PAGES * PAGE_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (memory == MAP_FAILED) {
		perror("switch: mmap");
		return 1;
	}
	for (i = 0; i < (int)WORDS; i += (int)STEP) {
		if (memory[i] != 0) {
			printf("switch: a new page is not zero\n");
			return 1;
		}
	}
	if (seconds == 0)
		return 0;
	if (processes < 1 || processes > PROCESSES_MAX)
		return 1;

	end = now() + seconds;
	for (i = 1; i <= processes; i++) {
		fflush(stdout);
		pid = fork();
		if (pid < 0) {
			perror("switch: fork");
			return 1;
		}
		if (pid == 0) {
			status = work(argv[0], (uint64_t)i, end);
			fflush(stdout);
			_exit(status);
		}
	}
	for (i = 0; i < processes; i++) {
		if (wait(&status) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			failed++;
	}
	printf("switch: %d processes, %d failed\n", processes, failed);
	return failed != 0;
}
