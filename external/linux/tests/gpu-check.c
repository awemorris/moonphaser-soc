/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A check of the GPU through the render node of the GHCI driver, without
 * libdrm.  It runs on mp1 and needs the rights of root.
 *
 *     gpu-check [-n ROUNDS] [DEVICE]
 *
 * DEVICE is /dev/dri/renderD128 by default, and ROUNDS 100.
 *
 * First the GPU fills both ends of a buffer of 8 MiB, which the kernel can
 * only take from contiguous memory set aside for it.  Then each round writes
 * two buffers of 1 MiB with new values, has the GPU fill a part of the first
 * and copy the whole of it to the second, and reads every word of both.  The
 * status is 0 when all the words are what they have to be and the GPU has
 * taken no fault.
 *
 * Only the flat address mode is tried: the GPU's addresses are the ones the
 * kernel gives with a buffer, and the commands go to the kernel as they are.
 *
 * Values referenced: spec/ghci-1.0.md of lumiere-gpu (7.1 the packet header,
 * 7.3 CMD_BARRIER, CMD_COPY_BUFFER and CMD_FILL_BUFFER, 11.5 the GPU's caches)
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "ghci_cmd.h"
#include "ghci_drm.h"

#define DEVICE_DEFAULT	"/dev/dri/renderD128"
#define ROUNDS_DEFAULT	100UL
#define ROUNDS_MAX	1000000UL

#define BUFFER_BYTES	(1024U * 1024U)
#define LARGE_BYTES	(8U * 1024U * 1024U)
/* What the GPU fills at each end of the large buffer, and the words beside
 * it that must stay as they are. */
#define END_BYTES	(64U * 1024U)
#define GUARD_BYTES	4096U

/* No wait for the GPU is longer than this. */
#define WAIT_SECONDS	10

/* The minor of GHCI_VERSION from which the L2 cache can be invalidated. */
#define VERSION_MINOR_1_1	1U

/* A buffer of the GPU that the CPU has mapped. */
struct buffer {
	uint32_t handle;
	uint32_t bytes;
	uint64_t address;		/* of byte 0, as the GPU sees it */
	volatile uint32_t *words;
};

/* The packets of one job. */
struct commands {
	uint32_t dwords[64];
	uint32_t count;
};

static int device = -1;
static uint32_t vm;
/* The GPU has an L2 cache that is invalidated after the CPU wrote. */
static int invalidate_l2;
/* What is tried, for the line of a failure. */
static char stage[64] = "setting up";

static void fail(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));

static void fail(const char *format, ...)
{
	va_list arguments;

	printf("gpu-check: FAIL: %s: ", stage);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
	exit(1);
}

/* An ioctl that a signal does not end; any other error is the caller's. */
static int drm_ioctl(unsigned long request, void *argument)
{
	int ret;

	do
		ret = ioctl(device, request, argument);
	while (ret != 0 && errno == EINTR);

	return ret;
}

static void must_ioctl(const char *name, unsigned long request, void *argument)
{
	if (drm_ioctl(request, argument) != 0)
		fail("%s: %s", name, strerror(errno));
}

static void open_device(const char *path)
{
	struct drm_version version;
	char name[32];

	device = open(path, O_RDWR | O_CLOEXEC);
	if (device < 0)
		fail("cannot open %s: %s", path, strerror(errno));

	memset(&version, 0, sizeof(version));
	memset(name, 0, sizeof(name));
	version.name = name;
	version.name_len = sizeof(name) - 1;
	must_ioctl("DRM_IOCTL_VERSION", DRM_IOCTL_VERSION, &version);
	if (strcmp(name, DRM_GHCI_DRIVER_NAME) != 0)
		fail("%s is driven by \"%s\", not \"%s\"", path, name, DRM_GHCI_DRIVER_NAME);

	printf("gpu-check: %s: driver %s %d.%d\n", path, name, version.version_major, version.version_minor);
}

/* Prints what the driver says of the GPU, and checks that it is one this
 * program can use. */
static void query_device(void)
{
	static uint32_t caps[GHCI_CAPS_MAX_DWORDS];
	static const char *const protections[] = { "none", "IOMMU", "PROT", "MMU" };
	struct drm_ghci_dev_info info;
	struct drm_ghci_dev_query query;
	uint32_t l2_kib;

	memset(&info, 0, sizeof(info));
	memset(&query, 0, sizeof(query));
	query.type = DRM_GHCI_DEV_QUERY_INFO;
	query.size = sizeof(info);
	query.pointer = (uintptr_t)&info;
	must_ioctl("DEV_QUERY of the information", DRM_IOCTL_GHCI_DEV_QUERY, &query);

	memset(&query, 0, sizeof(query));
	query.type = DRM_GHCI_DEV_QUERY_CAPS;
	query.size = sizeof(caps);
	query.pointer = (uintptr_t)caps;
	must_ioctl("DEV_QUERY of the capabilities", DRM_IOCTL_GHCI_DEV_QUERY, &query);
	l2_kib = caps[GHCI_CAP_WORD_MEM_CACHE_CFG] & 0xffffU;

	printf("gpu-check: GHCI version %u.%u\n", info.ghci_version >> 16, info.ghci_version & 0xffffU);
	printf("gpu-check: address mode %s\n", info.address_mode == DRM_GHCI_ADDRESS_FLAT ? "flat" : "MMU");
	printf("gpu-check: protection %s\n",
	       info.protection < sizeof(protections) / sizeof(protections[0]) ? protections[info.protection]
									      : "unknown");
	printf("gpu-check: flags 0x%x:%s%s%s\n", info.flags,
	       info.flags & DRM_GHCI_DEV_INFO_IRQ ? " interrupts" : " polled",
	       info.flags & DRM_GHCI_DEV_INFO_DISPLAY ? " display" : "",
	       info.flags & DRM_GHCI_DEV_INFO_INLINE_SUBMIT ? " inline-submit" : "");
	printf("gpu-check: GPU clock %u Hz\n", info.gclk_hz);
	printf("gpu-check: capabilities %u bytes, DEVICE_CAPS 0x%08x, L2 %u KiB\n", query.size,
	       caps[GHCI_CAP_WORD_DEVICE_CAPS], l2_kib);

	if (info.address_mode != DRM_GHCI_ADDRESS_FLAT || info.protection == DRM_GHCI_PROTECTION_PROT ||
	    !(info.flags & DRM_GHCI_DEV_INFO_INLINE_SUBMIT))
		fail("only the flat address mode without protection is tried");

	invalidate_l2 = l2_kib != 0 && (info.ghci_version & 0xffffU) >= VERSION_MINOR_1_1;
}

static void buffer_create(struct buffer *buffer, uint32_t bytes)
{
	struct drm_ghci_bo_create create;
	struct drm_ghci_bo_mmap_offset map;
	void *address;

	memset(&create, 0, sizeof(create));
	create.size = bytes;
	must_ioctl("BO_CREATE", DRM_IOCTL_GHCI_BO_CREATE, &create);

	memset(&map, 0, sizeof(map));
	map.handle = create.handle;
	must_ioctl("BO_MMAP_OFFSET", DRM_IOCTL_GHCI_BO_MMAP_OFFSET, &map);

	address = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, device, (off_t)map.offset);
	if (address == MAP_FAILED)
		fail("mmap of %u bytes: %s", bytes, strerror(errno));

	buffer->handle = create.handle;
	buffer->bytes = bytes;
	buffer->address = create.gpu_addr;
	buffer->words = address;
}

static void append(struct commands *commands, const void *packet, uint32_t dwords)
{
	if (commands->count + dwords > sizeof(commands->dwords) / sizeof(commands->dwords[0]))
		fail("too many commands");

	memcpy(&commands->dwords[commands->count], packet, dwords * sizeof(uint32_t));
	commands->count += dwords;
}

/* Waits for the copies and fills before it; the flags say what of the GPU's
 * caches is written back or thrown away. */
static void add_barrier(struct commands *commands, uint32_t flags)
{
	GhciCmdBarrier packet = {
		.header = GHCI_MAKE_HEADER(GHCI_CMD_BARRIER, 4, 0),
		.src_stage_mask = GHCI_STAGE_BLT,
		.dst_stage_mask = GHCI_STAGE_BLT,
		.flags = GHCI_BARRIER_FLAG_WAIT_IDLE | flags,
	};

	append(commands, &packet, 4);
}

/* A job starts after the CPU wrote buffers, which an L2 cache may hold. */
static void start_commands(struct commands *commands)
{
	commands->count = 0;
	if (invalidate_l2)
		add_barrier(commands, GHCI_BARRIER_FLAG_INVAL_L2);
}

static void add_fill(struct commands *commands, uint64_t address, uint32_t bytes, uint32_t value)
{
	GhciCmdFillBuffer packet = {
		.header = GHCI_MAKE_HEADER(GHCI_CMD_FILL_BUFFER, 5, 0),
		.dst_va_lo = (uint32_t)address,
		.dst_va_hi = (uint32_t)(address >> 32),
		.size_bytes = bytes,
		.pattern_data = value,
	};

	append(commands, &packet, 5);
}

static void add_copy(struct commands *commands, uint64_t destination, uint64_t source, uint32_t bytes)
{
	GhciCmdCopyBuffer packet = {
		.header = GHCI_MAKE_HEADER(GHCI_CMD_COPY_BUFFER, 8, 0),
		.src_va_lo = (uint32_t)source,
		.src_va_hi = (uint32_t)(source >> 32),
		.dst_va_lo = (uint32_t)destination,
		.dst_va_hi = (uint32_t)(destination >> 32),
		.size_bytes = bytes,
		.flags = GHCI_COPY_BUFFER_FLAG_FLUSH_SRC | GHCI_COPY_BUFFER_FLAG_FLUSH_DST,
	};

	append(commands, &packet, 8);
}

static void check_vm(void)
{
	struct drm_ghci_vm_get_state state;

	memset(&state, 0, sizeof(state));
	state.vm_id = vm;
	must_ioctl("VM_GET_STATE", DRM_IOCTL_GHCI_VM_GET_STATE, &state);
	if (state.state != DRM_GHCI_VM_USABLE)
		fail("the GPU took a fault: the state of the VM is %u (%s)", state.state,
		     state.state == DRM_GHCI_VM_GUILTY ? "guilty" : "innocent");
}

/* Runs the commands, which reach the listed buffers, and waits for the end. */
static void run(const struct commands *commands, const struct drm_ghci_submit_bo *buffers, uint32_t count)
{
	struct drm_ghci_submit_chunk chunk;
	struct drm_ghci_submit submit;
	struct drm_ghci_bo_wait wait;
	struct timespec now;
	uint32_t i;

	memset(&chunk, 0, sizeof(chunk));
	chunk.addr = (uintptr_t)commands->dwords;
	chunk.dwords = commands->count;

	memset(&submit, 0, sizeof(submit));
	submit.vm_id = vm;
	submit.chunks.stride = sizeof(chunk);
	submit.chunks.count = 1;
	submit.chunks.array = (uintptr_t)&chunk;
	submit.bos.stride = sizeof(*buffers);
	submit.bos.count = count;
	submit.bos.array = (uintptr_t)buffers;
	must_ioctl("SUBMIT", DRM_IOCTL_GHCI_SUBMIT, &submit);

	/* The wait ends at a time of the monotonic clock. */
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		fail("clock_gettime: %s", strerror(errno));

	for (i = 0; i < count; i++) {
		memset(&wait, 0, sizeof(wait));
		wait.handle = buffers[i].handle;
		wait.timeout_ns = ((int64_t)now.tv_sec + WAIT_SECONDS) * 1000000000 + now.tv_nsec;
		if (drm_ioctl(DRM_IOCTL_GHCI_BO_WAIT, &wait) != 0) {
			if (errno == ETIMEDOUT)
				fail("the GPU did not finish in %d s", WAIT_SECONDS);
			fail("BO_WAIT: %s", strerror(errno));
		}
	}

	check_vm();
}

/* The value of the word at index, different for every seed. */
static uint32_t pattern(uint32_t seed, uint32_t index)
{
	uint32_t x = seed * 0x9e3779b9U + index * 0x01000193U;

	x ^= x >> 15;
	x *= 0x2c1b3c6dU;
	x ^= x >> 12;

	return x;
}

static void expect_word(const char *name, const struct buffer *buffer, uint32_t index, uint32_t expected)
{
	uint32_t got = buffer->words[index];

	if (got != expected)
		fail("%s buffer at offset 0x%x (GPU address 0x%llx): expected 0x%08x, got 0x%08x", name,
		     index * 4U, (unsigned long long)(buffer->address + index * 4ULL), expected, got);
}

/* The GPU fills the first and the last END_BYTES of a buffer of 8 MiB; what
 * lies beside them stays as the CPU wrote it. */
static void try_large_buffer(void)
{
	const uint32_t first_value = 0x5a3c0f1eU;
	const uint32_t last_value = 0xc3a5f0e1U;
	const uint32_t tail = (LARGE_BYTES - END_BYTES) / 4U;
	const uint32_t tail_guard = tail - GUARD_BYTES / 4U;
	struct drm_ghci_submit_bo list;
	struct commands commands;
	struct buffer large;
	uint32_t i;

	snprintf(stage, sizeof(stage), "the 8 MiB buffer");
	buffer_create(&large, LARGE_BYTES);

	for (i = 0; i < (END_BYTES + GUARD_BYTES) / 4U; i++)
		large.words[i] = pattern(0, i);
	for (i = tail_guard; i < LARGE_BYTES / 4U; i++)
		large.words[i] = pattern(0, i);

	start_commands(&commands);
	add_fill(&commands, large.address, END_BYTES, first_value);
	add_fill(&commands, large.address + LARGE_BYTES - END_BYTES, END_BYTES, last_value);

	memset(&list, 0, sizeof(list));
	list.handle = large.handle;
	list.flags = DRM_GHCI_SUBMIT_BO_WRITE;
	run(&commands, &list, 1);

	for (i = 0; i < END_BYTES / 4U; i++)
		expect_word("the large", &large, i, first_value);
	for (; i < (END_BYTES + GUARD_BYTES) / 4U; i++)
		expect_word("the large", &large, i, pattern(0, i));
	for (i = tail_guard; i < tail; i++)
		expect_word("the large", &large, i, pattern(0, i));
	for (; i < LARGE_BYTES / 4U; i++)
		expect_word("the large", &large, i, last_value);

	printf("gpu-check: 8 MiB buffer at GPU address 0x%llx: both ends filled\n",
	       (unsigned long long)large.address);
}

/* One round: new values in both buffers, a fill of a part of the source and a
 * copy of the whole of it to the destination. */
static void try_round(const struct buffer *source, const struct buffer *destination, uint32_t seed)
{
	/* A part of the source, at a place and of a size that move. */
	const uint32_t start = 4096U / 4U + seed % 1024U;
	const uint32_t count = 256U * 1024U / 4U + seed % 512U;
	const uint32_t value = 0xf1110000U ^ (seed * 0x10001U);
	struct drm_ghci_submit_bo list[2];
	struct commands commands;
	uint32_t i;

	for (i = 0; i < BUFFER_BYTES / 4U; i++) {
		source->words[i] = pattern(seed, i);
		destination->words[i] = ~pattern(seed, i);
	}

	start_commands(&commands);
	add_fill(&commands, source->address + start * 4ULL, count * 4U, value);
	/* The copy reads what the fill wrote. */
	add_barrier(&commands, GHCI_BARRIER_FLAG_FLUSH_L1_DATA | GHCI_BARRIER_FLAG_INVAL_L1_DATA |
		    GHCI_BARRIER_FLAG_FLUSH_L2);
	add_copy(&commands, destination->address, source->address, BUFFER_BYTES);

	memset(list, 0, sizeof(list));
	list[0].handle = source->handle;
	list[0].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
	list[1].handle = destination->handle;
	list[1].flags = DRM_GHCI_SUBMIT_BO_WRITE;
	run(&commands, list, 2);

	for (i = 0; i < BUFFER_BYTES / 4U; i++) {
		uint32_t expected = i >= start && i - start < count ? value : pattern(seed, i);

		expect_word("the source", source, i, expected);
		expect_word("the destination", destination, i, expected);
	}
}

static void usage(void)
{
	fprintf(stderr, "usage: gpu-check [-n ROUNDS] [DEVICE]\n");
	exit(1);
}

int main(int argc, char **argv)
{
	struct drm_ghci_vm_create create;
	struct buffer source, destination;
	const char *path = DEVICE_DEFAULT;
	unsigned long rounds = ROUNDS_DEFAULT;
	unsigned long round;
	char *end;
	int option;

	/* The lines come out as they are made, also into a file. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	while ((option = getopt(argc, argv, "n:")) != -1) {
		if (option != 'n')
			usage();
		errno = 0;
		rounds = strtoul(optarg, &end, 10);
		if (errno != 0 || end == optarg || *end != '\0' || rounds == 0 || rounds > ROUNDS_MAX)
			usage();
	}
	if (argc - optind > 1)
		usage();
	if (argc - optind == 1)
		path = argv[optind];

	open_device(path);
	query_device();

	memset(&create, 0, sizeof(create));
	must_ioctl("VM_CREATE", DRM_IOCTL_GHCI_VM_CREATE, &create);
	vm = create.vm_id;

	try_large_buffer();

	snprintf(stage, sizeof(stage), "setting up");
	buffer_create(&source, BUFFER_BYTES);
	buffer_create(&destination, BUFFER_BYTES);

	for (round = 0; round < rounds; round++) {
		snprintf(stage, sizeof(stage), "round %lu", round + 1);
		try_round(&source, &destination, (uint32_t)round + 1U);
	}

	snprintf(stage, sizeof(stage), "the end");
	check_vm();

	printf("gpu-check: PASS %lu rounds\n", rounds);

	return 0;
}
